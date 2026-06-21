/**
 * ESP OTA Server  (Cloud Run + Cloud Storage + Firestore)
 * ----------------------------------------------------------------------------
 * Firmware binaries  -> Google Cloud Storage  (bucket = GCS_BUCKET)
 * Metadata (devices, -> Firestore             (durable + shared across the
 *   firmwares, events)                          up-to-3 Cloud Run instances)
 *
 * Why this rewrite: the old version wrote the SQLite DB *and* the .bin files to
 * Cloud Run's ephemeral, per-instance disk. With autoscaling (maxScale 3) and
 * scale-to-zero, each instance had its own throwaway copy, so /api/check could
 * offer a firmware that /api/firmware/:id on another instance then 404'd, and
 * everything was wiped on redeploy. GCS + Firestore are both shared + durable,
 * which fixes the 404s. Range streaming is handled explicitly so the ESP32's
 * partial_http_download (Range requests) gets correct 206 responses.
 *
 * The HTTP API and JSON shapes are identical to before, so the ESP32 firmware
 * and the React dashboard need no changes.
 *
 * Required IAM on the Cloud Run service account:
 *   - roles/datastore.user                 (Firestore read/write)
 *   - roles/storage.objectAdmin on bucket  (read/write/delete blobs)
 * Firestore must be enabled in Native mode for the project.
 */

import express  from 'express';
import multer   from 'multer';
import cors     from 'cors';
import crypto   from 'crypto';
import { Storage }            from '@google-cloud/storage';
import { Firestore } from '@google-cloud/firestore';

// ── Config ──────────────────────────────────────────────────────────────────
const PORT         = process.env.PORT         || 8080;          // Cloud Run sets PORT=8080
const ADMIN_SECRET = process.env.ADMIN_SECRET || 'secret123';
const GCS_BUCKET   = process.env.GCS_BUCKET;
const MAX_FW_MB    = Number(process.env.MAX_FW_MB || 16);       // upload size cap (MB)

if (!GCS_BUCKET) {
  console.error('FATAL: GCS_BUCKET env var is not set. Refusing to start so we ' +
                'do not silently fall back to ephemeral disk.');
  process.exit(1);
}

// On Cloud Run these use Application Default Credentials (the service account)
// automatically — no key file needed, provided the IAM roles above are granted.
const storage = new Storage();
const bucket  = storage.bucket(GCS_BUCKET);
const fsdb    = new Firestore();

const devicesCol   = fsdb.collection('devices');
const firmwaresCol = fsdb.collection('firmwares');
const eventsCol    = fsdb.collection('events');

const nowSecs = () => Math.floor(Date.now() / 1000);
const objectNameFor = (id) => `firmware/${id}.bin`;

// ── App ───────────────────────────────────────────────────────────────────────
const app = express();
// Cloud Run terminates TLS at the front end and forwards plain HTTP with an
// X-Forwarded-Proto header. Trust it so req.protocol is "https" (otherwise the
// download URL in /api/check comes out as http:// and the modem can't fetch it)
// and req.ip is the real device IP rather than the internal proxy address.
app.set('trust proxy', true);
app.use(cors());
app.use(express.json());

const auth = (req, res, next) => {
  const token = req.headers['x-secret'] || req.query.secret;
  if (token !== ADMIN_SECRET) return res.status(401).json({ error: 'Unauthorized' });
  next();
};

async function log(deviceId, type, message) {
  try {
    await eventsCol.add({ device_id: deviceId || 'system', type, message, ts: nowSecs() });
  } catch (e) {
    console.error('log() failed:', e.message);
  }
}

// Upload straight into memory, then stream to GCS. memoryStorage keeps the file
// in RAM only for the duration of the (rare, admin-only) upload request.
const upload = multer({
  storage: multer.memoryStorage(),
  limits:  { fileSize: MAX_FW_MB * 1024 * 1024 },
  fileFilter: (req, file, cb) =>
    file.originalname.toLowerCase().endsWith('.bin')
      ? cb(null, true)
      : cb(new Error('Only .bin files allowed')),
});

// ── Device-facing routes (no auth — ESP32 calls these) ────────────────────────

// ESP32 polls this to check for updates
app.get('/api/check', async (req, res) => {
  try {
    const id      = req.headers['x-device-id'];
    const version = req.headers['x-version'] || '0.0.0';
    const rssi    = req.headers['x-rssi']    || '';
    const ip      = req.ip;

    if (!id) return res.status(400).json({ error: 'x-device-id header required' });

    const ref  = devicesCol.doc(id);
    const snap = await ref.get();
    if (!snap.exists) {
      await ref.set({
        current_version: version, pending_version: null,
        last_seen: nowSecs(), ip, rssi, created_at: nowSecs(),
      });
      await log(id, 'registered', `First seen at ${ip}`);
    } else {
      await ref.set({ current_version: version, last_seen: nowSecs(), ip, rssi }, { merge: true });
    }

    const device = (await ref.get()).data();

    // Only firmware uploaded FOR this device is eligible (single-field query,
    // no composite index needed; we sort/pick in memory).
    const q = await firmwaresCol.where('device_id', '==', id).get();
    const mine = q.docs.map(doc => ({ id: doc.id, ...doc.data() }))
                       .sort((a, b) => (b.created_at || 0) - (a.created_at || 0));

    let firmware = null;
    if (device.pending_version) {
      firmware = mine.find(f => f.version === device.pending_version) || null;
    }
    if (!firmware) {
      firmware = mine[0] || null;   // newest build for this device
    }

    if (!firmware || firmware.version === version) {
      return res.json({ update: false });
    }

    await log(id, 'update_offered', `${version} → ${firmware.version}`);

    const base = `${req.protocol}://${req.get('host')}`;
    res.json({
      update:  true,
      version: firmware.version,
      url:     `${base}/api/firmware/${firmware.id}`,
      md5:     firmware.md5,
      size:    firmware.size,
    });
  } catch (e) {
    console.error('/api/check error:', e);
    res.status(500).json({ error: 'check failed' });
  }
});

// ESP32 downloads the .bin from here — streamed from GCS with Range support
app.get('/api/firmware/:id', async (req, res) => {
  try {
    const snap = await firmwaresCol.doc(req.params.id).get();
    if (!snap.exists) return res.status(404).json({ error: 'Not found' });
    const fw = snap.data();

    const obj = bucket.file(fw.object_name || objectNameFor(req.params.id));
    const [exists] = await obj.exists();
    if (!exists) return res.status(404).json({ error: 'File missing in storage' });

    const total = fw.size;
    res.setHeader('Accept-Ranges', 'bytes');
    res.setHeader('Content-Type', 'application/octet-stream');
    // Tell the Firebase/CDN layer (and any proxy) never to cache firmware bytes.
    res.setHeader('Cache-Control', 'no-store');

    const range = req.headers.range;
    const deviceId = req.headers['x-device-id'] || 'unknown';

    if (range) {
      const m = /^bytes=(\d+)-(\d*)$/.exec(range);
      if (!m) {
        res.setHeader('Content-Range', `bytes */${total}`);
        return res.status(416).end();
      }
      const start = parseInt(m[1], 10);
      const end   = m[2] ? Math.min(parseInt(m[2], 10), total - 1) : total - 1;
      if (Number.isNaN(start) || start > end || start >= total) {
        res.setHeader('Content-Range', `bytes */${total}`);
        return res.status(416).end();
      }
      // Log only the first chunk so partial downloads don't flood the event log
      if (start === 0) await log(deviceId, 'download_start', `Downloading v${fw.version}`);

      res.status(206);
      res.setHeader('Content-Range', `bytes ${start}-${end}/${total}`);
      res.setHeader('Content-Length', end - start + 1);
      obj.createReadStream({ start, end })
         .on('error', (e) => { console.error('GCS stream error:', e.message); if (!res.headersSent) res.status(500).end(); else res.destroy(); })
         .pipe(res);
    } else {
      await log(deviceId, 'download_start', `Downloading v${fw.version}`);
      res.status(200);
      res.setHeader('Content-Length', total);
      obj.createReadStream()
         .on('error', (e) => { console.error('GCS stream error:', e.message); if (!res.headersSent) res.status(500).end(); else res.destroy(); })
         .pipe(res);
    }
  } catch (e) {
    console.error('/api/firmware error:', e);
    if (!res.headersSent) res.status(500).json({ error: 'download failed' });
  }
});

// ESP32 reports success/failure after an OTA attempt
app.post('/api/report', async (req, res) => {
  try {
    const { device_id, version, success, error } = req.body;
    if (!device_id) return res.status(400).json({ error: 'device_id required' });

    if (success) {
      await devicesCol.doc(device_id).set(
        { current_version: version, pending_version: null }, { merge: true });
      await log(device_id, 'update_success', `Now on v${version}`);
    } else {
      await log(device_id, 'update_failed', error || 'Unknown error');
    }
    res.json({ ok: true });
  } catch (e) {
    console.error('/api/report error:', e);
    res.status(500).json({ error: 'report failed' });
  }
});

// ── Admin routes (dashboard) ──────────────────────────────────────────────────

// Upload a new .bin firmware
app.post('/api/upload', auth, upload.single('file'), async (req, res) => {
  try {
    if (!req.file) return res.status(400).json({ error: 'No .bin file' });

    const { version, notes, device_id } = req.body;
    if (!version || !/^\d+\.\d+\.\d+$/.test(version)) {
      return res.status(400).json({ error: 'version must be like 1.0.0' });
    }
    const devId = (device_id && String(device_id).trim()) || null;

    // Version must be unique within a device (single-field query + JS check,
    // so no composite index is required).
    const existing = devId
      ? (await firmwaresCol.where('device_id', '==', devId).get()).docs
      : (await firmwaresCol.where('version', '==', version).get()).docs;
    const clash = devId
      ? existing.some(d => d.data().version === version)
      : existing.length > 0;
    if (clash) return res.status(409).json({ error: `v${version} already exists for this device` });

    const id   = crypto.randomUUID();
    const md5  = crypto.createHash('md5').update(req.file.buffer).digest('hex');
    const name = objectNameFor(id);

    await bucket.file(name).save(req.file.buffer, {
      resumable: false,
      contentType: 'application/octet-stream',
      metadata: { metadata: { version, md5 } },
    });

    await firmwaresCol.doc(id).set({
      version,
      device_id:   devId,
      filename:    req.file.originalname,
      object_name: name,
      size:        req.file.size,
      md5,
      notes:       notes || '',
      created_at:  nowSecs(),
    });

    await log(devId || 'system', 'firmware_uploaded', `v${version} (${req.file.size} bytes)`);
    res.json({ ok: true, id, version, md5 });
  } catch (e) {
    console.error('/api/upload error:', e);
    res.status(500).json({ error: 'upload failed' });
  }
});

// Rename a device — sets a friendly display name shown in the dashboard
app.post('/api/device/:id', auth, async (req, res) => {
  try {
    const { name } = req.body || {};
    const clean = name && String(name).trim();
    await devicesCol.doc(req.params.id).set({ name: clean || null }, { merge: true });
    res.json({ ok: true });
  } catch (e) {
    console.error('/api/device rename error:', e);
    res.status(500).json({ error: 'rename failed' });
  }
});

// List devices
app.get('/api/devices', auth, async (req, res) => {
  try {
    const now  = nowSecs();
    const snap = await devicesCol.get();
    const devices = snap.docs
      .map(d => ({ id: d.id, ...d.data() }))
      .sort((a, b) => (b.last_seen || 0) - (a.last_seen || 0))
      .map(d => ({
        ...d,
        name:          d.name ?? null,
        pending_version: d.pending_version ?? null,
        online:        d.last_seen ? (now - d.last_seen) < 3600 : false,
        last_seen_ago: d.last_seen ? ago(now - d.last_seen) : 'Never',
      }));
    res.json(devices);
  } catch (e) {
    console.error('/api/devices error:', e);
    res.status(500).json({ error: 'list devices failed' });
  }
});

// List firmware releases — optionally scoped to one device via ?device_id=
app.get('/api/firmwares', auth, async (req, res) => {
  try {
    const devId = req.query.device_id;
    let docs;
    if (devId) {
      docs = (await firmwaresCol.where('device_id', '==', String(devId)).get()).docs;
    } else {
      docs = (await firmwaresCol.orderBy('created_at', 'desc').get()).docs;
    }
    const out = docs.map(d => ({ id: d.id, ...d.data() }))
                    .sort((a, b) => (b.created_at || 0) - (a.created_at || 0));
    res.json(out);
  } catch (e) {
    console.error('/api/firmwares error:', e);
    res.status(500).json({ error: 'list firmwares failed' });
  }
});

// Deploy a version to a specific device (per-device model)
app.post('/api/deploy', auth, async (req, res) => {
  try {
    const { version, device_id } = req.body;
    if (!version)   return res.status(400).json({ error: 'version required' });
    if (!device_id) return res.status(400).json({ error: 'device_id required' });

    // The version must belong to this device.
    const docs = (await firmwaresCol.where('device_id', '==', device_id).get()).docs;
    if (!docs.some(d => d.data().version === version)) {
      return res.status(404).json({ error: `v${version} not found for this device` });
    }

    await devicesCol.doc(device_id).set({ pending_version: version }, { merge: true });
    await log(device_id, 'deploy_queued', `v${version} queued`);
    res.json({ ok: true });
  } catch (e) {
    console.error('/api/deploy error:', e);
    res.status(500).json({ error: 'deploy failed' });
  }
});

// Delete a firmware release (blob + metadata)
app.delete('/api/firmware/:id', auth, async (req, res) => {
  try {
    const ref  = firmwaresCol.doc(req.params.id);
    const snap = await ref.get();
    if (!snap.exists) return res.status(404).json({ error: 'Not found' });
    const fw = snap.data();

    await bucket.file(fw.object_name || objectNameFor(req.params.id))
      .delete({ ignoreNotFound: true });
    await ref.delete();
    res.json({ ok: true });
  } catch (e) {
    console.error('/api/firmware DELETE error:', e);
    res.status(500).json({ error: 'delete failed' });
  }
});

// Recent events
app.get('/api/events', auth, async (req, res) => {
  try {
    const snap = await eventsCol.orderBy('ts', 'desc').limit(100).get();
    res.json(snap.docs.map((d, i) => ({ id: i, ...d.data() })));
  } catch (e) {
    console.error('/api/events error:', e);
    res.status(500).json({ error: 'list events failed' });
  }
});

// Health
app.get('/api/health', (req, res) => res.json({ ok: true, ts: Date.now() }));

// ── Multer / generic error handler (turns "File too large" into a clean 413) ──
app.use((err, req, res, next) => {
  if (err instanceof multer.MulterError) {
    if (err.code === 'LIMIT_FILE_SIZE') {
      return res.status(413).json({ error: `File too large (max ${MAX_FW_MB} MB)` });
    }
    return res.status(400).json({ error: err.message });
  }
  if (err) return res.status(400).json({ error: err.message });
  next();
});

// ── Helpers ───────────────────────────────────────────────────────────────────
function ago(secs) {
  if (secs < 60)    return `${secs}s ago`;
  if (secs < 3600)  return `${Math.floor(secs / 60)}m ago`;
  if (secs < 86400) return `${Math.floor(secs / 3600)}h ago`;
  return `${Math.floor(secs / 86400)}d ago`;
}

app.listen(PORT, () => {
  console.log(`\n🚀  ESP OTA Server on :${PORT}`);
  console.log(`   Bucket    : gs://${GCS_BUCKET}`);
  console.log(`   Metadata  : Firestore`);
  console.log(`   Max upload: ${MAX_FW_MB} MB\n`);
});
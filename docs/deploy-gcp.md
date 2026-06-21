# ESP32 OTA System — Deploy on Google Cloud (GCP)
### Complete Guide, From Scratch, For Beginners

---

## What Are We Building?

Imagine you have an ESP32 (a tiny computer) sitting somewhere in a factory, a field, or a room — connected to the internet via a 4G SIM card. You want to update its software **without physically going there**.

Here is what the full system looks like:

```
YOU (at your desk)
  ↓  1. Build new firmware (.bin file) on your PC
  ↓  2. Open dashboard in browser → upload .bin
  ↓
BACKEND SERVER (on Google Cloud, running 24/7)
  ↓  3. Stores the .bin file
  ↓  4. Waits for ESP32 to ask "any updates?"
  ↓
ESP32 (anywhere in the world, connected via 4G SIM)
  ↓  5. Polls server every 30 minutes: "Any new firmware?"
  ↓  6. Server says "Yes! Download this."
  ↓  7. ESP32 downloads and flashes itself
  ↓  8. Reboots with new firmware
  ↓  9. Reports back: "Success!"
      (If new firmware crashes → auto rolls back to old version)
```

---

## Can You Use GCP Instead of Railway?

**YES, absolutely.** The backend is just a Node.js server. It doesn't care whether it runs on Railway, GCP, Render, or your own PC. Railway was just an example.

For GCP, the best service to use is called **Cloud Run**. Here's why it's perfect:

- It runs your Node.js server as a container
- It is **free for small usage** (first 2 million requests/month free)
- It gives you a public HTTPS URL your ESP32 can reach
- You don't need to manage any servers or Linux machines
- Files are stored in **Google Cloud Storage** (like a hard drive in the cloud)
- The database uses **Google Cloud SQL** (PostgreSQL) or we keep SQLite on a persistent disk

> **Simple version:** Cloud Run = "plug in your code, get a URL, pay almost nothing."

---

## Overview of What You'll Do

| Step | What | Where | Time |
|------|------|--------|------|
| 1 | Understand the folder structure | Your PC | 5 min |
| 2 | Modify server code for GCP | Your PC | 20 min |
| 3 | Create GCP project + enable APIs | GCP Console | 15 min |
| 4 | Create a Cloud Storage bucket | GCP Console | 5 min |
| 5 | Deploy backend to Cloud Run | Terminal | 20 min |
| 6 | Deploy frontend to Firebase Hosting | Terminal | 15 min |
| 7 | Configure and flash ESP32 | Your PC + USB | 30 min |
| 8 | Test the full flow | Browser | 10 min |

---

## Part 1 — Understanding What You Already Have

Your zip file has 3 folders:

```
esp_ota/
├── server/      ← The backend (Node.js). This is what we deploy on GCP.
├── frontend/    ← The dashboard (React). You open this in your browser.
└── esp32/       ← The ESP32 firmware code. You compile and flash this.
```

### How the original Railway version works

The `server/index.js` uses:
- **SQLite** (a simple file-based database — like an Excel file that your code reads)
- **Local disk** to store the `.bin` files

On Railway, both worked fine because Railway gave you a persistent disk.

On GCP Cloud Run, the disk is **temporary** — it gets wiped when the server restarts. So we need to change:
- **SQLite → keep SQLite but store it on a GCP Persistent Disk** (simplest approach)
- **Local file storage → Google Cloud Storage** (a proper file bucket)

---

## Part 2 — Setting Up Your PC (Prerequisites)

Before touching GCP, make sure your PC has these tools installed.

### A. Install Node.js

Go to https://nodejs.org → download the **LTS** version → install with all defaults.

Test it worked:
```bash
node --version
# Should print something like: v20.11.0
```

### B. Install Google Cloud CLI (gcloud)

This is the command-line tool that talks to GCP.

Go to: https://cloud.google.com/sdk/docs/install

- **Windows:** Download the installer → run it → follow the wizard
- **Mac:** Run this in Terminal:
  ```bash
  brew install --cask google-cloud-sdk
  ```
- **Linux (Ubuntu/Debian):**
  ```bash
  curl https://packages.cloud.google.com/apt/doc/apt-key.gpg | sudo gpg --dearmor -o /usr/share/keyrings/cloud.google.gpg
  echo "deb [signed-by=/usr/share/keyrings/cloud.google.gpg] https://packages.cloud.google.com/apt cloud-sdk main" | sudo tee /etc/apt/sources.list.d/google-cloud-sdk.list
  sudo apt-get update && sudo apt-get install google-cloud-cli
  ```

Test it worked:
```bash
gcloud --version
# Should print Google Cloud SDK version
```

### C. Install Docker

Docker packages your server into a "container" (a self-contained box with everything it needs).

Go to https://www.docker.com/products/docker-desktop → download → install.

Test it worked:
```bash
docker --version
# Should print: Docker version 24.x.x
```

### D. Install Git

Go to https://git-scm.com/downloads → install with all defaults.

---

## Part 3 — Set Up Google Cloud

### A. Create a Google Account (if you don't have one)

Go to https://accounts.google.com/signup

### B. Go to Google Cloud Console

Open your browser → go to https://console.cloud.google.com

The first time, Google will ask you to accept terms. Do that.

### C. Create a New Project

Think of a GCP "project" like a folder that holds all your resources (server, storage, database).

1. Click the project dropdown at the top (it might say "Select a project")
2. Click **NEW PROJECT**
3. Project name: `esp-ota` (or anything you like)
4. Click **CREATE**
5. Wait ~10 seconds, then select your new project from the dropdown

### D. Enable Billing

GCP requires a billing account even for free-tier usage. You won't be charged if you stay within free limits.

1. In the GCP Console, go to the hamburger menu (☰) → **Billing**
2. Click **Link a billing account** → **Create billing account**
3. Fill in your country, payment method (credit/debit card)

> **Don't worry:** Cloud Run free tier = 2 million requests/month. Cloud Storage free tier = 5 GB. You will not be charged for a small OTA system.

### E. Enable Required APIs

GCP services are "off" by default. You have to turn on the ones you need.

Run this in your terminal (you'll be prompted to log in the first time):

```bash
gcloud auth login
# A browser window opens → sign in with your Google account → come back to terminal

gcloud config set project esp-ota
# If your project ID is different, use that instead of "esp-ota"

# Enable the services we need
gcloud services enable run.googleapis.com
gcloud services enable storage.googleapis.com
gcloud services enable cloudbuild.googleapis.com
gcloud services enable secretmanager.googleapis.com
```

Each command takes 10-30 seconds. You'll see "Operation finished successfully."

---

## Part 4 — Create a Cloud Storage Bucket

A "bucket" is like a folder in the cloud where we store the `.bin` firmware files.

```bash
# Replace YOUR_PROJECT_ID with your actual GCP project ID
# You can find it in the GCP Console top bar

gcloud storage buckets create gs://esp-ota-firmware \
  --location=asia-south1 \
  --uniform-bucket-level-access
```

> `asia-south1` = Mumbai region (closest to India). Use this for fast speeds if you're in India.

Test it worked:
```bash
gcloud storage buckets list
# Should list: gs://esp-ota-firmware/
```

---

## Part 5 — Modify the Server Code for GCP

The original `server/index.js` stores files on local disk. We need to change it to use Cloud Storage instead.

### A. Get the code onto your PC

If you haven't already, extract the zip file you downloaded.

Open a terminal and go into the `server` folder:
```bash
cd path/to/esp_ota/server
```

### B. Install the GCP Storage library

```bash
npm install @google-cloud/storage
```

### C. Replace `server/index.js` entirely

Open `server/index.js` in a text editor (VS Code, Notepad++, anything) and replace the **entire file** with this:

```javascript
/**
 * ESP OTA Server — GCP Version
 * Runs on Cloud Run. Stores .bin files in Google Cloud Storage.
 * SQLite database stored locally (Cloud Run persistent volume).
 */

import express   from 'express';
import multer    from 'multer';
import cors      from 'cors';
import crypto    from 'crypto';
import fs        from 'fs';
import path      from 'path';
import { fileURLToPath } from 'url';
import Database  from 'better-sqlite3';
import { Storage } from '@google-cloud/storage';

const __dirname    = path.dirname(fileURLToPath(import.meta.url));
const PORT         = process.env.PORT         || 4000;
const ADMIN_SECRET = process.env.ADMIN_SECRET || 'secret123';
const DB_PATH      = process.env.DB_PATH      || path.join(__dirname, 'ota.db');
const BUCKET_NAME  = process.env.GCS_BUCKET   || 'esp-ota-firmware';

// Google Cloud Storage client
// On Cloud Run, it auto-detects credentials. No key file needed.
const gcs    = new Storage();
const bucket = gcs.bucket(BUCKET_NAME);

// ── Database ──────────────────────────────────────────────────────────────────
const db = new Database(DB_PATH);
db.exec(`
  CREATE TABLE IF NOT EXISTS devices (
    id              TEXT PRIMARY KEY,
    name            TEXT,
    current_version TEXT DEFAULT '0.0.0',
    pending_version TEXT,
    last_seen       INTEGER,
    ip              TEXT,
    rssi            TEXT,
    created_at      INTEGER DEFAULT (unixepoch())
  );
  CREATE TABLE IF NOT EXISTS firmwares (
    id          TEXT PRIMARY KEY,
    version     TEXT NOT NULL UNIQUE,
    filename    TEXT NOT NULL,
    size        INTEGER,
    md5         TEXT,
    notes       TEXT,
    created_at  INTEGER DEFAULT (unixepoch())
  );
  CREATE TABLE IF NOT EXISTS events (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    device_id   TEXT,
    type        TEXT,
    message     TEXT,
    ts          INTEGER DEFAULT (unixepoch())
  );
`);

// ── File upload (multer stores in /tmp first, then we push to GCS) ─────────────
const upload = multer({
  storage: multer.memoryStorage(),   // keep in RAM, not disk
  limits: { fileSize: 4 * 1024 * 1024 },
  fileFilter: (req, file, cb) =>
    path.extname(file.originalname) === '.bin'
      ? cb(null, true)
      : cb(new Error('Only .bin files allowed')),
});

// ── App ───────────────────────────────────────────────────────────────────────
const app = express();
app.use(cors());
app.use(express.json());

const auth = (req, res, next) => {
  const token = req.headers['x-secret'] || req.query.secret;
  if (token !== ADMIN_SECRET) return res.status(401).json({ error: 'Unauthorized' });
  next();
};

const log = (deviceId, type, message) =>
  db.prepare('INSERT INTO events (device_id, type, message) VALUES (?,?,?)')
    .run(deviceId || 'system', type, message);

// ── Device-facing routes ──────────────────────────────────────────────────────

app.get('/api/check', (req, res) => {
  const id      = req.headers['x-device-id'];
  const version = req.headers['x-version'] || '0.0.0';
  const rssi    = req.headers['x-rssi']    || '';
  const ip      = req.ip;
  const now     = Math.floor(Date.now() / 1000);

  if (!id) return res.status(400).json({ error: 'x-device-id header required' });

  const existing = db.prepare('SELECT * FROM devices WHERE id = ?').get(id);
  if (!existing) {
    db.prepare('INSERT INTO devices (id, current_version, last_seen, ip, rssi) VALUES (?,?,?,?,?)')
      .run(id, version, now, ip, rssi);
    log(id, 'registered', `First seen at ${ip}`);
  } else {
    db.prepare('UPDATE devices SET current_version=?, last_seen=?, ip=?, rssi=? WHERE id=?')
      .run(version, now, ip, rssi, id);
  }

  const device = db.prepare('SELECT * FROM devices WHERE id = ?').get(id);

  let firmware = null;
  if (device.pending_version) {
    firmware = db.prepare('SELECT * FROM firmwares WHERE version = ?').get(device.pending_version);
  }
  if (!firmware) {
    firmware = db.prepare('SELECT * FROM firmwares ORDER BY created_at DESC LIMIT 1').get();
  }

  if (!firmware || firmware.version === version) {
    return res.json({ update: false });
  }

  log(id, 'update_offered', `${version} → ${firmware.version}`);

  const base = `${req.protocol}://${req.get('host')}`;
  res.json({
    update:  true,
    version: firmware.version,
    url:     `${base}/api/firmware/${firmware.id}`,
    md5:     firmware.md5,
    size:    firmware.size,
  });
});

// Stream .bin file directly from GCS to the ESP32
app.get('/api/firmware/:id', async (req, res) => {
  const fw = db.prepare('SELECT * FROM firmwares WHERE id = ?').get(req.params.id);
  if (!fw) return res.status(404).json({ error: 'Not found' });

  const deviceId = req.headers['x-device-id'] || 'unknown';
  log(deviceId, 'download_start', `Downloading v${fw.version}`);

  res.setHeader('Content-Type', 'application/octet-stream');
  res.setHeader('Content-Length', fw.size);

  // Stream directly from Cloud Storage → ESP32
  bucket.file(fw.filename).createReadStream()
    .on('error', (err) => {
      console.error('GCS stream error:', err);
      res.status(500).end();
    })
    .pipe(res);
});

app.post('/api/report', (req, res) => {
  const { device_id, version, success, error } = req.body;
  if (!device_id) return res.status(400).json({ error: 'device_id required' });

  if (success) {
    db.prepare('UPDATE devices SET current_version=?, pending_version=NULL WHERE id=?')
      .run(version, device_id);
    log(device_id, 'update_success', `Now on v${version}`);
  } else {
    log(device_id, 'update_failed', error || 'Unknown error');
  }
  res.json({ ok: true });
});

// ── Admin routes ──────────────────────────────────────────────────────────────

// Upload .bin → store in Cloud Storage
app.post('/api/upload', auth, upload.single('file'), async (req, res) => {
  if (!req.file) return res.status(400).json({ error: 'No .bin file' });

  const { version, notes } = req.body;
  if (!version || !/^\d+\.\d+\.\d+$/.test(version)) {
    return res.status(400).json({ error: 'version must be like 1.0.0' });
  }

  if (db.prepare('SELECT id FROM firmwares WHERE version=?').get(version)) {
    return res.status(409).json({ error: `v${version} already exists` });
  }

  const md5      = crypto.createHash('md5').update(req.file.buffer).digest('hex');
  const id       = crypto.randomUUID();
  const filename = `${Date.now()}_${req.file.originalname}`;

  try {
    // Upload buffer to Cloud Storage
    await bucket.file(filename).save(req.file.buffer, {
      contentType: 'application/octet-stream',
      metadata: { md5Hash: md5 },
    });
  } catch (err) {
    console.error('GCS upload error:', err);
    return res.status(500).json({ error: 'Failed to store file in GCS' });
  }

  db.prepare('INSERT INTO firmwares (id,version,filename,size,md5,notes) VALUES (?,?,?,?,?,?)')
    .run(id, version, filename, req.file.size, md5, notes || '');

  log('system', 'firmware_uploaded', `v${version} (${req.file.size} bytes)`);
  res.json({ ok: true, id, version, md5 });
});

app.get('/api/devices', auth, (req, res) => {
  const now = Math.floor(Date.now() / 1000);
  const devices = db.prepare('SELECT * FROM devices ORDER BY last_seen DESC').all()
    .map(d => ({
      ...d,
      online: d.last_seen ? (now - d.last_seen) < 3600 : false,
      last_seen_ago: d.last_seen ? ago(now - d.last_seen) : 'Never',
    }));
  res.json(devices);
});

app.get('/api/firmwares', auth, (req, res) => {
  res.json(db.prepare('SELECT * FROM firmwares ORDER BY created_at DESC').all());
});

app.post('/api/deploy', auth, (req, res) => {
  const { version, device_id } = req.body;
  if (!version) return res.status(400).json({ error: 'version required' });

  const fw = db.prepare('SELECT * FROM firmwares WHERE version=?').get(version);
  if (!fw) return res.status(404).json({ error: `v${version} not found` });

  if (device_id) {
    db.prepare('UPDATE devices SET pending_version=? WHERE id=?').run(version, device_id);
    log(device_id, 'deploy_queued', `v${version} queued`);
  } else {
    db.prepare('UPDATE devices SET pending_version=?').run(version);
    log('system', 'deploy_queued', `v${version} queued for all devices`);
  }
  res.json({ ok: true });
});

app.delete('/api/firmware/:id', auth, async (req, res) => {
  const fw = db.prepare('SELECT * FROM firmwares WHERE id=?').get(req.params.id);
  if (!fw) return res.status(404).json({ error: 'Not found' });

  try {
    await bucket.file(fw.filename).delete({ ignoreNotFound: true });
  } catch (err) {
    console.error('GCS delete error:', err);
  }
  db.prepare('DELETE FROM firmwares WHERE id=?').run(req.params.id);
  res.json({ ok: true });
});

app.get('/api/events', auth, (req, res) => {
  res.json(db.prepare('SELECT * FROM events ORDER BY ts DESC LIMIT 100').all());
});

app.get('/api/health', (req, res) => res.json({ ok: true, ts: Date.now() }));

function ago(secs) {
  if (secs < 60)    return `${secs}s ago`;
  if (secs < 3600)  return `${Math.floor(secs / 60)}m ago`;
  if (secs < 86400) return `${Math.floor(secs / 3600)}h ago`;
  return `${Math.floor(secs / 86400)}d ago`;
}

app.listen(PORT, () => {
  console.log(`\n🚀  ESP OTA Server on :${PORT}`);
  console.log(`   GCS Bucket   : ${BUCKET_NAME}`);
  console.log(`   DB Path      : ${DB_PATH}\n`);
});
```

### D. Create a Dockerfile

Cloud Run needs your code packaged as a Docker container. Create a new file called `Dockerfile` (no extension) inside the `server/` folder:

```dockerfile
FROM node:20-slim

WORKDIR /app

# Copy package files and install dependencies
COPY package*.json ./
RUN npm install --production

# Copy server code
COPY . .

# Create directory for SQLite database
RUN mkdir -p /data

# Cloud Run sets PORT automatically
ENV PORT=8080
ENV DB_PATH=/data/ota.db

EXPOSE 8080

CMD ["node", "index.js"]
```

### E. Update `server/package.json`

Add the GCS library to dependencies. Open `server/package.json` and make it look like this:

```json
{
  "name": "esp-ota-server",
  "version": "1.0.0",
  "type": "module",
  "scripts": {
    "start": "node index.js",
    "dev": "node --watch index.js"
  },
  "dependencies": {
    "@google-cloud/storage": "^7.10.0",
    "better-sqlite3": "^9.4.3",
    "cors": "^2.8.5",
    "express": "^4.18.2",
    "multer": "^1.4.5-lts.1"
  }
}
```

---

## Part 6 — Deploy the Backend to Cloud Run

### A. Set up your ADMIN_SECRET in GCP Secret Manager

This is your password that protects the dashboard. We store it securely in GCP.

```bash
# Create the secret (replace mySecretPassword123 with your own password)
echo -n "mySecretPassword123" | gcloud secrets create esp-ota-admin-secret \
  --data-file=- \
  --replication-policy=automatic

# Note this password down — you'll need it for the frontend too
```

### B. Give Cloud Run permission to use Cloud Storage

Cloud Run needs permission to read/write your bucket.

```bash
# Get your project number
PROJECT_NUMBER=$(gcloud projects describe $(gcloud config get-value project) --format="value(projectNumber)")

# Give Cloud Run's service account permission to use Storage
gcloud projects add-iam-policy-binding $(gcloud config get-value project) \
  --member="serviceAccount:${PROJECT_NUMBER}-compute@developer.gserviceaccount.com" \
  --role="roles/storage.objectAdmin"

gcloud projects add-iam-policy-binding $(gcloud config get-value project) \
  --member="serviceAccount:${PROJECT_NUMBER}-compute@developer.gserviceaccount.com" \
  --role="roles/secretmanager.secretAccessor"
```

### C. Deploy to Cloud Run

Navigate into your `server` folder in the terminal:

```bash
cd path/to/esp_ota/server

# Deploy! Replace YOUR_PROJECT_ID with your GCP project ID
gcloud run deploy esp-ota-server \
  --source . \
  --region asia-south1 \
  --allow-unauthenticated \
  --set-env-vars="GCS_BUCKET=esp-ota-firmware" \
  --set-secrets="ADMIN_SECRET=esp-ota-admin-secret:latest" \
  --memory 512Mi \
  --cpu 1 \
  --min-instances 0 \
  --max-instances 3
```

This command does all of these automatically:
1. Builds a Docker container from your Dockerfile
2. Pushes it to Google's container registry
3. Starts the server on Cloud Run
4. Gives it a public HTTPS URL

It takes about 3-5 minutes. At the end you will see something like:

```
Service URL: https://esp-ota-server-abc123xyz-em.a.run.app
```

**Copy this URL. This is your backend URL. You will need it in two places:**
1. The frontend (so the dashboard knows where to talk)
2. The ESP32 firmware (so the device knows where to poll)

### D. Test that it works

Open your browser and go to:
```
https://esp-ota-server-abc123xyz-em.a.run.app/api/health
```

You should see: `{"ok":true,"ts":1234567890}`

If you see that — 🎉 your backend is live and working.

---

### ⚠️ Important Note About the SQLite Database

The database (`ota.db`) lives inside the Cloud Run container. If Cloud Run restarts the container (which happens occasionally), your device list and firmware list will be wiped.

**For a production system**, you have two options:

**Option A — Use Cloud SQL (PostgreSQL) — Recommended for real production**
This stores the database in a proper managed database that never loses data. It costs ~$10-15/month minimum. Good if this is a real product.

**Option B — Attach a GCP Persistent Disk — Free**
Mount a persistent disk to Cloud Run so SQLite survives restarts.

For now, Option B works fine for testing. Your device registrations are not critical — devices re-register automatically the next time they check in. Your firmware list would be re-uploaded if lost.

**To add persistence (Option B):**
```bash
gcloud run services update esp-ota-server \
  --region asia-south1 \
  --add-volume=name=sqlite-vol,type=cloud-storage,bucket=esp-ota-firmware \
  --add-volume-mount=volume=sqlite-vol,mount-path=/data
```

This mounts the Cloud Storage bucket at `/data` so the SQLite file is saved there.

---

## Part 7 — Deploy the Frontend

The frontend is the React dashboard you open in your browser. We'll host it on **Firebase Hosting** (free, fast, and on GCP).

### A. Install Firebase tools

```bash
npm install -g firebase-tools
```

### B. Update the frontend to point to your new backend

Open `frontend/src/api/api.ts`. Find this line near the top:

```typescript
const API_URL = import.meta.env.VITE_API_URL;
const SECRET  = import.meta.env.VITE_SECRET;
```

Create a file called `frontend/.env` (yes, just `.env`):

```
VITE_API_URL=https://esp-ota-server-abc123xyz-em.a.run.app
VITE_SECRET=mySecretPassword123
```

Replace the URL with your actual Cloud Run URL, and the password with your actual ADMIN_SECRET.

### C. Build the frontend

```bash
cd path/to/esp_ota/frontend

# Install dependencies
npm install

# Build the production version
npm run build
```

This creates a `dist/` folder with the compiled website.

### D. Set up Firebase Hosting

```bash
# Log into Firebase
firebase login
# (a browser window opens → sign in → come back to terminal)

# Initialize Firebase in your frontend folder
cd path/to/esp_ota/frontend
firebase init hosting
```

Firebase will ask you several questions. Answer them like this:

```
? Please select an option: Use an existing project
? Select a default Firebase project: (select your esp-ota project)
? What do you want to use as your public directory? dist
? Configure as a single-page app (rewrite all urls to /index.html)? Yes
? Set up automatic builds and deploys with GitHub? No
? File dist/index.html already exists. Overwrite? No
```

### E. Deploy

```bash
firebase deploy --only hosting
```

This takes about 1 minute. At the end you'll see:

```
Hosting URL: https://esp-ota-abc123.web.app
```

Open that URL in your browser. You should see your OTA dashboard!

---

## Part 8 — Set Up the ESP32 Firmware

This part you do once with a USB cable. After this, all updates happen over 4G.

### A. Install ESP-IDF

ESP-IDF is the official development toolkit for ESP32.

Follow the official guide for your operating system:
https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/

This takes about 15-20 minutes. The guide is very detailed.

After installation, you need to run a setup script in your terminal once:
- **Windows:** Open "ESP-IDF Command Prompt" from Start menu
- **Mac/Linux:** Run `source ~/esp/esp-idf/export.sh`

### B. Edit `ota_config.h`

Open `esp32/main/ota_config.h` in a text editor and fill in YOUR values:

```c
// What version is this? (start with 1.0.0)
#define FIRMWARE_VERSION  "1.0.0"

// Give this device a unique name. No spaces. No special characters.
// If you have multiple ESP32s, name them differently: "esp32_device_01", "esp32_device_02"
#define DEVICE_ID         "esp32_device_01"

// Your Cloud Run backend URL (from Part 6, Step C)
#define OTA_SERVER_URL    "https://esp-ota-server-abc123xyz-em.a.run.app"

// Check every 30 minutes. Don't set below 5.
#define OTA_POLL_MINUTES  30

// Your SIM card's APN setting
// Jio:    "jionet"
// Airtel: "airtelgprs.com"
// BSNL:   "bsnlnet"
// Vi:     "portalnmms"
#define SIM_APN           "jionet"

// Which GPIO pins are connected to your 4G modem?
// Wire: ESP32 GPIO17 → Modem RX, ESP32 GPIO16 → Modem TX
#define MODEM_TX_GPIO     17
#define MODEM_RX_GPIO     16
#define MODEM_BAUD        115200
#define MODEM_RESET_GPIO  -1
#define MODEM_TIMEOUT_SEC 60
```

### C. Edit `ota_modem.c` — tell it which 4G module you have

Open `esp32/main/ota_modem.c`. Find this line (around line 60):

```c
esp_modem_dce_t *dce = esp_modem_new_dev(
    ESP_MODEM_DCE_SIM7600,   // ← CHANGE THIS to match YOUR module
```

Replace `ESP_MODEM_DCE_SIM7600` with the correct type for your module:

| Your 4G Module | Use this value |
|----------------|----------------|
| SIM7600 / SIM7600G | `ESP_MODEM_DCE_SIM7600` |
| SIM800L (2G)   | `ESP_MODEM_DCE_SIM800` |
| Quectel BG96   | `ESP_MODEM_DCE_BG96` |
| Quectel EC200U / EC200T | `ESP_MODEM_DCE_EC200` |
| Ai-Thinker A7670 | `ESP_MODEM_DCE_A7670` |

Not sure what module you have? Look at the label printed on the module itself, or check the datasheet.

### D. Wire the Hardware

```
ESP32 GPIO17  →  4G Module RXD pin
ESP32 GPIO16  →  4G Module TXD pin
ESP32 GND     →  4G Module GND
4G Module VCC →  3.3V or 5V power (check your module's datasheet)
```

> **Important:** Make sure the SIM card is inserted in the 4G module before powering on.

### E. Build and Flash (once via USB)

Open a terminal inside the `esp32/` folder:

```bash
cd path/to/esp_ota/esp32

# Install the 4G modem component (only needed once)
idf.py add-dependency "espressif/esp_modem^1.1.0"

# Build the firmware
idf.py build
```

Building takes 2-5 minutes the first time. When done, connect your ESP32 via USB.

Flash it:
```bash
# Windows (check Device Manager for your COM port number):
idf.py -p COM3 flash monitor

# Mac/Linux (check with: ls /dev/tty* before and after plugging in USB):
idf.py -p /dev/ttyUSB0 flash monitor
```

Watch the output. You should see something like:
```
=== Firmware v1.0.0 | Device: esp32_device_01 ===
Connecting to 4G...
Got IP: 10.128.4.x
4G connected!
Checking for update...
Up to date (v1.0.0)
Running.
```

If you see `Got IP` and `4G connected!` — it is working! 🎉

You can now **unplug the USB cable**. The ESP32 is running on 4G and will never need USB again.

---

## Part 9 — Test the Full System

Now let's make sure everything works end-to-end.

### 1. Check that your ESP32 shows up in the dashboard

Open your Firebase Hosting URL (e.g. `https://esp-ota-abc123.web.app`).

Click on the **Devices** section. You should see your ESP32 listed there.

> Note: The ESP32 takes 20 seconds after boot before it makes its first check. If it doesn't appear, wait a minute and refresh.

### 2. Test uploading and deploying a firmware update

Now let's simulate doing a real update:

**Step 1 — Make a tiny change to the firmware:**

Open `esp32/main/ota_config.h` and change the version:
```c
#define FIRMWARE_VERSION  "1.0.1"   // was 1.0.0
```

**Step 2 — Build the new .bin file:**
```bash
cd esp32
idf.py build
```
The `.bin` file is at: `esp32/build/esp_ota.bin`

**Step 3 — Upload it to the dashboard:**
- Open your dashboard URL
- Click on **Upload Firmware**
- Select `esp32/build/esp_ota.bin`
- Version: `1.0.1`
- Notes: "Test update"
- Click Upload

**Step 4 — Deploy it:**
- In the **Firmware** section, click **Deploy** next to v1.0.1
- Select "All devices" → click Deploy

**Step 5 — Wait for the ESP32 to pick it up:**

The ESP32 checks every 30 minutes. To test faster, restart the ESP32 (press the RESET button if it has one, or power cycle it). It checks 20 seconds after boot.

Watch the ESP32's serial monitor (if still connected via USB):
```
Checking for update...
Update: v1.0.0 → v1.0.1
URL: https://esp-ota-server-abc123xyz-em.a.run.app/api/firmware/...
Flashing...
Flash OK — rebooting into v1.0.1
```

Then it reboots and shows:
```
=== Firmware v1.0.1 | Device: esp32_device_01 ===
```

Your dashboard's event log will show the update success in real time.

---

## Part 10 — Normal Workflow From Now On

This is all you do for every future update:

```
1. Edit your ESP32 code (add sensors, features, bug fixes, etc.)
2. Bump version: change "1.0.1" → "1.0.2" in ota_config.h
3. Build: idf.py build
4. Open dashboard → Upload .bin → Deploy
5. Done. ESP32 updates itself automatically.
```

---

## Costs — What Will You Pay on GCP?

For a small OTA system (a few ESP32 devices, occasional updates):

| Service | Free tier | Estimated usage | Cost |
|---------|-----------|-----------------|------|
| Cloud Run | 2M requests/month | ~100-1000 req/month | **$0** |
| Cloud Storage | 5GB/month free | <100MB of .bin files | **$0** |
| Firebase Hosting | 10GB/month free | Small static site | **$0** |
| Data egress | 1GB/month free | Small .bin downloads | **$0** |

**Total: $0/month** for a small deployment.

---

## Troubleshooting

### "Cannot connect to backend" in dashboard
- Open your Cloud Run URL + `/api/health` in browser — should return `{"ok":true}`
- Check VITE_API_URL in `frontend/.env` matches your Cloud Run URL exactly (no trailing slash)
- Rebuild and redeploy frontend after changing `.env`

### ESP32 stuck on "Connecting to 4G..."
- Is SIM card inserted correctly?
- Is the APN correct? Google: "[your carrier] APN settings"
- Is DCE type correct in `ota_modem.c`?
- Is power supply sufficient? 4G modules need at least 2A peak current
- Open serial monitor and read the error messages

### "Version already exists" when uploading
- Each version can only be uploaded once
- Increment the version: 1.0.2, 1.0.3, etc.

### Cloud Run returns 503
- The container may have crashed. Check logs:
  ```bash
  gcloud run logs read esp-ota-server --region asia-south1
  ```

### Build error "esp_modem not found"
```bash
idf.py add-dependency "espressif/esp_modem^1.1.0"
idf.py build
```

---

## Summary of All URLs You Created

| What | URL |
|------|-----|
| Backend (Cloud Run) | `https://esp-ota-server-abc123xyz-em.a.run.app` |
| Dashboard (Firebase) | `https://esp-ota-abc123.web.app` |
| Health check | `https://esp-ota-server-abc123xyz-em.a.run.app/api/health` |

Write these down somewhere!

---

## What's Different From the Original Railway Version

| | Railway (original) | GCP (this guide) |
|-|--------------------|--------------------|
| Backend hosting | Railway (PaaS) | Cloud Run (serverless container) |
| File storage | Local disk | Google Cloud Storage |
| Database | SQLite on disk | SQLite (same, but on GCS-backed volume) |
| Frontend | Vercel | Firebase Hosting |
| Auto-deploy | Push to GitHub | Manual `gcloud run deploy` |
| Cost | ~$5/month | $0 (free tier) |
| Min setup | Low | Medium |
| ESP32 code | No changes | **No changes needed** |

The ESP32 firmware code is **100% unchanged**. Only the backend and where it's hosted changes.

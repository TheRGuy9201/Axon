/**
 * api.ts — all backend calls in one place
 *
 * VITE_API_URL  : full URL of your backend, e.g. https://my-ota.railway.app
 *                 Leave blank in dev (vite proxy handles /api → localhost:4000)
 * VITE_SECRET   : your ADMIN_SECRET from the server .env
 */

const BASE   = import.meta.env.VITE_API_URL   || '';
const SECRET = import.meta.env.VITE_SECRET    || 'secret123';

const adminHeaders = () => ({ 'x-secret': SECRET });

function url(path: string) {
  return `${BASE}${path}`;
}

// ── Types ─────────────────────────────────────────────────────────────────────

export interface Device {
  id:              string;
  name:            string | null;
  current_version: string;
  pending_version: string | null;
  last_seen:       number | null;
  last_seen_ago:   string;
  ip:              string | null;
  rssi:            string | null;
  online:          boolean;
}

export interface Firmware {
  id:         string;
  version:    string;
  filename:   string;
  size:       number;
  md5:        string;
  notes:      string | null;
  created_at: number;
}

export interface OtaEvent {
  id:        number;
  device_id: string;
  type:      string;
  message:   string;
  ts:        number;
}

// ── API calls ─────────────────────────────────────────────────────────────────

export async function getDevices(): Promise<Device[]> {
  const r = await fetch(url('/api/devices'), { headers: adminHeaders() });
  if (!r.ok) throw new Error('Failed to load devices');
  return r.json();
}

export async function getFirmwares(): Promise<Firmware[]> {
  const r = await fetch(url('/api/firmwares'), { headers: adminHeaders() });
  if (!r.ok) throw new Error('Failed to load firmwares');
  return r.json();
}

export async function getEvents(): Promise<OtaEvent[]> {
  const r = await fetch(url('/api/events'), { headers: adminHeaders() });
  if (!r.ok) throw new Error('Failed to load events');
  return r.json();
}

export async function uploadFirmware(
  file: File,
  version: string,
  notes: string
): Promise<{ id: string; version: string; md5: string }> {
  const form = new FormData();
  form.append('file',    file);
  form.append('version', version);
  form.append('notes',   notes);

  const r = await fetch(url('/api/upload'), {
    method:  'POST',
    headers: adminHeaders(),
    body:    form,
  });
  const data = await r.json();
  if (!r.ok) throw new Error(data.error || 'Upload failed');
  return data;
}

export async function deployFirmware(
  version: string,
  device_id?: string
): Promise<void> {
  const r = await fetch(url('/api/deploy'), {
    method:  'POST',
    headers: { ...adminHeaders(), 'Content-Type': 'application/json' },
    body:    JSON.stringify({ version, device_id }),
  });
  const data = await r.json();
  if (!r.ok) throw new Error(data.error || 'Deploy failed');
}

export async function deleteFirmware(id: string): Promise<void> {
  const r = await fetch(url(`/api/firmware/${id}`), {
    method:  'DELETE',
    headers: adminHeaders(),
  });
  if (!r.ok) throw new Error('Delete failed');
}

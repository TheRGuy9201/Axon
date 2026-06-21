import { useState, useEffect, useCallback, useRef } from 'react';
import {
  Upload, Cpu, RefreshCw, Trash2, Radio,
  CheckCircle2, XCircle, Clock, Wifi, WifiOff,
  ChevronDown, ChevronUp, Send, AlertCircle,
} from 'lucide-react';
import {
  getDevices, getFirmwares, getEvents, uploadFirmware,
  deployFirmware, deleteFirmware,
  type Device, type Firmware, type OtaEvent,
} from './api/api';

// ── Helpers ───────────────────────────────────────────────────────────────────
function bytes(n: number) {
  if (n < 1024) return `${n} B`;
  if (n < 1048576) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / 1048576).toFixed(2)} MB`;
}

function dt(unix: number) {
  return new Date(unix * 1000).toLocaleString('en-IN', {
    day: '2-digit', month: 'short',
    hour: '2-digit', minute: '2-digit',
  });
}

function eventBadgeClass(type: string) {
  if (type === 'update_success')  return 'bg-green-50 text-green-700';
  if (type === 'update_failed')   return 'bg-red-50 text-red-700';
  if (type === 'update_offered')  return 'bg-blue-50 text-blue-700';
  if (type === 'download_start')  return 'bg-amber-50 text-amber-700';
  if (type === 'registered')      return 'bg-purple-50 text-purple-700';
  if (type === 'deploy_queued')   return 'bg-indigo-50 text-indigo-700';
  return 'bg-gray-100 text-gray-600';
}

// ── Small reusable components ─────────────────────────────────────────────────
function Toast({ msg, type, onClose }: {
  msg: string; type: 'error' | 'success'; onClose: () => void;
}) {
  useEffect(() => {
    const t = setTimeout(onClose, 4000);
    return () => clearTimeout(t);
  }, [msg, onClose]);

  return (
    <div className={`fixed bottom-6 right-6 z-50 flex items-start gap-3 px-5 py-4 rounded-2xl
      shadow-lg max-w-sm text-sm font-medium
      ${type === 'error' ? 'bg-red-600 text-white' : 'bg-green-600 text-white'}`}>
      {type === 'error' ? <XCircle size={16} className="mt-0.5 shrink-0" /> : <CheckCircle2 size={16} className="mt-0.5 shrink-0" />}
      <span className="flex-1">{msg}</span>
      <button onClick={onClose} className="opacity-70 hover:opacity-100">✕</button>
    </div>
  );
}

function Card({ children, className = '' }: { children: React.ReactNode; className?: string }) {
  return (
    <div className={`bg-white rounded-2xl border border-gray-200 ${className}`}>
      {children}
    </div>
  );
}

function Stat({ label, value, sub }: { label: string; value: string | number; sub?: string }) {
  return (
    <div className="bg-gray-50 rounded-xl p-4 border border-gray-100">
      <div className="text-xs text-gray-500 mb-1">{label}</div>
      <div className="text-2xl font-semibold text-gray-900 leading-none">{value}</div>
      {sub && <div className="text-xs text-gray-400 mt-1">{sub}</div>}
    </div>
  );
}

// ── Deploy modal ──────────────────────────────────────────────────────────────
function DeployModal({
  fw, devices, onClose, onDeploy
}: {
  fw: Firmware;
  devices: Device[];
  onClose: () => void;
  onDeploy: (version: string, deviceId?: string) => Promise<void>;
}) {
  const [target, setTarget] = useState('all');
  const [busy,   setBusy]   = useState(false);

  async function go() {
    setBusy(true);
    await onDeploy(fw.version, target === 'all' ? undefined : target);
    setBusy(false);
    onClose();
  }

  return (
    <div className="fixed inset-0 bg-black/40 flex items-center justify-center z-40 p-4">
      <div className="bg-white rounded-2xl border border-gray-200 shadow-2xl p-6 w-full max-w-md">
        <div className="flex items-center gap-3 mb-4">
          <div className="w-10 h-10 rounded-xl bg-blue-50 flex items-center justify-center">
            <Send size={18} className="text-blue-600" />
          </div>
          <div>
            <h3 className="font-semibold text-gray-900">Deploy v{fw.version}</h3>
            <p className="text-xs text-gray-400">{bytes(fw.size)} · {fw.md5.slice(0, 12)}…</p>
          </div>
        </div>

        <div className="bg-amber-50 border border-amber-200 rounded-xl p-3 mb-5 text-xs text-amber-800 flex gap-2">
          <AlertCircle size={14} className="shrink-0 mt-0.5" />
          Devices update on their next poll cycle (up to 30 min). If the new firmware fails to boot, ESP32 auto-rolls back.
        </div>

        <label className="block text-xs text-gray-500 mb-1.5">Deploy to</label>
        <select
          value={target}
          onChange={e => setTarget(e.target.value)}
          className="w-full border border-gray-200 rounded-xl px-3 py-2.5 text-sm mb-5
                     focus:outline-none focus:ring-2 focus:ring-blue-500"
        >
          <option value="all">All devices ({devices.length})</option>
          {devices.map(d => (
            <option key={d.id} value={d.id}>
              {d.id} — v{d.current_version} {d.online ? '🟢' : '⚫'}
            </option>
          ))}
        </select>

        <div className="flex gap-3">
          <button
            onClick={go}
            disabled={busy}
            className="flex-1 flex items-center justify-center gap-2 bg-blue-600 text-white
                       text-sm font-medium py-2.5 rounded-xl hover:bg-blue-700
                       disabled:opacity-50 transition-colors"
          >
            <Send size={14} />
            {busy ? 'Deploying…' : 'Deploy now'}
          </button>
          <button
            onClick={onClose}
            className="flex-1 text-sm text-gray-600 border border-gray-200 rounded-xl
                       py-2.5 hover:bg-gray-50 transition-colors"
          >
            Cancel
          </button>
        </div>
      </div>
    </div>
  );
}

// ── Main app ──────────────────────────────────────────────────────────────────
export default function App() {
  const [devices,   setDevices]   = useState<Device[]>([]);
  const [firmwares, setFirmwares] = useState<Firmware[]>([]);
  const [events,    setEvents]    = useState<OtaEvent[]>([]);
  const [loading,   setLoading]   = useState(true);
  const [toast,     setToast]     = useState<{ msg: string; type: 'error' | 'success' } | null>(null);
  const [showLog,   setShowLog]   = useState(false);
  const [deployFw,  setDeployFw]  = useState<Firmware | null>(null);

  // Upload form
  const [file,      setFile]      = useState<File | null>(null);
  const [version,   setVersion]   = useState('');
  const [notes,     setNotes]     = useState('');
  const [uploading, setUploading] = useState(false);
  const fileRef = useRef<HTMLInputElement>(null);

  const ok  = (msg: string) => setToast({ msg, type: 'success' });
  const err = (msg: string) => setToast({ msg, type: 'error' });

  const refresh = useCallback(async () => {
    setLoading(true);
    try {
      const [d, f, e] = await Promise.all([getDevices(), getFirmwares(), getEvents()]);
      setDevices(d);
      setFirmwares(f);
      setEvents(e);
    } catch (e: any) {
      err(e.message || 'Cannot reach OTA server');
    } finally {
      setLoading(false);
    }
  }, []);

  useEffect(() => { refresh(); }, [refresh]);

  // Auto-refresh every 30 seconds
  useEffect(() => {
    const t = setInterval(refresh, 30_000);
    return () => clearInterval(t);
  }, [refresh]);

  async function handleUpload(e: React.FormEvent) {
    e.preventDefault();
    if (!file) return err('Select a .bin file first');
    if (!/^\d+\.\d+\.\d+$/.test(version.trim())) return err('Version must be like 1.0.3');

    setUploading(true);
    try {
      const res = await uploadFirmware(file, version.trim(), notes.trim());
      ok(`✓ v${res.version} uploaded — MD5: ${res.md5.slice(0, 8)}…`);
      setFile(null); setVersion(''); setNotes('');
      if (fileRef.current) fileRef.current.value = '';
      refresh();
    } catch (e: any) {
      err(e.message);
    } finally {
      setUploading(false);
    }
  }

  async function handleDeploy(version: string, deviceId?: string) {
    try {
      await deployFirmware(version, deviceId);
      ok(`✓ v${version} queued for ${deviceId || 'all devices'}`);
      refresh();
    } catch (e: any) {
      err(e.message);
    }
  }

  async function handleDelete(fw: Firmware) {
    if (!confirm(`Delete v${fw.version}? This can't be undone.`)) return;
    try {
      await deleteFirmware(fw.id);
      ok(`Deleted v${fw.version}`);
      refresh();
    } catch (e: any) {
      err(e.message);
    }
  }

  const onlineCount = devices.filter(d => d.online).length;
  const latest      = firmwares[0];

  return (
    <div className="min-h-screen bg-slate-50">
      {/* Header */}
      <div className="bg-white border-b border-gray-200 px-6 py-4 flex items-center justify-between">
        <div className="flex items-center gap-3">
          <div className="w-9 h-9 rounded-xl bg-blue-600 flex items-center justify-center">
            <Radio size={18} className="text-white" />
          </div>
          <div>
            <h1 className="text-base font-semibold text-gray-900 leading-none">ESP OTA</h1>
            <p className="text-xs text-gray-400 mt-0.5">Firmware Manager</p>
          </div>
        </div>
        <button
          onClick={refresh}
          className="flex items-center gap-1.5 text-sm text-gray-500 border border-gray-200
                     rounded-xl px-3 py-1.5 hover:bg-gray-50 transition-colors"
        >
          <RefreshCw size={13} className={loading ? 'animate-spin' : ''} />
          Refresh
        </button>
      </div>

      <div className="max-w-4xl mx-auto px-4 py-8 space-y-6">

        {/* Stats */}
        <div className="grid grid-cols-3 gap-4">
          <Stat label="Total devices"   value={devices.length} />
          <Stat label="Online now"      value={onlineCount}
                sub={`${devices.length - onlineCount} offline`} />
          <Stat label="Latest firmware" value={latest ? `v${latest.version}` : '—'}
                sub={latest ? bytes(latest.size) : 'No firmware yet'} />
        </div>

        {/* Upload */}
        <Card className="p-6">
          <h2 className="text-sm font-semibold text-gray-900 mb-4 flex items-center gap-2">
            <Upload size={15} className="text-blue-600" /> Upload firmware
          </h2>
          <form onSubmit={handleUpload} className="space-y-4">
            {/* Drop zone */}
            <div
              onClick={() => fileRef.current?.click()}
              className={`border-2 border-dashed rounded-xl p-8 text-center cursor-pointer
                transition-colors
                ${file ? 'border-blue-400 bg-blue-50' : 'border-gray-200 hover:border-blue-300'}`}
            >
              <Upload size={28} className={`mx-auto mb-2 ${file ? 'text-blue-500' : 'text-gray-300'}`} />
              {file ? (
                <div>
                  <p className="text-sm font-medium text-blue-700">{file.name}</p>
                  <p className="text-xs text-blue-500 mt-0.5">{bytes(file.size)}</p>
                </div>
              ) : (
                <div>
                  <p className="text-sm text-gray-500">Click to select your <strong>.bin</strong> file</p>
                  <p className="text-xs text-gray-400 mt-1">Max 4 MB (ESP32 flash size)</p>
                </div>
              )}
              <input
                ref={fileRef} type="file" accept=".bin" className="hidden"
                onChange={e => setFile(e.target.files?.[0] ?? null)}
              />
            </div>

            <div className="grid grid-cols-2 gap-3">
              <div>
                <label className="block text-xs text-gray-500 mb-1">Version *</label>
                <input
                  type="text" placeholder="1.0.3"
                  value={version} onChange={e => setVersion(e.target.value)}
                  className="w-full border border-gray-200 rounded-xl px-3 py-2.5 text-sm
                             focus:outline-none focus:ring-2 focus:ring-blue-500"
                  required
                />
              </div>
              <div>
                <label className="block text-xs text-gray-500 mb-1">Notes</label>
                <input
                  type="text" placeholder="What changed..."
                  value={notes} onChange={e => setNotes(e.target.value)}
                  className="w-full border border-gray-200 rounded-xl px-3 py-2.5 text-sm
                             focus:outline-none focus:ring-2 focus:ring-blue-500"
                />
              </div>
            </div>

            <button
              type="submit" disabled={uploading || !file}
              className="w-full flex items-center justify-center gap-2 bg-blue-600 text-white
                         text-sm font-medium py-3 rounded-xl hover:bg-blue-700
                         disabled:opacity-40 disabled:cursor-not-allowed transition-colors"
            >
              <Upload size={15} />
              {uploading ? 'Uploading…' : 'Upload firmware'}
            </button>
          </form>
        </Card>

        {/* Firmwares list */}
        <Card className="p-6">
          <h2 className="text-sm font-semibold text-gray-900 mb-4 flex items-center gap-2">
            <Radio size={15} className="text-indigo-600" />
            Firmware releases
            <span className="ml-auto text-xs font-normal bg-gray-100 text-gray-500 px-2 py-0.5 rounded-full">
              {firmwares.length}
            </span>
          </h2>
          {firmwares.length === 0 ? (
            <div className="text-center py-10 text-sm text-gray-400">
              No firmware uploaded yet
            </div>
          ) : (
            <div className="space-y-2">
              {firmwares.map((fw, i) => (
                <div
                  key={fw.id}
                  className={`flex items-center justify-between p-4 rounded-xl border transition-colors
                    ${i === 0 ? 'border-blue-200 bg-blue-50/50' : 'border-gray-100 hover:bg-gray-50'}`}
                >
                  <div className="flex items-center gap-4 min-w-0">
                    {i === 0 && (
                      <span className="text-xs bg-blue-600 text-white px-2 py-0.5 rounded-full shrink-0">
                        latest
                      </span>
                    )}
                    <span className="font-mono text-sm font-semibold text-gray-900">
                      v{fw.version}
                    </span>
                    <span className="text-xs text-gray-400">{bytes(fw.size)}</span>
                    <span className="text-xs text-gray-400 hidden sm:block">{dt(fw.created_at)}</span>
                    {fw.notes && (
                      <span className="text-xs text-gray-500 italic truncate hidden md:block">
                        {fw.notes}
                      </span>
                    )}
                  </div>
                  <div className="flex items-center gap-2 shrink-0">
                    <button
                      onClick={() => setDeployFw(fw)}
                      className="flex items-center gap-1.5 text-xs text-blue-600 border border-blue-200
                                 px-3 py-1.5 rounded-lg hover:bg-blue-50 transition-colors font-medium"
                    >
                      <Send size={11} /> Deploy
                    </button>
                    <button
                      onClick={() => handleDelete(fw)}
                      className="text-gray-400 hover:text-red-500 p-1.5 rounded-lg hover:bg-red-50 transition-colors"
                    >
                      <Trash2 size={14} />
                    </button>
                  </div>
                </div>
              ))}
            </div>
          )}
        </Card>

        {/* Devices */}
        <Card className="p-6">
          <h2 className="text-sm font-semibold text-gray-900 mb-4 flex items-center gap-2">
            <Cpu size={15} className="text-green-600" />
            Devices
            <span className="ml-auto text-xs font-normal bg-gray-100 text-gray-500 px-2 py-0.5 rounded-full">
              {onlineCount} online / {devices.length} total
            </span>
          </h2>
          {devices.length === 0 ? (
            <div className="text-center py-10 text-sm text-gray-400">
              No devices registered yet.<br />
              <span className="text-xs mt-1 block">
                Power on an ESP32 — it will appear here after its first /api/check call.
              </span>
            </div>
          ) : (
            <div className="overflow-x-auto -mx-1">
              <table className="w-full text-sm">
                <thead>
                  <tr className="text-left text-xs text-gray-400 border-b border-gray-100">
                    <th className="pb-2 px-1 font-medium">Device ID</th>
                    <th className="pb-2 px-1 font-medium">Status</th>
                    <th className="pb-2 px-1 font-medium">Version</th>
                    <th className="pb-2 px-1 font-medium">Last seen</th>
                    <th className="pb-2 px-1 font-medium">Signal</th>
                  </tr>
                </thead>
                <tbody className="divide-y divide-gray-50">
                  {devices.map(d => (
                    <tr key={d.id} className="hover:bg-gray-50">
                      <td className="py-3 px-1 font-mono text-xs text-gray-700">{d.id}</td>
                      <td className="py-3 px-1">
                        {d.online ? (
                          <span className="inline-flex items-center gap-1 text-xs text-green-700 bg-green-50 px-2 py-0.5 rounded-full">
                            <Wifi size={10} /> Online
                          </span>
                        ) : (
                          <span className="inline-flex items-center gap-1 text-xs text-gray-500 bg-gray-100 px-2 py-0.5 rounded-full">
                            <WifiOff size={10} /> Offline
                          </span>
                        )}
                      </td>
                      <td className="py-3 px-1">
                        <div className="flex items-center gap-2">
                          <span className="font-mono text-xs">v{d.current_version}</span>
                          {d.pending_version && d.pending_version !== d.current_version && (
                            <span className="inline-flex items-center gap-1 text-xs text-amber-700 bg-amber-50 px-2 py-0.5 rounded-full">
                              <Clock size={9} /> → v{d.pending_version}
                            </span>
                          )}
                        </div>
                      </td>
                      <td className="py-3 px-1 text-xs text-gray-400">{d.last_seen_ago}</td>
                      <td className="py-3 px-1 text-xs text-gray-400">{d.rssi || '—'}</td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}
        </Card>

        {/* Event log */}
        <Card className="overflow-hidden">
          <button
            onClick={() => setShowLog(v => !v)}
            className="w-full flex items-center justify-between px-6 py-4
                       hover:bg-gray-50 transition-colors text-left"
          >
            <h2 className="text-sm font-semibold text-gray-900 flex items-center gap-2">
              <Clock size={15} className="text-gray-400" />
              Event log
              <span className="text-xs font-normal bg-gray-100 text-gray-500 px-2 py-0.5 rounded-full">
                {events.length}
              </span>
            </h2>
            {showLog
              ? <ChevronUp size={16} className="text-gray-400" />
              : <ChevronDown size={16} className="text-gray-400" />}
          </button>

          {showLog && (
            <div className="border-t border-gray-100 divide-y divide-gray-50 max-h-80 overflow-y-auto">
              {events.length === 0 ? (
                <div className="text-center py-8 text-sm text-gray-400">No events yet</div>
              ) : events.map(ev => (
                <div key={ev.id} className="flex items-center gap-3 px-6 py-2.5 text-xs hover:bg-gray-50">
                  <span className="text-gray-400 shrink-0 w-28">{dt(ev.ts)}</span>
                  <span className="font-mono text-gray-500 shrink-0 w-32 truncate">{ev.device_id}</span>
                  <span className={`text-xs font-medium px-2 py-0.5 rounded-full shrink-0 ${eventBadgeClass(ev.type)}`}>
                    {ev.type}
                  </span>
                  <span className="text-gray-400 truncate">{ev.message}</span>
                </div>
              ))}
            </div>
          )}
        </Card>

      </div>

      {/* Toast */}
      {toast && (
        <Toast msg={toast.msg} type={toast.type} onClose={() => setToast(null)} />
      )}

      {/* Deploy modal */}
      {deployFw && (
        <DeployModal
          fw={deployFw}
          devices={devices}
          onClose={() => setDeployFw(null)}
          onDeploy={handleDeploy}
        />
      )}
    </div>
  );
}

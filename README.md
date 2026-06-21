# ESP OTA — Remote Firmware Updates for ESP32 over 4G

Push a new firmware `.bin` from a browser dashboard and have field-deployed ESP32 devices update themselves over a 4G/LTE SIM — no physical access, no re-flashing by hand. Devices poll a cloud backend on a schedule, download the firmware they've been assigned, **verify its MD5 checksum**, flash it, and reboot into the new build.

---

## How it works

```
  [ Dashboard in browser ]                         (React, Firebase Hosting)
            │  upload .bin  +  "deploy v1.2.0 to device X"
            ▼
  [ Backend API ]                                  (Node.js, Cloud Run)
            │  .bin  ->  Cloud Storage bucket
            │  metadata (devices, firmwares, events) -> Firestore
            ▲
            │  every 30 min, over 4G:  "any update for me?"
  [ ESP32 + 4G modem in the field ]                (Arduino firmware)
            └─ downloads .bin (HTTP Range) → flashes inactive partition
               → verifies MD5 → reboots → reports success
```

The firmware-to-device assignment is **per device**: each firmware build can be scoped to a specific `device_id`, and you deploy a chosen version to a chosen device. A device only ever downloads firmware that was uploaded for it.

---

## Repository structure

```
esp-ota/
├── README.md
├── .gitignore
├── docs/
│   └── deploy-gcp.md          # Full step-by-step GCP deployment guide
├── scripts/
│   └── smoke-test.sh          # End-to-end backend sanity check
├── esp32/                     # Device firmware (Arduino sketch)
│   └── LK4410/
│       ├── LK4410.ino         # VIREON master firmware: Modbus poll + 4G + OTA
│       └── config.h           # >>> EDIT THIS: device id, server URL, APN, pins
├── server/                    # Backend API (Node.js)
│   ├── index.js               # All routes; GCS + Firestore
│   ├── package.json
│   ├── Dockerfile             # Cloud Run container
│   └── .env.example
└── frontend/                  # Dashboard (React + Vite)
    ├── src/
    │   ├── App.tsx
    │   └── api/api.ts
    ├── firebase.json          # Firebase Hosting config
    ├── vite.config.ts
    └── .env.example
```

> **Why `esp32/` is in the repo:** it's the device side of the system — the Arduino sketch that runs on the hardware, reads the LK4410 power meter over Modbus/RS485, and performs the over-the-air update. The `.bin` files you upload to the dashboard are *built from this sketch*. Only compiled build output is excluded via `.gitignore`.

---

## Tech stack

| Layer        | Technology                                              |
|--------------|---------------------------------------------------------|
| Firmware     | Arduino (ESP32 core, C++), Quectel **EC200U-CN** 4G modem via AT commands, native `Update` OTA |
| Backend      | Node.js + Express, deployed on **Google Cloud Run**     |
| File storage | **Google Cloud Storage** (firmware `.bin` blobs)        |
| Metadata     | **Firestore** (devices, firmwares, events)              |
| Dashboard    | React + Vite + Tailwind, hosted on **Firebase Hosting** |

The default deployment region in the docs is `asia-south1` (Mumbai). Change it to whatever is closest to your devices.

---

## Quick start (local development)

**Backend**
```bash
cd server
npm install
cp .env.example .env        # fill in GCS_BUCKET + ADMIN_SECRET
npm start                   # listens on :8080
```
Running locally still talks to a real Cloud Storage bucket and Firestore, so you need GCP Application Default Credentials available (`gcloud auth application-default login`).

**Frontend**
```bash
cd frontend
npm install
cp .env.example .env        # set VITE_API_URL + VITE_SECRET
npm run dev                 # http://localhost:5173
```
In dev, `/api` calls are proxied to `localhost:4000` (see `vite.config.ts` — adjust if your local backend uses a different port).

---

## Deployment

Full beginner-friendly walkthrough — creating the GCP project, bucket, Firestore, deploying to Cloud Run, and Firebase Hosting — is in **[`docs/deploy-gcp.md`](docs/deploy-gcp.md)**.

The short version, once your GCP project and bucket exist:

```bash
# Backend → Cloud Run
cd server
gcloud run deploy esp-ota-server \
  --source . \
  --region asia-south1 \
  --allow-unauthenticated \
  --set-env-vars="GCS_BUCKET=esp-ota-firmware" \
  --set-secrets="ADMIN_SECRET=esp-ota-admin-secret:latest"

# Frontend → Firebase Hosting
cd ../frontend
npm run build
firebase deploy --only hosting
```

The Cloud Run service account needs `roles/datastore.user` and `roles/storage.objectAdmin` on the bucket. Firestore must be in **Native mode**.

---

## Configuration

### Backend env vars (`server/.env.example`)

| Variable       | Required | Purpose                                              |
|----------------|----------|------------------------------------------------------|
| `GCS_BUCKET`   | yes      | Cloud Storage bucket for firmware. Server won't start without it. |
| `ADMIN_SECRET` | yes      | Admin password; sent as the `x-secret` header. Use Secret Manager in prod. |
| `MAX_FW_MB`    | no       | Max upload size in MB (default 16).                  |
| `PORT`         | no       | Set automatically by Cloud Run (8080).               |

### Frontend env vars (`frontend/.env.example`)

| Variable        | Purpose                                          |
|-----------------|--------------------------------------------------|
| `VITE_API_URL`  | Cloud Run backend URL, no trailing slash.        |
| `VITE_SECRET`   | Must match the backend `ADMIN_SECRET`.           |

### Firmware (`esp32/LK4410/config.h`)

Edit before building: `DEVICE_ID`, `OTA_SERVER_URL` / `OTA_SERVER_HOST` (your Cloud Run URL), `GSM_APN` (carrier APN), `FIRMWARE_VERSION` (bump every build), `OTA_POLL_SECONDS`, and the modem / RS485 / SD / RTC pin assignments. The shipped defaults target a Quectel **EC200U-CN** modem on an **Airtel** SIM (`airtelgprs.com`), reading an **LK4410** meter over Modbus/RS485 and uploading readings to a Google Apps Script endpoint (`GAS_PATH`).

---

## Build & flash the firmware (one time, via USB)

The firmware is an Arduino sketch. Open `esp32/LK4410/LK4410.ino` in the Arduino IDE (or use `arduino-cli`) with the **ESP32 board support** installed.

Required libraries: **ArduinoJson** and **RTClib** (the rest — `SD`, `SPI`, `Wire`, `Update`, `MD5Builder`, `esp_task_wdt` — ship with the ESP32 core).

1. Select your ESP32 board and an **OTA-capable partition scheme** (one with two app slots, e.g. *Default 4MB with spiffs* or *Minimal SPIFFS (1.9MB APP with OTA)*). OTA needs two app partitions to flash into the inactive slot.
2. Set the serial monitor to **115200** baud.
3. Compile and upload over USB.

```bash
# arduino-cli equivalent
arduino-cli compile  --fqbn esp32:esp32:esp32 esp32/LK4410
arduino-cli upload   --fqbn esp32:esp32:esp32 -p /dev/ttyUSB0 esp32/LK4410   # Windows: -p COM3
```

After the first USB flash, every future update happens over 4G. The OTA download verifies an **MD5** checksum and checks the ESP32 image magic byte before flashing, so a corrupt download is rejected rather than bricking the device.

---

## Day-to-day update workflow

1. Make your changes in `esp32/LK4410/`, bump `FIRMWARE_VERSION` in `config.h`.
2. In the Arduino IDE: **Sketch → Export Compiled Binary** (or `arduino-cli compile --output-dir`) → produces the `.bin`.
3. In the dashboard: upload that `.bin` (assign it to a device + version), then **Deploy** it to the target device.
4. Within the poll interval (default 30 min) the device picks it up, flashes, reboots, and reports back. The **Event log** shows each step live.

---

## API reference

**Device-facing** (no auth — called by the ESP32):

| Method | Path                  | Notes                                             |
|--------|-----------------------|---------------------------------------------------|
| GET    | `/api/check`          | Headers: `x-device-id`, `x-version`, `x-rssi`. Returns whether an update is available. |
| GET    | `/api/firmware/:id`   | Streams the `.bin` from Cloud Storage with HTTP Range (206) support. |
| POST   | `/api/report`         | Device reports update success/failure.            |

**Admin** (require `x-secret` header):

| Method | Path                  | Notes                                  |
|--------|-----------------------|----------------------------------------|
| POST   | `/api/upload`         | Multipart `.bin` upload (version, notes, optional device_id). |
| POST   | `/api/deploy`         | Queue a version for a device.          |
| GET    | `/api/devices`        | List devices + online status.          |
| GET    | `/api/firmwares`      | List firmware releases.                |
| POST   | `/api/device/:id`     | Set a friendly device name.            |
| DELETE | `/api/firmware/:id`   | Delete a release (blob + metadata).    |
| GET    | `/api/events`         | Recent event log (last 100).           |
| GET    | `/api/health`         | Liveness check → `{ "ok": true }`.     |

You can sanity-check a live backend end-to-end with `scripts/smoke-test.sh` (reads the server URL and secret from environment variables).

---

## Security notes

- **Never commit secrets.** `ADMIN_SECRET`, `.env` files, and service-account JSON keys are excluded by `.gitignore`. In production, store `ADMIN_SECRET` in **Secret Manager** and inject it with `--set-secrets`, not as a plaintext env var.
- The single shared `ADMIN_SECRET` protects all admin routes and is also embedded in the frontend bundle (`VITE_SECRET`). Treat it as a deployment password and rotate it if exposed. For anything beyond a small internal tool, consider moving to proper auth (e.g. Identity-Aware Proxy or Firebase Auth).
- Device-facing routes are intentionally unauthenticated so the ESP32 can reach them; they expose no admin capability.

---

## License

Internal project. Add your organization's license terms here before making the repository public.

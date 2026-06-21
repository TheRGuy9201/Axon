#!/usr/bin/env bash
#
# smoke-test.sh — end-to-end sanity check of a deployed ESP OTA backend.
#
# It verifies: service health, that a firmware uploads to Cloud Storage and
# registers in Firestore, and that HTTP Range requests return 206 (the ESP32
# downloads firmware in chunks, so Range support must work).
#
# Usage:
#   export OTA_SERVER_URL="https://esp-ota-server-xxxx.asia-south1.run.app"
#   export ADMIN_SECRET="your-admin-secret"
#   export GCS_BUCKET="esp-ota-firmware"
#   ./scripts/smoke-test.sh /path/to/firmware.bin 1.0.1
#
# Nothing secret is hardcoded here — everything comes from the environment.

set -euo pipefail

: "${OTA_SERVER_URL:?Set OTA_SERVER_URL to your Cloud Run URL}"
: "${ADMIN_SECRET:?Set ADMIN_SECRET to your admin password}"

BIN_PATH="${1:-}"
VERSION="${2:-1.0.1}"

echo "1) Health check"
curl -fsS "$OTA_SERVER_URL/api/health"; echo

if [[ -n "$BIN_PATH" ]]; then
  echo "2) Uploading $BIN_PATH as v$VERSION"
  curl -fsS -X POST "$OTA_SERVER_URL/api/upload" \
    -H "x-secret: $ADMIN_SECRET" \
    -F "file=@${BIN_PATH}" \
    -F "version=${VERSION}" \
    -F "notes=smoke-test upload"; echo
fi

echo "3) Listing firmwares"
curl -fsS -H "x-secret: $ADMIN_SECRET" "$OTA_SERVER_URL/api/firmwares"; echo

echo "4) Range request test (expect HTTP/2 206 + Content-Range)"
UUID=$(curl -fsS -H "x-secret: $ADMIN_SECRET" "$OTA_SERVER_URL/api/firmwares" \
        | grep -o '"id":"[^"]*"' | head -1 | sed 's/.*"id":"//;s/"//')
if [[ -n "$UUID" ]]; then
  echo "   using firmware id=$UUID"
  curl -fsS -D - -o /dev/null -H "Range: bytes=0-1023" \
    "$OTA_SERVER_URL/api/firmware/$UUID" \
    | grep -iE 'HTTP/|accept-ranges|content-range|content-length|cache-control'
else
  echo "   no firmware found to range-test (upload one first)"
fi

# Optional: confirm the blob actually landed in the bucket.
if [[ -n "${GCS_BUCKET:-}" ]]; then
  echo "5) Objects in gs://$GCS_BUCKET/firmware/"
  gcloud storage ls "gs://$GCS_BUCKET/firmware/" || true
fi

echo "Done."

#pragma once

// ═══════════════════════════════════════════════════════════
//  VIREON config.h — EC200U-CN build  (v5 — OTA via Range GET)
// ═══════════════════════════════════════════════════════════

// ── Modem ────────────────────────────────────────────────
#define GSM_APN             "airtelgprs.com"
#define MODEM_TX_PIN        16
#define MODEM_RX_PIN        17
#define MODEM_BAUD          115200
#define MODEM_PWRKEY        -1
#define MODEM_RESET_PIN     13

// ── Device identity ──────────────────────────────────────
#define DEVICE_ID           "VIREON_ESP32_03"

// ── OTA server ───────────────────────────────────────────
#define OTA_SERVER_HOST     "esp-ota-server-157892956590.asia-south1.run.app"
#define OTA_SERVER_URL      "https://esp-ota-server-157892956590.asia-south1.run.app"
#define FIRMWARE_VERSION    "1.0.4"   // bump every build

// ── OTA tuning ───────────────────────────────────────────
// Range-GET chunk size — must stay well under the ~288KB QHTTPREAD cap.
#define OTA_CHUNK_SIZE       16384
#define OTA_MAX_CHUNK_RETRY  3
#define OTA_DEBUG            1

// ── Behaviour ────────────────────────────────────────────
#define OTA_POLL_SECONDS     60        // use 1800+ in production
#define LED_BLINK_MS         1000
#define HEARTBEAT_MS         3000
#define LED_PIN              2

// ── RS485 / LK4410 (UART2) ───────────────────────────────
#define RS485_RX             26
#define RS485_TX             27
#define RS485_DE_RE           4
#define RS485_BAUD          9600
#define SLAVE_ADDR            1

// ── DS3231 RTC (I2C) ─────────────────────────────────────
#define RTC_SDA              21
#define RTC_SCL              22

// ── MicroSD (VSPI) ────────────────────────────────────────
#define SD_CS                 5
#define SD_MOSI              23
#define SD_MISO              19
#define SD_SCK               18

// ── Supply voltage monitor ────────────────────────────────
#define VBAT_PIN             -1
#define VBAT_SCALE           4.09f

// ── Serial aliases ────────────────────────────────────────
#define SerialMon    Serial
#define SerialRS485  Serial2

// ── Google Apps Script ───────────────────────────────────
#define GAS_HOST  "script.google.com"
#define GAS_PATH  "/macros/s/AKfycbwXIQuWWJIrBgeRB1K8LgnjKTFiFGacX8oFroJu921fb8qy_jleKde7Yy3IH-ZKbs_x5A/exec"
#define UPLOAD_INTERVAL_MS   30000UL

// ── Watchdog & self-healing ──────────────────────────────
#define HW_WDT_TIMEOUT_SEC       120
#define MODEM_FAIL_MAX             5
#define MODEM_RESET_MAX            3
#define MODEM_PWRON_WAIT_MS     8000
#define MODEM_RESET_WAIT_MS    10000

// ── Safety thresholds ────────────────────────────────────
#define CPU_TEMP_WARN_C         75.0f
#define CPU_TEMP_CRIT_C         90.0f
#define VBAT_MIN_V               9.5f
#define SD_FLUSH_INTERVAL_MS  60000UL

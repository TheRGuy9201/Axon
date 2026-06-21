/**
 * ═══════════════════════════════════════════════════════════════════════
 *  VIREON ESP32 MASTER FIRMWARE — EC200U-CN  (v6 — OTA via Range GET)
 *  OTA: server supports HTTP Range requests. Each chunk is its own
 *  QHTTPGET (with custom Range header) + QHTTPREAD, capped at
 *  OTA_CHUNK_SIZE — stays safely under the modem's ~288KB QHTTPREAD limit.
 * ═══════════════════════════════════════════════════════════════════════
 */

#include "config.h"
#include <ArduinoJson.h>
#include <HardwareSerial.h>
#include <Arduino.h>
#include <Wire.h>
#include <SPI.h>
#include <SD.h>
#include <RTClib.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include <driver/adc.h>
#include <Update.h>
#include <MD5Builder.h>

#define WDT_FEED()  esp_task_wdt_reset()

// ═══════════════════════════════════════════════════════════
//  MODBUS REGISTER MAP — LK4410 (101 registers)
// ═══════════════════════════════════════════════════════════
const uint16_t reg_offsets[101] = {
  100,102,104,106,108,110,112,114,116,118,
  120,122,124,126,128,130,132,134,136,138,
  140,142,144,146,148,150,152,154,156,158,
  160,162,164,166,168,170,172,174,176,178,
  180,182,184,186,188,190,192,194,196,
  200,202,204,206,208,214,
  216,218,220,222,
  232,234,236,238,240,242,
  258,260,262,264,266,268,
  272,274,
  284,286,288,290,292,294,296,298,300,302,304,306,308,310,312,314,
  478,480,482,484,486,488,490,492,494,496,498,500
};
float meterValues[101];

// ═══════════════════════════════════════════════════════════
//  GLOBAL STATE
// ═══════════════════════════════════════════════════════════
RTC_DS3231 rtc;
bool       rtcOk            = false;
bool       sdOk             = false;
bool       modemPowered     = false;

uint8_t    modemFailCount   = 0;
uint8_t    modemResetCount  = 0;
uint8_t    networkDropCount = 0;

uint32_t   lastUpload   = 0;
uint32_t   lastSdFlush  = 0;
uint32_t   bootTime     = 0;

unsigned long lastHeartbeatMs = 0;
unsigned long lastBlinkMs     = 0;
unsigned long lastCheckMs     = 0;

esp_reset_reason_t resetReason;

HardwareSerial SerialAT(1);             // UART1 → EC200U

static uint8_t g_buf[OTA_CHUNK_SIZE];   // OTA chunk staging buffer

// ── forward declarations ─────────────────────────────────
void   sdLogEvent(const String& tag, const String& msg);
String getTimestamp();
String getDateStr();
float  getCpuTemp();

// ═══════════════════════════════════════════════════════════
//  AT COMMAND ENGINE
// ═══════════════════════════════════════════════════════════
String sendAT(const String& cmd, uint32_t timeout = 5000) {
  while (SerialAT.available()) SerialAT.read();
  SerialAT.print(cmd); SerialAT.print("\r\n");
  String resp = "";
  uint32_t t0 = millis();
  while (millis() - t0 < timeout) {
    WDT_FEED();
    while (SerialAT.available()) {
      resp += (char)SerialAT.read();
      if (resp.indexOf("OK\r\n") >= 0) return resp;
      if (resp.indexOf("ERROR")  >= 0) return resp;
    }
    delay(5);
  }
  return resp;
}

bool cleanPipe() {
  for (int attempt = 0; attempt < 4; attempt++) {
    uint32_t last = millis();
    while (millis() - last < 300) {
      if (SerialAT.available()) { SerialAT.read(); last = millis(); }
      else delay(1);
      WDT_FEED();
    }
    while (SerialAT.available()) SerialAT.read();
    SerialAT.print("AT\r\n");
    String r = ""; uint32_t t0 = millis();
    while (millis() - t0 < 1500) {
      WDT_FEED();
      while (SerialAT.available()) r += (char)SerialAT.read();
      if (r.indexOf("OK") >= 0) break;
      delay(5);
    }
    if (r.indexOf("OK") >= 0 && r.length() < 20) return true;
  }
  SerialMon.println("[Q] cleanPipe: pipe still dirty after 4 attempts");
  return false;
}

String printable(const String& s) {
  String out = "";
  for (size_t i = 0; i < s.length() && i < 120; i++) {
    char c = s.charAt(i);
    out += (c >= 32 && c < 127) ? c : '.';
  }
  if (s.length() > 120) out += "...(" + String(s.length()) + "B)";
  return out;
}

bool atContains(const String& r, const char* s) { return r.indexOf(s) >= 0; }

bool ceregRegistered(const String& r) {
  return r.indexOf("+CEREG: 0,1") >= 0 || r.indexOf("+CEREG: 0,5") >= 0 ||
         r.indexOf("+CEREG: 1,1") >= 0 || r.indexOf("+CEREG: 1,5") >= 0 ||
         r.indexOf("+CEREG: 2,1") >= 0 || r.indexOf("+CEREG: 2,5") >= 0;
}

String waitForURC(const char* prefix, uint32_t timeout) {
  String buf = "";
  uint32_t t0 = millis();
  while (millis() - t0 < timeout) {
    WDT_FEED();
    while (SerialAT.available()) buf += (char)SerialAT.read();
    int idx = buf.indexOf(prefix);
    if (idx >= 0) {
      int eol = buf.indexOf('\n', idx);
      if (eol > idx) return buf.substring(idx, eol);
    }
    delay(10);
  }
  return "";
}

void drainQuiet(uint32_t quietMs) {
  uint32_t last = millis();
  while (millis() - last < quietMs) {
    if (SerialAT.available()) { SerialAT.read(); last = millis(); }
    else delay(1);
    WDT_FEED();
  }
}

// Read exactly n binary bytes from SerialAT into dst
bool readExact(uint8_t* dst, size_t n, uint32_t timeoutMs) {
  size_t i = 0;
  uint32_t last = millis();
  while (i < n) {
    WDT_FEED();
    int av = SerialAT.available();
    if (av > 0) {
      int toRead = av < (int)(n - i) ? av : (int)(n - i);
      i += SerialAT.readBytes(dst + i, toRead);
      last = millis();
    } else {
      if (millis() - last > timeoutMs) return false;
      delay(1);
    }
  }
  return true;
}

bool quecDataWrite(const String& cmd, const uint8_t* data, size_t len, uint32_t timeout) {
  while (SerialAT.available()) SerialAT.read();
  SerialAT.print(cmd); SerialAT.print("\r\n");
  String buf = ""; uint32_t t0 = millis();
  while (millis() - t0 < timeout) {
    WDT_FEED();
    while (SerialAT.available()) buf += (char)SerialAT.read();
    if (buf.indexOf("CONNECT") >= 0) break;
    if (buf.indexOf("ERROR")   >= 0) {
      SerialMon.println("[Q] ERR on [" + cmd + "]: " + printable(buf));
      return false;
    }
    delay(5);
  }
  if (buf.indexOf("CONNECT") < 0) {
    SerialMon.println("[Q] no CONNECT for [" + cmd + "] got: " + printable(buf));
    return false;
  }
  SerialAT.write(data, len);
  SerialAT.flush();
  buf = ""; t0 = millis();
  while (millis() - t0 < timeout) {
    WDT_FEED();
    while (SerialAT.available()) buf += (char)SerialAT.read();
    if (buf.indexOf("OK")    >= 0) return true;
    if (buf.indexOf("ERROR") >= 0) {
      SerialMon.println("[Q] ERR after data: " + printable(buf));
      return false;
    }
    delay(5);
  }
  SerialMon.println("[Q] timeout after data write");
  return false;
}

bool quecSetURL(const String& url) {
  sendAT("AT+QHTTPSTOP", 2000);
  delay(100);
  return quecDataWrite("AT+QHTTPURL=" + String(url.length()) + ",60",
                       (const uint8_t*)url.c_str(), url.length(), 10000);
}

String urlPath(const String& url) {
  int se = url.indexOf("://");
  if (se >= 0) { int ps = url.indexOf('/', se + 3); if (ps >= 0) return url.substring(ps); }
  return "/";
}

// ═══════════════════════════════════════════════════════════
//  PDP MANAGEMENT
// ═══════════════════════════════════════════════════════════
bool ensurePdpActive() {
  drainQuiet(100);

  String r = sendAT("AT+QIACT?", 5000);
  if (r.indexOf("+QIACT: 1,1") >= 0) return true;

  SerialMon.println("[PDP] Context not active — reactivating...");
  sendAT("AT+QIDEACT=1", 5000);
  delay(500); WDT_FEED();

  for (int i = 0; i < 3; i++) {
    WDT_FEED();
    String ar = sendAT("AT+QIACT=1", 30000);
    if (atContains(ar, "OK")) {
      r = sendAT("AT+QIACT?", 3000);
      if (r.indexOf("+QIACT: 1,1") >= 0) {
        SerialMon.println("[PDP] Reactivated OK");
        return true;
      }
    }
    SerialMon.printf("[PDP] Attempt %d failed\n", i + 1);
    delay(3000);
  }
  SerialMon.println("[PDP] Reactivation FAILED");
  modemPowered = false;
  return false;
}

void configHttp(bool isHttps, bool customHeader) {
  String r;
  r = sendAT("AT+QHTTPCFG=\"contextid\",1", 3000);
  if (!atContains(r, "OK")) SerialMon.println("[CFG] contextid ERR: " + printable(r));
  r = sendAT("AT+QHTTPCFG=\"responseheader\",0", 3000);
  if (!atContains(r, "OK")) SerialMon.println("[CFG] responseheader ERR: " + printable(r));
  r = sendAT(customHeader ? "AT+QHTTPCFG=\"requestheader\",1"
                          : "AT+QHTTPCFG=\"requestheader\",0", 3000);
  if (!atContains(r, "OK")) SerialMon.println("[CFG] requestheader ERR: " + printable(r));
  if (isHttps) {
    r = sendAT("AT+QHTTPCFG=\"sslctxid\",1", 3000);
    if (!atContains(r, "OK")) SerialMon.println("[CFG] sslctxid ERR: " + printable(r));
  }
}

// ═══════════════════════════════════════════════════════════
//  HTTP BODY READER (small text bodies — /api/check + GAS response)
// ═══════════════════════════════════════════════════════════
String quecHttpReadBody(uint32_t readTimeoutS = 30) {
  while (SerialAT.available()) SerialAT.read();
  SerialAT.print("AT+QHTTPREAD="); SerialAT.print(readTimeoutS); SerialAT.print("\r\n");

  String buf = ""; uint32_t t0 = millis();
  int dataStart = -1;
  while (millis() - t0 < 10000 && dataStart < 0) {
    WDT_FEED();
    while (SerialAT.available()) {
      buf += (char)SerialAT.read();
      int ci = buf.indexOf("CONNECT");
      if (ci >= 0) {
        int nl = buf.indexOf('\n', ci);
        if (nl > ci) { dataStart = nl + 1; break; }
      }
      if (buf.indexOf("ERROR") >= 0) return "";
    }
    if (dataStart < 0) delay(5);
  }
  if (dataStart < 0) { SerialMon.println("[HTTP] QHTTPREAD: no CONNECT"); return ""; }

  String body = (dataStart < (int)buf.length()) ? buf.substring(dataStart) : "";
  uint32_t last = millis();
  while (millis() - last < (readTimeoutS * 1000UL + 5000UL)) {
    WDT_FEED();
    while (SerialAT.available()) { body += (char)SerialAT.read(); last = millis(); }
    if (body.indexOf("+QHTTPREAD:") >= 0) break;
    delay(5);
  }
  int urc = body.indexOf("+QHTTPREAD:");
  if (urc >= 0) body = body.substring(0, urc);
  int ok = body.lastIndexOf("\r\nOK");
  if (ok >= 0) body = body.substring(0, ok);
  body.trim();
  return body;
}

// Reads exactly `want` bytes of BINARY body via AT+QHTTPREAD into dst.
// Used for OTA chunks (fixed, known length per Range request).
bool quecHttpReadExact(uint8_t* dst, size_t want, uint32_t timeoutMs) {
  while (SerialAT.available()) SerialAT.read();
  SerialAT.print("AT+QHTTPREAD=30\r\n");

  // Wait for CONNECT\r\n
  String pre = ""; bool gotConnect = false, gotNL = false, gotError = false;
  uint32_t t0 = millis();
  while (millis() - t0 < 15000 && !gotNL && !gotError) {
    WDT_FEED();
    if (!SerialAT.available()) { delay(2); continue; }
    char c = (char)SerialAT.read();
    if (!gotConnect) {
      pre += c; if (pre.length() > 64) pre = pre.substring(pre.length()-32);
      if (pre.indexOf("CONNECT") >= 0) gotConnect = true;
      else if (pre.indexOf("ERROR") >= 0) gotError = true;
    } else if (c == '\n') gotNL = true;
  }
  if (gotError || !gotNL) { SerialMon.println("[OTA] QHTTPREAD no CONNECT"); return false; }

  if (!readExact(dst, want, timeoutMs)) {
    SerialMon.println("[OTA] QHTTPREAD body incomplete");
    return false;
  }

  // Drain trailing "OK" + "+QHTTPREAD: <n>"
  char tail[64] = {0}; int ti = 0;
  uint32_t ft0 = millis();
  while (millis() - ft0 < 5000 && ti < 62) {
    WDT_FEED();
    if (!SerialAT.available()) { delay(2); continue; }
    tail[ti++] = (char)SerialAT.read(); tail[ti] = 0;
    if (strstr(tail, "+QHTTPREAD:")) break;
  }
  return true;
}

// ═══════════════════════════════════════════════════════════
//  MODEM — POWER, RESET, CONNECT
// ═══════════════════════════════════════════════════════════
void modemPowerOn() {
  if (MODEM_PWRKEY < 0) {
    SerialMon.println("[4G] PWRKEY not wired — auto power-on");
    uint32_t t0 = millis();
    while (millis() - t0 < MODEM_PWRON_WAIT_MS) { WDT_FEED(); delay(250); }
    return;
  }
  SerialMon.println("[4G] PWRKEY pulse...");
  digitalWrite(MODEM_PWRKEY, LOW); delay(600); digitalWrite(MODEM_PWRKEY, HIGH);
  uint32_t t0 = millis();
  while (millis() - t0 < MODEM_PWRON_WAIT_MS) { WDT_FEED(); delay(250); }
}

void modemEnsurePowered() {
  SerialAT.setRxBufferSize(32768);
  SerialAT.begin(MODEM_BAUD, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  delay(300);
  for (int i = 0; i < 3; i++) {
    WDT_FEED();
    if (sendAT("AT", 1000).indexOf("OK") >= 0) {
      SerialMon.println("[4G] Modem already on");
      return;
    }
  }
  SerialMon.println("[4G] Modem silent — power-on");
  modemPowerOn();
}

void modemHardReset() {
  if (MODEM_RESET_PIN < 0) { modemResetCount++; return; }
  SerialMon.println("[4G] Hard reset...");
  digitalWrite(MODEM_RESET_PIN, LOW); delay(200); digitalWrite(MODEM_RESET_PIN, HIGH);
  uint32_t t0 = millis();
  while (millis() - t0 < MODEM_RESET_WAIT_MS) { WDT_FEED(); delay(250); }
  modemResetCount++;
  SerialMon.printf("[4G] Reset done (#%d)\n", modemResetCount);
}

bool syncRtcFromNetwork() {
  if (!rtcOk) return false;
  String resp = sendAT("AT+QLTS=2", 3000);
  int q1 = resp.indexOf('"'), q2 = resp.lastIndexOf('"');
  for (int pass = 0; pass < 2; pass++) {
    if (q1 >= 0 && q2 > q1) {
      String ts = resp.substring(q1 + 1, q2);
      int yy = ts.substring(0, 2).toInt() + 2000;
      int mo = ts.substring(3, 5).toInt();
      int dd = ts.substring(6, 8).toInt();
      int hh = ts.substring(9, 11).toInt();
      int mm = ts.substring(12, 14).toInt();
      int ss = ts.substring(15, 17).toInt();
      if (yy > 2024) {
        rtc.adjust(DateTime(yy, mo, dd, hh, mm, ss));
        SerialMon.printf("[NTP] RTC set: %04d-%02d-%02d %02d:%02d:%02d\n", yy,mo,dd,hh,mm,ss);
        return true;
      }
    }
    resp = sendAT("AT+CCLK?", 3000);
    q1 = resp.indexOf('"'); q2 = resp.lastIndexOf('"');
  }
  return false;
}

void configureSSL() {
  sendAT("AT+QSSLCFG=\"sslversion\",1,4",       3000);
  sendAT("AT+QSSLCFG=\"ciphersuite\",1,0xFFFF", 3000);
  sendAT("AT+QSSLCFG=\"ignorelocaltime\",1,1",  3000);
  sendAT("AT+QSSLCFG=\"seclevel\",1,0",         3000);
  SerialMon.println("[SSL] Context 1 configured");
}

bool connect4G() {
  SerialMon.println("[4G] Initializing EC200U...");
  SerialAT.setRxBufferSize(32768);
  SerialAT.begin(MODEM_BAUD, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  delay(1000); WDT_FEED();

  for (int i = 0; i < 5; i++) {
    if (sendAT("AT", 2000).indexOf("OK") >= 0) break;
    WDT_FEED(); delay(500);
  }
  sendAT("ATE0",      2000);
  sendAT("AT+CMEE=2", 2000);

  String resp = sendAT("AT+CPIN?", 5000);
  if (!atContains(resp, "READY")) { SerialMon.println("[4G] SIM not ready: " + resp); return false; }

  SerialMon.println("[4G] Modem: " + sendAT("ATI", 3000));

  SerialMon.print("[4G] Network");
  bool netOk = false;
  for (int i = 0; i < 12 && !netOk; i++) {
    WDT_FEED();
    if (ceregRegistered(sendAT("AT+CEREG?", 2000))) netOk = true;
    else { SerialMon.print("."); delay(5000); }
  }
  if (!netOk) { SerialMon.println(" FAILED"); return false; }
  SerialMon.println(" OK");
  WDT_FEED();

  sendAT("AT+QICSGP=1,1,\"" + String(GSM_APN) + "\",\"\",\"\",1", 3000);
  WDT_FEED();
  sendAT("AT+QIDEACT=1", 5000);
  delay(500); WDT_FEED();

  SerialMon.print("[4G] PDP");
  bool pdpOk = false;
  for (int i = 0; i < 5 && !pdpOk; i++) {
    WDT_FEED();
    if (atContains(sendAT("AT+QIACT=1", 30000), "OK")) pdpOk = true;
    else { SerialMon.print("."); delay(2000); }
  }
  if (!pdpOk) { SerialMon.println(" FAILED"); return false; }
  SerialMon.println(" OK");
  SerialMon.println("[4G] " + sendAT("AT+QIACT?", 3000));

  resp = sendAT("AT+CSQ", 3000);
  int ci = resp.indexOf("+CSQ:");
  if (ci >= 0) {
    int csq = resp.substring(ci + 5).toInt();
    SerialMon.printf("[4G] Signal CSQ=%d (%d dBm)\n", csq, csq == 99 ? -999 : csq*2-113);
  }

  configureSSL();
  modemPowered = true;
  syncRtcFromNetwork();
  return true;
}

void checkNetworkHealth() {
  if (!modemPowered) return;
  if (!ceregRegistered(sendAT("AT+CEREG?", 2000))) {
    networkDropCount++;
    SerialMon.println("[4G] Network dropout");
    modemPowered = false;
  }
}

// ═══════════════════════════════════════════════════════════
//  HTTPS GET — /api/check (custom headers, requestheader=1)
// ═══════════════════════════════════════════════════════════
String httpsGet(const String& url, int& statusCode) {
  statusCode = -1;
  WDT_FEED();
  if (!ensurePdpActive()) return "";

  configHttp(true, true);
  if (!quecSetURL(url)) { SerialMon.println("[HTTP] URL set failed"); return ""; }
  WDT_FEED();

  String req  = "GET " + urlPath(url) + " HTTP/1.1\r\n";
  req += "Host: " OTA_SERVER_HOST "\r\n";
  req += "x-device-id: " DEVICE_ID "\r\n";
  req += "x-version: " FIRMWARE_VERSION "\r\n";
  req += "Accept: */*\r\n\r\n";

  if (!quecDataWrite("AT+QHTTPGET=60," + String(req.length()) + ",60",
                     (const uint8_t*)req.c_str(), req.length(), 15000)) {
    SerialMon.println("[HTTP] QHTTPGET send failed");
    return "";
  }

  String urc = waitForURC("+QHTTPGET:", 65000);
  SerialMon.println("[HTTP] URC: " + printable(urc));
  if (urc.length() == 0) return "";

  int colon = urc.indexOf(':'), c1 = urc.indexOf(',', colon), c2 = urc.indexOf(',', c1+1);
  int err = urc.substring(colon + 1, c1 < 0 ? urc.length() : c1).toInt();
  if (err != 0) { SerialMon.printf("[HTTP] modem err=%d\n", err); return ""; }
  statusCode = (c1 >= 0 && c2 > c1) ? urc.substring(c1+1, c2).toInt() : -1;
  long clen  = (c2 >= 0) ? urc.substring(c2+1).toInt() : 0;
  SerialMon.printf("[HTTP] status=%d len=%ld\n", statusCode, clen);
  if (clen <= 0) return "";

  return quecHttpReadBody(30);
}

// ═══════════════════════════════════════════════════════════
//  OTA — RANGE-BASED CHUNKED DOWNLOAD
//  Each chunk = its own QHTTPGET (Range: bytes=X-Y) + QHTTPREAD.
//  Stays under the modem's ~288KB QHTTPREAD cap by construction.
// ═══════════════════════════════════════════════════════════
bool downloadAndFlash(const String& url, const String& expectedMd5, long fwSize) {
  SerialMon.printf("[OTA] Size: %ld bytes\n", fwSize);
  sdLogEvent("OTA", "Download start: " + url);
  WDT_FEED();

  if (!ensurePdpActive()) { SerialMon.println("[OTA] No PDP"); return false; }

  if (!Update.begin((size_t)fwSize)) {
    SerialMon.printf("[OTA] Update.begin failed: %s\n", Update.errorString());
    return false;
  }

  MD5Builder md5; md5.begin();
  size_t total = 0;
  bool firstBlock = true;
  uint32_t lastReport = millis();

  while (total < (size_t)fwSize) {
    WDT_FEED();
    size_t want = (size_t)fwSize - total;
    if (want > OTA_CHUNK_SIZE) want = OTA_CHUNK_SIZE;
    size_t rangeEnd = total + want - 1;

    bool chunkOk = false;
    for (int attempt = 1; attempt <= OTA_MAX_CHUNK_RETRY && !chunkOk; attempt++) {
      configHttp(true, true);   // requestheader=1 — we supply Range header
      if (!quecSetURL(url)) {
        SerialMon.println("[OTA] URL set failed, retrying...");
        delay(500); continue;
      }

      String req  = "GET " + urlPath(url) + " HTTP/1.1\r\n";
      req += "Host: " OTA_SERVER_HOST "\r\n";
      req += "Range: bytes=" + String((unsigned long)total) + "-" + String((unsigned long)rangeEnd) + "\r\n";
      req += "Accept: */*\r\n\r\n";

      if (!quecDataWrite("AT+QHTTPGET=60," + String(req.length()) + ",60",
                         (const uint8_t*)req.c_str(), req.length(), 15000)) {
        SerialMon.printf("[OTA] chunk @%u GET send failed (attempt %d)\n", (unsigned)total, attempt);
        delay(500); continue;
      }

      
      String rawResp = "";
      String urc = "";
      {
        uint32_t t0 = millis();
        while (millis() - t0 < 65000) {
          WDT_FEED();
          while (SerialAT.available()) rawResp += (char)SerialAT.read();
          if (rawResp.indexOf("+QHTTPGET:") >= 0) {
             int idx = rawResp.indexOf("+QHTTPGET:");
             int eol = rawResp.indexOf('\n', idx);
             if (eol > idx) { urc = rawResp.substring(idx, eol); break; }
          }
          if (rawResp.indexOf("ERROR") >= 0) break;
          delay(10);
        }
      }
      SerialMon.println("[OTA] chunk @" + String((unsigned)total) + " raw: " + printable(rawResp));

      if (urc.length() == 0) {
       SerialMon.printf("[OTA] chunk @%u no URC (attempt %d)\n", (unsigned)total, attempt);
       delay(500); continue;
      }

      int colon=urc.indexOf(':'), c1=urc.indexOf(',',colon), c2=urc.indexOf(',',c1+1);
      int gErr  = urc.substring(colon+1, c1<0?urc.length():c1).toInt();
      int gCode = (c1>=0&&c2>c1) ? urc.substring(c1+1,c2).toInt() : 0;
      long clen = (c2>=0) ? urc.substring(c2+1).toInt() : 0;

      if (gErr != 0 || gCode != 206 || clen != (long)want) {
        SerialMon.printf("[OTA] chunk @%u bad resp err=%d http=%d clen=%ld want=%u (attempt %d)\n",
                          (unsigned)total, gErr, gCode, clen, (unsigned)want, attempt);
        delay(500); continue;
      }

      if (!quecHttpReadExact(g_buf, want, 20000)) {
        SerialMon.printf("[OTA] chunk @%u body read failed (attempt %d)\n", (unsigned)total, attempt);
        delay(500); continue;
      }

      chunkOk = true;
    }

    if (!chunkOk) {
      SerialMon.printf("[OTA] chunk @%u failed after %d attempts — abort\n",
                        (unsigned)total, OTA_MAX_CHUNK_RETRY);
      sdLogEvent("OTA", "Chunk failed at " + String((unsigned)total));
      Update.abort();
      return false;
    }

    if (firstBlock) {
      firstBlock = false;
      if (g_buf[0] != 0xE9) {
        SerialMon.printf("[OTA] Bad magic byte 0x%02X — abort\n", g_buf[0]);
        sdLogEvent("OTA", "Bad magic byte");
        Update.abort();
        return false;
      }
      if (OTA_DEBUG) {
        SerialMon.print("[OTA] first8:");
        for (int i = 0; i < 8; i++) SerialMon.printf(" %02X", g_buf[i]);
        SerialMon.println();
      }
    }

    Update.write(g_buf, want);
    md5.add(g_buf, want);
    total += want;

    if (millis() - lastReport > 3000) {
      lastReport = millis();
      SerialMon.printf("[OTA] %u / %ld (%u%%)\n",
                       (unsigned)total, fwSize, (unsigned)((total*100)/fwSize));
    }
  }

  SerialMon.printf("[OTA] Streamed: %u / %ld\n", (unsigned)total, fwSize);

  md5.calculate();
  String gotMd5 = md5.toString();
  SerialMon.printf("[OTA] MD5 got=%s exp=%s\n", gotMd5.c_str(), expectedMd5.c_str());

  if (expectedMd5.length() == 32 && !gotMd5.equalsIgnoreCase(expectedMd5)) {
    SerialMon.println("[OTA] MD5 MISMATCH — NOT flashing");
    sdLogEvent("OTA", "MD5 mismatch");
    Update.abort();
    return false;
  }
  if (expectedMd5.length() == 32) SerialMon.println("[OTA] MD5 OK");

  if (!Update.end(true)) {
    SerialMon.printf("[OTA] Update.end failed: %s\n", Update.errorString());
    return false;
  }
  SerialMon.println("[OTA] Flash OK — rebooting...");
  sdLogEvent("OTA", "Flashed OK MD5=" + gotMd5);
  delay(2000);
  ESP.restart();
  return true;
}

// ═══════════════════════════════════════════════════════════
//  OTA — CHECK FOR UPDATE
// ═══════════════════════════════════════════════════════════
void checkForUpdate() {
  if (!modemPowered) { SerialMon.println("[OTA] No modem — skip"); return; }
  SerialMon.println("[OTA] Checking...");
  int statusCode = 0;
  String body = httpsGet(String(OTA_SERVER_URL) + "/api/check", statusCode);
  if (statusCode != 200) { SerialMon.printf("[OTA] HTTP %d\n", statusCode); return; }
  if (body.length() == 0) { SerialMon.println("[OTA] Empty response"); return; }

  StaticJsonDocument<512> doc;
  if (deserializeJson(doc, body)) { SerialMon.println("[OTA] Bad JSON: " + body); return; }
  if (!doc["update"].as<bool>()) { SerialMon.printf("[OTA] Up to date v%s\n", FIRMWARE_VERSION); return; }

  const char* newVer    = doc["version"] | "";
  const char* fwUrl     = doc["url"]     | "";
  const char* expectMd5 = doc["md5"]     | "";
  long        fwSize    = doc["size"]    | 0L;

  if (strcmp(newVer, FIRMWARE_VERSION) == 0) {
    SerialMon.printf("[OTA] Already v%s\n", FIRMWARE_VERSION);
    return;
  }
  if (fwSize <= 0) {
    SerialMon.println("[OTA] No size in /api/check response — cannot proceed");
    return;
  }
  SerialMon.printf("[OTA] Update: v%s → v%s (%ld bytes)\n", FIRMWARE_VERSION, newVer, fwSize);
  sdLogEvent("OTA", "Update: v" + String(FIRMWARE_VERSION) + "->v" + String(newVer));
  downloadAndFlash(String(fwUrl), String(expectMd5), fwSize);
}

// ═══════════════════════════════════════════════════════════
//  HTTP POST TO GOOGLE APPS SCRIPT
// ═══════════════════════════════════════════════════════════
bool uploadToGAS(const String& ts, const String& csvRow) {
  SerialMon.println("[GAS] Building payload...");
  char payload[2200];
  snprintf(payload, sizeof(payload),
      "device=%s&ts=%s&uptime=%lu&esp_temp=%.1f&esp_heap=%lu&data=%s",
      DEVICE_ID, ts.c_str(), millis()/1000UL, getCpuTemp(),
      (uint32_t)ESP.getFreeHeap(), csvRow.c_str());
  size_t payloadLen = strlen(payload);
  SerialMon.printf("[GAS] Payload %u bytes\n", (unsigned)payloadLen);
  WDT_FEED();

  if (!ensurePdpActive()) { SerialMon.println("[GAS] No PDP"); return false; }

  configHttp(true, false);
  sendAT("AT+QHTTPCFG=\"contenttype\",0", 3000);

  if (!quecSetURL("https://" GAS_HOST GAS_PATH)) {
    SerialMon.println("[GAS] URL set failed");
    return false;
  }
  WDT_FEED();

  if (!quecDataWrite("AT+QHTTPPOST=" + String(payloadLen) + ",60,80",
                     (const uint8_t*)payload, payloadLen, 15000)) {
    SerialMon.println("[GAS] POST send failed");
    return false;
  }

  String urc = waitForURC("+QHTTPPOST:", 85000);
  SerialMon.println("[GAS] POST URC: " + printable(urc));
  if (urc.length() == 0) { SerialMon.println("[GAS] POST URC timeout"); return false; }

  int colon = urc.indexOf(':'), c1 = urc.indexOf(',', colon);
  int c2 = (c1 >= 0) ? urc.indexOf(',', c1 + 1) : -1;
  int postErr  = (c1 > colon) ? urc.substring(colon+1, c1).toInt() : -1;
  int httpCode = (c1 >= 0) ? ((c2 > c1) ? urc.substring(c1+1, c2).toInt()
                                         : urc.substring(c1+1).toInt()) : -1;
  long rspLen  = (c2 >= 0) ? urc.substring(c2+1).toInt() : 0;
  SerialMon.printf("[GAS] err=%d http=%d len=%ld\n", postErr, httpCode, rspLen);

  if (postErr != 0) { sdLogEvent("GAS", "POST err=" + String(postErr)); return false; }
  if (rspLen > 0) { WDT_FEED(); quecHttpReadBody(15); }

  if (httpCode == 200 || httpCode == 201 || httpCode == 302) {
    SerialMon.printf("[GAS] Upload OK (HTTP %d)\n", httpCode);
    return true;
  }
  SerialMon.printf("[GAS] Unexpected HTTP %d\n", httpCode);
  sdLogEvent("GAS", "HTTP " + String(httpCode));
  return false;
}

// ═══════════════════════════════════════════════════════════
//  HARDWARE WATCHDOG
// ═══════════════════════════════════════════════════════════
void hwWdtInit() {
  esp_task_wdt_config_t wdt_cfg = {
    .timeout_ms     = HW_WDT_TIMEOUT_SEC * 1000,
    .idle_core_mask = 0,
    .trigger_panic  = true
  };
  esp_task_wdt_reconfigure(&wdt_cfg);
  esp_task_wdt_add(NULL);
  SerialMon.printf("[WDT] Armed: %d s\n", HW_WDT_TIMEOUT_SEC);
}

// ═══════════════════════════════════════════════════════════
//  SUPPLY VOLTAGE / CPU TEMP
// ═══════════════════════════════════════════════════════════
float readSupplyVoltage() {
  if (VBAT_PIN < 0) return 0.0f;
  uint32_t raw = 0;
  for (int i = 0; i < 16; i++) { raw += analogRead(VBAT_PIN); delay(2); }
  return ((raw / 16) / 4095.0f) * 3.3f * VBAT_SCALE;
}
float getCpuTemp() { return temperatureRead(); }

// ═══════════════════════════════════════════════════════════
//  RTC HELPERS
// ═══════════════════════════════════════════════════════════
void rtcInit() {
  Wire.begin(RTC_SDA, RTC_SCL);
  if (!rtc.begin()) { SerialMon.println("[RTC] ERROR: DS3231 not found!"); rtcOk = false; return; }
  rtcOk = true;
  if (rtc.lostPower()) rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  DateTime now = rtc.now();
  SerialMon.printf("[RTC] %04d-%02d-%02d %02d:%02d:%02d  %.1fC\n",
      now.year(),now.month(),now.day(),now.hour(),now.minute(),now.second(),rtc.getTemperature());
}
String getTimestamp() {
  if (!rtcOk) return "0000-00-00 00:00:00";
  DateTime now = rtc.now(); char buf[20];
  snprintf(buf,sizeof(buf),"%04d-%02d-%02d %02d:%02d:%02d",
      now.year(),now.month(),now.day(),now.hour(),now.minute(),now.second());
  return String(buf);
}
String getDateStr() {
  if (!rtcOk) return "00000000";
  DateTime now = rtc.now(); char buf[10];
  snprintf(buf,sizeof(buf),"%04d%02d%02d",now.year(),now.month(),now.day());
  return String(buf);
}

// ═══════════════════════════════════════════════════════════
//  SD CARD HELPERS
// ═══════════════════════════════════════════════════════════
void sdInit() {
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (!SD.begin(SD_CS)) { SerialMon.println("[SD] ERROR: Mount failed"); sdOk = false; return; }
  sdOk = true;
  if (!SD.exists("/logs")) SD.mkdir("/logs");
  if (!SD.exists("/data")) SD.mkdir("/data");
  if (!SD.exists("/boot")) SD.mkdir("/boot");
  SerialMon.printf("[SD] OK — Free: %.0f MB\n",
      (float)(SD.totalBytes()-SD.usedBytes())/(1024*1024));
}
void sdAppend(const char* path, const String& line) {
  if (!sdOk) return;
  File f = SD.open(path, FILE_APPEND);
  if (f) { f.println(line); f.close(); }
}
void sdWriteBootLog() {
  if (!sdOk) return;
  const char* reasons[] = {"UNKNOWN","POWERON","EXT","SW","PANIC",
                            "INT_WDT","TASK_WDT","WDT","DEEPSLEEP","BROWNOUT","SDIO"};
  uint8_t ri = (uint8_t)resetReason;
  String entry = "["+getTimestamp()+"] BOOT reason="
               + String(ri<11?reasons[ri]:"UNKNOWN")
               + " fw=v"+FIRMWARE_VERSION
               + " temp="+String(getCpuTemp(),1)+"C"
               + " heap="+String(ESP.getFreeHeap());
  sdAppend(("/boot/boot_"+getDateStr()+".log").c_str(), entry);
  SerialMon.println("[BOOT] " + entry);
}
void sdLogData(const String& ts, const String& csvRow) {
  if (!sdOk) return;
  String path = "/data/data_" + getDateStr() + ".csv";
  if (!SD.exists(path.c_str())) {
    File f = SD.open(path.c_str(), FILE_WRITE);
    if (f) { f.println("timestamp,r0,...,r100"); f.close(); }
  }
  sdAppend(path.c_str(), ts + "," + csvRow);
}
void sdLogEvent(const String& tag, const String& msg) {
  if (!sdOk) return;
  sdAppend(("/logs/events_"+getDateStr()+".log").c_str(),
           "["+getTimestamp()+"]["+tag+"] "+msg);
}
void sdCleanup(uint8_t keepDays) {
  if (!sdOk || !rtcOk) return;
  DateTime now = rtc.now();
  const char* folders[] = {"/data", "/logs", "/boot"};
  for (int f = 0; f < 3; f++) {
    File dir = SD.open(folders[f]); if (!dir) continue;
    while (true) {
      WDT_FEED();
      File entry = dir.openNextFile(); if (!entry) break;
      String name = String(entry.name()); entry.close();
      int und = name.lastIndexOf('_'), dot = name.lastIndexOf('.');
      if (und < 0 || dot <= und) continue;
      String ds = name.substring(und+1, dot); if (ds.length() != 8) continue;
      int yy=ds.substring(0,4).toInt(), mo=ds.substring(4,6).toInt(), dd=ds.substring(6,8).toInt();
      if (yy < 2024) continue;
      if ((now - DateTime(yy,mo,dd,0,0,0)).days() > keepDays) {
        String fp = String(folders[f]) + "/" + name;
        SD.remove(fp.c_str());
        SerialMon.println("[SD] Deleted: " + fp);
      }
    }
    dir.close();
  }
}

// ═══════════════════════════════════════════════════════════
//  MODBUS / RS485 (LK4410 on UART2)
// ═══════════════════════════════════════════════════════════
void rs485Tx() { digitalWrite(RS485_DE_RE, HIGH); delayMicroseconds(500); }
void rs485Rx() { delay(6); digitalWrite(RS485_DE_RE, LOW); delay(2); }

uint16_t modbusCRC(byte* buf, uint8_t len) {
  uint16_t crc = 0xFFFF;
  for (uint8_t i = 0; i < len; i++) {
    crc ^= buf[i];
    for (uint8_t j = 0; j < 8; j++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : (crc >> 1);
  }
  return crc;
}

bool modbusReadRaw(uint16_t regOffset, byte* response) {
  byte frame[8];
  frame[0] = SLAVE_ADDR; frame[1] = 0x03;
  frame[2] = (regOffset >> 8) & 0xFF; frame[3] = regOffset & 0xFF;
  frame[4] = 0x00; frame[5] = 0x02;
  uint16_t crc = modbusCRC(frame, 6);
  frame[6] = crc & 0xFF; frame[7] = (crc >> 8) & 0xFF;

  while (SerialRS485.available()) SerialRS485.read();
  rs485Tx();
  SerialRS485.write(frame, 8);
  SerialRS485.flush();
  rs485Rx();

  uint8_t rxCount = 0; uint32_t t0 = millis();
  while (millis() - t0 < 200 && rxCount < 9) {
    if (SerialRS485.available()) response[rxCount++] = SerialRS485.read();
    else delay(1);
  }

  if (rxCount != 9 || response[1] != 0x03) {
    SerialMon.printf("[MB-DBG] reg=%u rxCount=%d", regOffset, rxCount);
    for (int k = 0; k < rxCount; k++) SerialMon.printf(" %02X", response[k]);
    SerialMon.println();
    return false;
  }
  uint16_t rxCRC   = (uint16_t)response[8] << 8 | response[7];
  uint16_t calcCRC = modbusCRC(response, 7);
  if (rxCRC != calcCRC) {
    SerialMon.printf("[MB-CRC] reg=%u rx=%04X calc=%04X\n", regOffset, rxCRC, calcCRC);
    return false;
  }
  return true;
}

float parseFloat(byte* r) {
  union { uint32_t i; float f; } v;
  v.i = ((uint32_t)r[5]<<24)|((uint32_t)r[6]<<16)|((uint32_t)r[3]<<8)|(uint32_t)r[4];
  return (isnan(v.f)||isinf(v.f)) ? 0.0f : v.f;
}
uint32_t parseUlong(byte* r) {
  return ((uint32_t)r[5]<<24)|((uint32_t)r[6]<<16)|((uint32_t)r[3]<<8)|(uint32_t)r[4];
}

uint8_t pollAllRegisters() {
  SerialMon.println("[MB] Sweeping 101 registers...");
  uint8_t ok = 0;
  for (int i = 0; i < 101; i++) {
    WDT_FEED();
    byte resp[16] = {};
    bool got = false;
    for (int retry = 0; retry < 3; retry++) {
      if (modbusReadRaw(reg_offsets[i], resp)) { got = true; break; }
      delay(50);
    }
    meterValues[i] = got ? ((i>=55&&i<=58)?(float)parseUlong(resp):parseFloat(resp)) : -1.0f;
    if (got) ok++;
    delay(15);
  }
  SerialMon.printf("[MB] Done: %d/101 OK. Total W: %.2f\n", ok, meterValues[0]);
  return ok;
}

String buildCsvRow() {
  char buf[1600]; int pos = 0;
  for (int i = 0; i < 101; i++) {
    char v[16];
    if (i>=55&&i<=58) snprintf(v,sizeof(v),"%lu",(uint32_t)meterValues[i]);
    else              snprintf(v,sizeof(v),"%.2f",meterValues[i]);
    if (i < 100) strcat(v, ",");
    strcpy(buf + pos, v); pos += strlen(v);
  }
  return String(buf);
}

// ═══════════════════════════════════════════════════════════
//  SELF-HEALING MODEM WATCHDOG
// ═══════════════════════════════════════════════════════════
void handleModemFailure() {
  modemFailCount++;
  SerialMon.printf("[HEAL] Fail #%d\n", modemFailCount);
  sdLogEvent("HEAL", "fail=" + String(modemFailCount));
  if (modemFailCount >= MODEM_FAIL_MAX) {
    SerialMon.println("[HEAL] Reconnecting...");
    modemPowered = false; modemFailCount = 0;
    if (!connect4G()) {
      modemHardReset();
      if (!connect4G() && modemResetCount >= MODEM_RESET_MAX) {
        sdLogEvent("HEAL", "ESP reboot after " + String(modemResetCount) + " resets");
        delay(500); ESP.restart();
      }
    } else modemResetCount = 0;
  }
}

// ═══════════════════════════════════════════════════════════
//  THERMAL & SUPPLY SAFETY
// ═══════════════════════════════════════════════════════════
void safetyCheck() {
  float t = getCpuTemp(), v = readSupplyVoltage();
  SerialMon.printf("[SYS] CPU=%.1fC Supply=%.2fV Heap=%lu\n", t, v, ESP.getFreeHeap());
  if (t >= CPU_TEMP_CRIT_C) { sdLogEvent("SAFETY","Reboot temp "+String(t)); delay(200); ESP.restart(); }
  if (t >= CPU_TEMP_WARN_C)   sdLogEvent("SAFETY","Temp warn "+String(t));
  if (v > 1.0f && v < VBAT_MIN_V) sdLogEvent("SAFETY","Low V "+String(v));
  if (ESP.getFreeHeap() < 8000) { sdLogEvent("SAFETY","Reboot heap "+String(ESP.getFreeHeap())); delay(200); ESP.restart(); }
}
void logAmbientTemp() {
  if (!rtcOk) return;
  float t = rtc.getTemperature();
  SerialMon.printf("[RTC] Ambient: %.2fC\n", t);
  if (t > 70.0f) sdLogEvent("THERMAL","Ambient critical: "+String(t)+"C");
}

// ═══════════════════════════════════════════════════════════
//  SETUP
// ═══════════════════════════════════════════════════════════
void setup() {
  SerialMon.begin(115200); delay(500);
  SerialMon.printf("\n=== VIREON v%s | %s (EC200U) ===\n", FIRMWARE_VERSION, DEVICE_ID);
  SerialMon.println("BUILD: v6-ota-range " __DATE__ " " __TIME__);
  resetReason = esp_reset_reason();
  SerialMon.printf("[BOOT] Reset reason code: %d\n", (int)resetReason);

  pinMode(LED_PIN, OUTPUT);
  pinMode(RS485_DE_RE, OUTPUT); digitalWrite(RS485_DE_RE, LOW);
  if (MODEM_PWRKEY    >= 0) { pinMode(MODEM_PWRKEY,    OUTPUT); digitalWrite(MODEM_PWRKEY,    HIGH); }
  if (MODEM_RESET_PIN >= 0) { pinMode(MODEM_RESET_PIN, OUTPUT); digitalWrite(MODEM_RESET_PIN, HIGH); }
  if (VBAT_PIN >= 0) pinMode(VBAT_PIN, INPUT);
  analogReadResolution(12); analogSetAttenuation(ADC_11db);

  SerialRS485.begin(RS485_BAUD, SERIAL_8E1, RS485_RX, RS485_TX);

  rtcInit(); sdInit(); sdWriteBootLog();
  if (rtcOk) sdCleanup(30);
  hwWdtInit();
  modemEnsurePowered();
  if (!connect4G()) {
    SerialMon.println("[SETUP] Modem failed — retry in loop");
    sdLogEvent("SETUP", "Modem fail at boot");
  }
  if (modemPowered) { delay(2000); checkForUpdate(); }

  bootTime    = millis();
  lastCheckMs = millis();
  lastUpload  = millis() - UPLOAD_INTERVAL_MS;   // upload immediately
  SerialMon.println("[SETUP] Ready");
}

// ═══════════════════════════════════════════════════════════
//  MAIN LOOP
// ═══════════════════════════════════════════════════════════
void loop() {
  WDT_FEED();
  unsigned long now = millis();

  if (now - lastBlinkMs >= LED_BLINK_MS) {
    lastBlinkMs = now;
    digitalWrite(LED_PIN, !digitalRead(LED_PIN));
  }
  if (now - lastHeartbeatMs >= HEARTBEAT_MS) {
    lastHeartbeatMs = now;
    SerialMon.printf("Heartbeat v%s\n", FIRMWARE_VERSION);
  }

  if (now - lastSdFlush >= SD_FLUSH_INTERVAL_MS) {
    lastSdFlush = now;
    sdLogEvent("HB","fw=v"+String(FIRMWARE_VERSION)
               +" cpu="+String(getCpuTemp(),1)+"C"
               +" heap="+String(ESP.getFreeHeap())
               +" vbat="+String(readSupplyVoltage(),2)+"V"
               +" uptime="+String(millis()/1000UL)+"s");
    checkNetworkHealth();
    WDT_FEED();
  }

  if (now - lastUpload >= UPLOAD_INTERVAL_MS) {
    lastUpload = now;
    SerialMon.println("\n── Upload Cycle ──────────────────");
    WDT_FEED(); safetyCheck(); logAmbientTemp(); WDT_FEED();
    uint8_t mbOk = pollAllRegisters();
    String ts = getTimestamp(), csvRow = buildCsvRow();
    sdLogData(ts, csvRow);
    sdLogEvent("POLL", "OK="+String(mbOk)+"/101");
    WDT_FEED();
    if (!modemPowered) connect4G();
    if (modemPowered) {
      bool ok = uploadToGAS(ts, csvRow);
      if (ok) { SerialMon.println("[LOOP] Upload OK"); modemFailCount = 0; modemResetCount = 0; }
      else    { SerialMon.println("[LOOP] Upload FAILED"); sdLogEvent("UPLOAD","Failed at "+ts); handleModemFailure(); }
    } else {
      SerialMon.println("[LOOP] No modem — SD only");
      sdLogEvent("UPLOAD","Skipped at "+ts);
      handleModemFailure();
    }
    WDT_FEED();
  }

  if (now - lastCheckMs >= (unsigned long)OTA_POLL_SECONDS * 1000UL) {
    lastCheckMs = now;
    checkForUpdate();
  }

  delay(10);
}

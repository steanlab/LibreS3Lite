#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266HTTPUpdateServer.h>
#include <DNSServer.h>
#include <WiFiClient.h>
#include <PubSubClient.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <time.h>

#define FW_VERSION "1.1.0"
#define UART0_BAUD 9600
#define UART1_BAUD 115200
#define OFFLINE_TIMEOUT_MS 18000UL
#define FAST_WIFI_TIMEOUT_MS 4000UL
#define PORTAL_IDLE_TIMEOUT_MS 300000UL
#define MAX_OFFLINE_RECORDS 64

#define DEFAULT_AP_PASS "libres3lite"
#define RECORD_MAGIC 0xA5
#define DEST_MQTT    0x01
#define DEST_HOOK    0x02

#define DBG(fmt, ...) Serial1.printf("[LibreS3Lite] " fmt "\n", ##__VA_ARGS__)

struct Config {
  char ssid[33]        = "";
  char pass[65]        = "";
  char staticIp[16]    = "";
  char gateway[16]     = "";
  char subnet[16]      = "255.255.255.0";
  char dns[16]         = "";
  uint8_t bssid[6]     = {0, 0, 0, 0, 0, 0};
  uint8_t channel      = 0;

  char mqttHost[64]    = "";
  uint16_t mqttPort    = 1883;
  char mqttUser[33]    = "";
  char mqttPass[33]    = "";
  char mqttTopic[64]   = "picooc/s3lite/measurement";
  bool haDiscovery     = true;
  bool useImperial     = false;

  char webhookUrl[128] = "";
  char ntpServer[64]   = "pool.ntp.org";
  float minWeightKg    = 3.0f;

  char webUser[25]     = "admin";
  char webPass[33]     = DEFAULT_AP_PASS;
} cfg;

struct __attribute__((packed)) OfflineRecord {
  uint32_t utc;
  uint16_t weightRaw;
  uint16_t impRaw;
  uint8_t  rtsS;
  uint8_t  pendingMask;
  uint16_t seq;
  uint8_t  magic;
  uint8_t  crc8;
};

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;
DNSServer dnsServer;

bool fsMounted             = false;
bool apConfigMode          = false;
bool staPortalMode         = false;
bool webRoutesReady        = false;
bool sessionHasMeasurement = false;
bool sessionUploadDone     = false;
bool sessionSavedOffline   = false;
bool sessionPersistFailed  = false;
bool wifiResetRequested    = false;
bool discoveryPublished    = false;
bool fallbackScanTried     = false;
bool otaCommandPending     = false;

uint16_t nextRecordSeq     = 1;
uint32_t bootMs            = 0;
uint32_t measReceivedMs    = 0;
uint32_t lastUploadTryMs   = 0;
uint32_t portalStartMs     = 0;
OfflineRecord currentMeas  = {0, 0, 0, 0, 0, 0, 0, 0};

void pollUart0();

// ===================== CHECKSUMS & UART0 FRAMING =====================
uint8_t calcChecksum(const uint8_t* buf, size_t lenWithoutChk) {
  uint8_t sum = 0;
  for (size_t i = 0; i < lenWithoutChk; i++) {
    sum += buf[i];
  }
  return (uint8_t)(~sum);
}

uint8_t calcCrc8(const uint8_t* data, size_t len) {
  uint8_t crc = 0xFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; b++) {
      crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1);
    }
  }
  return crc;
}

void sealRecord(OfflineRecord& rec) {
  rec.magic = RECORD_MAGIC;
  rec.crc8 = calcCrc8((const uint8_t*)&rec, sizeof(OfflineRecord) - 1);
}

bool isValidRecord(const OfflineRecord& rec) {
  if (rec.magic != RECORD_MAGIC) return false;
  return rec.crc8 == calcCrc8((const uint8_t*)&rec, sizeof(OfflineRecord) - 1);
}

void sendUartPacket(const uint8_t* payload, uint8_t payloadLen) {
  if (payloadLen > 60) return;
  uint8_t buf[64];
  uint8_t totalLen = payloadLen + 4;
  buf[0] = 0xAA;
  buf[1] = totalLen;
  buf[2] = 0xF1;
  memcpy(&buf[3], payload, payloadLen);
  buf[3 + payloadLen] = calcChecksum(buf, 3 + payloadLen);
  Serial.write(buf, totalLen);
  Serial.flush();
}

void sendCmdAck(uint8_t cmd) {
  sendUartPacket(&cmd, 1);
}

void sendCmdAckByte(uint8_t cmd, uint8_t val) {
  uint8_t p[2] = {cmd, val};
  sendUartPacket(p, 2);
}

// ===================== HELPERS & LITTLEFS =====================
bool hasValidBssid(const uint8_t* b) {
  for (int i = 0; i < 6; i++) {
    if (b[i] != 0) return true;
  }
  return false;
}

uint8_t configuredDestinationsMask() {
  uint8_t mask = 0;
  if (strlen(cfg.mqttHost) > 0) mask |= DEST_MQTT;
  if (strlen(cfg.webhookUrl) > 0) mask |= DEST_HOOK;
  return mask;
}

String otaCommandTopic() {
  return String(cfg.mqttTopic) + "/ota";
}

String otaStatusTopic() {
  return String(cfg.mqttTopic) + "/ota/status";
}

bool mountLittleFsSafe() {
  LittleFSConfig lfsCfg;
  lfsCfg.setAutoFormat(false);
  LittleFS.setConfig(lfsCfg);
  for (int i = 0; i < 3; i++) {
    if (LittleFS.begin()) {
      fsMounted = true;
      return true;
    }
    delay(50);
  }
  fsMounted = false;
  DBG("LittleFS mount failed (unformatted or I/O error)");
  return false;
}

void loadConfig() {
  if (!mountLittleFsSafe()) return;

  File f = LittleFS.open("/config.json", "r");
  if (!f) return;

  JsonDocument doc;
  if (!deserializeJson(doc, f)) {
    strlcpy(cfg.ssid, doc["ssid"] | "", sizeof(cfg.ssid));
    strlcpy(cfg.pass, doc["pass"] | "", sizeof(cfg.pass));
    strlcpy(cfg.staticIp, doc["staticIp"] | "", sizeof(cfg.staticIp));
    strlcpy(cfg.gateway, doc["gateway"] | "", sizeof(cfg.gateway));
    strlcpy(cfg.subnet, doc["subnet"] | "255.255.255.0", sizeof(cfg.subnet));
    strlcpy(cfg.dns, doc["dns"] | "", sizeof(cfg.dns));
    cfg.channel = doc["channel"] | 0;
    JsonArray ba = doc["bssid"];
    if (ba.size() == 6) {
      for (int i = 0; i < 6; i++) cfg.bssid[i] = ba[i] | 0;
    }

    strlcpy(cfg.mqttHost, doc["mqttHost"] | "", sizeof(cfg.mqttHost));
    cfg.mqttPort = doc["mqttPort"] | 1883;
    strlcpy(cfg.mqttUser, doc["mqttUser"] | "", sizeof(cfg.mqttUser));
    strlcpy(cfg.mqttPass, doc["mqttPass"] | "", sizeof(cfg.mqttPass));
    strlcpy(cfg.mqttTopic, doc["mqttTopic"] | "picooc/s3lite/measurement", sizeof(cfg.mqttTopic));
    cfg.haDiscovery = doc["haDiscovery"] | true;
    cfg.useImperial = doc["useImperial"] | false;

    strlcpy(cfg.webhookUrl, doc["webhookUrl"] | "", sizeof(cfg.webhookUrl));
    strlcpy(cfg.ntpServer, doc["ntpServer"] | "pool.ntp.org", sizeof(cfg.ntpServer));
    if (!doc["minWeightKg"].isNull()) {
      cfg.minWeightKg = doc["minWeightKg"].as<float>();
    }
    strlcpy(cfg.webUser, doc["webUser"] | "admin", sizeof(cfg.webUser));
    strlcpy(cfg.webPass, doc["webPass"] | DEFAULT_AP_PASS, sizeof(cfg.webPass));
  }
  f.close();
}

bool saveConfig() {
  if (!fsMounted) return false;
  File f = LittleFS.open("/config.tmp", "w");
  if (!f) return false;

  JsonDocument doc;
  doc["ssid"] = cfg.ssid;
  doc["pass"] = cfg.pass;
  doc["staticIp"] = cfg.staticIp;
  doc["gateway"] = cfg.gateway;
  doc["subnet"] = cfg.subnet;
  doc["dns"] = cfg.dns;
  doc["channel"] = cfg.channel;
  JsonArray ba = doc["bssid"].to<JsonArray>();
  for (int i = 0; i < 6; i++) ba.add(cfg.bssid[i]);

  doc["mqttHost"] = cfg.mqttHost;
  doc["mqttPort"] = cfg.mqttPort;
  doc["mqttUser"] = cfg.mqttUser;
  doc["mqttPass"] = cfg.mqttPass;
  doc["mqttTopic"] = cfg.mqttTopic;
  doc["haDiscovery"] = cfg.haDiscovery;
  doc["useImperial"] = cfg.useImperial;

  doc["webhookUrl"] = cfg.webhookUrl;
  doc["ntpServer"] = cfg.ntpServer;
  doc["minWeightKg"] = cfg.minWeightKg;
  doc["webUser"] = cfg.webUser;
  doc["webPass"] = cfg.webPass;

  size_t written = serializeJson(doc, f);
  f.flush();
  f.close();
  if (written == 0) {
    LittleFS.remove("/config.tmp");
    return false;
  }
  return LittleFS.rename("/config.tmp", "/config.json");
}

size_t getOfflineCount() {
  if (!fsMounted) return 0;
  File f = LittleFS.open("/queue.bin", "r");
  if (!f) return 0;
  size_t sz = f.size();
  f.close();
  return sz / sizeof(OfflineRecord);
}

bool pushOfflineRecord(OfflineRecord rec) {
  if (!fsMounted) {
    DBG("Cannot push offline record: FS not mounted");
    return false;
  }
  if (rec.pendingMask == 0) {
    rec.pendingMask = configuredDestinationsMask();
    if (rec.pendingMask == 0) rec.pendingMask = DEST_MQTT;
  }
  if (getOfflineCount() >= MAX_OFFLINE_RECORDS) {
    DBG("Offline queue full, cannot save record");
    return false;
  }

  rec.seq = nextRecordSeq++;
  sealRecord(rec);

  File f = LittleFS.open("/queue.bin", "a");
  if (!f) {
    DBG("Failed to open /queue.bin for append");
    return false;
  }
  size_t written = f.write((const uint8_t*)&rec, sizeof(OfflineRecord));
  f.flush();
  f.close();
  if (written != sizeof(OfflineRecord)) {
    DBG("Short write to /queue.bin (%u/%u)", (unsigned)written, (unsigned)sizeof(OfflineRecord));
    return false;
  }
  DBG("Saved offline record seq=%u weightRaw=%u impRaw=%u mask=0x%02x",
      rec.seq, rec.weightRaw, rec.impRaw, rec.pendingMask);
  return true;
}

bool writeQueueAtomically(const OfflineRecord* recs, size_t count) {
  if (!fsMounted) return false;
  if (count == 0) {
    LittleFS.remove("/queue.bin");
    return true;
  }
  File f = LittleFS.open("/queue.tmp", "w");
  if (!f) return false;
  size_t expected = count * sizeof(OfflineRecord);
  size_t written = f.write((const uint8_t*)recs, expected);
  f.flush();
  f.close();
  if (written != expected) {
    LittleFS.remove("/queue.tmp");
    return false;
  }
  return LittleFS.rename("/queue.tmp", "/queue.bin");
}

// ===================== WEB PORTAL, CAPTIVE PORTAL & OTA =====================
String htmlEscape(const char* s) {
  String out = String(s);
  out.replace("&", "&amp;");
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  out.replace("'", "&#39;");
  return out;
}

bool ensureWebAuth() {
  if (strlen(cfg.webPass) > 0 && !server.authenticate(cfg.webUser, cfg.webPass)) {
    server.requestAuthentication();
    return false;
  }
  return true;
}

void setupWebRoutes() {
  if (webRoutesReady) return;
  webRoutesReady = true;

  server.on("/", HTTP_GET, []() {
    if (!ensureWebAuth()) return;
    portalStartMs = millis();

    String fsBanner = fsMounted
      ? "<p>Offline queue records: <b>" + String(getOfflineCount()) + "</b> (<a href='/queue.json'>download JSON</a>)</p>"
      : "<p style='color:#b00'><b>Warning:</b> LittleFS is unformatted or failed to mount. Saving settings will initialize storage.</p>";
    String modeBanner = staPortalMode
      ? "<p style='color:#060'><b>LAN OTA Mode active</b> (auto-reboot after 5 min idle). IP: " + WiFi.localIP().toString() + "</p>"
      : "<p>SoftAP Setup Mode (<code>LibreS3Lite-Setup</code>)</p>";

    String passHint = (strlen(cfg.pass) > 0) ? "(saved, leave blank to keep)" : "(not set)";
    String mpassHint = (strlen(cfg.mqttPass) > 0) ? "(saved, leave blank to keep)" : "(not set)";

    String h = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<style>body{font-family:sans-serif;max-width:520px;margin:20px auto;padding:0 12px}"
               "input,select{width:100%;padding:6px;margin:4px 0 12px;box-sizing:border-box}"
               "input[type=checkbox]{width:auto;margin-right:6px}"
               "button{padding:9px 14px;font-size:14px;margin:4px 4px 4px 0}"
               ".box{background:#f5f5f5;padding:10px;border-radius:6px;margin:10px 0}</style></head><body>"
               "<h2>LibreS3Lite Setup (v" FW_VERSION ")</h2>" + modeBanner + fsBanner +
               "<div class='box'>"
               "<button type='button' onclick='scanWifi()'>Scan Wi-Fi</button>"
               "<button type='button' onclick='testConn()'>Test Connection</button>"
               "<a href='/status'><button type='button'>System Status</button></a>"
               "<a href='/update'><button type='button'>OTA Update</button></a>"
               "<div id='diag' style='margin-top:8px;font-size:13px'></div>"
               "<select id='nets' style='display:none' onchange='pickNet(this.value)'></select>"
               "</div>"
               "<form id='cfgForm' method='POST' action='/save'>"
               "Wi-Fi SSID:<input id='ssid' name='ssid' value='" + htmlEscape(cfg.ssid) + "'>"
               "Wi-Fi Password:<input name='pass' type='password' placeholder='" + passHint + "'>"
               "Static IP (leave blank for DHCP):<input id='ip' name='ip' value='" + htmlEscape(cfg.staticIp) + "'>"
               "Gateway:<input id='gw' name='gw' value='" + htmlEscape(cfg.gateway) + "'>"
               "Subnet Mask:<input id='sn' name='sn' value='" + htmlEscape(cfg.subnet) + "'>"
               "DNS Server:<input id='dns' name='dns' value='" + htmlEscape(cfg.dns) + "'>"
               "MQTT Host (leave blank to disable):<input name='mhost' value='" + htmlEscape(cfg.mqttHost) + "'>"
               "MQTT Port:<input name='mport' value='" + String(cfg.mqttPort) + "'>"
               "MQTT User:<input name='muser' value='" + htmlEscape(cfg.mqttUser) + "'>"
               "MQTT Password:<input name='mpass' type='password' placeholder='" + mpassHint + "'>"
               "<label><input type='checkbox' name='clear_mpass' value='1'>Clear MQTT password</label><br><br>"
               "MQTT Topic:<input name='mtopic' value='" + htmlEscape(cfg.mqttTopic) + "'>"
               "HA MQTT Discovery (1=yes, 0=no):<input name='hadisc' value='" + String(cfg.haDiscovery ? 1 : 0) + "'>"
               "HA Discovery Units (0=Metric kg, 1=Imperial lb):<input name='imp' value='" + String(cfg.useImperial ? 1 : 0) + "'>"
               "Min Weight Filter (kg, 0 disables):<input name='minw' value='" + String(cfg.minWeightKg, 1) + "'>"
               "HTTP Webhook URL (http:// only, optional):<input name='wh' value='" + htmlEscape(cfg.webhookUrl) + "'>"
               "NTP Server (router IP recommended):<input name='ntp' value='" + htmlEscape(cfg.ntpServer) + "'>"
               "Portal/OTA Username:<input name='wuser' value='" + htmlEscape(cfg.webUser) + "'>"
               "Portal/OTA Password:<input name='wpass' type='password' placeholder='(saved, leave blank to keep)'>"
               "<button type='submit'>Save &amp; Reboot</button></form>"
               "<form method='POST' action='/clear_queue' style='display:inline' onsubmit='return confirm(\"Clear offline measurement queue?\")'>"
               "<button type='submit'>Clear Queue Only</button></form>"
               "<form method='POST' action='/format' style='display:inline' onsubmit='return confirm(\"Format LittleFS and erase config + queue?\")'>"
               "<button type='submit'>Format LittleFS</button></form>"
               "<script>"
               "function pickNet(v){if(v)document.getElementById('ssid').value=v;}"
               "function scanWifi(){var d=document.getElementById('diag');d.textContent='Scanning...';"
               "fetch('/scan').then(r=>r.json()).then(a=>{var s=document.getElementById('nets');s.innerHTML='<option value=\"\">-- Select network --</option>';"
               "a.forEach(n=>{var o=document.createElement('option');o.value=n.ssid;o.textContent=n.ssid+' ('+n.rssi+' dBm)';s.appendChild(o);});"
               "s.style.display='block';d.textContent='Found '+a.length+' networks';}).catch(e=>{d.textContent='Scan failed: '+e;});}"
               "function fillDhcp(j){document.getElementById('ip').value=j.ip;document.getElementById('gw').value=j.gw;"
               "document.getElementById('sn').value=j.sn;document.getElementById('dns').value=j.dns;}"
               "function testConn(){var d=document.getElementById('diag');d.textContent='Testing Wi-Fi & MQTT (up to 8s)...';"
               "var fd=new FormData(document.getElementById('cfgForm'));"
               "fetch('/test',{method:'POST',body:fd}).then(r=>r.json()).then(j=>{"
               "if(!j.wifi_ok){d.innerHTML='Wi-Fi failed (status '+j.wifi_status+')';return;}"
               "var msg='Wi-Fi OK! IP '+j.ip+' ('+j.rssi+' dBm)';"
               "if(j.mqtt_tested){msg+=(j.mqtt_ok?' | MQTT OK':' | MQTT failed rc='+j.mqtt_rc);}"
               "d.innerHTML=msg+' <button type=\"button\" id=\"useDhcp\">Use DHCP IP as Static</button>';"
               "document.getElementById('useDhcp').onclick=function(){fillDhcp(j);};"
               "}).catch(e=>{d.textContent='Test error: '+e;});}"
               "</script></body></html>";
    server.send(200, "text/html", h);
  });

  server.on("/scan", HTTP_GET, []() {
    if (!ensureWebAuth()) return;
    portalStartMs = millis();
    int n = WiFi.scanNetworks();
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    for (int i = 0; i < n; i++) {
      if (WiFi.SSID(i).length() == 0) continue;
      JsonObject obj = arr.add<JsonObject>();
      obj["ssid"] = WiFi.SSID(i);
      obj["rssi"] = WiFi.RSSI(i);
      obj["ch"] = WiFi.channel(i);
    }
    WiFi.scanDelete();
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/test", HTTP_POST, []() {
    if (!ensureWebAuth()) return;
    portalStartMs = millis();

    String tSsid = server.hasArg("ssid") && server.arg("ssid").length() > 0 ? server.arg("ssid") : String(cfg.ssid);
    String tPass = server.hasArg("pass") && server.arg("pass").length() > 0 ? server.arg("pass") : String(cfg.pass);
    String tIp   = server.hasArg("ip") ? server.arg("ip") : String(cfg.staticIp);
    String tGw   = server.hasArg("gw") ? server.arg("gw") : String(cfg.gateway);
    String tSn   = server.hasArg("sn") && server.arg("sn").length() > 0 ? server.arg("sn") : String(cfg.subnet);
    String tDns  = server.hasArg("dns") ? server.arg("dns") : String(cfg.dns);

    String tMhost = server.hasArg("mhost") ? server.arg("mhost") : String(cfg.mqttHost);
    uint16_t tMport = (server.hasArg("mport") && server.arg("mport").toInt() > 0)
      ? (uint16_t)server.arg("mport").toInt() : cfg.mqttPort;
    String tMuser = server.hasArg("muser") ? server.arg("muser") : String(cfg.mqttUser);
    String tMpass = server.hasArg("clear_mpass") ? String("") :
      (server.hasArg("mpass") && server.arg("mpass").length() > 0 ? server.arg("mpass") : String(cfg.mqttPass));

    bool connectedAlready = (WiFi.status() == WL_CONNECTED && staPortalMode);
    if (!connectedAlready) {
      WiFi.disconnect(false);
      IPAddress ip, gw, sn, dns;
      if (tIp.length() > 0 && ip.fromString(tIp) && gw.fromString(tGw) && sn.fromString(tSn)) {
        if (!dns.fromString(tDns)) dns = gw;
        WiFi.config(ip, gw, sn, dns);
      } else {
        WiFi.config(0U, 0U, 0U);
      }
      WiFi.begin(tSsid.c_str(), tPass.c_str());
      uint32_t t0 = millis();
      while (WiFi.status() != WL_CONNECTED && millis() - t0 < 8000) {
        delay(100);
        pollUart0();
      }
    }

    JsonDocument doc;
    bool wifiOk = (WiFi.status() == WL_CONNECTED);
    doc["wifi_ok"] = wifiOk;
    doc["wifi_status"] = (int)WiFi.status();

    if (wifiOk) {
      doc["ip"] = WiFi.localIP().toString();
      doc["gw"] = WiFi.gatewayIP().toString();
      doc["sn"] = WiFi.subnetMask().toString();
      doc["dns"] = WiFi.dnsIP().toString();
      doc["rssi"] = WiFi.RSSI();

      if (tMhost.length() > 0) {
        doc["mqtt_tested"] = true;
        mqtt.setServer(tMhost.c_str(), tMport);
        String cid = "s3lite-test-" + String(ESP.getChipId(), HEX);
        bool mok = (tMuser.length() > 0)
          ? mqtt.connect(cid.c_str(), tMuser.c_str(), tMpass.c_str())
          : mqtt.connect(cid.c_str());
        doc["mqtt_ok"] = mok;
        doc["mqtt_rc"] = mqtt.state();
        if (mok) mqtt.disconnect();
      } else {
        doc["mqtt_tested"] = false;
      }
    }

    if (!connectedAlready && apConfigMode) {
      WiFi.disconnect(false);
    }

    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
  });

  server.on("/status", HTTP_GET, []() {
    if (!ensureWebAuth()) return;
    portalStartMs = millis();

    FSInfo fsInfo;
    String fsStr = "unmounted";
    if (fsMounted && LittleFS.info(fsInfo)) {
      fsStr = String(fsInfo.usedBytes) + " / " + String(fsInfo.totalBytes) + " bytes used";
    }
    String h = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<style>body{font-family:sans-serif;max-width:480px;margin:20px auto;padding:0 12px}</style></head><body>"
               "<h2>LibreS3Lite Status</h2>"
               "<p>Firmware: v" FW_VERSION "</p>"
               "<p>MAC: " + WiFi.macAddress() + "</p>"
               "<p>Chip ID: 0x" + String(ESP.getChipId(), HEX) + "</p>"
               "<p>Free Heap: " + String(ESP.getFreeHeap()) + " bytes</p>"
               "<p>LittleFS: " + fsStr + "</p>"
               "<p>Offline Queue: " + String(getOfflineCount()) + " / " + String(MAX_OFFLINE_RECORDS) + "</p>"
               "<p>Cached Channel: " + String(cfg.channel) + "</p>"
               "<p>STA IP: " + WiFi.localIP().toString() + " (RSSI " + String(WiFi.RSSI()) + " dBm)</p>"
               "<p>MQTT OTA Topic: <code>" + htmlEscape(otaCommandTopic().c_str()) + "</code></p>"
               "<p><a href='/'>Back to Setup</a> | <a href='/queue.json'>Download Queue JSON</a></p>"
               "<form method='POST' action='/reboot'><button type='submit'>Reboot Scale Wi-Fi</button></form>"
               "</body></html>";
    server.send(200, "text/html", h);
  });

  server.on("/queue.json", HTTP_GET, []() {
    if (!ensureWebAuth()) return;
    portalStartMs = millis();

    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    if (fsMounted && LittleFS.exists("/queue.bin")) {
      File f = LittleFS.open("/queue.bin", "r");
      if (f) {
        OfflineRecord rec;
        while (f.read((uint8_t*)&rec, sizeof(OfflineRecord)) == sizeof(OfflineRecord)) {
          if (!isValidRecord(rec)) continue;
          JsonObject o = arr.add<JsonObject>();
          o["seq"] = rec.seq;
          o["utc"] = rec.utc;
          o["weight_kg"] = roundf((rec.weightRaw / 10.0f) * 10.0f) / 10.0f;
          o["impedance_ohm"] = rec.impRaw;
          o["pending_mask"] = rec.pendingMask;
        }
        f.close();
      }
    }
    String out;
    serializeJsonPretty(doc, out);
    server.sendHeader("Content-Disposition", "attachment; filename=\"queue.json\"");
    server.send(200, "application/json", out);
  });

  server.on("/save", HTTP_POST, []() {
    if (!ensureWebAuth()) return;
    if (!fsMounted) {
      DBG("Formatting uninitialized LittleFS on explicit /save");
      LittleFS.format();
      fsMounted = LittleFS.begin();
    }

    if (server.hasArg("ssid")) strlcpy(cfg.ssid, server.arg("ssid").c_str(), sizeof(cfg.ssid));
    if (server.hasArg("pass") && server.arg("pass").length() > 0) {
      strlcpy(cfg.pass, server.arg("pass").c_str(), sizeof(cfg.pass));
    }
    if (server.hasArg("ip"))   strlcpy(cfg.staticIp, server.arg("ip").c_str(), sizeof(cfg.staticIp));
    if (server.hasArg("gw"))   strlcpy(cfg.gateway, server.arg("gw").c_str(), sizeof(cfg.gateway));
    if (server.hasArg("sn"))   strlcpy(cfg.subnet, server.arg("sn").c_str(), sizeof(cfg.subnet));
    if (server.hasArg("dns"))  strlcpy(cfg.dns, server.arg("dns").c_str(), sizeof(cfg.dns));
    if (server.hasArg("mhost"))  strlcpy(cfg.mqttHost, server.arg("mhost").c_str(), sizeof(cfg.mqttHost));
    if (server.hasArg("mport"))  cfg.mqttPort = (uint16_t)server.arg("mport").toInt();
    if (server.hasArg("muser"))  strlcpy(cfg.mqttUser, server.arg("muser").c_str(), sizeof(cfg.mqttUser));
    if (server.hasArg("clear_mpass")) {
      cfg.mqttPass[0] = '\0';
    } else if (server.hasArg("mpass") && server.arg("mpass").length() > 0) {
      strlcpy(cfg.mqttPass, server.arg("mpass").c_str(), sizeof(cfg.mqttPass));
    }
    if (server.hasArg("mtopic")) strlcpy(cfg.mqttTopic, server.arg("mtopic").c_str(), sizeof(cfg.mqttTopic));
    if (server.hasArg("hadisc")) cfg.haDiscovery = (server.arg("hadisc").toInt() != 0);
    if (server.hasArg("imp"))    cfg.useImperial = (server.arg("imp").toInt() != 0);
    if (server.hasArg("minw")) {
      float mw = server.arg("minw").toFloat();
      cfg.minWeightKg = (mw < 0.0f) ? 0.0f : mw;
    }
    if (server.hasArg("wh"))     strlcpy(cfg.webhookUrl, server.arg("wh").c_str(), sizeof(cfg.webhookUrl));
    if (server.hasArg("ntp"))    strlcpy(cfg.ntpServer, server.arg("ntp").c_str(), sizeof(cfg.ntpServer));
    if (server.hasArg("wuser") && server.arg("wuser").length() > 0) {
      strlcpy(cfg.webUser, server.arg("wuser").c_str(), sizeof(cfg.webUser));
    }
    if (server.hasArg("wpass") && server.arg("wpass").length() > 0) {
      strlcpy(cfg.webPass, server.arg("wpass").c_str(), sizeof(cfg.webPass));
    }

    cfg.channel = 0;
    memset(cfg.bssid, 0, 6);
    if (!saveConfig()) {
      server.send(500, "text/plain", "Failed to save config to LittleFS");
      return;
    }

    server.send(200, "text/plain", "Saved! Rebooting...");
    delay(500);
    ESP.restart();
  });

  server.on("/clear_queue", HTTP_POST, []() {
    if (!ensureWebAuth()) return;
    if (fsMounted) LittleFS.remove("/queue.bin");
    server.send(200, "text/html", "Offline queue cleared. <a href='/'>Back</a>");
  });

  server.on("/format", HTTP_POST, []() {
    if (!ensureWebAuth()) return;
    LittleFS.format();
    fsMounted = LittleFS.begin();
    server.send(200, "text/plain", "LittleFS formatted. Rebooting...");
    delay(500);
    ESP.restart();
  });

  server.on("/reboot", HTTP_POST, []() {
    if (!ensureWebAuth()) return;
    server.send(200, "text/plain", "Rebooting...");
    delay(300);
    ESP.restart();
  });

  server.onNotFound([]() {
    if (apConfigMode) {
      server.sendHeader("Location", "http://192.168.4.1/", true);
      server.send(302, "text/plain", "");
    } else {
      server.send(404, "text/plain", "Not Found");
    }
  });

  httpUpdater.setup(&server, "/update", cfg.webUser, cfg.webPass);
}

void startWebPortal(bool withSoftAp) {
  portalStartMs = millis();
  if (withSoftAp) {
    if (apConfigMode) return;
    apConfigMode = true;
    staPortalMode = false;
    WiFi.disconnect(false);
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP("LibreS3Lite-Setup", DEFAULT_AP_PASS);
    dnsServer.start(53, "*", WiFi.softAPIP());
    DBG("SoftAP + Captive Portal started: LibreS3Lite-Setup (192.168.4.1)");
  } else {
    if (staPortalMode || apConfigMode) return;
    staPortalMode = true;
    DBG("LAN OTA/Portal started on http://%s/", WiFi.localIP().toString().c_str());
  }
  setupWebRoutes();
  server.begin();
}

// ===================== TRANSPORT: MQTT & WEBHOOK =====================
void mqttCallback(char* topic, byte* payload, unsigned int length) {
  if (String(topic) != otaCommandTopic()) return;
  char buf[32];
  size_t copyLen = (length < sizeof(buf) - 1) ? length : (sizeof(buf) - 1);
  memcpy(buf, payload, copyLen);
  buf[copyLen] = '\0';

  if (strcmp(buf, "1") == 0 || strcasecmp(buf, "on") == 0 ||
      strcasecmp(buf, "true") == 0 || strcasecmp(buf, "ota") == 0 ||
      strstr(buf, "\"ota\":true") != nullptr) {
    otaCommandPending = true;
    DBG("MQTT OTA trigger received");
  }
}

String buildMeasurementJson(const OfflineRecord& rec, bool isOffline) {
  float wKg = roundf((rec.weightRaw / 10.0f) * 10.0f) / 10.0f;
  float wLbs = roundf((wKg * 2.20462262f) * 10.0f) / 10.0f;

  JsonDocument doc;
  doc["weight_kg"]     = wKg;
  doc["weight_lbs"]    = wLbs;
  doc["weight_raw"]    = rec.weightRaw;
  doc["impedance_ohm"] = rec.impRaw;
  doc["meas_utc"]      = rec.utc;
  doc["rts_s"]         = rec.rtsS;
  doc["offline"]       = isOffline;
  doc["seq"]           = rec.seq;
  doc["boot_ms"]       = millis() - bootMs;
  doc["rssi"]          = WiFi.RSSI();
  doc["mac"]           = WiFi.macAddress();
  doc["fw"]            = FW_VERSION;

  String out;
  serializeJson(doc, out);
  return out;
}

void publishHaDiscoveryIfNeeded() {
  if (!cfg.haDiscovery || discoveryPublished) return;

  String chipHex = String(ESP.getChipId(), HEX);

  auto pubSensor = [&](const char* key, const char* name, const char* unit, const char* devClass, const char* tpl, const char* icon) {
    JsonDocument doc;
    doc["name"] = name;
    doc["unique_id"] = "s3lite_" + chipHex + "_" + key;
    doc["state_topic"] = cfg.mqttTopic;
    doc["value_template"] = tpl;
    if (strlen(unit) > 0) doc["unit_of_measurement"] = unit;
    if (strlen(devClass) > 0) doc["device_class"] = devClass;
    if (strlen(icon) > 0) doc["icon"] = icon;
    doc["state_class"] = "measurement";

    JsonObject dev = doc["device"].to<JsonObject>();
    JsonArray ids = dev["identifiers"].to<JsonArray>();
    ids.add("s3lite_" + chipHex);
    dev["name"] = "Picooc S3 Lite";
    dev["manufacturer"] = "Picooc / LibreS3Lite";
    dev["model"] = "S3 Lite (ESP8266EX)";
    dev["sw_version"] = FW_VERSION;

    String topic = "homeassistant/sensor/s3lite_" + chipHex + "_" + key + "/config";
    String payload;
    serializeJson(doc, payload);
    mqtt.publish(topic.c_str(), payload.c_str(), true);
  };

  if (cfg.useImperial) {
    pubSensor("weight", "Weight", "lb", "weight", "{{ value_json.weight_lbs }}", "mdi:scale-bathroom");
  } else {
    pubSensor("weight", "Weight", "kg", "weight", "{{ value_json.weight_kg }}", "mdi:scale-bathroom");
  }
  pubSensor("impedance", "Impedance", "Ohm", "", "{{ value_json.impedance_ohm }}", "mdi:ohm");
  pubSensor("rssi", "Wi-Fi Signal", "dBm", "signal_strength", "{{ value_json.rssi }}", "");
  pubSensor("boot_ms", "Upload Duration", "ms", "duration", "{{ value_json.boot_ms }}", "mdi:timer-outline");
  discoveryPublished = true;
}

bool ensureMqttConnected() {
  if (strlen(cfg.mqttHost) == 0) return false;
  if (mqtt.connected()) return true;

  mqtt.setServer(cfg.mqttHost, cfg.mqttPort);
  mqtt.setBufferSize(768);
  mqtt.setCallback(mqttCallback);
  String clientId = "s3lite-" + String(ESP.getChipId(), HEX);

  bool ok = (strlen(cfg.mqttUser) > 0)
    ? mqtt.connect(clientId.c_str(), cfg.mqttUser, cfg.mqttPass)
    : mqtt.connect(clientId.c_str());
  if (ok) {
    mqtt.subscribe(otaCommandTopic().c_str());
    publishHaDiscoveryIfNeeded();
    uint32_t t0 = millis();
    while (!otaCommandPending && millis() - t0 < 60) {
      mqtt.loop();
      pollUart0();
      delay(5);
    }
    if (otaCommandPending) {
      mqtt.publish(otaCommandTopic().c_str(), "", true);
      JsonDocument otaDoc;
      otaDoc["active"] = true;
      otaDoc["ip"] = WiFi.localIP().toString();
      otaDoc["url"] = "http://" + WiFi.localIP().toString() + "/update";
      String otaOut;
      serializeJson(otaDoc, otaOut);
      mqtt.publish(otaStatusTopic().c_str(), otaOut.c_str(), false);
      mqtt.loop();
    }
  }
  return ok;
}

bool publishMqttRecord(const OfflineRecord& rec, bool isOffline) {
  if (!ensureMqttConnected()) return false;
  String json = buildMeasurementJson(rec, isOffline);
  bool pubOk = mqtt.publish(cfg.mqttTopic, json.c_str(), false);
  mqtt.loop();
  return pubOk;
}

bool sendViaWebhook(const OfflineRecord& rec, bool isOffline) {
  if (strlen(cfg.webhookUrl) == 0) return false;
  if (strncmp(cfg.webhookUrl, "http://", 7) != 0) {
    DBG("Webhook skipped: only plain http:// URLs are supported");
    return false;
  }
  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, cfg.webhookUrl)) return false;
  http.setTimeout(3000);
  http.addHeader("Content-Type", "application/json");
  String json = buildMeasurementJson(rec, isOffline);
  int code = http.POST(json);
  http.end();
  return (code >= 200 && code < 300);
}

bool dispatchRecordPartial(OfflineRecord& rec, bool isOffline, bool keepMqttOpen = false) {
  uint8_t cfgMask = configuredDestinationsMask();
  if (cfgMask == 0) return false;
  rec.pendingMask &= cfgMask;
  if (rec.pendingMask == 0) return true;

  if (rec.pendingMask & DEST_MQTT) {
    if (publishMqttRecord(rec, isOffline)) {
      rec.pendingMask &= (uint8_t)(~DEST_MQTT);
    }
    if (!keepMqttOpen && mqtt.connected()) {
      mqtt.disconnect();
    }
  }

  if (rec.pendingMask & DEST_HOOK) {
    if (sendViaWebhook(rec, isOffline)) {
      rec.pendingMask &= (uint8_t)(~DEST_HOOK);
    }
  }

  return rec.pendingMask == 0;
}

bool flushOfflineQueue() {
  if (!fsMounted || !LittleFS.exists("/queue.bin")) return true;

  File f = LittleFS.open("/queue.bin", "r");
  if (!f) return false;

  static OfflineRecord recs[MAX_OFFLINE_RECORDS];
  size_t count = 0;
  size_t corruptCount = 0;
  size_t fileSize = f.size();

  while (count < MAX_OFFLINE_RECORDS &&
         f.read((uint8_t*)&recs[count], sizeof(OfflineRecord)) == sizeof(OfflineRecord)) {
    if (isValidRecord(recs[count])) {
      count++;
    } else {
      corruptCount++;
    }
  }
  size_t trailing = fileSize % sizeof(OfflineRecord);
  f.close();

  if (corruptCount > 0 || trailing > 0) {
    DBG("Queue cleanup: %u corrupt records, %u trailing bytes", (unsigned)corruptCount, (unsigned)trailing);
  }

  if (count == 0) {
    LittleFS.remove("/queue.bin");
    return true;
  }

  bool modified = (corruptCount > 0 || trailing > 0);
  size_t firstUnsent = 0;

  for (size_t i = 0; i < count; i++) {
    pollUart0();
    uint8_t beforeMask = recs[i].pendingMask;
    bool done = dispatchRecordPartial(recs[i], true, true);
    if (recs[i].pendingMask != beforeMask) {
      sealRecord(recs[i]);
      modified = true;
    }
    if (!done) {
      break;
    }
    firstUnsent = i + 1;
  }

  if (mqtt.connected()) {
    mqtt.disconnect();
  }

  if (firstUnsent >= count) {
    LittleFS.remove("/queue.bin");
    DBG("Flushed offline queue (%u records)", (unsigned)count);
    return true;
  }

  if (modified || firstUnsent > 0) {
    size_t remaining = count - firstUnsent;
    if (!writeQueueAtomically(&recs[firstUnsent], remaining)) {
      DBG("Failed to compact /queue.bin after partial flush");
    } else {
      DBG("Partial queue flush: %u sent, %u remaining", (unsigned)firstUnsent, (unsigned)remaining);
    }
  }
  return false;
}

// ===================== UART0 COMMAND HANDLER =====================
void handleUartPacket(const uint8_t* pkt, uint8_t len) {
  if (len < 4) return;
  uint8_t cmd = pkt[2];

  switch (cmd) {
    case 0x54: { // Live measurement
      if (len >= 13) {
        currentMeas.utc = ((uint32_t)pkt[3] << 24) | ((uint32_t)pkt[4] << 16) |
                          ((uint32_t)pkt[5] << 8)  | (uint32_t)pkt[6];
        currentMeas.weightRaw = ((uint16_t)pkt[7] << 8) | pkt[8];
        currentMeas.impRaw    = ((uint16_t)pkt[9] << 8) | pkt[10];
        currentMeas.rtsS      = pkt[11];
        currentMeas.pendingMask = configuredDestinationsMask();
        currentMeas.seq       = nextRecordSeq++;
        sealRecord(currentMeas);

        float wKg = currentMeas.weightRaw / 10.0f;
        sessionHasMeasurement = true;
        sessionSavedOffline = false;
        sessionPersistFailed = false;
        measReceivedMs = millis();

        if (cfg.minWeightKg > 0.0f && wKg < cfg.minWeightKg) {
          sessionUploadDone = true;
          DBG("RX 0x54 ignored (%.1f kg < min %.1f kg)", wKg, cfg.minWeightKg);
        } else {
          sessionUploadDone = false;
          DBG("RX 0x54: weightRaw=%u impRaw=%u utc=0x%08x", currentMeas.weightRaw, currentMeas.impRaw, currentMeas.utc);
        }
      }
      sendCmdAck(0x54);
      break;
    }

    case 0x55: { // UTC request
      uint32_t nowUtc = (uint32_t)time(nullptr);
      if (nowUtc > 1700000000UL) {
        uint8_t p[5] = {
          0x55,
          (uint8_t)((nowUtc >> 24) & 0xFF),
          (uint8_t)((nowUtc >> 16) & 0xFF),
          (uint8_t)((nowUtc >> 8) & 0xFF),
          (uint8_t)(nowUtc & 0xFF)
        };
        sendUartPacket(p, 5);
      }
      break;
    }

    case 0x56: { // Diff UTC / RTS
      sendCmdAck(0x56);
      break;
    }

    case 0x5A: { // Status poll from Holtek MCU
      uint8_t status = 1;
      if (wifiResetRequested || apConfigMode || staPortalMode || otaCommandPending) {
        status = 8;
      } else if (sessionUploadDone) {
        status = 6; // Upload OK
      } else if (sessionSavedOffline) {
        status = 7; // Saved offline after timeout
      } else if (WiFi.status() == WL_CONNECTED) {
        status = sessionHasMeasurement ? 4 : 3;
      }
      sendCmdAckByte(0x5A, status);
      break;
    }

    case 0x5B: { // New session reset
      sessionHasMeasurement = false;
      sessionUploadDone = false;
      sessionSavedOffline = false;
      sessionPersistFailed = false;
      wifiResetRequested = false;
      sendCmdAckByte(0x5B, 0x01);
      break;
    }

    case 0x5C: { // Scale reset button held -> SoftAP setup + OTA
      wifiResetRequested = true;
      sendCmdAckByte(0x5C, 0x08);
      startWebPortal(true);
      break;
    }

    case 0x5D: { // Offline check
      sendCmdAckByte(0x5D, getOfflineCount() > 0 ? 1 : 0);
      break;
    }

    case 0x5E: { // Save 12-byte offline record from MCU
      bool ok = false;
      if (len >= 15) {
        OfflineRecord rec = {0, 0, 0, 0, 0, 0, 0, 0};
        rec.utc = ((uint32_t)pkt[3] << 24) | ((uint32_t)pkt[4] << 16) |
                  ((uint32_t)pkt[5] << 8)  | (uint32_t)pkt[6];
        rec.weightRaw = ((uint16_t)pkt[7] << 8) | pkt[8];
        rec.impRaw    = ((uint16_t)pkt[9] << 8) | pkt[10];
        rec.rtsS      = pkt[11];
        rec.pendingMask = configuredDestinationsMask();
        if (cfg.minWeightKg > 0.0f && (rec.weightRaw / 10.0f) < cfg.minWeightKg) {
          ok = true;
        } else {
          ok = pushOfflineRecord(rec);
        }
      }
      sendCmdAckByte(0x5E, ok ? 0x01 : 0x00);
      break;
    }

    default:
      break;
  }
}

void pollUart0() {
  static uint8_t rxBuf[64];
  static uint8_t rxPos = 0;
  static uint8_t expectedLen = 0;

  while (Serial.available() > 0) {
    uint8_t b = (uint8_t)Serial.read();
    if (rxPos == 0) {
      if (b == 0xAA) {
        rxBuf[rxPos++] = b;
        expectedLen = 0;
      }
      continue;
    }

    rxBuf[rxPos++] = b;
    if (rxPos == 2) {
      expectedLen = b;
      if (expectedLen < 4 || expectedLen > sizeof(rxBuf)) {
        rxPos = 0;
        expectedLen = 0;
      }
      continue;
    }

    if (expectedLen > 0 && rxPos >= expectedLen) {
      if (rxBuf[expectedLen - 1] == calcChecksum(rxBuf, expectedLen - 1)) {
        handleUartPacket(rxBuf, expectedLen);
      } else {
        DBG("UART0 checksum error");
      }
      rxPos = 0;
      expectedLen = 0;
    }
  }
}

// ===================== WIFI START & MAIN LOOP =====================
void startFastWifi() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);

  IPAddress ip, gw, sn, dns;
  if (strlen(cfg.staticIp) > 0 && ip.fromString(cfg.staticIp) &&
      gw.fromString(cfg.gateway) && sn.fromString(cfg.subnet)) {
    if (!dns.fromString(cfg.dns)) dns = gw;
    WiFi.config(ip, gw, sn, dns);
  }

  if (cfg.channel > 0 && hasValidBssid(cfg.bssid)) {
    DBG("Fast Wi-Fi connect ch=%u", cfg.channel);
    WiFi.begin(cfg.ssid, cfg.pass, cfg.channel, cfg.bssid, true);
  } else {
    DBG("Standard Wi-Fi connect");
    WiFi.begin(cfg.ssid, cfg.pass);
    fallbackScanTried = true;
  }

  configTime(0, 0, cfg.ntpServer, "pool.ntp.org");
}

void cacheWifiChannelIfChanged() {
  if (WiFi.status() != WL_CONNECTED) return;
  uint8_t ch = (uint8_t)WiFi.channel();
  const uint8_t* b = WiFi.BSSID();
  if (ch > 0 && b && (ch != cfg.channel || memcmp(b, cfg.bssid, 6) != 0)) {
    cfg.channel = ch;
    memcpy(cfg.bssid, b, 6);
    saveConfig();
    DBG("Cached router ch=%u", ch);
  }
}

void setup() {
  bootMs = millis();
  Serial.begin(UART0_BAUD);
  Serial1.begin(UART1_BAUD);
  DBG("Boot LibreS3Lite v%s", FW_VERSION);

  loadConfig();
  if (strlen(cfg.ssid) == 0) {
    startWebPortal(true);
  } else {
    startFastWifi();
  }
}

void loop() {
  pollUart0();

  if (apConfigMode) {
    dnsServer.processNextRequest();
    server.handleClient();
    return;
  }

  if (staPortalMode) {
    server.handleClient();
    if (millis() - portalStartMs > PORTAL_IDLE_TIMEOUT_MS) {
      DBG("LAN OTA/Portal idle timeout, rebooting");
      ESP.restart();
    }
    return;
  }

  if (!fallbackScanTried && WiFi.status() != WL_CONNECTED && (millis() - bootMs > FAST_WIFI_TIMEOUT_MS)) {
    fallbackScanTried = true;
    DBG("Fast connect timeout, falling back to full scan");
    WiFi.disconnect();
    WiFi.begin(cfg.ssid, cfg.pass);
  }

  if (sessionHasMeasurement && !sessionUploadDone && !sessionSavedOffline) {
    if (WiFi.status() == WL_CONNECTED && (millis() - lastUploadTryMs >= 400)) {
      lastUploadTryMs = millis();
      cacheWifiChannelIfChanged();
      if (flushOfflineQueue()) {
        if (dispatchRecordPartial(currentMeas, false, false)) {
          if (otaCommandPending) {
            otaCommandPending = false;
            startWebPortal(false);
            return;
          }
          sessionUploadDone = true;
          DBG("Upload OK in %lu ms -> status=6", millis() - bootMs);
        }
      }
    } else if (!sessionPersistFailed && (millis() - measReceivedMs > OFFLINE_TIMEOUT_MS)) {
      if (pushOfflineRecord(currentMeas)) {
        sessionSavedOffline = true;
        DBG("Upload timeout -> saved offline, status=7");
      } else {
        sessionPersistFailed = true;
        DBG("Upload timeout and offline save failed");
      }
    }
  }
}

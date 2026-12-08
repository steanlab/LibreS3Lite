#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266HTTPUpdateServer.h>
#include <WiFiClient.h>
#include <PubSubClient.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <time.h>

#define FW_VERSION "1.0.1"
#define UART0_BAUD 9600
#define UART1_BAUD 115200
#define OFFLINE_TIMEOUT_MS 18000UL
#define FAST_WIFI_TIMEOUT_MS 4000UL
#define MAX_OFFLINE_RECORDS 64

#define DBG(fmt, ...) Serial1.printf("[S3Lite] " fmt "\n", ##__VA_ARGS__)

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
} cfg;

struct __attribute__((packed)) OfflineRecord {
  uint32_t utc;
  uint16_t weightRaw;
  uint16_t impRaw;
  uint8_t  rtsS;
  uint8_t  reserved[3];
};

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);
ESP8266WebServer server(80);
ESP8266HTTPUpdateServer httpUpdater;

bool apConfigMode          = false;
bool sessionHasMeasurement = false;
bool sessionUploadDone     = false;
bool sessionSavedOffline   = false;
bool wifiResetRequested    = false;
bool discoveryPublished    = false;
bool fallbackScanTried     = false;

uint32_t bootMs            = 0;
uint32_t measReceivedMs    = 0;
uint32_t lastUploadTryMs   = 0;
OfflineRecord currentMeas  = {0, 0, 0, 0, {0, 0, 0}};

// ===================== CHECKSUM & UART0 FRAMING =====================
uint8_t calcChecksum(const uint8_t* buf, size_t lenWithoutChk) {
  uint8_t sum = 0;
  for (size_t i = 0; i < lenWithoutChk; i++) {
    sum += buf[i];
  }
  return (uint8_t)(~sum);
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

// ===================== LITTLEFS CONFIG & OFFLINE QUEUE =====================
bool hasValidBssid(const uint8_t* b) {
  for (int i = 0; i < 6; i++) {
    if (b[i] != 0) return true;
  }
  return false;
}

void loadConfig() {
  if (!LittleFS.begin()) {
    LittleFS.format();
    LittleFS.begin();
  }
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
  }
  f.close();
}

void saveConfig() {
  File f = LittleFS.open("/config.json", "w");
  if (!f) return;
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
  serializeJson(doc, f);
  f.close();
}

size_t getOfflineCount() {
  File f = LittleFS.open("/queue.bin", "r");
  if (!f) return 0;
  size_t sz = f.size();
  f.close();
  return sz / sizeof(OfflineRecord);
}

void pushOfflineRecord(const OfflineRecord& rec) {
  if (getOfflineCount() >= MAX_OFFLINE_RECORDS) {
    DBG("Offline queue full, skipping");
    return;
  }
  File f = LittleFS.open("/queue.bin", "a");
  if (!f) return;
  f.write((const uint8_t*)&rec, sizeof(OfflineRecord));
  f.close();
  DBG("Saved offline record: weightRaw=%u impRaw=%u", rec.weightRaw, rec.impRaw);
}

void clearOfflineQueue() {
  LittleFS.remove("/queue.bin");
}

// ===================== SOFTAP CONFIG & WEB OTA PORTAL =====================
String htmlEscape(const char* s) {
  String out = String(s);
  out.replace("&", "&amp;");
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  out.replace("'", "&#39;");
  return out;
}

void startConfigPortal() {
  if (apConfigMode) return;
  apConfigMode = true;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP);
  WiFi.softAP("S3LiteScale-Setup");
  DBG("SoftAP started: S3LiteScale-Setup (192.168.4.1)");

  server.on("/", HTTP_GET, []() {
    String h = "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<style>body{font-family:sans-serif;max-width:480px;margin:20px auto;padding:0 12px}"
               "input{width:100%;padding:6px;margin:4px 0 12px;box-sizing:border-box}"
               "button{padding:10px 16px;font-size:15px}</style></head><body>"
               "<h2>S3LiteScale Setup (v" FW_VERSION ")</h2>"
               "<p>Offline queue records: " + String(getOfflineCount()) + "</p>"
               "<form method='POST' action='/save'>"
               "Wi-Fi SSID:<input name='ssid' value='" + htmlEscape(cfg.ssid) + "'>"
               "Wi-Fi Password:<input name='pass' type='password' value='" + htmlEscape(cfg.pass) + "'>"
               "Static IP (leave blank for DHCP):<input name='ip' value='" + htmlEscape(cfg.staticIp) + "'>"
               "Gateway:<input name='gw' value='" + htmlEscape(cfg.gateway) + "'>"
               "Subnet Mask:<input name='sn' value='" + htmlEscape(cfg.subnet) + "'>"
               "DNS Server:<input name='dns' value='" + htmlEscape(cfg.dns) + "'>"
               "MQTT Host (leave blank to disable):<input name='mhost' value='" + htmlEscape(cfg.mqttHost) + "'>"
               "MQTT Port:<input name='mport' value='" + String(cfg.mqttPort) + "'>"
               "MQTT User:<input name='muser' value='" + htmlEscape(cfg.mqttUser) + "'>"
               "MQTT Password:<input name='mpass' type='password' value='" + htmlEscape(cfg.mqttPass) + "'>"
               "MQTT Topic:<input name='mtopic' value='" + htmlEscape(cfg.mqttTopic) + "'>"
               "HA MQTT Discovery (1=yes, 0=no):<input name='hadisc' value='" + String(cfg.haDiscovery ? 1 : 0) + "'>"
               "HA Discovery Units (0=Metric kg, 1=Imperial lb):<input name='imp' value='" + String(cfg.useImperial ? 1 : 0) + "'>"
               "HTTP Webhook URL (optional):<input name='wh' value='" + htmlEscape(cfg.webhookUrl) + "'>"
               "NTP Server:<input name='ntp' value='" + htmlEscape(cfg.ntpServer) + "'>"
               "<button type='submit'>Save &amp; Reboot</button></form>"
               "<p><a href='/update'>Firmware OTA Update</a></p></body></html>";
    server.send(200, "text/html", h);
  });

  server.on("/save", HTTP_POST, []() {
    if (server.hasArg("ssid")) strlcpy(cfg.ssid, server.arg("ssid").c_str(), sizeof(cfg.ssid));
    if (server.hasArg("pass")) strlcpy(cfg.pass, server.arg("pass").c_str(), sizeof(cfg.pass));
    if (server.hasArg("ip"))   strlcpy(cfg.staticIp, server.arg("ip").c_str(), sizeof(cfg.staticIp));
    if (server.hasArg("gw"))   strlcpy(cfg.gateway, server.arg("gw").c_str(), sizeof(cfg.gateway));
    if (server.hasArg("sn"))   strlcpy(cfg.subnet, server.arg("sn").c_str(), sizeof(cfg.subnet));
    if (server.hasArg("dns"))  strlcpy(cfg.dns, server.arg("dns").c_str(), sizeof(cfg.dns));
    if (server.hasArg("mhost"))  strlcpy(cfg.mqttHost, server.arg("mhost").c_str(), sizeof(cfg.mqttHost));
    if (server.hasArg("mport"))  cfg.mqttPort = (uint16_t)server.arg("mport").toInt();
    if (server.hasArg("muser"))  strlcpy(cfg.mqttUser, server.arg("muser").c_str(), sizeof(cfg.mqttUser));
    if (server.hasArg("mpass"))  strlcpy(cfg.mqttPass, server.arg("mpass").c_str(), sizeof(cfg.mqttPass));
    if (server.hasArg("mtopic")) strlcpy(cfg.mqttTopic, server.arg("mtopic").c_str(), sizeof(cfg.mqttTopic));
    if (server.hasArg("hadisc")) cfg.haDiscovery = (server.arg("hadisc").toInt() != 0);
    if (server.hasArg("imp"))    cfg.useImperial = (server.arg("imp").toInt() != 0);
    if (server.hasArg("wh"))     strlcpy(cfg.webhookUrl, server.arg("wh").c_str(), sizeof(cfg.webhookUrl));
    if (server.hasArg("ntp"))    strlcpy(cfg.ntpServer, server.arg("ntp").c_str(), sizeof(cfg.ntpServer));

    // Clear cached channel/BSSID so next boot associates cleanly to new settings
    cfg.channel = 0;
    memset(cfg.bssid, 0, 6);
    saveConfig();

    server.send(200, "text/plain", "Saved! Rebooting...");
    delay(500);
    ESP.restart();
  });

  httpUpdater.setup(&server, "/update");
  server.begin();
}

// ===================== TRANSPORT: MQTT & WEBHOOK =====================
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
    dev["manufacturer"] = "Picooc / S3LiteScale";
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
  discoveryPublished = true;
}

bool sendViaMqtt(const OfflineRecord& rec, bool isOffline) {
  if (strlen(cfg.mqttHost) == 0) return false;
  mqtt.setServer(cfg.mqttHost, cfg.mqttPort);
  mqtt.setBufferSize(768);
  String clientId = "s3lite-" + String(ESP.getChipId(), HEX);

  bool ok = (strlen(cfg.mqttUser) > 0)
    ? mqtt.connect(clientId.c_str(), cfg.mqttUser, cfg.mqttPass)
    : mqtt.connect(clientId.c_str());
  if (!ok) return false;

  publishHaDiscoveryIfNeeded();
  String json = buildMeasurementJson(rec, isOffline);
  bool pubOk = mqtt.publish(cfg.mqttTopic, json.c_str(), false);
  mqtt.loop();
  mqtt.disconnect();
  return pubOk;
}

bool sendViaWebhook(const OfflineRecord& rec, bool isOffline) {
  if (strlen(cfg.webhookUrl) == 0) return false;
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

bool dispatchRecord(const OfflineRecord& rec, bool isOffline) {
  bool anyConfigured = (strlen(cfg.mqttHost) > 0) || (strlen(cfg.webhookUrl) > 0);
  if (!anyConfigured) return false;
  bool okMqtt = sendViaMqtt(rec, isOffline);
  bool okHook = sendViaWebhook(rec, isOffline);
  return okMqtt || okHook;
}

bool flushOfflineQueue() {
  File f = LittleFS.open("/queue.bin", "r");
  if (!f) return true;

  OfflineRecord rec;
  while (f.read((uint8_t*)&rec, sizeof(OfflineRecord)) == sizeof(OfflineRecord)) {
    if (!dispatchRecord(rec, true)) {
      f.close();
      return false;
    }
  }
  f.close();
  clearOfflineQueue();
  DBG("Flushed offline queue");
  return true;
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
        sessionHasMeasurement = true;
        sessionUploadDone = false;
        sessionSavedOffline = false;
        measReceivedMs = millis();
        DBG("RX 0x54: weightRaw=%u impRaw=%u utc=0x%08x", currentMeas.weightRaw, currentMeas.impRaw, currentMeas.utc);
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
      if (wifiResetRequested || apConfigMode) {
        status = 8;
      } else if (sessionUploadDone) {
        status = 6; // Verified in live stock capture: 6 = Upload OK
      } else if (sessionSavedOffline) {
        status = 7; // Verified in stock firmware: 7 = Saved offline after timeout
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
      wifiResetRequested = false;
      sendCmdAckByte(0x5B, 0x01);
      break;
    }

    case 0x5C: { // Scale reset button held -> SoftAP setup + OTA
      wifiResetRequested = true;
      sendCmdAckByte(0x5C, 0x08);
      startConfigPortal();
      break;
    }

    case 0x5D: { // Offline check
      sendCmdAckByte(0x5D, getOfflineCount() > 0 ? 1 : 0);
      break;
    }

    case 0x5E: { // Save 12-byte offline record from MCU
      if (len >= 15) {
        OfflineRecord rec = {0, 0, 0, 0, {0, 0, 0}};
        rec.utc = ((uint32_t)pkt[3] << 24) | ((uint32_t)pkt[4] << 16) |
                  ((uint32_t)pkt[5] << 8)  | (uint32_t)pkt[6];
        rec.weightRaw = ((uint16_t)pkt[7] << 8) | pkt[8];
        rec.impRaw    = ((uint16_t)pkt[9] << 8) | pkt[10];
        rec.rtsS      = pkt[11];
        pushOfflineRecord(rec);
      }
      sendCmdAckByte(0x5E, 0x01);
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
  DBG("Boot S3LiteScale v%s", FW_VERSION);

  loadConfig();
  if (strlen(cfg.ssid) == 0) {
    startConfigPortal();
  } else {
    startFastWifi();
  }
}

void loop() {
  pollUart0();

  if (apConfigMode) {
    server.handleClient();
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
      flushOfflineQueue();
      if (dispatchRecord(currentMeas, false)) {
        sessionUploadDone = true;
        DBG("Upload OK in %lu ms -> status=6", millis() - bootMs);
      }
    } else if (millis() - measReceivedMs > OFFLINE_TIMEOUT_MS) {
      pushOfflineRecord(currentMeas);
      sessionSavedOffline = true;
      DBG("Upload timeout -> saved offline, status=7");
    }
  }
}

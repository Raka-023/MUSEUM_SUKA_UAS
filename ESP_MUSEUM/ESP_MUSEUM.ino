#include <WiFi.h>
#include <PubSubClient.h>

// ===== KONFIGURASI WI-FI (WAJIB 2.4 GHz) =====
const char* WIFI_SSID = "";
const char* WIFI_PASS = "";

// ===== KONFIGURASI MQTT =====
const char* MQTT_HOST = "broker.emqx.io";
const uint16_t MQTT_PORT = 1883;
const char* TOPIC_PREFIX = "raka/museum/etalase1";

// ===== PIN UART KE ARDUINO UNO (9600 BAUD) =====
// RX2_PIN (GPIO16) <- Uno D1 (TX)
// TX2_PIN (GPIO17) -> Uno D0 (RX)
// Jika tidak ada label TX2/RX2 di papan ESP32, ganti ke RX2_PIN = 26, TX2_PIN = 27
const int RX2_PIN = 26;
const int TX2_PIN = 27;
const unsigned long UNO_BAUD = 9600;

const size_t MAX_LINE_LEN = 240;
const size_t MAX_CMD_LEN = 64;
const unsigned long WIFI_RETRY_MS = 10000;
const unsigned long MQTT_RETRY_MS = 4000;

WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

String clientId;
String topicTelemetry;
String topicEvent;
String topicStatus;
String topicReply;
String topicCmd;

String unoLine = "";
bool lineOverflow = false;
bool wifiStarted = false;
bool mqttAttempted = false;
unsigned long lastWifiAttempt = 0;
unsigned long lastMqttAttempt = 0;

String escapeJson(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '"') {
      out += "\\\"";
    } else if ((uint8_t)c >= 0x20) {
      out += c;
    }
  }
  return out;
}

bool isStringKey(const String& key) {
  return key == "state" || key == "env" || key == "type";
}

bool isNumericToken(const String& v) {
  size_t len = v.length();
  if (len == 0) return false;

  size_t start = 0;
  if (v[0] == '-') {
    if (len == 1) return false;
    start = 1;
  }

  if (start < len - 1 && v[start] == '0' && v[start + 1] != '.') {
    return false;
  }

  bool hasDigit = false;
  bool hasDot = false;
  for (size_t i = start; i < len; i++) {
    char c = v[i];
    if (c >= '0' && c <= '9') {
      hasDigit = true;
    } else if (c == '.') {
      if (hasDot || !hasDigit || i == len - 1) return false;
      hasDot = true;
    } else {
      return false;
    }
  }
  return hasDigit;
}

String kvToJson(const String& body) {
  String json = "{";
  int start = 0;
  int count = 0;
  int len = body.length();

  while (start <= len) {
    int comma = body.indexOf(',', start);
    if (comma == -1) comma = len;

    String pair = body.substring(start, comma);
    start = comma + 1;

    int eq = pair.indexOf('=');
    if (eq <= 0) continue;

    String key = pair.substring(0, eq);
    String val = pair.substring(eq + 1);
    key.trim();
    val.trim();
    if (key.length() == 0) continue;

    if (count > 0) json += ',';
    json += '"';
    json += escapeJson(key);
    json += "\":";

    if (val.equalsIgnoreCase("NA")) {
      json += "null";
    } else if (!isStringKey(key) && isNumericToken(val)) {
      json += val;
    } else {
      json += '"';
      json += escapeJson(val);
      json += '"';
    }
    count++;
  }

  json += '}';
  return count > 0 ? json : "";
}

void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  if (String(topic) != topicCmd) return;

  String cmd;
  size_t take = length < MAX_CMD_LEN ? length : MAX_CMD_LEN;
  cmd.reserve(take);
  for (size_t i = 0; i < take; i++) {
    char c = (char)payload[i];
    if (c == '\r' || c == '\n') continue;
    if ((uint8_t)c >= 0x20 && (uint8_t)c <= 0x7E) {
      cmd += c;
    }
  }
  cmd.trim();
  if (cmd.length() == 0) return;

  Serial2.println(cmd);
  Serial.print("[MQTT -> UNO] ");
  Serial.println(cmd);
}

void maintainWifi() {
  if (WiFi.status() == WL_CONNECTED) return;

  unsigned long now = millis();
  if (!wifiStarted || now - lastWifiAttempt >= WIFI_RETRY_MS) {
    wifiStarted = true;
    lastWifiAttempt = now;
    Serial.print("[WIFI] Menghubungkan ke ");
    Serial.println(WIFI_SSID);
    WiFi.disconnect(false);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

void maintainMqtt() {
  if (mqtt.connected()) return;

  unsigned long now = millis();
  if (!mqttAttempted || now - lastMqttAttempt >= MQTT_RETRY_MS) {
    mqttAttempted = true;
    lastMqttAttempt = now;
    Serial.print("[MQTT] Konek sebagai ");
    Serial.print(clientId);
    Serial.print(" ... ");

    if (mqtt.connect(clientId.c_str(), topicStatus.c_str(), 1, true, "offline")) {
      Serial.println("OK");
      mqtt.publish(topicStatus.c_str(), "online", true);
      mqtt.subscribe(topicCmd.c_str());
      Serial.print("[MQTT] Subscribe: ");
      Serial.println(topicCmd);
    } else {
      Serial.print("GAGAL, rc=");
      Serial.println(mqtt.state());
    }
  }
}

void handleUnoLine(String line) {
  line.trim();
  if (line.length() == 0) return;

  Serial.print("[UNO] ");
  Serial.println(line);

  if (!mqtt.connected()) return;

  if (line.startsWith("DATA,")) {
    String json = kvToJson(line.substring(5));
    if (json.length() > 0) {
      mqtt.publish(topicTelemetry.c_str(), json.c_str(), true);
    }
  } else if (line.startsWith("EVENT,")) {
    String json = kvToJson(line.substring(6));
    if (json.length() > 0) {
      mqtt.publish(topicEvent.c_str(), json.c_str(), false);
    }
  } else {
    mqtt.publish(topicReply.c_str(), line.c_str(), false);
  }
}

void readUnoSerial() {
  while (Serial2.available() > 0) {
    char c = (char)Serial2.read();
    if (c == '\r') continue;

    if (c == '\n') {
      if (!lineOverflow && unoLine.length() > 0) {
        handleUnoLine(unoLine);
      }
      unoLine = "";
      lineOverflow = false;
    } else if (unoLine.length() < MAX_LINE_LEN) {
      unoLine += c;
    } else {
      lineOverflow = true;
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(UNO_BAUD, SERIAL_8N1, RX2_PIN, TX2_PIN);

  String prefix = String(TOPIC_PREFIX);
  topicTelemetry = prefix + "/telemetry";
  topicEvent = prefix + "/event";
  topicStatus = prefix + "/status";
  topicReply = prefix + "/reply";
  topicCmd = prefix + "/cmd";

  clientId = "esp32-museum-" + String((uint32_t)ESP.getEfuseMac(), HEX);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
  mqtt.setBufferSize(512);
  mqtt.setKeepAlive(30);

  Serial.println("\n=== ESP32 Smart Museum MQTT Gateway ===");
  Serial.print("Prefix topik: ");
  Serial.println(TOPIC_PREFIX);
}

void loop() {
  maintainWifi();
  if (WiFi.status() == WL_CONNECTED) {
    maintainMqtt();
    mqtt.loop();
  }
  readUnoSerial();
}
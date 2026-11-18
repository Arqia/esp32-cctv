#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

// Pinout ESP32-D sesuai HANDOFF.md (bebas strapping & input-only)
static constexpr uint8_t PIN_UART_RX = 16;   // Terhubung ke ESP32-CAM TX (GPIO 14)
static constexpr uint8_t PIN_UART_TX = 17;   // Terhubung ke ESP32-CAM RX (GPIO 15)
static constexpr uint8_t PIN_SERVO_PAN = 18;
static constexpr uint8_t PIN_SERVO_TILT = 19;

// Batas mekanik aman & parameter proteksi osilasi
static constexpr int PAN_MIN = 20;
static constexpr int PAN_MAX = 160;
static constexpr int TILT_MIN = 35;
static constexpr int TILT_MAX = 135;
static constexpr int MOTION_DEADZONE_PCT = 15;
static constexpr unsigned long SETTLING_COOLDOWN_MS = 200;
static constexpr unsigned long MANUAL_TIMEOUT_MS = 30000;
static constexpr unsigned long STATUS_INTERVAL_MS = 2000;

static constexpr uint8_t CH_PAN = 0;
static constexpr uint8_t CH_TILT = 1;
static constexpr uint32_t SERVO_FREQ_HZ = 50;
static constexpr uint8_t SERVO_RES_BITS = 16;

WiFiMulti wifiMulti;
WiFiClientSecure tlsClient;
PubSubClient mqtt(tlsClient);

int panAngle = 90;
int tiltAngle = 90;
bool manualMode = false;
bool flashOn = false;
bool camOnline = false;

unsigned long lastServoMoveMs = 0;
unsigned long lastManualActionMs = 0;
unsigned long lastCamHeartbeatMs = 0;
unsigned long lastStatusPublishMs = 0;
unsigned long lastMqttAttemptMs = 0;
unsigned long lastWifiLogMs = 0;
bool wasWifiConnected = false;
String cachedTunnelUrl;

String topicCmd = String(SECRET_MQTT_PREFIX) + "/cmd";
String topicStatus = String(SECRET_MQTT_PREFIX) + "/status";
String topicTunnelUrl = String(SECRET_MQTT_PREFIX) + "/config/tunnel_url";

static void initServoChannel(uint8_t pin, uint8_t channel) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  ledcAttach(pin, SERVO_FREQ_HZ, SERVO_RES_BITS);
#else
  ledcSetup(channel, SERVO_FREQ_HZ, SERVO_RES_BITS);
  ledcAttachPin(pin, channel);
#endif
}

static int writeServoAngle(uint8_t pin, uint8_t channel, int angle, int minDeg, int maxDeg) {
  int clamped = constrain(angle, minDeg, maxDeg);
  uint32_t pulseUs = map(clamped, 0, 180, 500, 2500);
  uint32_t duty = (pulseUs * ((1UL << SERVO_RES_BITS) - 1)) / 20000UL;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  (void)channel;
  ledcWrite(pin, duty);
#else
  (void)pin;
  ledcWrite(channel, duty);
#endif
  return clamped;
}

static void setServos(int pan, int tilt) {
  int nextPan = constrain(pan, PAN_MIN, PAN_MAX);
  int nextTilt = constrain(tilt, TILT_MIN, TILT_MAX);
  bool moved = (nextPan != panAngle) || (nextTilt != tiltAngle);
  panAngle = writeServoAngle(PIN_SERVO_PAN, CH_PAN, nextPan, PAN_MIN, PAN_MAX);
  tiltAngle = writeServoAngle(PIN_SERVO_TILT, CH_TILT, nextTilt, TILT_MIN, TILT_MAX);
  if (moved) {
    lastServoMoveMs = millis();
  }
}

static void setFlash(bool on) {
  flashOn = on;
  Serial2.printf("FLASH:%d\n", on ? 1 : 0);
}

static void publishStatus(bool force = false) {
  if (!mqtt.connected()) return;
  unsigned long now = millis();
  if (!force && (now - lastStatusPublishMs < STATUS_INTERVAL_MS)) return;
  lastStatusPublishMs = now;

  camOnline = (now - lastCamHeartbeatMs) < 5000 && lastCamHeartbeatMs > 0;
  JsonDocument doc;
  doc["mode"] = manualMode ? "MANUAL" : "AUTO";
  doc["pan"] = panAngle;
  doc["tilt"] = tiltAngle;
  doc["flash"] = flashOn;
  doc["camOnline"] = camOnline;

  char buf[160];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  mqtt.publish(topicStatus.c_str(), reinterpret_cast<const uint8_t *>(buf), n, false);
}

static void onMqttMessage(char *topic, byte *payload, unsigned int length) {
  String msg;
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; ++i) {
    msg += static_cast<char>(payload[i]);
  }
  msg.trim();

  if (String(topic) == topicTunnelUrl) {
    if (!msg.isEmpty()) {
      cachedTunnelUrl = msg;
      Serial2.printf("URL:%s\n", cachedTunnelUrl.c_str());
      Serial.printf("[MQTT] Tunnel URL diteruskan ke CAM: %s\n", cachedTunnelUrl.c_str());
    }
    return;
  }

  if (String(topic) == topicCmd) {
    JsonDocument doc;
    if (deserializeJson(doc, msg) != DeserializationError::Ok) return;

    if (doc["mode"].is<const char *>()) {
      String m = doc["mode"].as<String>();
      manualMode = (m == "MANUAL");
      if (manualMode) lastManualActionMs = millis();
    }
    if (doc["pan"].is<int>() || doc["tilt"].is<int>()) {
      manualMode = true;
      lastManualActionMs = millis();
      int targetPan = doc["pan"].is<int>() ? doc["pan"].as<int>() : panAngle;
      int targetTilt = doc["tilt"].is<int>() ? doc["tilt"].as<int>() : tiltAngle;
      setServos(targetPan, targetTilt);
    }
    if (doc["flash"].is<bool>()) {
      setFlash(doc["flash"].as<bool>());
    }
    publishStatus(true);
  }
}

static void maintainMqtt() {
  if (strcmp(SECRET_MQTT_HOST, "xxx.emqxsl.com") == 0) return;
  if (mqtt.connected()) {
    mqtt.loop();
    return;
  }
  unsigned long now = millis();
  if (now - lastMqttAttemptMs < 4000) return;
  lastMqttAttemptMs = now;

  String clientId = "esp32d-" + String(static_cast<uint32_t>(ESP.getEfuseMac()), HEX);
  if (mqtt.connect(clientId.c_str(), SECRET_MQTT_USER, SECRET_MQTT_PASS)) {
    Serial.println("[MQTT] Terhubung ke broker TLS");
    mqtt.subscribe(topicTunnelUrl.c_str(), 1);
    mqtt.subscribe(topicCmd.c_str(), 1);
    publishStatus(true);
  } else {
    Serial.printf("[MQTT] Gagal konek rc=%d\n", mqtt.state());
  }
}

static void handleCameraLine(String line) {
  line.trim();
  if (line.isEmpty()) return;

  if (line.startsWith("CAM_OK:")) {
    bool wasOffline = (lastCamHeartbeatMs == 0) || (millis() - lastCamHeartbeatMs > 5000);
    lastCamHeartbeatMs = millis();
    if (wasOffline && !cachedTunnelUrl.isEmpty()) {
      Serial2.printf("URL:%s\n", cachedTunnelUrl.c_str());
    }
    return;
  }

  if (line.startsWith("MOTION:")) {
    if (manualMode) return;
    unsigned long now = millis();
    if (now - lastServoMoveMs < SETTLING_COOLDOWN_MS) return;

    int comma = line.indexOf(',', 7);
    if (comma < 0) return;
    int dx = line.substring(7, comma).toInt();
    int dy = line.substring(comma + 1).toInt();

    int stepPan = (abs(dx) > MOTION_DEADZONE_PCT) ? constrain(dx / 12, -8, 8) : 0;
    int stepTilt = (abs(dy) > MOTION_DEADZONE_PCT) ? constrain(dy / 14, -6, 6) : 0;
    if (stepPan != 0 || stepTilt != 0) {
      setServos(panAngle - stepPan, tiltAngle + stepTilt);
    }
    return;
  }

  Serial.printf("[UART2 RX <- CAM] %s\n", line.c_str());
}

static void sweepTest() {
  Serial.println("[TEST] Sweep aman dimulai...");
  for (int a = 90; a <= PAN_MAX; a += 5) { setServos(a, 90); delay(40); }
  for (int a = PAN_MAX; a >= PAN_MIN; a -= 5) { setServos(a, 90); delay(40); }
  for (int a = PAN_MIN; a <= 90; a += 5) { setServos(a, 90); delay(40); }
  for (int a = 90; a <= TILT_MAX; a += 5) { setServos(90, a); delay(40); }
  for (int a = TILT_MAX; a >= TILT_MIN; a -= 5) { setServos(90, a); delay(40); }
  for (int a = TILT_MIN; a <= 90; a += 5) { setServos(90, a); delay(40); }
  Serial.println("[TEST] Sweep selesai (90, 90).");
}

static void handleUsbCommand(String cmd) {
  cmd.trim();
  if (cmd.isEmpty()) return;

  if (cmd == "c") {
    manualMode = false;
    setServos(90, 90);
    Serial.printf("[SERVO] Center Pan=%d | Tilt=%d\n", panAngle, tiltAngle);
  } else if (cmd == "s") {
    sweepTest();
  } else if (cmd == "f1") {
    setFlash(true);
    Serial.println("[UART2 TX] FLASH:1");
  } else if (cmd == "f0") {
    setFlash(false);
    Serial.println("[UART2 TX] FLASH:0");
  } else if (cmd.startsWith("p")) {
    manualMode = true;
    lastManualActionMs = millis();
    setServos(cmd.substring(1).toInt(), tiltAngle);
    Serial.printf("[SERVO] Pan=%d | Tilt=%d\n", panAngle, tiltAngle);
  } else if (cmd.startsWith("t")) {
    manualMode = true;
    lastManualActionMs = millis();
    setServos(panAngle, cmd.substring(1).toInt());
    Serial.printf("[SERVO] Pan=%d | Tilt=%d\n", panAngle, tiltAngle);
  } else {
    Serial.println("Perintah: c | s | p<deg> | t<deg> | f1 | f0");
  }
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(115200, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);
  delay(250);

  initServoChannel(PIN_SERVO_PAN, CH_PAN);
  initServoChannel(PIN_SERVO_TILT, CH_TILT);
  setServos(90, 90);

  WiFi.mode(WIFI_STA);
  for (size_t i = 0; i < WIFI_COUNT; ++i) {
    if (strcmp(WIFI_LIST[i].ssid, "WIFI_KOS_ANDA") != 0 &&
        strcmp(WIFI_LIST[i].ssid, "HOTSPOT_HP_KAMPUS") != 0) {
      wifiMulti.addAP(WIFI_LIST[i].ssid, WIFI_LIST[i].pass);
    }
  }

  tlsClient.setInsecure();
  mqtt.setServer(SECRET_MQTT_HOST, SECRET_MQTT_PORT);
  mqtt.setBufferSize(512);
  mqtt.setCallback(onMqttMessage);

  Serial.println("\n=== ESP32-D Master IoT + Servo Ready ===");
  if (strcmp(SECRET_MQTT_HOST, "xxx.emqxsl.com") == 0) {
    Serial.println("[MQTT] Host masih placeholder (secrets.h belum diisi?)");
  }
}

void loop() {
  if (Serial.available()) {
    handleUsbCommand(Serial.readStringUntil('\n'));
  }
  if (Serial2.available()) {
    handleCameraLine(Serial2.readStringUntil('\n'));
  }

  if (manualMode && (millis() - lastManualActionMs >= MANUAL_TIMEOUT_MS)) {
    manualMode = false;
    Serial.println("[MODE] Manual timeout -> kembali ke AUTO");
    publishStatus(true);
  }

  if (wifiMulti.run() == WL_CONNECTED) {
    if (!wasWifiConnected) {
      wasWifiConnected = true;
      Serial.printf("[WIFI] Terhubung! IP=%s\n", WiFi.localIP().toString().c_str());
    }
    maintainMqtt();
    publishStatus(false);
  } else {
    wasWifiConnected = false;
    if (millis() - lastWifiLogMs >= 5000) {
      lastWifiLogMs = millis();
      Serial.printf("[WIFI] Menunggu koneksi Wi-Fi (status=%d)...\n", WiFi.status());
    }
  }
}

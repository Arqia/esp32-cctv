#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <cstdio>
#include <mbedtls/sha256.h>

#include "keypad4x4.h"
#include "oled_ui.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

#ifndef SECRET_DOOR_PIN
#define SECRET_DOOR_PIN "654321"
#endif

// Pinout ESP32-D Plan B (OLED I2C + Keypad 4x4 — aman dari pin strapping & SPI flash)
static constexpr uint8_t PIN_UART_RX = 16;    // Terhubung ke ESP32-CAM TX (GPIO 14)
static constexpr uint8_t PIN_UART_TX = 17;    // Terhubung ke ESP32-CAM RX (GPIO 15)
static constexpr uint8_t PIN_LED_RED = 26;    // Indikator TERKUNCI
static constexpr uint8_t PIN_LED_GREEN = 27;  // Indikator TERBUKA (simulasi solenoid)
static constexpr uint8_t PIN_BUZZER = 32;     // Buzzer Aktif (ON/OFF berpola)
static constexpr uint8_t PIN_OLED_SDA = 21;   // Pin SDA OLED (pin 4 di modul)
static constexpr uint8_t PIN_OLED_SCL = 22;   // Pin SCK/SCL OLED (pin 3 di modul)

// Urutan kabel ribbon Keypad Membrane 4x4 (sesuaikan di sini jika modul terbalik)
static constexpr uint8_t KEYPAD_ROW_PINS[4] = {13, 14, 25, 33};  // R1..R4
static constexpr uint8_t KEYPAD_COL_PINS[4] = {4, 18, 19, 23};   // C1..C4

static constexpr unsigned long DEFAULT_UNLOCK_MS = 5000;
static constexpr unsigned long LOCKOUT_DURATION_MS = 30000;
static constexpr unsigned long ALARM_MAX_DURATION_MS = 30000;
static constexpr unsigned long BELL_TIMEOUT_MS = 15000;
static constexpr unsigned long DENY_DISPLAY_MS = 5000;
static constexpr unsigned long INTRUDER_HOLD_MS = 3000;
static constexpr unsigned long STATUS_INTERVAL_MS = 2000;
static constexpr unsigned long PIN_IDLE_TIMEOUT_MS = 12000;
static constexpr unsigned long PIN_DIGIT_MASK_MS = 500;
static constexpr unsigned long PIN_FEEDBACK_MS = 1800;
static constexpr unsigned long INFO_SCREEN_MS = 5000;
static constexpr uint8_t MAX_PIN_FAILS = 3;

enum class DoorExpr {
  IDLE,
  VERIFYING,
  UNLOCKED,
  INTRUDER,
  BELL_RINGING,
  ACCESS_DENIED,
  LOCKOUT,
  OFFLINE,
};

struct BeepStep {
  uint16_t onMs;
  uint16_t offMs;
};

static constexpr BeepStep PATTERN_KEY[] = {{35, 0}};
static constexpr BeepStep PATTERN_BELL[] = {{120, 80}, {220, 0}};
static constexpr BeepStep PATTERN_UNLOCK[] = {{70, 60}, {70, 0}};
static constexpr BeepStep PATTERN_DENY[] = {{350, 0}};

WiFiClientSecure tlsClient;
PubSubClient mqtt(tlsClient);
Preferences prefs;
Keypad4x4 keypad(KEYPAD_ROW_PINS, KEYPAD_COL_PINS);
OledUi oledUi;

String topicDoorCmd = String(SECRET_MQTT_PREFIX) + "/door/cmd";
String topicDoorEvent = String(SECRET_MQTT_PREFIX) + "/door/event";
String topicStatus = String(SECRET_MQTT_PREFIX) + "/status";
String topicTunnelUrl = String(SECRET_MQTT_PREFIX) + "/config/tunnel_url";
String topicDoorPin = String(SECRET_MQTT_PREFIX) + "/config/door_pin";

String cachedTunnelUrl;
String pinSalt;
String pinHash;
bool offlinePinReady = false;

bool doorLocked = true;
bool flashOn = false;
bool alarmActive = false;
bool camOnline = false;
uint8_t pinFailCount = 0;

DoorExpr currentExpr = DoorExpr::IDLE;
String activeFaceLabel;
int activeFaceProgress = 0;

// State buffer keypad PIN & layar OLED sementara
String pinBuf;
bool pinModeActive = false;
unsigned long pinLastActivityMs = 0;
char pinLastDigitChar = '\0';
unsigned long pinMaskAtMs = 0;
String pinFeedbackMsg;
unsigned long pinFeedbackUntilMs = 0;
unsigned long infoScreenUntilMs = 0;

unsigned long unlockUntilMs = 0;
unsigned long lockoutUntilMs = 0;
unsigned long alarmUntilMs = 0;
unsigned long exprUntilMs = 0;
unsigned long lastCamHeartbeatMs = 0;
unsigned long lastStatusPublishMs = 0;
unsigned long lastMqttAttemptMs = 0;
unsigned long lastWifiLogMs = 0;
unsigned long lastWifiAttemptDoneMs = 0;
unsigned long wifiConnectDeadlineMs = 0;
bool wasWifiConnected = false;
bool wifiScanning = false;
bool wifiConnecting = false;

// State engine buzzer non-blocking
const BeepStep *beepSeq = nullptr;
size_t beepCount = 0;
size_t beepIdx = 0;
bool beepInOnPhase = false;
unsigned long beepNextMs = 0;
bool alarmPhaseOn = false;
unsigned long alarmNextToggleMs = 0;

static const char *exprToString(DoorExpr e) {
  switch (e) {
    case DoorExpr::VERIFYING: return "VERIFYING";
    case DoorExpr::UNLOCKED: return "UNLOCKED";
    case DoorExpr::INTRUDER: return "INTRUDER";
    case DoorExpr::BELL_RINGING: return "BELL_RINGING";
    case DoorExpr::ACCESS_DENIED: return "ACCESS_DENIED";
    case DoorExpr::LOCKOUT: return "LOCKOUT";
    case DoorExpr::OFFLINE: return "OFFLINE";
    default: return "IDLE";
  }
}

static OledExpr mapOledExpr(DoorExpr e) {
  switch (e) {
    case DoorExpr::VERIFYING: return OledExpr::VERIFYING;
    case DoorExpr::UNLOCKED: return OledExpr::UNLOCKED;
    case DoorExpr::INTRUDER: return OledExpr::INTRUDER;
    case DoorExpr::BELL_RINGING: return OledExpr::BELL_RINGING;
    case DoorExpr::ACCESS_DENIED: return OledExpr::ACCESS_DENIED;
    case DoorExpr::LOCKOUT: return OledExpr::LOCKOUT;
    case DoorExpr::OFFLINE: return OledExpr::OFFLINE;
    default: return OledExpr::IDLE;
  }
}

static OledUiState buildOledState(unsigned long now) {
  OledUiState st;
  st.nowMs = now;
  st.locked = doorLocked;
  st.alarm = alarmActive;
  st.wifiOk = wasWifiConnected;
  st.mqttOk = mqtt.connected();
  st.camOnline = (lastCamHeartbeatMs > 0) && ((now - lastCamHeartbeatMs) < 5000);
  st.offlinePinReady = offlinePinReady;
  st.unlockRemainingSec = (!doorLocked && static_cast<long>(unlockUntilMs - now) > 0)
                              ? static_cast<int>((unlockUntilMs - now + 999) / 1000)
                              : 0;
  st.lockoutSec = (static_cast<long>(lockoutUntilMs - now) > 0)
                      ? static_cast<int>((lockoutUntilMs - now + 999) / 1000)
                      : 0;
  st.faceProgressPct = activeFaceProgress;
  snprintf(st.faceLabel, sizeof(st.faceLabel), "%s", activeFaceLabel.c_str());

  if (wasWifiConnected) {
    snprintf(st.ipStr, sizeof(st.ipStr), "%s", WiFi.localIP().toString().c_str());
  } else {
    snprintf(st.ipStr, sizeof(st.ipStr), "Offline");
  }

  if (infoScreenUntilMs > 0 && static_cast<long>(infoScreenUntilMs - now) > 0) {
    st.screen = OledScreen::SYSTEM_INFO;
  } else if (pinModeActive) {
    st.screen = OledScreen::PIN_ENTRY;
  } else {
    st.screen = OledScreen::FACE;
  }

  st.expr = mapOledExpr(currentExpr);
  st.pinLen = static_cast<uint8_t>(min<size_t>(pinBuf.length(), 6));
  st.pinLastChar =
      (pinLastDigitChar != '\0' && static_cast<long>(pinMaskAtMs - now) > 0) ? pinLastDigitChar : '\0';
  st.pinAttemptsLeft = (pinFailCount < MAX_PIN_FAILS) ? (MAX_PIN_FAILS - pinFailCount) : 0;
  if (pinFeedbackUntilMs > 0 && static_cast<long>(pinFeedbackUntilMs - now) > 0) {
    snprintf(st.pinFeedback, sizeof(st.pinFeedback), "%s", pinFeedbackMsg.c_str());
  }
  return st;
}

static String sha256Hex(const String &input) {
  uint8_t digest[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, reinterpret_cast<const unsigned char *>(input.c_str()), input.length());
  mbedtls_sha256_finish(&ctx, digest);
  mbedtls_sha256_free(&ctx);

  static const char hex[] = "0123456789abcdef";
  char out[65];
  for (int i = 0; i < 32; ++i) {
    out[i * 2] = hex[(digest[i] >> 4) & 0x0F];
    out[i * 2 + 1] = hex[digest[i] & 0x0F];
  }
  out[64] = '\0';
  return String(out);
}

static bool constantTimeEquals(const String &a, const String &b) {
  if (a.length() != b.length()) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < a.length(); ++i) {
    diff |= static_cast<uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

static void savePinHash(const String &salt, const String &hash) {
  if (salt.isEmpty() || hash.length() != 64) return;
  pinSalt = salt;
  pinHash = hash;
  offlinePinReady = true;
  prefs.putString("salt", pinSalt);
  prefs.putString("hash", pinHash);
}

static void loadPinFromNvs() {
  prefs.begin("smartdoor", false);
  pinSalt = prefs.getString("salt", "");
  pinHash = prefs.getString("hash", "");
  if (pinSalt.isEmpty() || pinHash.length() != 64) {
    pinSalt = "default";
    pinHash = sha256Hex(pinSalt + ":" + String(SECRET_DOOR_PIN));
    prefs.putString("salt", pinSalt);
    prefs.putString("hash", pinHash);
  }
  offlinePinReady = true;
}

static void clearPinInputState() {
  pinBuf = "";
  pinModeActive = false;
  pinLastDigitChar = '\0';
  pinFeedbackUntilMs = 0;
  pinFeedbackMsg = "";
}

static void applyLockLeds() {
  digitalWrite(PIN_LED_RED, doorLocked ? HIGH : LOW);
  digitalWrite(PIN_LED_GREEN, doorLocked ? LOW : HIGH);
}

static void playPattern(const BeepStep *seq, size_t count) {
  if (alarmActive || !seq || count == 0) return;
  beepSeq = seq;
  beepCount = count;
  beepIdx = 0;
  beepInOnPhase = true;
  digitalWrite(PIN_BUZZER, HIGH);
  beepNextMs = millis() + seq[0].onMs;
}

static void setAlarm(bool on, unsigned long durationMs = ALARM_MAX_DURATION_MS) {
  alarmActive = on;
  if (on) {
    beepSeq = nullptr;
    alarmUntilMs = millis() + durationMs;
    alarmPhaseOn = true;
    alarmNextToggleMs = millis() + 200;
    digitalWrite(PIN_BUZZER, HIGH);
  } else {
    alarmPhaseOn = false;
    digitalWrite(PIN_BUZZER, LOW);
  }
}

static void updateBuzzer(unsigned long now) {
  if (alarmActive) {
    if (static_cast<long>(now - alarmUntilMs) >= 0) {
      setAlarm(false);
      return;
    }
    if (static_cast<long>(now - alarmNextToggleMs) >= 0) {
      alarmPhaseOn = !alarmPhaseOn;
      digitalWrite(PIN_BUZZER, alarmPhaseOn ? HIGH : LOW);
      alarmNextToggleMs = now + (alarmPhaseOn ? 200UL : 150UL);
    }
    return;
  }

  if (!beepSeq) return;
  if (static_cast<long>(now - beepNextMs) < 0) return;

  if (beepInOnPhase) {
    digitalWrite(PIN_BUZZER, LOW);
    if (beepSeq[beepIdx].offMs > 0) {
      beepInOnPhase = false;
      beepNextMs = now + beepSeq[beepIdx].offMs;
      return;
    }
  }

  ++beepIdx;
  if (beepIdx >= beepCount) {
    beepSeq = nullptr;
    digitalWrite(PIN_BUZZER, LOW);
    return;
  }
  beepInOnPhase = true;
  digitalWrite(PIN_BUZZER, HIGH);
  beepNextMs = now + beepSeq[beepIdx].onMs;
}

static void setFlash(bool on) {
  flashOn = on;
  Serial2.printf("FLASH:%d\n", on ? 1 : 0);
}

static void publishDoorEvent(const char *evName, const char *source = "", int attemptsLeft = -1) {
  if (!mqtt.connected()) return;
  JsonDocument doc;
  doc["event"] = evName;
  if (source && source[0] != '\0') doc["source"] = source;
  if (attemptsLeft >= 0) doc["attemptsLeft"] = attemptsLeft;
  char buf[160];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  mqtt.publish(topicDoorEvent.c_str(), reinterpret_cast<const uint8_t *>(buf), n, false);
}

static void publishStatus(bool force = false) {
  if (!mqtt.connected()) return;
  unsigned long now = millis();
  if (!force && (now - lastStatusPublishMs < STATUS_INTERVAL_MS)) return;
  lastStatusPublishMs = now;

  camOnline = (now - lastCamHeartbeatMs) < 5000 && lastCamHeartbeatMs > 0;
  int unlockRem = (!doorLocked && static_cast<long>(unlockUntilMs - now) > 0)
                      ? static_cast<int>((unlockUntilMs - now + 999) / 1000)
                      : 0;
  int lockoutRem = (static_cast<long>(lockoutUntilMs - now) > 0)
                       ? static_cast<int>((lockoutUntilMs - now + 999) / 1000)
                       : 0;

  JsonDocument doc;
  doc["locked"] = doorLocked;
  doc["unlockRemainingSec"] = unlockRem;
  doc["alarm"] = alarmActive;
  doc["lockoutSec"] = lockoutRem;
  doc["expression"] = exprToString(currentExpr);
  doc["flash"] = flashOn;
  doc["offlinePinReady"] = offlinePinReady;
  doc["camOnline"] = camOnline;

  char buf[224];
  size_t n = serializeJson(doc, buf, sizeof(buf));
  mqtt.publish(topicStatus.c_str(), reinterpret_cast<const uint8_t *>(buf), n, false);
}

static void unlockDoor(const char *source, unsigned long durationMs = DEFAULT_UNLOCK_MS) {
  doorLocked = false;
  pinFailCount = 0;
  lockoutUntilMs = 0;
  clearPinInputState();
  infoScreenUntilMs = 0;
  if (alarmActive) setAlarm(false);
  unlockUntilMs = millis() + durationMs;
  currentExpr = DoorExpr::UNLOCKED;
  exprUntilMs = unlockUntilMs;
  applyLockLeds();
  playPattern(PATTERN_UNLOCK, sizeof(PATTERN_UNLOCK) / sizeof(PATTERN_UNLOCK[0]));
  Serial.printf("[DOOR] TERBUKA (%lus) | sumber=%s\n", durationMs / 1000UL, source);
  publishDoorEvent("unlocked", source);
  publishStatus(true);
  oledUi.render(buildOledState(millis()), true);
}

static void lockDoor(bool silent = false) {
  bool wasOpen = !doorLocked;
  doorLocked = true;
  unlockUntilMs = 0;
  if (currentExpr == DoorExpr::UNLOCKED) {
    currentExpr = wasWifiConnected ? DoorExpr::IDLE : DoorExpr::OFFLINE;
  }
  applyLockLeds();
  if (wasOpen && !silent) {
    Serial.println("[DOOR] TERKUNCI (auto-relock / manual)");
    publishDoorEvent("locked");
  }
  publishStatus(true);
  oledUi.render(buildOledState(millis()), true);
}

static void triggerBell() {
  unsigned long now = millis();
  clearPinInputState();
  infoScreenUntilMs = 0;

  if (static_cast<long>(lockoutUntilMs - now) > 0) {
    // Saat LOCKOUT tombol A (BEL) tetap mengirim notifikasi agar tamu bisa memanggil pemilik
    Serial.println("[DOOR] BEL DITEKAN (saat lockout)");
    publishDoorEvent("bell");
    publishStatus(true);
    oledUi.render(buildOledState(now), true);
    return;
  }

  currentExpr = DoorExpr::BELL_RINGING;
  exprUntilMs = now + BELL_TIMEOUT_MS;
  playPattern(PATTERN_BELL, sizeof(PATTERN_BELL) / sizeof(PATTERN_BELL[0]));
  Serial.println("[DOOR] BEL DITEKAN");
  publishDoorEvent("bell");
  publishStatus(true);
  oledUi.render(buildOledState(now), true);
}

static bool submitPin(const String &candidate) {
  unsigned long now = millis();
  if (static_cast<long>(lockoutUntilMs - now) > 0) {
    playPattern(PATTERN_DENY, 1);
    Serial.println("[PIN] Sedang lockout 30 detik!");
    return false;
  }
  if (!offlinePinReady || candidate.length() != 6) {
    playPattern(PATTERN_DENY, 1);
    Serial.println("[PIN] Format PIN harus 6 digit");
    return false;
  }

  String computed = sha256Hex(pinSalt + ":" + candidate);
  if (constantTimeEquals(computed, pinHash)) {
    publishDoorEvent("pin_ok", "pin");
    unlockDoor("pin", DEFAULT_UNLOCK_MS);
    return true;
  }

  ++pinFailCount;
  int left = max(0, static_cast<int>(MAX_PIN_FAILS) - static_cast<int>(pinFailCount));
  Serial.printf("[PIN] SALAH (%u/%u)\n", pinFailCount, MAX_PIN_FAILS);
  if (pinFailCount >= MAX_PIN_FAILS) {
    pinFailCount = 0;
    lockoutUntilMs = now + LOCKOUT_DURATION_MS;
    currentExpr = DoorExpr::LOCKOUT;
    exprUntilMs = lockoutUntilMs;
    clearPinInputState();
    setAlarm(true, LOCKOUT_DURATION_MS);
    publishDoorEvent("pin_lockout", "pin", 0);
    publishStatus(true);
    oledUi.render(buildOledState(now), true);
  } else {
    playPattern(PATTERN_DENY, 1);
    publishDoorEvent("pin_fail", "pin", left);
  }
  return false;
}

static void handleKeyPress(char key, unsigned long now) {
  if (key < '0' || key > '9') {
    Serial.printf("[KEY] Tombol '%c'\n", key);
  }

  if (key == 'A') {
    triggerBell();
    return;
  }

  if (key == 'B') {
    playPattern(PATTERN_KEY, 1);
    if (infoScreenUntilMs > 0 && static_cast<long>(infoScreenUntilMs - now) > 0) {
      infoScreenUntilMs = 0;
    } else {
      infoScreenUntilMs = now + INFO_SCREEN_MS;
    }
    oledUi.render(buildOledState(now), true);
    return;
  }

  if (key == 'D') {
    infoScreenUntilMs = 0;
    if (pinModeActive) {
      clearPinInputState();
      playPattern(PATTERN_KEY, 1);
      oledUi.render(buildOledState(now), true);
    } else if (!doorLocked) {
      playPattern(PATTERN_KEY, 1);
      lockDoor();
    }
    return;
  }

  // Selama LOCKOUT 30 detik, seluruh tombol PIN diblokir kecuali BEL ('A') dan INFO ('B')
  if (static_cast<long>(lockoutUntilMs - now) > 0) {
    clearPinInputState();
    playPattern(PATTERN_DENY, 1);
    Serial.println("[PIN] Terkunci lockout (tunggu countdown selesai)");
    oledUi.render(buildOledState(now), true);
    return;
  }

  if (key >= '0' && key <= '9') {
    infoScreenUntilMs = 0;
    pinModeActive = true;
    pinLastActivityMs = now;
    pinFeedbackUntilMs = 0;
    pinFeedbackMsg = "";

    if (pinBuf.length() < 6) {
      pinBuf += key;
      pinLastDigitChar = key;
      pinMaskAtMs = now + PIN_DIGIT_MASK_MS;
      playPattern(PATTERN_KEY, 1);
      Serial.printf("[KEY] digit masuk (len=%u/6)\n", static_cast<unsigned>(pinBuf.length()));
    }

    if (pinBuf.length() >= 6) {
      String candidate = pinBuf;
      pinBuf = "";
      pinLastDigitChar = '\0';
      if (!submitPin(candidate) && static_cast<long>(lockoutUntilMs - now) <= 0) {
        pinModeActive = true;
        pinFeedbackMsg = "PIN SALAH!";
        pinFeedbackUntilMs = now + PIN_FEEDBACK_MS;
        pinLastActivityMs = now;
      }
    }
    oledUi.render(buildOledState(now), true);
    return;
  }

  if (key == '#') {
    infoScreenUntilMs = 0;
    if (!pinModeActive) {
      pinModeActive = true;
      pinBuf = "";
      pinLastDigitChar = '\0';
      pinFeedbackMsg = "";
      pinFeedbackUntilMs = 0;
      pinLastActivityMs = now;
      playPattern(PATTERN_KEY, 1);
      oledUi.render(buildOledState(now), true);
      return;
    }

    if (pinBuf.length() < 6) {
      playPattern(PATTERN_DENY, 1);
      pinFeedbackMsg = "Butuh 6 digit!";
      pinFeedbackUntilMs = now + PIN_FEEDBACK_MS;
      pinLastActivityMs = now;
      oledUi.render(buildOledState(now), true);
      return;
    }

    String candidate = pinBuf;
    pinBuf = "";
    pinLastDigitChar = '\0';
    if (!submitPin(candidate) && static_cast<long>(lockoutUntilMs - now) <= 0) {
      pinModeActive = true;
      pinFeedbackMsg = "PIN SALAH!";
      pinFeedbackUntilMs = now + PIN_FEEDBACK_MS;
      pinLastActivityMs = now;
    }
    oledUi.render(buildOledState(now), true);
    return;
  }

  if (key == '*' && pinModeActive) {
    infoScreenUntilMs = 0;
    if (!pinBuf.isEmpty()) {
      pinBuf.remove(pinBuf.length() - 1);
    }
    pinLastDigitChar = '\0';
    pinLastActivityMs = now;
    playPattern(PATTERN_KEY, 1);
    oledUi.render(buildOledState(now), true);
    return;
  }

  if (key == 'C' && pinModeActive) {
    infoScreenUntilMs = 0;
    pinBuf = "";
    pinLastDigitChar = '\0';
    pinFeedbackUntilMs = 0;
    pinLastActivityMs = now;
    playPattern(PATTERN_KEY, 1);
    oledUi.render(buildOledState(now), true);
  }
}

static void onMqttMessage(char *topic, byte *payload, unsigned int length) {
  String msg;
  msg.reserve(length + 1);
  for (unsigned int i = 0; i < length; ++i) {
    msg += static_cast<char>(payload[i]);
  }
  msg.trim();

  String t(topic);
  if (t == topicTunnelUrl) {
    if (!msg.isEmpty()) {
      cachedTunnelUrl = msg;
      Serial2.printf("URL:%s\n", cachedTunnelUrl.c_str());
      Serial.printf("[MQTT] Endpoint diteruskan ke CAM: %s\n", cachedTunnelUrl.c_str());
    }
    return;
  }

  if (t == topicDoorPin) {
    JsonDocument doc;
    if (deserializeJson(doc, msg) == DeserializationError::Ok) {
      const char *s = doc["salt"] | "";
      const char *h = doc["hash"] | "";
      if (strlen(s) > 0 && strlen(h) == 64) {
        savePinHash(String(s), String(h));
        Serial.println("[NVS] Hash PIN pintu diperbarui dari fvault");
        publishStatus(true);
      }
    }
    return;
  }

  if (t == topicDoorCmd) {
    JsonDocument doc;
    if (deserializeJson(doc, msg) != DeserializationError::Ok) return;
    String action = doc["action"] | "";

    if (action == "unlock") {
      const char *src = doc["source"] | "remote";
      unsigned long durSec = doc["durationSec"] | 5;
      durSec = constrain(durSec, 2UL, 30UL);
      unlockDoor(src, durSec * 1000UL);
    } else if (action == "lock") {
      lockDoor();
    } else if (action == "deny") {
      currentExpr = DoorExpr::ACCESS_DENIED;
      exprUntilMs = millis() + DENY_DISPLAY_MS;
      playPattern(PATTERN_DENY, 1);
      Serial.println("[DOOR] Akses ditolak pemilik");
      publishStatus(true);
      oledUi.render(buildOledState(millis()), true);
    } else if (action == "alarm") {
      bool on = doc["enabled"] | false;
      setAlarm(on, ALARM_MAX_DURATION_MS);
      Serial.printf("[ALARM] %s\n", on ? "NYALA" : "MATI");
      publishStatus(true);
      oledUi.render(buildOledState(millis()), true);
    } else if (action == "flash") {
      setFlash(doc["enabled"] | false);
      publishStatus(true);
    } else if (action == "face_state") {
      if (!doorLocked || currentExpr == DoorExpr::LOCKOUT || currentExpr == DoorExpr::BELL_RINGING) {
        return;
      }
      String fs = doc["state"] | "idle";
      activeFaceLabel = doc["label"] | "";
      activeFaceProgress = doc["progressPct"] | 0;
      if (fs == "verifying") {
        currentExpr = DoorExpr::VERIFYING;
        exprUntilMs = millis() + 2000;
      } else if (fs == "intruder") {
        currentExpr = DoorExpr::INTRUDER;
        exprUntilMs = millis() + INTRUDER_HOLD_MS;
      } else if (fs == "idle") {
        currentExpr = DoorExpr::IDLE;
        exprUntilMs = 0;
      }
    }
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
    mqtt.subscribe(topicDoorPin.c_str(), 1);
    mqtt.subscribe(topicDoorCmd.c_str(), 1);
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
  Serial.printf("[UART2 RX <- CAM] %s\n", line.c_str());
}

static void handleUsbCommand(String cmd) {
  cmd.trim();
  if (cmd.isEmpty()) return;
  if (cmd == "u") {
    unlockDoor("serial", DEFAULT_UNLOCK_MS);
  } else if (cmd == "l") {
    lockDoor();
  } else if (cmd == "b") {
    triggerBell();
  } else if (cmd.startsWith("p")) {
    playPattern(PATTERN_KEY, 1);
    submitPin(cmd.substring(1));
  } else if (cmd.startsWith("k") && cmd.length() >= 2) {
    handleKeyPress(cmd[1], millis());
  } else if (cmd == "a1") {
    setAlarm(true, ALARM_MAX_DURATION_MS);
    publishStatus(true);
  } else if (cmd == "a0") {
    setAlarm(false);
    publishStatus(true);
  } else if (cmd == "f1") {
    setFlash(true);
    publishStatus(true);
  } else if (cmd == "f0") {
    setFlash(false);
    publishStatus(true);
  } else if (cmd == "s") {
    Serial.printf("[STATE] locked=%d expr=%s alarm=%d wifi=%d mqtt=%d nvsPin=%d oled=%s(0x%02X)\n",
                  doorLocked ? 1 : 0, exprToString(currentExpr), alarmActive ? 1 : 0,
                  wasWifiConnected ? 1 : 0, mqtt.connected() ? 1 : 0, offlinePinReady ? 1 : 0,
                  oledUi.isReady() ? oledUi.driverName() : "OFF", oledUi.detectedAddress());
  } else {
    Serial.println("Perintah uji: u | l | b | p<6digit> | k<tombol> | a1/a0 | f1/f0 | s");
  }
}

static bool isValidWifiCred(size_t i) {
  if (i >= WIFI_COUNT) return false;
  const char *s = WIFI_LIST[i].ssid;
  if (!s || s[0] == '\0') return false;
  return strcmp(s, "WIFI_KOS_ANDA") != 0 && strcmp(s, "HOTSPOT_HP_KAMPUS") != 0;
}

static void maintainWifiNonBlocking(unsigned long now) {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wasWifiConnected) {
      wasWifiConnected = true;
      wifiScanning = false;
      wifiConnecting = false;
      if (currentExpr == DoorExpr::OFFLINE) currentExpr = DoorExpr::IDLE;
      Serial.printf("[WIFI] Terhubung! IP=%s\n", WiFi.localIP().toString().c_str());
    }
    maintainMqtt();
    publishStatus(false);
    return;
  }

  if (wasWifiConnected) {
    wasWifiConnected = false;
    wifiConnecting = false;
    lastWifiAttemptDoneMs = 0;
    if (doorLocked && currentExpr == DoorExpr::IDLE) currentExpr = DoorExpr::OFFLINE;
  }

  if (doorLocked && currentExpr == DoorExpr::IDLE && exprUntilMs == 0 && now >= 12000UL) {
    currentExpr = DoorExpr::OFFLINE;
  }

  if (now - lastWifiLogMs >= 10000UL) {
    lastWifiLogMs = now;
    Serial.printf("[WIFI] Mode offline — cek Wi-Fi di background (status=%d)\n", WiFi.status());
  }

  if (wifiConnecting) {
    if (static_cast<long>(now - wifiConnectDeadlineMs) < 0L) return;
    wifiConnecting = false;
    lastWifiAttemptDoneMs = now;
    WiFi.disconnect(false);
    return;
  }

  if (wifiScanning) {
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    wifiScanning = false;
    int bestCred = -1;
    int32_t bestRssi = -999;
    if (n > 0) {
      for (int i = 0; i < n; ++i) {
        String ssid = WiFi.SSID(i);
        int32_t rssi = WiFi.RSSI(i);
        for (size_t j = 0; j < WIFI_COUNT; ++j) {
          if (isValidWifiCred(j) && ssid == WIFI_LIST[j].ssid && rssi > bestRssi) {
            bestRssi = rssi;
            bestCred = static_cast<int>(j);
          }
        }
      }
    }
    WiFi.scanDelete();

    if (bestCred >= 0) {
      WiFi.begin(WIFI_LIST[bestCred].ssid, WIFI_LIST[bestCred].pass);
      wifiConnecting = true;
      wifiConnectDeadlineMs = now + 8000UL;
      Serial.printf("[WIFI] Menyambung ke %s (%ld dBm)...\n", WIFI_LIST[bestCred].ssid,
                    static_cast<long>(bestRssi));
    } else {
      lastWifiAttemptDoneMs = now;
    }
    return;
  }

  if (lastWifiAttemptDoneMs == 0 || static_cast<long>(now - lastWifiAttemptDoneMs) >= 12000L) {
    bool hasValid = false;
    for (size_t i = 0; i < WIFI_COUNT; ++i) {
      if (isValidWifiCred(i)) { hasValid = true; break; }
    }
    if (hasValid) {
      WiFi.scanNetworks(true /* async */);
      wifiScanning = true;
    } else {
      lastWifiAttemptDoneMs = now;
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial2.begin(115200, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);

  pinMode(PIN_LED_RED, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
  applyLockLeds();
  loadPinFromNvs();

  keypad.begin();
  oledUi.begin(PIN_OLED_SDA, PIN_OLED_SCL);

  delay(250);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);

  tlsClient.setInsecure();
  mqtt.setServer(SECRET_MQTT_HOST, SECRET_MQTT_PORT);
  mqtt.setBufferSize(512);
  mqtt.setCallback(onMqttMessage);

  Serial.println("\n=== ESP32-D Smart Door Controller (Plan B: OLED I2C + Keypad 4x4) ===");
  Serial.println("Perintah uji serial: u | l | b | p<6digit> | k<tombol> | a1/a0 | f1/f0 | s");
  oledUi.render(buildOledState(millis()), true);
}

void loop() {
  unsigned long now = millis();
  updateBuzzer(now);

  if (char key = keypad.poll(now)) {
    handleKeyPress(key, now);
  }

  if (Serial.available()) {
    handleUsbCommand(Serial.readStringUntil('\n'));
  }
  if (Serial2.available()) {
    handleCameraLine(Serial2.readStringUntil('\n'));
  }

  // Masking digit terakhir PIN setelah 0,5 detik & timeout input PIN 12 detik
  if (pinLastDigitChar != '\0' && static_cast<long>(now - pinMaskAtMs) >= 0) {
    pinLastDigitChar = '\0';
  }
  if (pinModeActive && static_cast<long>(now - pinLastActivityMs) >= static_cast<long>(PIN_IDLE_TIMEOUT_MS)) {
    clearPinInputState();
  }
  if (pinFeedbackUntilMs > 0 && static_cast<long>(now - pinFeedbackUntilMs) >= 0) {
    pinFeedbackUntilMs = 0;
    pinFeedbackMsg = "";
  }
  if (infoScreenUntilMs > 0 && static_cast<long>(now - infoScreenUntilMs) >= 0) {
    infoScreenUntilMs = 0;
  }

  // Auto-relock setelah 5 detik terbuka
  if (!doorLocked && static_cast<long>(now - unlockUntilMs) >= 0) {
    lockDoor();
  }

  // Reset lockout 30 detik & matikan alarm lockout
  if (currentExpr == DoorExpr::LOCKOUT && static_cast<long>(now - lockoutUntilMs) >= 0) {
    lockoutUntilMs = 0;
    setAlarm(false);
    currentExpr = wasWifiConnected ? DoorExpr::IDLE : DoorExpr::OFFLINE;
    publishStatus(true);
  }

  // Kembali ke IDLE saat ekspresi sementara (BEL / DENIED / INTRUDER / VERIFYING) berakhir
  if (exprUntilMs > 0 && currentExpr != DoorExpr::UNLOCKED && currentExpr != DoorExpr::LOCKOUT &&
      static_cast<long>(now - exprUntilMs) >= 0) {
    exprUntilMs = 0;
    currentExpr = wasWifiConnected ? DoorExpr::IDLE : DoorExpr::OFFLINE;
    publishStatus(true);
  }

  maintainWifiNonBlocking(now);

  oledUi.render(buildOledState(now));
}

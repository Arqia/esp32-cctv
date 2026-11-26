#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <cstdio>
#include <mbedtls/sha256.h>

#include "tft_ui.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

#ifndef SECRET_DOOR_PIN
#define SECRET_DOOR_PIN "654321"
#endif

// Pinout ESP32-D Smart Door (sesuai PLAN.md — bebas strapping & input-only; pin TFT/Touch via build_flags)
static constexpr uint8_t PIN_UART_RX = 16;    // Terhubung ke ESP32-CAM TX (GPIO 14)
static constexpr uint8_t PIN_UART_TX = 17;    // Terhubung ke ESP32-CAM RX (GPIO 15)
static constexpr uint8_t PIN_LED_RED = 26;    // Indikator TERKUNCI
static constexpr uint8_t PIN_LED_GREEN = 27;  // Indikator TERBUKA (simulasi solenoid)
static constexpr uint8_t PIN_BUZZER = 32;     // Buzzer Aktif (ON/OFF berpola)

static constexpr unsigned long DEFAULT_UNLOCK_MS = 5000;
static constexpr unsigned long LOCKOUT_DURATION_MS = 30000;
static constexpr unsigned long ALARM_MAX_DURATION_MS = 30000;
static constexpr unsigned long BELL_TIMEOUT_MS = 15000;
static constexpr unsigned long DENY_DISPLAY_MS = 5000;
static constexpr unsigned long INTRUDER_HOLD_MS = 3000;
static constexpr unsigned long STATUS_INTERVAL_MS = 2000;
static constexpr unsigned long CAM_ONLINE_TIMEOUT_MS = 8000;
static constexpr unsigned long PIN_IDLE_TIMEOUT_MS = 15000;
static constexpr unsigned long PIN_DIGIT_MASK_MS = 500;
static constexpr unsigned long PIN_FEEDBACK_MS = 1800;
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

Preferences prefs;
TftUi tftUi;

String lastCamDiag = "-";
String usbCmdBuf;
String camLineBuf;
String pinSalt;
String pinHash;
bool offlinePinReady = false;

bool doorLocked = true;
bool flashOn = false;
bool alarmActive = false;
bool camOnline = false;
bool camWifiOk = false;
bool camLinkUp = false;
String camIpStr = "-";
uint8_t pinFailCount = 0;

DoorExpr currentExpr = DoorExpr::IDLE;
String activeFaceLabel;
int activeFaceProgress = 0;

// State buffer PIN sentuh & layar info
String pinBuf;
bool pinModeActive = false;
bool infoScreenOpen = false;
unsigned long pinLastActivityMs = 0;
char pinLastDigitChar = '\0';
unsigned long pinMaskAtMs = 0;
String pinFeedbackMsg;
unsigned long pinFeedbackUntilMs = 0;

unsigned long unlockUntilMs = 0;
unsigned long lockoutUntilMs = 0;
unsigned long alarmUntilMs = 0;
unsigned long exprUntilMs = 0;
unsigned long lastCamHeartbeatMs = 0;
unsigned long lastStatusPublishMs = 0;

static bool isServerLinkUp(unsigned long now) {
  return (lastCamHeartbeatMs > 0) &&
         (static_cast<long>(now - lastCamHeartbeatMs) < static_cast<long>(CAM_ONLINE_TIMEOUT_MS)) &&
         camLinkUp;
}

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

static TftExpr mapTftExpr(DoorExpr e) {
  switch (e) {
    case DoorExpr::VERIFYING: return TftExpr::VERIFYING;
    case DoorExpr::UNLOCKED: return TftExpr::UNLOCKED;
    case DoorExpr::INTRUDER: return TftExpr::INTRUDER;
    case DoorExpr::BELL_RINGING: return TftExpr::BELL_RINGING;
    case DoorExpr::ACCESS_DENIED: return TftExpr::ACCESS_DENIED;
    case DoorExpr::LOCKOUT: return TftExpr::LOCKOUT;
    case DoorExpr::OFFLINE: return TftExpr::OFFLINE;
    default: return TftExpr::IDLE;
  }
}

static TftUiState buildTftState(unsigned long now) {
  TftUiState st;
  st.nowMs = now;
  bool camAlive = (lastCamHeartbeatMs > 0) &&
                  (static_cast<long>(now - lastCamHeartbeatMs) < static_cast<long>(CAM_ONLINE_TIMEOUT_MS));
  st.locked = doorLocked;
  st.alarm = alarmActive;
  st.wifiOk = camAlive && camWifiOk;
  st.mqttOk = camAlive && camLinkUp;
  st.camOnline = camAlive;
  st.offlinePinReady = offlinePinReady;
  st.unlockRemainingSec = (!doorLocked && static_cast<long>(unlockUntilMs - now) > 0)
                              ? static_cast<int>((unlockUntilMs - now + 999) / 1000)
                              : 0;
  st.lockoutSec = (static_cast<long>(lockoutUntilMs - now) > 0)
                      ? static_cast<int>((lockoutUntilMs - now + 999) / 1000)
                      : 0;
  st.faceProgressPct = activeFaceProgress;
  snprintf(st.faceLabel, sizeof(st.faceLabel), "%s", activeFaceLabel.c_str());

  if (camAlive && !camIpStr.isEmpty() && camIpStr != "-") {
    snprintf(st.ipStr, sizeof(st.ipStr), "%s", camIpStr.c_str());
  } else {
    snprintf(st.ipStr, sizeof(st.ipStr), "Offline");
  }

  if (infoScreenOpen) {
    st.screen = TftScreen::SYSTEM_INFO;
  } else if (pinModeActive) {
    st.screen = TftScreen::PIN_ENTRY;
  } else {
    st.screen = TftScreen::FACE;
  }

  st.expr = mapTftExpr(currentExpr);
  st.pinLen = static_cast<uint8_t>(min<size_t>(pinBuf.length(), 6));
  st.pinLastChar =
      (pinLastDigitChar != '\0' && static_cast<long>(pinMaskAtMs - now) > 0) ? pinLastDigitChar : '\0';
  st.pinAttemptsLeft = (pinFailCount < MAX_PIN_FAILS) ? (MAX_PIN_FAILS - pinFailCount) : 0;
  if (pinModeActive) {
    long remPinMs = static_cast<long>(PIN_IDLE_TIMEOUT_MS) - static_cast<long>(now - pinLastActivityMs);
    st.pinTimeoutRemSec = (remPinMs > 0) ? static_cast<int>((remPinMs + 999) / 1000) : 0;
  } else {
    st.pinTimeoutRemSec = 0;
  }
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
  pinLastActivityMs = 0;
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
  JsonDocument doc;
  doc["event"] = evName;
  if (source && source[0] != '\0') doc["source"] = source;
  if (attemptsLeft >= 0) doc["attemptsLeft"] = attemptsLeft;
  char buf[160];
  size_t n = serializeJson(doc, buf, sizeof(buf) - 1);
  buf[n] = '\0';
  Serial2.printf("EVT:%s\n", buf);
}

static void publishStatus(bool force = false) {
  unsigned long now = millis();
  if (!force && (now - lastStatusPublishMs < STATUS_INTERVAL_MS)) return;
  lastStatusPublishMs = now;

  camOnline = (lastCamHeartbeatMs > 0) &&
              (static_cast<long>(now - lastCamHeartbeatMs) < static_cast<long>(CAM_ONLINE_TIMEOUT_MS));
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
  doc["pinHash8"] = pinHash.substring(0, 8);

  char buf[256];
  size_t n = serializeJson(doc, buf, sizeof(buf) - 1);
  buf[n] = '\0';
  Serial2.printf("STAT:%s\n", buf);
}

static void unlockDoor(const char *source, unsigned long durationMs = DEFAULT_UNLOCK_MS) {
  doorLocked = false;
  pinFailCount = 0;
  lockoutUntilMs = 0;
  clearPinInputState();
  infoScreenOpen = false;
  if (alarmActive) setAlarm(false);
  unlockUntilMs = millis() + durationMs;
  currentExpr = DoorExpr::UNLOCKED;
  exprUntilMs = unlockUntilMs;
  applyLockLeds();
  playPattern(PATTERN_UNLOCK, sizeof(PATTERN_UNLOCK) / sizeof(PATTERN_UNLOCK[0]));
  Serial.printf("[DOOR] TERBUKA (%lus) | sumber=%s\n", durationMs / 1000UL, source);
  publishDoorEvent("unlocked", source);
  publishStatus(true);
  tftUi.render(buildTftState(millis()), false);
}

static void lockDoor(bool silent = false) {
  bool wasOpen = !doorLocked;
  doorLocked = true;
  unlockUntilMs = 0;
  if (currentExpr == DoorExpr::UNLOCKED) {
    currentExpr = isServerLinkUp(millis()) ? DoorExpr::IDLE : DoorExpr::OFFLINE;
  }
  applyLockLeds();
  if (wasOpen && !silent) {
    Serial.println("[DOOR] TERKUNCI (auto-relock / manual)");
    publishDoorEvent("locked");
  }
  publishStatus(true);
  tftUi.render(buildTftState(millis()), false);
}

static void triggerBell() {
  unsigned long now = millis();
  clearPinInputState();
  infoScreenOpen = false;

  if (static_cast<long>(lockoutUntilMs - now) > 0) {
    Serial.println("[DOOR] BEL DITEKAN (saat lockout)");
    publishDoorEvent("bell");
    publishStatus(true);
    return;
  }

  currentExpr = DoorExpr::BELL_RINGING;
  exprUntilMs = now + BELL_TIMEOUT_MS;
  playPattern(PATTERN_BELL, sizeof(PATTERN_BELL) / sizeof(PATTERN_BELL[0]));
  Serial.println("[DOOR] BEL DITEKAN");
  publishDoorEvent("bell");
  publishStatus(true);
  tftUi.render(buildTftState(now), false);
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
    tftUi.render(buildTftState(now), false);
  } else {
    playPattern(PATTERN_DENY, 1);
    publishDoorEvent("pin_fail", "pin", left);
  }
  return false;
}

static void handleDigitInput(char digit, unsigned long now) {
  if (static_cast<long>(lockoutUntilMs - now) > 0) {
    playPattern(PATTERN_DENY, 1);
    return;
  }
  infoScreenOpen = false;
  pinModeActive = true;
  pinLastActivityMs = now;
  pinFeedbackUntilMs = 0;
  pinFeedbackMsg = "";

  if (pinBuf.length() < 6) {
    pinBuf += digit;
    pinLastDigitChar = digit;
    pinMaskAtMs = now + PIN_DIGIT_MASK_MS;
    playPattern(PATTERN_KEY, 1);
    Serial.printf("[TOUCH] digit masuk (len=%u/6)\n", static_cast<unsigned>(pinBuf.length()));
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
}

static void handleTouchEvent(TftTouchEvent ev, unsigned long now) {
  if (ev == TftTouchEvent::NONE) return;

  if (ev >= TftTouchEvent::DIGIT_0 && ev <= TftTouchEvent::DIGIT_9) {
    char d = static_cast<char>('0' + (static_cast<uint8_t>(ev) - static_cast<uint8_t>(TftTouchEvent::DIGIT_0)));
    handleDigitInput(d, now);
    return;
  }

  switch (ev) {
    case TftTouchEvent::BELL:
      triggerBell();
      break;
    case TftTouchEvent::INFO_TOGGLE:
      playPattern(PATTERN_KEY, 1);
      infoScreenOpen = !infoScreenOpen;
      if (infoScreenOpen) clearPinInputState();
      break;
    case TftTouchEvent::CALIBRATE:
      playPattern(PATTERN_KEY, 1);
      tftUi.runTouchCalibration(prefs);
      infoScreenOpen = false;
      break;
    case TftTouchEvent::LOCK_NOW:
      if (!doorLocked) {
        playPattern(PATTERN_KEY, 1);
        lockDoor();
      }
      break;
    case TftTouchEvent::LOCKED_OUT_TAP:
      playPattern(PATTERN_DENY, 1);
      Serial.println("[PIN] Diblokir selama LOCKOUT");
      break;
    case TftTouchEvent::PIN_OPEN:
      if (static_cast<long>(lockoutUntilMs - now) > 0) {
        playPattern(PATTERN_DENY, 1);
        break;
      }
      infoScreenOpen = false;
      pinModeActive = true;
      pinBuf = "";
      pinLastDigitChar = '\0';
      pinFeedbackMsg = "";
      pinFeedbackUntilMs = 0;
      pinLastActivityMs = now;
      playPattern(PATTERN_KEY, 1);
      break;
    case TftTouchEvent::PIN_CANCEL:
      clearPinInputState();
      playPattern(PATTERN_KEY, 1);
      break;
    case TftTouchEvent::PIN_CLR:
      pinBuf = "";
      pinLastDigitChar = '\0';
      pinFeedbackUntilMs = 0;
      pinFeedbackMsg = "";
      pinLastActivityMs = now;
      playPattern(PATTERN_KEY, 1);
      break;
    case TftTouchEvent::PIN_OK: {
      if (!pinModeActive) break;
      if (pinBuf.length() < 6) {
        playPattern(PATTERN_DENY, 1);
        pinFeedbackMsg = "Butuh 6 digit!";
        pinFeedbackUntilMs = now + PIN_FEEDBACK_MS;
        pinLastActivityMs = now;
        break;
      }
      String cand = pinBuf;
      pinBuf = "";
      pinLastDigitChar = '\0';
      if (!submitPin(cand) && static_cast<long>(lockoutUntilMs - now) <= 0) {
        pinModeActive = true;
        pinFeedbackMsg = "PIN SALAH!";
        pinFeedbackUntilMs = now + PIN_FEEDBACK_MS;
        pinLastActivityMs = now;
      }
      break;
    }
    default:
      break;
  }
}

static void handleServerPin(const String &msg) {
  JsonDocument doc;
  if (deserializeJson(doc, msg) == DeserializationError::Ok) {
    const char *s = doc["salt"] | "";
    const char *h = doc["hash"] | "";
    if (strlen(s) > 0 && strlen(h) == 64) {
      if (String(s) != pinSalt || String(h) != pinHash) {
        savePinHash(String(s), String(h));
        Serial.println("[NVS] Hash PIN pintu diperbarui dari fvault");
      }
      publishStatus(true);
    }
  }
}

static void handleServerCommand(const String &msg) {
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
  } else if (action == "alarm") {
    bool on = doc["enabled"] | false;
    setAlarm(on, ALARM_MAX_DURATION_MS);
    Serial.printf("[ALARM] %s\n", on ? "NYALA" : "MATI");
    publishStatus(true);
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

static void handleCameraLine(String line) {
  line.trim();
  if (line.isEmpty()) return;
  if (line.startsWith("CAM_OK:")) {
    lastCamHeartbeatMs = millis();
    lastCamDiag = line.substring(7);
    // Format: <len>:<fps>:<wg>:<rssi>:<tx_err>[:<ip>]
    int c1 = lastCamDiag.indexOf(':');
    int c2 = (c1 >= 0) ? lastCamDiag.indexOf(':', c1 + 1) : -1;
    int c3 = (c2 >= 0) ? lastCamDiag.indexOf(':', c2 + 1) : -1;
    int c4 = (c3 >= 0) ? lastCamDiag.indexOf(':', c3 + 1) : -1;
    int c5 = (c4 >= 0) ? lastCamDiag.indexOf(':', c4 + 1) : -1;
    if (c2 >= 0 && c3 > c2) {
      String wg = lastCamDiag.substring(c2 + 1, c3);
      camLinkUp = (wg == "up");
    }
    if (c3 >= 0 && c4 > c3) {
      camWifiOk = (lastCamDiag.substring(c3 + 1, c4).toInt() != 0);
    }
    if (c5 > c4) {
      camIpStr = lastCamDiag.substring(c5 + 1);
    }
    if (camLinkUp && currentExpr == DoorExpr::OFFLINE) {
      currentExpr = DoorExpr::IDLE;
    }
    return;
  }
  if (line.startsWith("CMD:")) {
    handleServerCommand(line.substring(4));
    return;
  }
  if (line.startsWith("PIN:")) {
    handleServerPin(line.substring(4));
    return;
  }
  Serial.printf("[UART2 RX <- CAM] %s\n", line.c_str());
}

static void drainSerialLines(Stream &port, String &buf, void (*handler)(String)) {
  while (port.available()) {
    char ch = static_cast<char>(port.read());
    if (ch == '\n' || ch == '\r') {
      if (!buf.isEmpty()) {
        handler(buf);
        buf = "";
      }
    } else if (buf.length() >= 256) {
      buf = "";
    } else {
      buf += ch;
    }
  }
}

static void handleUsbCommand(String cmd) {
  cmd.trim();
  if (cmd.isEmpty()) return;
  unsigned long now = millis();
  if (cmd == "u") {
    unlockDoor("serial", DEFAULT_UNLOCK_MS);
  } else if (cmd == "l") {
    lockDoor();
  } else if (cmd == "b") {
    triggerBell();
  } else if (cmd == "c") {
    tftUi.runTouchCalibration(prefs);
  } else if (cmd.startsWith("p")) {
    playPattern(PATTERN_KEY, 1);
    submitPin(cmd.substring(1));
  } else if (cmd.startsWith("k") && cmd.length() >= 2) {
    char c = cmd[1];
    if (c >= '0' && c <= '9') {
      handleDigitInput(c, now);
    } else if (c == 'A') {
      handleTouchEvent(TftTouchEvent::BELL, now);
    } else if (c == 'B') {
      handleTouchEvent(TftTouchEvent::INFO_TOGGLE, now);
    } else if (c == 'C') {
      handleTouchEvent(TftTouchEvent::PIN_CLR, now);
    } else if (c == 'D') {
      handleTouchEvent(pinModeActive ? TftTouchEvent::PIN_CANCEL : TftTouchEvent::LOCK_NOW, now);
    } else if (c == '#') {
      handleTouchEvent(pinModeActive ? TftTouchEvent::PIN_OK : TftTouchEvent::PIN_OPEN, now);
    }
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
    bool camAlive = (lastCamHeartbeatMs > 0) &&
                  (static_cast<long>(now - lastCamHeartbeatMs) < static_cast<long>(CAM_ONLINE_TIMEOUT_MS));
    Serial.printf("[STATE] locked=%d expr=%s alarm=%d wifi=%d link=%d cam=%d nvsPin=%d touchCal=%d camDiag=%s\n",
                  doorLocked ? 1 : 0, exprToString(currentExpr), alarmActive ? 1 : 0,
                  (camAlive && camWifiOk) ? 1 : 0, (camAlive && camLinkUp) ? 1 : 0, camAlive ? 1 : 0,
                  offlinePinReady ? 1 : 0, tftUi.isCalibrated() ? 1 : 0, lastCamDiag.c_str());
    tftUi.printDiag();
  } else {
    Serial.println("Perintah uji: u | l | b | c | p<6digit> | k<0-9/A/B/C/D/#> | a1/a0 | f1/f0 | s");
  }
}

void setup() {
  Serial.begin(115200);
  Serial2.setRxBufferSize(1024);
  Serial2.begin(115200, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);

  pinMode(PIN_LED_RED, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
  applyLockLeds();
  loadPinFromNvs();

  tftUi.begin(prefs);

  delay(250);
  Serial.println("\n=== ESP32-D Smart Door Controller (Tahap 2: ILI9341 320x240 Touch + EVE | Single-Radio UART) ===");
  Serial.println("Perintah uji serial: u | l | b | c | p<6digit> | k<tombol> | a1/a0 | f1/f0 | s");
  tftUi.render(buildTftState(millis()), true);
}

void loop() {
  unsigned long now = millis();
  updateBuzzer(now);

  TftTouchEvent touchEv = tftUi.pollTouch(now);
  if (touchEv != TftTouchEvent::NONE) {
    handleTouchEvent(touchEv, now);
  }

  drainSerialLines(Serial, usbCmdBuf, handleUsbCommand);
  drainSerialLines(Serial2, camLineBuf, handleCameraLine);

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

  // Auto-relock setelah 5 detik terbuka
  if (!doorLocked && static_cast<long>(now - unlockUntilMs) >= 0) {
    lockDoor();
  }

  // Reset lockout 30 detik & matikan alarm lockout
  if (currentExpr == DoorExpr::LOCKOUT && static_cast<long>(now - lockoutUntilMs) >= 0) {
    lockoutUntilMs = 0;
    setAlarm(false);
    currentExpr = isServerLinkUp(now) ? DoorExpr::IDLE : DoorExpr::OFFLINE;
    publishStatus(true);
  }

  // Kembali ke IDLE saat ekspresi sementara (BEL / DENIED / INTRUDER / VERIFYING) berakhir
  if (exprUntilMs > 0 && currentExpr != DoorExpr::UNLOCKED && currentExpr != DoorExpr::LOCKOUT &&
      static_cast<long>(now - exprUntilMs) >= 0) {
    exprUntilMs = 0;
    currentExpr = isServerLinkUp(now) ? DoorExpr::IDLE : DoorExpr::OFFLINE;
    publishStatus(true);
  }

  if (!isServerLinkUp(now) && doorLocked && currentExpr == DoorExpr::IDLE && exprUntilMs == 0 && now >= 12000UL) {
    currentExpr = DoorExpr::OFFLINE;
  }
  publishStatus(false);

  tftUi.render(buildTftState(now));
}

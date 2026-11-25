#include "oled_ui.h"

#include <Wire.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <esp_system.h>

namespace {

constexpr unsigned long FACE_RENDER_INTERVAL_MS = 33;  // ~30 FPS
constexpr unsigned long STATIC_REFRESH_MS = 400;

bool probeI2cAddress(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

float randFloat(float lo, float hi) {
  float unit = static_cast<float>(esp_random() & 0xFFFFFFUL) / 16777216.0f;
  return lo + unit * (hi - lo);
}

uint16_t randMs(uint16_t lo, uint16_t hi) {
  if (hi <= lo) return lo;
  return static_cast<uint16_t>(lo + (esp_random() % static_cast<uint32_t>(hi - lo + 1)));
}

float clampf(float v, float lo, float hi) {
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

float lerpf(float a, float b, float t) {
  return a + (b - a) * t;
}

float easeInCubic(float t) {
  return t * t * t;
}

float easeOutBack(float t) {
  constexpr float c1 = 1.45f;
  constexpr float c3 = c1 + 1.0f;
  float tm1 = t - 1.0f;
  return 1.0f + c3 * tm1 * tm1 * tm1 + c1 * tm1 * tm1;
}

bool timeReached(unsigned long now, unsigned long target) {
  return target > 0 && static_cast<long>(now - target) >= 0;
}

uint32_t fnv1aStep(uint32_t h, uint8_t b) {
  h ^= b;
  return h * 16777619UL;
}

uint32_t computeStaticHash(const OledUiState &s) {
  uint32_t h = 2166136261UL;
  h = fnv1aStep(h, static_cast<uint8_t>(s.screen));
  h = fnv1aStep(h, s.locked ? 1 : 0);
  h = fnv1aStep(h, s.alarm ? 1 : 0);
  h = fnv1aStep(h, s.wifiOk ? 1 : 0);
  h = fnv1aStep(h, s.mqttOk ? 1 : 0);
  h = fnv1aStep(h, s.camOnline ? 1 : 0);
  h = fnv1aStep(h, s.offlinePinReady ? 1 : 0);
  h = fnv1aStep(h, static_cast<uint8_t>(s.unlockRemainingSec));
  h = fnv1aStep(h, static_cast<uint8_t>(s.lockoutSec));
  h = fnv1aStep(h, s.pinLen);
  h = fnv1aStep(h, static_cast<uint8_t>(s.pinLastChar));
  h = fnv1aStep(h, s.pinAttemptsLeft);
  for (size_t i = 0; i < sizeof(s.pinFeedback) && s.pinFeedback[i] != '\0'; ++i) {
    h = fnv1aStep(h, static_cast<uint8_t>(s.pinFeedback[i]));
  }
  for (size_t i = 0; i < sizeof(s.ipStr) && s.ipStr[i] != '\0'; ++i) {
    h = fnv1aStep(h, static_cast<uint8_t>(s.ipStr[i]));
  }
  return h;
}

// Rest frame tables per ekspresi (sinkron 1:1 dengan simulator)
const uint8_t REST_IDLE[] = {0, 1, 2, 3, 2, 1};
const uint8_t REST_BELL[] = {26, 27, 28, 29, 30, 29, 28, 27};
const uint8_t REST_OFFLINE[] = {
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65,
    64, 63, 62, 61, 60, 59, 58, 57, 56, 55, 54, 53, 52, 51, 50, 49,
};
const uint8_t REST_UNLOCKED[] = {
    72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87,
    86, 85, 84, 83, 82, 81, 80, 79, 78, 77, 76, 75, 74, 73,
};
const uint8_t REST_VERIFYING[] = {
    89, 90, 91, 92, 93, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108,
};
const uint8_t REST_DENIED[] = {121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133};
const uint8_t REST_ANGRY[] = {145, 146, 147, 148, 149, 150, 151, 152, 153, 154, 155, 156};

void getRestTable(OledExpr expr, const uint8_t *&arr, uint8_t &len) {
  switch (expr) {
    case OledExpr::BELL_RINGING:
      arr = REST_BELL;
      len = sizeof(REST_BELL);
      break;
    case OledExpr::OFFLINE:
      arr = REST_OFFLINE;
      len = sizeof(REST_OFFLINE);
      break;
    case OledExpr::UNLOCKED:
      arr = REST_UNLOCKED;
      len = sizeof(REST_UNLOCKED);
      break;
    case OledExpr::VERIFYING:
      arr = REST_VERIFYING;
      len = sizeof(REST_VERIFYING);
      break;
    case OledExpr::ACCESS_DENIED:
      arr = REST_DENIED;
      len = sizeof(REST_DENIED);
      break;
    case OledExpr::INTRUDER:
    case OledExpr::LOCKOUT:
      arr = REST_ANGRY;
      len = sizeof(REST_ANGRY);
      break;
    case OledExpr::IDLE:
    default:
      arr = REST_IDLE;
      len = sizeof(REST_IDLE);
      break;
  }
}

uint16_t pickRestFrameMs(OledExpr expr) {
  switch (expr) {
    case OledExpr::IDLE: return randMs(105, 135);
    case OledExpr::BELL_RINGING: return randMs(80, 100);
    case OledExpr::OFFLINE: return randMs(90, 115);
    case OledExpr::UNLOCKED: return randMs(60, 78);
    case OledExpr::VERIFYING: return 72;
    case OledExpr::ACCESS_DENIED: return randMs(60, 75);
    case OledExpr::INTRUDER: return randMs(62, 78);
    case OledExpr::LOCKOUT:
    default: return 50;
  }
}

}  // namespace

OledUi::OledUi() : u8g2_(U8G2_R0, U8X8_PIN_NONE) {}

bool OledUi::begin(uint8_t sdaPin, uint8_t sclPin) {
  Wire.begin(sdaPin, sclPin);

  const uint8_t primary = OLED_I2C_ADDR;
  const uint8_t secondary = (primary == 0x3C) ? 0x3D : 0x3C;

  if (probeI2cAddress(primary)) {
    addr_ = primary;
  } else if (probeI2cAddress(secondary)) {
    addr_ = secondary;
  } else {
    ready_ = false;
    Serial.println("[OLED] Tidak terdeteksi di I2C (0x3C/0x3D) — lanjut mode headless");
    return false;
  }

  // U8g2 membutuhkan alamat I2C tergeser (addr << 1); set 400kHz untuk 30 FPS mulus
  u8g2_.setI2CAddress(static_cast<uint8_t>(addr_ << 1));
  u8g2_.setBusClock(400000);
  u8g2_.begin();
  Wire.begin(sdaPin, sclPin);
  Wire.setClock(400000);
  u8g2_.setFontMode(1);
  u8g2_.setDrawColor(1);

  unsigned long now = millis();
  brain_.lastTickMs = now;
  seedExpressionQueue(OledExpr::IDLE, now);
  loadCurrentIdx(eveLookupFrameIdx(0));

  ready_ = true;
  Serial.printf("[OLED] Aktif (%s @ 0x%02X, 400kHz I2C, SDA=%u SCL=%u)\n", driverName(), addr_, sdaPin,
                sclPin);
  return true;
}

void OledUi::clearQueue() {
  brain_.qHead = 0;
  brain_.qTail = 0;
  brain_.qCount = 0;
}

void OledUi::pushQueue(uint8_t src, uint16_t ms) {
  if (brain_.qCount >= QUEUE_CAP) return;
  brain_.queue[brain_.qTail] = {src, ms};
  brain_.qTail = (brain_.qTail + 1) % QUEUE_CAP;
  ++brain_.qCount;
}

void OledUi::enqueueRange(uint8_t fromSrc, uint8_t toSrc, uint16_t fixedMs, uint16_t randMinMs,
                          uint16_t randMaxMs) {
  int step = (fromSrc <= toSrc) ? 1 : -1;
  for (int v = fromSrc; (step > 0) ? (v <= toSrc) : (v >= toSrc); v += step) {
    uint16_t ms = (randMaxMs > randMinMs) ? randMs(randMinMs, randMaxMs) : fixedMs;
    pushQueue(static_cast<uint8_t>(v), ms);
  }
}

void OledUi::decodeFrame(uint8_t idx, uint8_t *dst) {
  if (idx >= EVE_FRAME_COUNT) idx = 0;
  EveFrameMeta meta{};
  memcpy_P(&meta, &EVE_FRAMES_META[idx], sizeof(EveFrameMeta));

  uint16_t pos = 0;
  uint8_t curVal = 0;
  for (uint8_t i = 0; i < meta.len && pos < EVE_PIXELS; ++i) {
    uint8_t run = pgm_read_byte(&EVE_OLED_RLE_BLOB[meta.offset + i]);
    if (run > 0) {
      uint16_t stop = pos + run;
      if (stop > EVE_PIXELS) stop = EVE_PIXELS;
      memset(dst + pos, curVal, stop - pos);
      pos = stop;
    }
    curVal = 1 - curVal;
  }
  if (pos < EVE_PIXELS) {
    memset(dst + pos, 0, EVE_PIXELS - pos);
  }
}

void OledUi::loadCurrentIdx(uint8_t idx) {
  if (idx >= EVE_FRAME_COUNT) idx = 0;
  EveFrameMeta meta{};
  memcpy_P(&meta, &EVE_FRAMES_META[idx], sizeof(EveFrameMeta));
  brain_.curIdx = idx;
  brain_.curDx = meta.dx;
  brain_.curDy = meta.dy;
  if (brain_.decodedIdx != idx) {
    decodeFrame(idx, decodedCur_);
    brain_.decodedIdx = idx;
  }
}

void OledUi::seedExpressionQueue(OledExpr expr, unsigned long nowMs) {
  brain_.expr = expr;
  clearQueue();
  brain_.restCycleStep = 0;
  brain_.targetGx = 0.0f;
  brain_.targetGy = 0.0f;
  brain_.gazeResetAt = 0;
  brain_.pendingDoubleBlinkAt = 0;
  brain_.microBlinkStart = 0;
  brain_.nextStepAt = nowMs;

  switch (expr) {
    case OledExpr::IDLE:
      pushQueue(0, 105);
      pushQueue(1, 105);
      brain_.nextBehaviorAt = nowMs + randMs(1500, 3200);
      loadCurrentIdx(eveLookupFrameIdx(0));
      break;
    case OledExpr::BELL_RINGING:
      enqueueRange(22, 26, 42);
      brain_.nextBehaviorAt = nowMs + randMs(1400, 2800);
      brain_.nextSubGazeAt = nowMs + randMs(450, 900);
      loadCurrentIdx(eveLookupFrameIdx(22));
      break;
    case OledExpr::OFFLINE:
      pushQueue(45, 85);
      pushQueue(46, 85);
      pushQueue(47, 85);
      brain_.nextBehaviorAt = nowMs + randMs(3800, 6800);
      loadCurrentIdx(eveLookupFrameIdx(45));
      break;
    case OledExpr::UNLOCKED:
      enqueueRange(67, 72, 42);
      brain_.nextBehaviorAt = nowMs + randMs(1000, 1900);
      loadCurrentIdx(eveLookupFrameIdx(67));
      break;
    case OledExpr::VERIFYING:
      enqueueRange(89, 93, 72);
      brain_.nextSubGazeAt = nowMs + randMs(350, 750);
      brain_.nextBehaviorAt = nowMs + randMs(1400, 2600);
      loadCurrentIdx(eveLookupFrameIdx(89));
      break;
    case OledExpr::ACCESS_DENIED:
      enqueueRange(111, 120, 60);
      brain_.nextBehaviorAt = nowMs + randMs(2000, 3400);
      loadCurrentIdx(eveLookupFrameIdx(111));
      break;
    case OledExpr::INTRUDER:
      enqueueRange(134, 144, 55);
      brain_.nextSubGazeAt = nowMs + randMs(450, 900);
      brain_.nextBehaviorAt = nowMs + randMs(1600, 3000);
      loadCurrentIdx(eveLookupFrameIdx(134));
      break;
    case OledExpr::LOCKOUT:
    default:
      enqueueRange(145, 150, 50);
      brain_.nextTremorAt = nowMs + randMs(240, 620);
      brain_.lockoutTremorUntil = nowMs + 220;
      loadCurrentIdx(eveLookupFrameIdx(145));
      break;
  }
}

void OledUi::startFaceTransition(OledExpr nextExpr, unsigned long nowMs) {
  if (brain_.expr == nextExpr) return;

  // INTRUDER <-> LOCKOUT berbagi mata marah V-cut secara langsung tanpa kedip ulang
  const bool fiercePair = (brain_.expr == OledExpr::INTRUDER && nextExpr == OledExpr::LOCKOUT) ||
                          (brain_.expr == OledExpr::LOCKOUT && nextExpr == OledExpr::INTRUDER);
  if (fiercePair) {
    brain_.expr = nextExpr;
    brain_.nextTremorAt = nowMs + randMs(220, 550);
    if (nextExpr == OledExpr::LOCKOUT) brain_.lockoutTremorUntil = nowMs + 220;
    return;
  }

  if (brain_.decodedIdx != brain_.curIdx) {
    loadCurrentIdx(brain_.curIdx);
  }
  memcpy(decodedFrom_, decodedCur_, EVE_PIXELS);
  trans_.fromIdx = brain_.curIdx;
  trans_.fromDx = brain_.curDx;
  trans_.fromDy = brain_.curDy;
  trans_.fromGx = brain_.gx;
  trans_.fromGy = brain_.gy;
  trans_.active = true;
  trans_.startMs = nowMs;
  trans_.durationMs = 220;

  seedExpressionQueue(nextExpr, nowMs);
}

void OledUi::triggerMicroBehavior(OledExpr expr, unsigned long nowMs) {
  if (expr == OledExpr::IDLE) {
    // 0:glance (40%), 1:blink (28%), 2:wink (22%), 3:calm (10%)
    uint8_t choice = 3;
    for (int tries = 0; tries < 5; ++tries) {
      uint32_t roll = esp_random() % 100UL;
      uint8_t cand = (roll < 40) ? 0 : (roll < 68) ? 1 : (roll < 90) ? 2 : 3;
      if (!(cand == brain_.lastBehavior && brain_.repeatBehaviorCount >= 2)) {
        choice = cand;
        if (cand == brain_.lastBehavior) {
          ++brain_.repeatBehaviorCount;
        } else {
          brain_.lastBehavior = cand;
          brain_.repeatBehaviorCount = 1;
        }
        break;
      }
    }

    if (choice == 0) {
      float sign = (esp_random() & 1UL) ? 1.0f : -1.0f;
      brain_.targetGx = sign * randFloat(2.5f, 5.0f);
      brain_.targetGy = randFloat(-1.5f, 1.5f);
      brain_.gazeResetAt = nowMs + randMs(900, 2100);
    } else if (choice == 1) {
      brain_.microBlinkStart = nowMs;
      brain_.microBlinkDur = randMs(125, 160);
      if ((esp_random() % 100UL) < 30UL) {
        brain_.pendingDoubleBlinkAt = nowMs + randMs(200, 260);
      }
    } else if (choice == 2) {
      brain_.targetGx = 0.0f;
      brain_.targetGy = 0.0f;
      brain_.gazeResetAt = 0;
      enqueueRange(0, 12, 45);
      enqueueRange(13, 18, 0, 65, 120);
      pushQueue(19, 48);
      enqueueRange(12, 0, 48);
    } else {
      brain_.targetGx = randFloat(-0.6f, 0.6f);
      brain_.targetGy = randFloat(-0.4f, 0.4f);
    }
    brain_.nextBehaviorAt = nowMs + randMs(1800, 4000);
  } else if (expr == OledExpr::BELL_RINGING) {
    bool dbl = (esp_random() % 100UL) < 40UL;
    enqueueRange(31, dbl ? 42 : 36, 45);
    brain_.nextBehaviorAt = nowMs + randMs(1400, 3000);
  } else if (expr == OledExpr::OFFLINE) {
    if ((esp_random() % 100UL) < 55UL) {
      enqueueRange(54, 58, 0, 110, 210);
    } else {
      pushQueue(47, 95);
      pushQueue(46, 95);
      pushQueue(47, 95);
      pushQueue(48, 95);
    }
    brain_.nextBehaviorAt = nowMs + randMs(3800, 7000);
  } else if (expr == OledExpr::UNLOCKED) {
    enqueueRange(78, 82, 0, 55, 105);
    brain_.targetGx = randFloat(-2.2f, 2.2f);
    brain_.gazeResetAt = nowMs + randMs(700, 1200);
    brain_.nextBehaviorAt = nowMs + randMs(1300, 2500);
  } else if (expr == OledExpr::VERIFYING) {
    if (esp_random() & 1UL) {
      pushQueue(94, 55);
      pushQueue(95, 55);
      pushQueue(94, 55);
    } else {
      pushQueue(109, 55);
      pushQueue(110, 55);
      pushQueue(109, 55);
    }
    brain_.nextBehaviorAt = nowMs + randMs(1400, 2600);
  } else if (expr == OledExpr::ACCESS_DENIED) {
    enqueueRange(118, 122, 82);
    brain_.nextBehaviorAt = nowMs + randMs(2000, 3500);
  } else if (expr == OledExpr::INTRUDER) {
    brain_.microBlinkStart = nowMs;
    brain_.microBlinkDur = 115;
    brain_.nextBehaviorAt = nowMs + randMs(1500, 3200);
  }
}

void OledUi::advanceBrain(unsigned long nowMs) {
  float dt = static_cast<float>(nowMs - brain_.lastTickMs) / 1000.0f;
  brain_.lastTickMs = nowMs;
  if (dt < 0.0f || dt > 0.1f) dt = 0.033f;

  const OledExpr expr = brain_.expr;
  const float gazeSpeed = (expr == OledExpr::INTRUDER || expr == OledExpr::LOCKOUT) ? 13.0f : 6.2f;
  const float gK = clampf(dt * gazeSpeed, 0.0f, 1.0f);
  brain_.gx = lerpf(brain_.gx, brain_.targetGx, gK);
  brain_.gy = lerpf(brain_.gy, brain_.targetGy, gK);
  brain_.breathPhase += dt * ((expr == OledExpr::OFFLINE) ? 1.2f : 1.9f);
  if (brain_.breathPhase > 628.318f) brain_.breathPhase -= 628.318f;

  if (timeReached(nowMs, brain_.gazeResetAt)) {
    brain_.targetGx = 0.0f;
    brain_.targetGy = 0.0f;
    brain_.gazeResetAt = 0;
  }
  if (timeReached(nowMs, brain_.pendingDoubleBlinkAt)) {
    brain_.microBlinkStart = nowMs;
    brain_.microBlinkDur = 125;
    brain_.pendingDoubleBlinkAt = 0;
  }

  if (expr == OledExpr::BELL_RINGING && timeReached(nowMs, brain_.nextSubGazeAt)) {
    brain_.targetGx = randFloat(-3.0f, 3.0f);
    brain_.targetGy = randFloat(-1.0f, 1.0f);
    brain_.nextSubGazeAt = nowMs + randMs(650, 1450);
  } else if (expr == OledExpr::VERIFYING && timeReached(nowMs, brain_.nextSubGazeAt)) {
    static constexpr float pts[4] = {-4.6f, 0.0f, 4.6f, 0.0f};
    brain_.targetGx = pts[esp_random() % 4UL] + randFloat(-0.6f, 0.6f);
    brain_.targetGy = randFloat(-0.6f, 0.6f);
    brain_.nextSubGazeAt = nowMs + randMs(680, 1150);
  } else if (expr == OledExpr::INTRUDER && timeReached(nowMs, brain_.nextSubGazeAt)) {
    static constexpr float dart[3] = {-4.8f, 4.8f, 0.0f};
    brain_.targetGx = dart[esp_random() % 3UL];
    brain_.targetGy = randFloat(-1.0f, 0.8f);
    brain_.nextSubGazeAt = nowMs + randMs(480, 1100);
  } else if (expr == OledExpr::LOCKOUT && timeReached(nowMs, brain_.nextTremorAt)) {
    brain_.lockoutTremorUntil = nowMs + randMs(140, 260);
    brain_.targetGx = randFloat(-2.5f, 2.5f);
    brain_.nextTremorAt = nowMs + randMs(320, 780);
  }

  if (trans_.active) {
    float u = static_cast<float>(nowMs - trans_.startMs) / static_cast<float>(trans_.durationMs);
    if (u < 0.54f) {
      if (static_cast<long>(brain_.nextStepAt - nowMs) < 35L) {
        brain_.nextStepAt = nowMs + 35UL;
      }
      return;
    }
  }

  if (static_cast<long>(nowMs - brain_.nextStepAt) >= 0L) {
    if (brain_.qCount == 0 && timeReached(nowMs, brain_.nextBehaviorAt)) {
      triggerMicroBehavior(expr, nowMs);
    }

    if (brain_.qCount > 0) {
      QueueItem item = brain_.queue[brain_.qHead];
      brain_.qHead = (brain_.qHead + 1) % QUEUE_CAP;
      --brain_.qCount;
      loadCurrentIdx(eveLookupFrameIdx(item.src));
      brain_.nextStepAt = nowMs + item.ms;
    } else {
      const uint8_t *restArr = nullptr;
      uint8_t restLen = 0;
      getRestTable(expr, restArr, restLen);
      uint8_t src = restArr[brain_.restCycleStep % restLen];
      brain_.restCycleStep = (brain_.restCycleStep + 1) % restLen;
      loadCurrentIdx(eveLookupFrameIdx(src));
      brain_.nextStepAt = nowMs + pickRestFrameMs(expr);
    }
  }
}

void OledUi::blitEveSprite(const uint8_t *bits, int16_t ox, int16_t oy, int16_t yMin,
                           int16_t yMax, float scaleX, float scaleY) {
  constexpr uint8_t W = EVE_OLED_W;
  constexpr uint8_t H = EVE_OLED_H;

  if (scaleY <= 0.22f) {
    int16_t midY = static_cast<int16_t>(clampf(static_cast<float>(oy + 17), static_cast<float>(yMin + 1),
                                               static_cast<float>(yMax - 1)));
    constexpr float cx = W * 0.5f;
    for (uint8_t c = 0; c < W; ++c) {
      int srcC = (fabsf(scaleX - 1.0f) < 0.02f)
                     ? static_cast<int>(c)
                     : static_cast<int>(lroundf(cx + (static_cast<float>(c) - cx) / scaleX));
      if (srcC < 0 || srcC >= W) continue;
      bool hasCol = false;
      for (uint8_t r = 0; r < H; ++r) {
        if (bits[r * W + srcC] != 0) {
          hasCol = true;
          break;
        }
      }
      if (hasCol) {
        int16_t gx = ox + c;
        if (gx >= 1 && gx <= 126) u8g2_.drawVLine(gx, midY, 2);
      }
    }
    return;
  }

  if (fabsf(scaleY - 1.0f) > 0.02f || fabsf(scaleX - 1.0f) > 0.02f) {
    constexpr float cx = W * 0.5f;
    constexpr float cy = 18.0f;
    for (uint8_t r = 0; r < H; ++r) {
      int srcR = static_cast<int>(lroundf(cy + (static_cast<float>(r) - cy) / scaleY));
      if (srcR < 0 || srcR >= H) continue;
      int16_t gy = oy + r;
      if (gy < yMin || gy > yMax) continue;
      uint16_t rowBase = static_cast<uint16_t>(srcR) * W;
      bool scanRow = (scaleY > 0.72f) && ((gy % 3) == 0) && srcR > 0 && srcR < (H - 1);
      for (uint8_t c = 0; c < W; ++c) {
        int srcC = (fabsf(scaleX - 1.0f) < 0.02f)
                       ? static_cast<int>(c)
                       : static_cast<int>(lroundf(cx + (static_cast<float>(c) - cx) / scaleX));
        if (srcC < 0 || srcC >= W || bits[rowBase + srcC] == 0) continue;
        if (scanRow && bits[(srcR - 1) * W + srcC] != 0 && bits[(srcR + 1) * W + srcC] != 0) {
          continue;
        }
        int16_t gx = ox + c;
        if (gx >= 1 && gx <= 126) u8g2_.drawPixel(gx, gy);
      }
    }
    return;
  }

  for (uint8_t r = 0; r < H; ++r) {
    int16_t gy = oy + r;
    if (gy < yMin || gy > yMax) continue;
    uint16_t rowBase = static_cast<uint16_t>(r) * W;
    bool scanRow = ((gy % 3) == 0) && r > 0 && r < (H - 1);
    for (uint8_t c = 0; c < W; ++c) {
      if (bits[rowBase + c] == 0) continue;
      if (scanRow && bits[(r - 1) * W + c] != 0 && bits[(r + 1) * W + c] != 0) continue;
      int16_t gx = ox + c;
      if (gx >= 1 && gx <= 126) u8g2_.drawPixel(gx, gy);
    }
  }
}

void OledUi::render(const OledUiState &state, bool force) {
  if (!ready_) return;

  if (state.screen != OledScreen::FACE) {
    // Tetap majukan transisi di background agar ketika kembali ke FACE mulus
    if (brain_.expr != state.expr) startFaceTransition(state.expr, state.nowMs);
    uint32_t h = computeStaticHash(state);
    if (!force && h == lastStaticHash_ && (state.nowMs - lastDrawMs_) < STATIC_REFRESH_MS) {
      return;
    }
    lastStaticHash_ = h;
    lastDrawMs_ = state.nowMs;

    u8g2_.clearBuffer();
    drawTopBar(state);
    if (state.screen == OledScreen::PIN_ENTRY) {
      drawPinScreen(state);
    } else {
      drawInfoScreen(state);
    }
    u8g2_.sendBuffer();
    return;
  }

  lastStaticHash_ = 0;
  if (!force && (state.nowMs - lastDrawMs_) < FACE_RENDER_INTERVAL_MS) return;
  lastDrawMs_ = state.nowMs;

  if (brain_.expr != state.expr) {
    startFaceTransition(state.expr, state.nowMs);
  }
  advanceBrain(state.nowMs);

  u8g2_.clearBuffer();
  drawTopBar(state);
  drawRobotFace(state);
  u8g2_.sendBuffer();
}

void OledUi::drawCenteredText(int16_t baselineY, const char *text) {
  if (!text || text[0] == '\0') return;
  int16_t w = u8g2_.getStrWidth(text);
  int16_t x = (128 - w) / 2;
  if (x < 0) x = 0;
  u8g2_.drawStr(x, baselineY, text);
}

void OledUi::drawTopBar(const OledUiState &state) {
  u8g2_.setFont(u8g2_font_6x10_tf);

  char left[20];
  if (state.screen == OledScreen::PIN_ENTRY) {
    snprintf(left, sizeof(left), "INPUT PIN");
  } else if (state.screen == OledScreen::SYSTEM_INFO) {
    snprintf(left, sizeof(left), "INFO SISTEM");
  } else if (state.lockoutSec > 0 || state.expr == OledExpr::LOCKOUT) {
    snprintf(left, sizeof(left), "LOCKOUT %ds", state.lockoutSec);
  } else if (state.alarm) {
    snprintf(left, sizeof(left), "ALARM!");
  } else if (!state.locked) {
    snprintf(left, sizeof(left), "OPEN %ds", state.unlockRemainingSec);
  } else {
    snprintf(left, sizeof(left), "LOCKED");
  }
  u8g2_.drawStr(2, 11, left);

  char right[10];
  snprintf(right, sizeof(right), "%c %c %c", state.wifiOk ? 'W' : '-', state.mqttOk ? 'M' : '-',
           state.camOnline ? 'C' : '-');
  int16_t rw = u8g2_.getStrWidth(right);
  u8g2_.drawStr(126 - rw, 11, right);

  // Garis pemisah y=14 aman di dalam zona kuning (y=0..15) OLED dual-color
  u8g2_.drawHLine(0, 14, 128);
}

void OledUi::drawRobotFace(const OledUiState &state) {
  const unsigned long now = state.nowMs;

  float microScaleY = 1.0f;
  if (brain_.microBlinkStart > 0) {
    float bp = static_cast<float>(now - brain_.microBlinkStart) /
               static_cast<float>(brain_.microBlinkDur);
    if (bp < 1.0f) {
      microScaleY = clampf(1.0f - 0.92f * sinf(bp * 3.1415926f), 0.08f, 1.0f);
    } else {
      brain_.microBlinkStart = 0;
    }
  }

  const float breathY = sinf(brain_.breathPhase) * ((brain_.expr == OledExpr::OFFLINE) ? 1.0f : 0.7f);
  const uint8_t *spriteBits = decodedCur_;
  float effDx = static_cast<float>(brain_.curDx);
  float effDy = static_cast<float>(brain_.curDy);
  float effGx = brain_.gx;
  float effGy = brain_.gy + breathY;
  float scaleX = 1.0f;
  float scaleY = microScaleY;

  if (trans_.active) {
    float u = static_cast<float>(now - trans_.startMs) / static_cast<float>(trans_.durationMs);
    if (u < 0.44f) {
      float p = easeInCubic(u / 0.44f);
      spriteBits = decodedFrom_;
      effDx = static_cast<float>(trans_.fromDx);
      effDy = static_cast<float>(trans_.fromDy);
      effGx = lerpf(trans_.fromGx, 0.0f, p);
      effGy = lerpf(trans_.fromGy, 0.0f, p) + breathY * (1.0f - p);
      scaleX = 1.0f + 0.06f * p;
      scaleY = clampf(1.0f - 0.92f * p, 0.08f, 1.0f);
    } else if (u < 0.54f) {
      spriteBits = decodedFrom_;
      effDx = static_cast<float>(trans_.fromDx);
      effDy = static_cast<float>(trans_.fromDy);
      effGx = 0.0f;
      effGy = 0.0f;
      scaleX = 1.06f;
      scaleY = 0.08f;
    } else if (u < 1.0f) {
      float p = (u - 0.54f) / 0.46f;
      spriteBits = decodedCur_;
      effDx = lerpf(static_cast<float>(trans_.fromDx), static_cast<float>(brain_.curDx), p);
      effDy = lerpf(static_cast<float>(trans_.fromDy), static_cast<float>(brain_.curDy), p);
      effGx = brain_.gx * p;
      effGy = (brain_.gy + breathY) * p;
      scaleX = lerpf(1.06f, 1.0f, clampf(p, 0.0f, 1.0f));
      scaleY = clampf(0.08f + 0.92f * easeOutBack(p), 0.08f, 1.08f);
    } else {
      trans_.active = false;
    }
  }

  int16_t shakeX = 0;
  if (state.expr == OledExpr::LOCKOUT && static_cast<long>(brain_.lockoutTremorUntil - now) > 0L) {
    shakeX = (((now / 55UL) % 2UL) == 0) ? -1 : 1;
  }

  const int16_t baseOx = static_cast<int16_t>((128 - EVE_OLED_W) / 2);
  const int16_t baseOy = (state.expr == OledExpr::VERIFYING) ? 13 : 16;
  const int16_t ox = baseOx + static_cast<int16_t>(lroundf(effDx * 0.08f + effGx)) + shakeX;
  const int16_t oy = baseOy + static_cast<int16_t>(lroundf(effDy * 0.08f + effGy));
  const int16_t yMin = 15;
  const int16_t yMax = (state.expr == OledExpr::VERIFYING) ? 43 : 53;

  blitEveSprite(spriteBits, ox, oy, yMin, yMax, scaleX, scaleY);

  if (state.expr == OledExpr::VERIFYING) {
    u8g2_.setFont(u8g2_font_5x8_tf);
    char msg[28];
    snprintf(msg, sizeof(msg), "%.14s %d%%", state.faceLabel[0] ? state.faceLabel : "Verifikasi",
             state.faceProgressPct);
    drawCenteredText(51, msg);

    u8g2_.drawFrame(14, 54, 100, 7);
    int16_t fillW = static_cast<int16_t>(constrain(state.faceProgressPct, 0, 100) * 96 / 100);
    if (fillW > 0) u8g2_.drawBox(16, 56, fillW, 3);
    return;
  }

  if (state.expr == OledExpr::LOCKOUT && ((now / 220UL) % 2UL) == 0) {
    u8g2_.drawFrame(0, 15, 128, 49);
  }

  u8g2_.setFont(u8g2_font_5x8_tf);
  switch (state.expr) {
    case OledExpr::UNLOCKED:
      drawCenteredText(62, "PINTU TERBUKA");
      break;
    case OledExpr::INTRUDER:
      drawCenteredText(62, "ORANG ASING!");
      break;
    case OledExpr::BELL_RINGING:
      drawCenteredText(62, "BEL PINTU...");
      break;
    case OledExpr::ACCESS_DENIED:
      drawCenteredText(62, "AKSES DITOLAK");
      break;
    case OledExpr::LOCKOUT: {
      char msg[24];
      snprintf(msg, sizeof(msg), "LOCKOUT %d DTK", state.lockoutSec);
      drawCenteredText(62, msg);
      break;
    }
    case OledExpr::OFFLINE:
      drawCenteredText(62, "MODE OFFLINE");
      break;
    case OledExpr::IDLE:
    default:
      drawCenteredText(62, "KETIK PIN | A:BEL");
      break;
  }
}

void OledUi::drawPinScreen(const OledUiState &state) {
  const int16_t slotW = 16;
  const int16_t slotH = 18;
  const int16_t gap = 3;
  const int16_t startX = 8;  // 6*16 + 5*3 = 111 px -> terpusat di 128 px
  const int16_t boxY = 20;

  u8g2_.setFont(u8g2_font_6x10_tf);
  for (uint8_t i = 0; i < 6; ++i) {
    int16_t x = startX + static_cast<int16_t>(i) * (slotW + gap);
    u8g2_.drawRFrame(x, boxY, slotW, slotH, 2);

    char ch[2] = {'\0', '\0'};
    if (i < state.pinLen) {
      if (i == (state.pinLen - 1) && state.pinLastChar != '\0') {
        ch[0] = state.pinLastChar;
      } else {
        ch[0] = '*';
      }
    } else {
      ch[0] = '_';
    }
    int16_t cw = u8g2_.getStrWidth(ch);
    u8g2_.drawStr(x + (slotW - cw) / 2, boxY + 13, ch);
  }

  u8g2_.setFont(u8g2_font_5x8_tf);
  if (state.pinFeedback[0] != '\0') {
    drawCenteredText(50, state.pinFeedback);
  } else {
    char msg[24];
    snprintf(msg, sizeof(msg), "Masukkan PIN (sisa %u)", state.pinAttemptsLeft);
    drawCenteredText(50, msg);
  }
  drawCenteredText(61, "*:Hps C:Clr #:OK D:Btl");
}

void OledUi::drawInfoScreen(const OledUiState &state) {
  u8g2_.setFont(u8g2_font_5x8_tf);
  char line[32];

  snprintf(line, sizeof(line), "IP : %.19s", state.ipStr);
  u8g2_.drawStr(4, 26, line);

  snprintf(line, sizeof(line), "NET: WiFi:%s MQTT:%s", state.wifiOk ? "OK" : "--",
           state.mqttOk ? "OK" : "--");
  u8g2_.drawStr(4, 37, line);

  snprintf(line, sizeof(line), "CAM: %s  NVS PIN:%s", state.camOnline ? "ON" : "OFF",
           state.offlinePinReady ? "OK" : "--");
  u8g2_.drawStr(4, 48, line);

  snprintf(line, sizeof(line), "LCD: %s 0x%02X | B:Ttp", driverName(), addr_);
  u8g2_.drawStr(4, 59, line);
}

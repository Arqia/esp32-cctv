#include "tft_ui.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <esp_system.h>

namespace {

constexpr unsigned long FACE_RENDER_INTERVAL_MS = 100;  // ~10 FPS (hemat duty cycle SPI agar tidak ganggu Wi-Fi 2,4 GHz)
constexpr unsigned long TOUCH_POLL_INTERVAL_MS = 35;
constexpr unsigned long TOUCH_DEBOUNCE_MS = 200;
constexpr uint16_t TOUCH_Z_THRESHOLD = 350;

// Palet RGB565 EVE (BG #04070d)
constexpr uint16_t COL_BG = 0x0021;
constexpr uint16_t COL_BAR = 0x08A4;
constexpr uint16_t COL_PILL_RED = 0xE228;
constexpr uint16_t COL_PILL_GREEN = 0x262B;
constexpr uint16_t COL_PILL_BLUE = 0x0439;
constexpr uint16_t COL_PILL_PURPLE = 0x79FD;

constexpr uint16_t COL_BTN_CYAN_FILL = 0x08A5;
constexpr uint16_t COL_BTN_CYAN_EDGE = 0x3DFD;
constexpr uint16_t COL_BTN_AMBER_FILL = 0x1880;
constexpr uint16_t COL_BTN_AMBER_EDGE = 0xFCE1;
constexpr uint16_t COL_BTN_RED_FILL = 0x2042;
constexpr uint16_t COL_BTN_RED_EDGE = 0xEA28;
constexpr uint16_t COL_BTN_GREEN_FILL = 0x0902;
constexpr uint16_t COL_BTN_GREEN_EDGE = 0x262B;
constexpr uint16_t COL_BTN_INFO_FILL = 0x1085;
constexpr uint16_t COL_BTN_INFO_EDGE = 0xAAFF;
constexpr uint16_t COL_BTN_MUTED_FILL = 0x10A4;
constexpr uint16_t COL_BTN_MUTED_EDGE = 0x42AE;

constexpr uint16_t COL_TEXT_MAIN = 0xF7DF;
constexpr uint16_t COL_TEXT_SUB = 0x9517;
constexpr uint16_t COL_TEXT_CYAN = 0x3DFD;
constexpr uint16_t COL_TEXT_RED = 0xFB8E;

// Palet mata EVE 2-bit bebas-bleeding + warna kepala robot (RGB565)
constexpr uint16_t COL_VISOR_BG = 0x0042;     // #050a14
constexpr uint16_t COL_VISOR_RIM = 0x1947;    // #1e293b
constexpr uint16_t COL_VISOR_LOCK = 0xEA28;   // #ef4444
constexpr uint16_t COL_SHELL_EDGE = 0x9517;   // #94a3b8
constexpr uint16_t COL_EAR_OUT = 0x08A4;      // #0f172a
constexpr uint16_t COL_EAR_DARK = 0x1947;     // #1e293b
constexpr uint16_t COL_EAR_MID = 0x320A;      // #334155
constexpr uint16_t COL_ACCENT_DARKRED = 0x78E3;

constexpr uint16_t EVE_PAL_CYAN[4] = {COL_VISOR_BG, 0x0A6D, 0x269D, 0x8F9F};
constexpr uint16_t SHELL_GRAD[8] = {
    0xFFDF, 0xF7BE, 0xEF7D, 0xE73E, 0xDF1D, 0xD6DC, 0xCEBC, 0xCEBC,
};

uint16_t getAccentRgb565(TftExpr expr, unsigned long nowMs) {
  switch (expr) {
    case TftExpr::UNLOCKED:
      return COL_PILL_GREEN;
    case TftExpr::BELL_RINGING:
      return COL_BTN_AMBER_EDGE;
    case TftExpr::LOCKOUT:
      return (((nowMs / 220UL) % 2UL) == 0) ? COL_PILL_RED : COL_ACCENT_DARKRED;
    case TftExpr::INTRUDER:
    case TftExpr::ACCESS_DENIED:
      return COL_PILL_RED;
    default:
      return 0x269D;  // #22d3ee cyan
  }
}

void buildDomeHalfW(int8_t rx, int8_t ry, uint16_t *outHalfW4) {
  const int16_t count = ry * 2 + 1;
  for (int16_t i = 0; i < count; ++i) outHalfW4[i] = 0;

  auto sampleQuad = [&](float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3) {
    for (int s = 0; s <= 400; ++s) {
      float t = static_cast<float>(s) / 400.0f;
      float u = 1.0f - t;
      float uu = u * u, tt = t * t;
      float x = uu * u * x0 + 3.0f * uu * t * x1 + 3.0f * u * tt * x2 + tt * t * x3;
      float y = uu * u * y0 + 3.0f * uu * t * y1 + 3.0f * u * tt * y2 + tt * t * y3;
      int16_t iy = static_cast<int16_t>(lroundf(y)) + ry;
      if (iy >= 0 && iy < count) {
        uint16_t x4 = static_cast<uint16_t>(lroundf(x * 4.0f));
        if (x4 > outHalfW4[iy]) outHalfW4[iy] = x4;
      }
    }
  };

  float frx = static_cast<float>(rx);
  float fry = static_cast<float>(ry);
  sampleQuad(0.0f, -fry, frx * 0.62f, -fry, frx, -fry * 0.56f, frx, fry * 0.08f);
  sampleQuad(frx, fry * 0.08f, frx, fry * 0.72f, frx * 0.66f, fry, 0.0f, fry);
}

inline uint16_t dimRgb565(uint16_t c) {
  return static_cast<uint16_t>((c >> 1) & 0x7BEF);
}

inline uint8_t getPix2Bit(const uint8_t *buf, uint16_t idx) {
  return (buf[idx >> 2] >> ((idx & 3U) << 1)) & 0x03U;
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

uint32_t fnvStep(uint32_t h, uint8_t b) {
  h ^= b;
  return h * 16777619UL;
}

uint32_t fnvStr(uint32_t h, const char *s) {
  if (!s) return h;
  while (*s != '\0') {
    h = fnvStep(h, static_cast<uint8_t>(*s++));
  }
  return fnvStep(h, 0);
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

void getRestTable(TftExpr expr, const uint8_t *&arr, uint8_t &len) {
  switch (expr) {
    case TftExpr::BELL_RINGING:
      arr = REST_BELL;
      len = sizeof(REST_BELL);
      break;
    case TftExpr::OFFLINE:
      arr = REST_OFFLINE;
      len = sizeof(REST_OFFLINE);
      break;
    case TftExpr::UNLOCKED:
      arr = REST_UNLOCKED;
      len = sizeof(REST_UNLOCKED);
      break;
    case TftExpr::VERIFYING:
      arr = REST_VERIFYING;
      len = sizeof(REST_VERIFYING);
      break;
    case TftExpr::ACCESS_DENIED:
      arr = REST_DENIED;
      len = sizeof(REST_DENIED);
      break;
    case TftExpr::INTRUDER:
    case TftExpr::LOCKOUT:
      arr = REST_ANGRY;
      len = sizeof(REST_ANGRY);
      break;
    case TftExpr::IDLE:
    default:
      arr = REST_IDLE;
      len = sizeof(REST_IDLE);
      break;
  }
}

uint16_t pickRestFrameMs(TftExpr expr) {
  switch (expr) {
    case TftExpr::IDLE: return randMs(105, 135);
    case TftExpr::BELL_RINGING: return randMs(80, 100);
    case TftExpr::OFFLINE: return randMs(90, 115);
    case TftExpr::UNLOCKED: return randMs(60, 78);
    case TftExpr::VERIFYING: return 72;
    case TftExpr::ACCESS_DENIED: return randMs(60, 75);
    case TftExpr::INTRUDER: return randMs(62, 78);
    case TftExpr::LOCKOUT:
    default: return 50;
  }
}

}  // namespace

TftUi::TftUi() : tft_() {}

void TftUi::loadTouchCalibration(Preferences &prefs) {
  const char *tcalKey = (TFT_ROTATION == 3) ? "tcal3" : "tcal";
  uint16_t stored[5]{};
  if (prefs.getBytesLength(tcalKey) == sizeof(stored) &&
      prefs.getBytes(tcalKey, stored, sizeof(stored)) == sizeof(stored)) {
    memcpy(calData_, stored, sizeof(calData_));
    calibrated_ = true;
    Serial.printf("[TFT] Kalibrasi sentuh (%s) dimuat dari NVS: [%u, %u, %u, %u, %u]\n",
                  tcalKey, calData_[0], calData_[1], calData_[2], calData_[3], calData_[4]);
  } else {
    calibrated_ = false;
    Serial.printf("[TFT] Kalibrasi NVS (%s) belum ada — memakai preset default (klik INFO -> KALIBRASI)\n", tcalKey);
  }
  tft_.setTouch(calData_);
}

void TftUi::initHeadGeometry() {
  buildDomeHalfW(65, SHELL_RY, shellHalfW4_);
  buildDomeHalfW(57, VISOR_RY, visorHalfW4_);
}

void TftUi::begin(Preferences &prefs) {
  initHeadGeometry();
  tft_.init();
  // Turunkan frame rate ILI9341 ke 70 Hz (standar datasheet, default library 100 Hz memicu kedip VCOM pada bidang biru)
  tft_.startWrite();
  tft_.writecommand(0xB1);
  tft_.writedata(0x00);
  tft_.writedata(0x1B);
  tft_.endWrite();
  tft_.setRotation(TFT_ROTATION);
  tft_.setSwapBytes(true);
  tft_.fillScreen(COL_BG);

  loadTouchCalibration(prefs);

  unsigned long now = millis();
  brain_.lastTickMs = now;
  seedExpressionQueue(TftExpr::IDLE, now);
  loadCurrentIdx(eveTftLookupIdx(0));

  Serial.printf("[TFT] ILI9341 320x240 aktif (rot=%d, swapBytes=1)\n", TFT_ROTATION);
  printDiag();
}

void TftUi::printDiag() {
  uint32_t id04 = tft_.readcommand32(0x04);
  uint32_t idD3 = tft_.readcommand32(0xD3);
  uint32_t st09 = tft_.readcommand32(0x09);
  uint16_t rawZ = tft_.getTouchRawZ();
  Serial.printf("[TFT_DIAG] id04=0x%08lX idD3=0x%08lX st09=0x%08lX touchZ=%u\n",
                static_cast<unsigned long>(id04), static_cast<unsigned long>(idD3),
                static_cast<unsigned long>(st09), static_cast<unsigned>(rawZ));
}

void TftUi::runTouchCalibration(Preferences &prefs) {
  tft_.fillScreen(COL_BG);
  tft_.setTextDatum(MC_DATUM);
  tft_.setTextColor(COL_TEXT_CYAN, COL_BG);
  tft_.drawString("KALIBRASI TOUCH XPT2046", 160, 96, 4);
  tft_.setTextColor(COL_TEXT_MAIN, COL_BG);
  tft_.drawString("Sentuh ujung panah pada 4 sudut", 160, 128, 2);
  delay(400);

  tft_.calibrateTouch(calData_, TFT_CYAN, COL_BG, 15);
  const char *tcalKey = (TFT_ROTATION == 3) ? "tcal3" : "tcal";
  prefs.putBytes(tcalKey, calData_, sizeof(calData_));
  calibrated_ = true;
  tft_.setTouch(calData_);

  Serial.printf("[TFT] Kalibrasi tersimpan ke NVS: [%u, %u, %u, %u, %u]\n",
                calData_[0], calData_[1], calData_[2], calData_[3], calData_[4]);

  tft_.fillScreen(COL_BG);
  tft_.setTextColor(COL_PILL_GREEN, COL_BG);
  tft_.drawString("KALIBRASI OK!", 160, 120, 4);
  tft_.setTextDatum(TL_DATUM);
  delay(650);

  // Paksa gambar ulang layar aktif
  lastScreenRaw_ = 255;
  lastTopHash_ = 0;
  lastCaptionHash_ = 0;
  lastBtnHash_ = 0;
  lastPinSlotHash_ = 0;
  lastPinMsgHash_ = 0;
  lastInfoHash_ = 0;
}

void TftUi::clearQueue() {
  brain_.qHead = 0;
  brain_.qTail = 0;
  brain_.qCount = 0;
}

void TftUi::pushQueue(uint8_t src, uint16_t ms) {
  if (brain_.qCount >= QUEUE_CAP) return;
  brain_.queue[brain_.qTail] = {src, ms};
  brain_.qTail = (brain_.qTail + 1) % QUEUE_CAP;
  ++brain_.qCount;
}

void TftUi::enqueueRange(uint8_t fromSrc, uint8_t toSrc, uint16_t fixedMs, uint16_t randMinMs,
                         uint16_t randMaxMs) {
  int step = (fromSrc <= toSrc) ? 1 : -1;
  for (int v = fromSrc; (step > 0) ? (v <= toSrc) : (v >= toSrc); v += step) {
    uint16_t ms = (randMaxMs > randMinMs) ? randMs(randMinMs, randMaxMs) : fixedMs;
    pushQueue(static_cast<uint8_t>(v), ms);
  }
}

void TftUi::decodeFrame(uint8_t idx, uint8_t *dst) {
  if (idx >= EVE_TFT_FRAME_COUNT) idx = 0;
  EveTftFrameMeta meta{};
  memcpy_P(&meta, &EVE_TFT_FRAMES_META[idx], sizeof(EveTftFrameMeta));

  memset(dst, 0, EVE_PACKED_BYTES);
  constexpr uint16_t totalPixels = EVE_TFT_W * EVE_TFT_H;
  uint16_t pos = 0;

  for (uint16_t i = 0; i < meta.len && pos < totalPixels; ++i) {
    uint8_t b = pgm_read_byte(&EVE_TFT_RLE_BLOB[meta.offset + i]);
    uint8_t val = (b >> 6) & 0x03U;
    uint16_t run = static_cast<uint16_t>((b & 0x3FU) + 1U);
    uint16_t stop = pos + run;
    if (stop > totalPixels) stop = totalPixels;
    if (val != 0) {
      for (uint16_t p = pos; p < stop; ++p) {
        dst[p >> 2] |= static_cast<uint8_t>(val << ((p & 3U) << 1));
      }
    }
    pos = stop;
  }
}

void TftUi::loadCurrentIdx(uint8_t idx) {
  if (idx >= EVE_TFT_FRAME_COUNT) idx = 0;
  EveTftFrameMeta meta{};
  memcpy_P(&meta, &EVE_TFT_FRAMES_META[idx], sizeof(EveTftFrameMeta));
  brain_.curIdx = idx;
  brain_.curDx = meta.dx;
  brain_.curDy = meta.dy;
  brain_.curTiltDeg = static_cast<float>(meta.tiltX10) * 0.1f;
  if (brain_.decodedIdx != idx) {
    decodeFrame(idx, decodedCur_);
    brain_.decodedIdx = idx;
  }
}

void TftUi::seedExpressionQueue(TftExpr expr, unsigned long nowMs) {
  brain_.expr = expr;
  clearQueue();
  brain_.restCycleStep = 0;
  brain_.targetGx = 0.0f;
  brain_.targetGy = 0.0f;
  brain_.targetHx = 0.0f;
  brain_.targetHy = 0.0f;
  brain_.targetHeadTilt = 0.0f;
  brain_.tiltBias = 0.0f;
  brain_.nodOffsetY = 0.0f;
  brain_.nodUntil = 0;
  brain_.bounceStartAt = 0;
  brain_.gazeResetAt = 0;
  brain_.pendingDoubleBlinkAt = 0;
  brain_.microBlinkStart = 0;
  brain_.nextStepAt = nowMs;

  switch (expr) {
    case TftExpr::IDLE:
      pushQueue(0, 105);
      pushQueue(1, 105);
      brain_.nextBehaviorAt = nowMs + randMs(1300, 2800);
      loadCurrentIdx(eveTftLookupIdx(0));
      break;
    case TftExpr::BELL_RINGING:
      enqueueRange(22, 26, 42);
      brain_.bounceStartAt = nowMs;
      brain_.bounceDur = 320;
      brain_.bounceAmp = -3.6f;
      brain_.nextBehaviorAt = nowMs + randMs(1400, 2800);
      brain_.nextSubGazeAt = nowMs + randMs(380, 750);
      loadCurrentIdx(eveTftLookupIdx(22));
      break;
    case TftExpr::OFFLINE:
      pushQueue(45, 85);
      pushQueue(46, 85);
      pushQueue(47, 85);
      brain_.nextBehaviorAt = nowMs + randMs(3200, 5800);
      loadCurrentIdx(eveTftLookupIdx(45));
      break;
    case TftExpr::UNLOCKED:
      enqueueRange(67, 72, 42);
      brain_.bounceStartAt = nowMs;
      brain_.bounceDur = 380;
      brain_.bounceAmp = -4.0f;
      brain_.nextBehaviorAt = nowMs + randMs(900, 1700);
      loadCurrentIdx(eveTftLookupIdx(67));
      break;
    case TftExpr::VERIFYING:
      enqueueRange(89, 93, 72);
      brain_.nextSubGazeAt = nowMs + randMs(300, 650);
      brain_.nextBehaviorAt = nowMs + randMs(1300, 2400);
      loadCurrentIdx(eveTftLookupIdx(89));
      break;
    case TftExpr::ACCESS_DENIED:
      enqueueRange(111, 120, 60);
      brain_.nextBehaviorAt = nowMs + randMs(1800, 3000);
      loadCurrentIdx(eveTftLookupIdx(111));
      break;
    case TftExpr::INTRUDER:
      enqueueRange(134, 144, 55);
      brain_.nextSubGazeAt = nowMs + randMs(400, 800);
      brain_.nextBehaviorAt = nowMs + randMs(1400, 2700);
      loadCurrentIdx(eveTftLookupIdx(134));
      break;
    case TftExpr::LOCKOUT:
    default:
      enqueueRange(145, 150, 50);
      brain_.nextTremorAt = nowMs + randMs(240, 580);
      brain_.lockoutTremorUntil = nowMs + 220;
      loadCurrentIdx(eveTftLookupIdx(145));
      break;
  }
}

void TftUi::startFaceTransition(TftExpr nextExpr, unsigned long nowMs) {
  if (brain_.expr == nextExpr) return;

  const bool fiercePair = (brain_.expr == TftExpr::INTRUDER && nextExpr == TftExpr::LOCKOUT) ||
                          (brain_.expr == TftExpr::LOCKOUT && nextExpr == TftExpr::INTRUDER);
  if (fiercePair) {
    brain_.expr = nextExpr;
    brain_.nextTremorAt = nowMs + randMs(220, 550);
    if (nextExpr == TftExpr::LOCKOUT) brain_.lockoutTremorUntil = nowMs + 220;
    return;
  }

  if (brain_.decodedIdx != brain_.curIdx) {
    loadCurrentIdx(brain_.curIdx);
  }
  memcpy(decodedFrom_, decodedCur_, EVE_PACKED_BYTES);
  trans_.fromIdx = brain_.curIdx;
  trans_.fromDx = brain_.curDx;
  trans_.fromDy = brain_.curDy;
  trans_.fromTiltDeg = brain_.curTiltDeg;
  trans_.fromGx = brain_.gx;
  trans_.fromGy = brain_.gy;
  trans_.active = true;
  trans_.startMs = nowMs;
  trans_.durationMs = 220;

  seedExpressionQueue(nextExpr, nowMs);
}

void TftUi::triggerMicroBehavior(TftExpr expr, unsigned long nowMs) {
  if (expr == TftExpr::IDLE) {
    uint8_t choice = 4;
    for (int tries = 0; tries < 5; ++tries) {
      uint32_t roll = esp_random() % 100UL;
      uint8_t cand = (roll < 36) ? 0 : (roll < 58) ? 1 : (roll < 80) ? 2 : (roll < 92) ? 3 : 4;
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
      brain_.targetGx = sign * randFloat(2.5f, 5.2f);
      brain_.targetGy = randFloat(-1.8f, 1.8f);
      brain_.tiltBias = sign * randFloat(1.5f, 4.0f);
      brain_.gazeResetAt = nowMs + randMs(1100, 2200);
    } else if (choice == 1) {
      brain_.microBlinkStart = nowMs;
      brain_.microBlinkDur = randMs(125, 160);
      brain_.bounceStartAt = nowMs;
      brain_.bounceDur = 260;
      brain_.bounceAmp = 2.0f;
      if ((esp_random() % 100UL) < 30UL) {
        brain_.pendingDoubleBlinkAt = nowMs + randMs(200, 260);
      }
    } else if (choice == 2) {
      brain_.targetGx = 0.0f;
      brain_.targetGy = 0.0f;
      brain_.tiltBias = randFloat(-2.5f, 1.5f);
      brain_.gazeResetAt = 0;
      brain_.bounceStartAt = nowMs;
      brain_.bounceDur = 360;
      brain_.bounceAmp = -2.8f;
      enqueueRange(0, 12, 45);
      enqueueRange(13, 18, 0, 65, 120);
      pushQueue(19, 48);
      enqueueRange(12, 0, 48);
    } else if (choice == 3) {
      float sign = (esp_random() & 1UL) ? 1.0f : -1.0f;
      brain_.targetGx = sign * randFloat(1.2f, 2.8f);
      brain_.targetGy = randFloat(-1.0f, 0.8f);
      brain_.tiltBias = sign * randFloat(5.5f, 8.2f);
      brain_.gazeResetAt = nowMs + randMs(1200, 2100);
    } else {
      brain_.targetGx = randFloat(-0.8f, 0.8f);
      brain_.targetGy = randFloat(-0.5f, 0.5f);
      brain_.tiltBias = randFloat(-2.0f, 2.0f);
    }
    brain_.nextBehaviorAt = nowMs + randMs(1600, 3600);
  } else if (expr == TftExpr::BELL_RINGING) {
    bool dbl = (esp_random() % 100UL) < 40UL;
    enqueueRange(31, dbl ? 42 : 36, 45);
    brain_.bounceStartAt = nowMs;
    brain_.bounceDur = 300;
    brain_.bounceAmp = -3.4f;
    brain_.tiltBias = ((esp_random() & 1UL) ? 1.0f : -1.0f) * randFloat(3.5f, 7.0f);
    brain_.nextBehaviorAt = nowMs + randMs(1400, 2800);
  } else if (expr == TftExpr::OFFLINE) {
    if ((esp_random() % 100UL) < 55UL) {
      enqueueRange(54, 58, 0, 110, 210);
    } else {
      pushQueue(47, 95);
      pushQueue(46, 95);
      pushQueue(47, 95);
      pushQueue(48, 95);
    }
    brain_.nodUntil = nowMs + randMs(850, 1300);
    brain_.nodOffsetY = randFloat(2.5f, 4.0f);
    brain_.tiltBias = ((esp_random() & 1UL) ? 1.0f : -1.0f) * randFloat(2.5f, 5.0f);
    brain_.nextBehaviorAt = nowMs + randMs(3400, 6200);
  } else if (expr == TftExpr::UNLOCKED) {
    enqueueRange(78, 82, 0, 55, 105);
    float sign = (esp_random() & 1UL) ? 1.0f : -1.0f;
    brain_.targetGx = sign * randFloat(1.4f, 2.6f);
    brain_.tiltBias = sign * randFloat(3.0f, 6.0f);
    brain_.bounceStartAt = nowMs;
    brain_.bounceDur = 360;
    brain_.bounceAmp = -3.6f;
    brain_.gazeResetAt = nowMs + randMs(750, 1300);
    brain_.nextBehaviorAt = nowMs + randMs(1200, 2200);
  } else if (expr == TftExpr::VERIFYING) {
    if (esp_random() & 1UL) {
      pushQueue(94, 55);
      pushQueue(95, 55);
      pushQueue(94, 55);
    } else {
      pushQueue(109, 55);
      pushQueue(110, 55);
      pushQueue(109, 55);
    }
    brain_.nextBehaviorAt = nowMs + randMs(1400, 2500);
  } else if (expr == TftExpr::ACCESS_DENIED) {
    enqueueRange(118, 122, 82);
    brain_.targetGx = ((esp_random() & 1UL) ? 1.0f : -1.0f) * randFloat(1.4f, 2.8f);
    brain_.tiltBias = ((esp_random() & 1UL) ? 1.0f : -1.0f) * randFloat(2.5f, 4.5f);
    brain_.gazeResetAt = nowMs + randMs(900, 1400);
    brain_.nextBehaviorAt = nowMs + randMs(1900, 3200);
  } else if (expr == TftExpr::INTRUDER) {
    brain_.microBlinkStart = nowMs;
    brain_.microBlinkDur = 115;
    brain_.tiltBias = ((esp_random() & 1UL) ? 1.0f : -1.0f) * randFloat(3.5f, 6.5f);
    brain_.nextBehaviorAt = nowMs + randMs(1300, 2800);
  }
}

void TftUi::advanceBrain(unsigned long nowMs) {
  float dt = static_cast<float>(nowMs - brain_.lastTickMs) / 1000.0f;
  brain_.lastTickMs = nowMs;
  if (dt < 0.0f || dt > 0.1f) dt = 0.033f;

  const TftExpr expr = brain_.expr;
  const float gazeSpeed = (expr == TftExpr::INTRUDER || expr == TftExpr::LOCKOUT) ? 13.0f : 6.4f;
  const float gK = clampf(dt * gazeSpeed, 0.0f, 1.0f);
  brain_.gx = lerpf(brain_.gx, brain_.targetGx, gK);
  brain_.gy = lerpf(brain_.gy, brain_.targetGy, gK);
  brain_.breathPhase += dt * ((expr == TftExpr::OFFLINE) ? 1.2f : 1.9f);
  if (brain_.breathPhase > 628.318f) brain_.breathPhase -= 628.318f;
  const float bobFreq =
      (expr == TftExpr::UNLOCKED) ? 5.2f : ((expr == TftExpr::OFFLINE) ? 1.15f : 2.1f);
  brain_.headBobPhase += dt * bobFreq;
  if (brain_.headBobPhase > 628.318f) brain_.headBobPhase -= 628.318f;

  if (timeReached(nowMs, brain_.gazeResetAt)) {
    brain_.targetGx = 0.0f;
    brain_.targetGy = 0.0f;
    brain_.tiltBias = 0.0f;
    brain_.gazeResetAt = 0;
  }
  if (timeReached(nowMs, brain_.pendingDoubleBlinkAt)) {
    brain_.microBlinkStart = nowMs;
    brain_.microBlinkDur = 125;
    brain_.pendingDoubleBlinkAt = 0;
  }

  if (expr == TftExpr::BELL_RINGING && timeReached(nowMs, brain_.nextSubGazeAt)) {
    brain_.targetGx = randFloat(-3.4f, 3.4f);
    brain_.targetGy = randFloat(-1.4f, 1.0f);
    brain_.tiltBias = ((brain_.targetGx >= 0.0f) ? 1.0f : -1.0f) * randFloat(2.5f, 6.5f);
    brain_.nextSubGazeAt = nowMs + randMs(620, 1300);
  } else if (expr == TftExpr::VERIFYING && timeReached(nowMs, brain_.nextSubGazeAt)) {
    static constexpr float pts[5] = {-4.8f, -1.6f, 4.8f, 1.6f, 0.0f};
    brain_.targetGx = pts[esp_random() % 5UL] + randFloat(-0.6f, 0.6f);
    brain_.targetGy = randFloat(-0.8f, 0.8f);
    brain_.tiltBias = clampf(brain_.targetGx * 0.6f, -4.0f, 4.0f);
    brain_.nextSubGazeAt = nowMs + randMs(620, 1080);
  } else if (expr == TftExpr::INTRUDER && timeReached(nowMs, brain_.nextSubGazeAt)) {
    static constexpr float dart[3] = {-4.8f, 4.8f, 0.0f};
    brain_.targetGx = dart[esp_random() % 3UL];
    brain_.targetGy = randFloat(-1.1f, 0.8f);
    brain_.tiltBias =
        (brain_.targetGx == 0.0f) ? randFloat(-3.5f, 3.5f) : clampf(brain_.targetGx * 1.1f, -6.0f, 6.0f);
    brain_.nextSubGazeAt = nowMs + randMs(480, 1050);
  } else if (expr == TftExpr::LOCKOUT && timeReached(nowMs, brain_.nextTremorAt)) {
    brain_.lockoutTremorUntil = nowMs + randMs(150, 270);
    brain_.targetGx = randFloat(-3.0f, 3.0f);
    brain_.tiltBias = randFloat(-4.5f, 4.5f);
    brain_.nextTremorAt = nowMs + randMs(300, 740);
  }

  brain_.targetHx = clampf(brain_.gx * 3.0f, -16.0f, 16.0f);
  brain_.targetHy = clampf(brain_.gy * 1.6f, -4.5f, 4.5f);
  brain_.targetHeadTilt = clampf(brain_.gx * 1.5f + brain_.tiltBias, -10.0f, 10.0f);

  float baseHy = 0.0f;
  if (expr == TftExpr::BELL_RINGING) baseHy = -2.8f;
  else if (expr == TftExpr::OFFLINE) baseHy = 3.5f;
  else if (expr == TftExpr::ACCESS_DENIED) baseHy = 2.2f;
  else if (expr == TftExpr::INTRUDER) baseHy = -1.0f;

  const float vidHxTarget = clampf(static_cast<float>(brain_.curDx) * 0.72f, -8.0f, 8.0f);
  const float vidHyTarget = clampf(static_cast<float>(brain_.curDy) * 0.20f, -6.0f, 5.0f);
  const float vK = clampf(dt * 11.0f, 0.0f, 1.0f);
  brain_.smoothVidHx = lerpf(brain_.smoothVidHx, vidHxTarget, vK);
  brain_.smoothVidHy = lerpf(brain_.smoothVidHy, vidHyTarget, vK);
  brain_.smoothVidTilt = lerpf(brain_.smoothVidTilt, brain_.curTiltDeg, vK);

  const float hK =
      clampf(dt * ((expr == TftExpr::INTRUDER || expr == TftExpr::LOCKOUT) ? 11.5f : 6.2f), 0.0f, 1.0f);
  brain_.hx = lerpf(brain_.hx, brain_.targetHx, hK);
  brain_.hy = lerpf(brain_.hy, brain_.targetHy + baseHy, hK);
  brain_.headTilt = lerpf(brain_.headTilt, brain_.targetHeadTilt, hK);

  float targetSx = 1.0f;
  float targetSy = 1.0f;
  if (expr == TftExpr::UNLOCKED) {
    float s = sinf(brain_.headBobPhase * 2.0f);
    targetSy = 1.0f + 0.025f * s;
    targetSx = 1.0f - 0.015f * s;
  } else if (expr == TftExpr::BELL_RINGING && brain_.bounceStartAt > 0 &&
             static_cast<long>(nowMs - brain_.bounceStartAt) < 220L) {
    targetSy = 1.04f;
    targetSx = 0.97f;
  }
  const float sK = clampf(dt * 10.0f, 0.0f, 1.0f);
  brain_.headSx = lerpf(brain_.headSx, targetSx, sK);
  brain_.headSy = lerpf(brain_.headSy, targetSy, sK);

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
      loadCurrentIdx(eveTftLookupIdx(item.src));
      brain_.nextStepAt = nowMs + item.ms;
    } else {
      const uint8_t *restArr = nullptr;
      uint8_t restLen = 0;
      getRestTable(expr, restArr, restLen);
      uint8_t src = restArr[brain_.restCycleStep % restLen];
      brain_.restCycleStep = (brain_.restCycleStep + 1) % restLen;
      loadCurrentIdx(eveTftLookupIdx(src));
      brain_.nextStepAt = nowMs + pickRestFrameMs(expr);
    }
  }
}

void TftUi::blitRobotHeadViewport(const uint8_t *packedBits, float headX, float headY, float angleDeg,
                                  float headSx, float headSy, float headYaw, float eyeCx, float eyeCy,
                                  float eyeSx, float eyeSy, TftExpr expr, unsigned long nowMs) {
  const uint16_t accentCol = getAccentRgb565(expr, nowMs);
  const bool lockoutPulse = (expr == TftExpr::LOCKOUT && ((nowMs / 220UL) % 2UL) == 0);
  const uint16_t visorRimCol = lockoutPulse ? COL_VISOR_LOCK : COL_VISOR_RIM;

  const float rad = angleDeg * 0.017453292f;
  const float cosA = cosf(rad);
  const float sinA = sinf(rad);
  const float invHeadSx = 1.0f / clampf(headSx, 0.85f, 1.15f);
  const float invHeadSy = 1.0f / clampf(headSy, 0.85f, 1.15f);

  // 16.16 fixed-point langkah per piksel layar (lx = (dx*cosA + dy*sinA)/headSx, ly = (-dx*sinA + dy*cosA)/headSy)
  const int32_t dlx_dx = static_cast<int32_t>(cosA * invHeadSx * 65536.0f);
  const int32_t dlx_dy = static_cast<int32_t>(sinA * invHeadSx * 65536.0f);
  const int32_t dly_dx = static_cast<int32_t>(-sinA * invHeadSy * 65536.0f);
  const int32_t dly_dy = static_cast<int32_t>(cosA * invHeadSy * 65536.0f);

  const float startDx = static_cast<float>(VIEW_X) + 0.5f - headX;
  const float startDy0 = static_cast<float>(VIEW_Y) + 0.5f - headY;
  const int32_t lxRow0 = static_cast<int32_t>((startDx * cosA + startDy0 * sinA) * invHeadSx * 65536.0f);
  const int32_t lyRow0 = static_cast<int32_t>((-startDx * sinA + startDy0 * cosA) * invHeadSy * 65536.0f);

  const int32_t yawShift4 = static_cast<int32_t>(lroundf(clampf(headYaw * 0.16f, -2.5f, 2.5f) * 4.0f));
  const int32_t visorOff4 = static_cast<int32_t>(lroundf(clampf(headYaw * 0.056f, -1.0f, 1.0f) * 4.0f));
  const int32_t earShift2 = (yawShift4 >> 1);

  const bool blinkSlit = (eyeSy <= 0.16f);
  const bool useScanline = (eyeSy > 0.55f);
  const float invEyeSx = 1.2f / clampf(eyeSx, 0.5f, 1.4f);
  const float invEyeSy = 1.2f / clampf(eyeSy, 0.15f, 1.4f);
  const int32_t eyeCx_fp = static_cast<int32_t>(eyeCx * 65536.0f);
  const int32_t eyeCy_fp = static_cast<int32_t>(eyeCy * 65536.0f);
  const int32_t dex_dlx = static_cast<int32_t>(invEyeSx * 65536.0f);
  const int32_t dey_dly = static_cast<int32_t>(invEyeSy * 65536.0f);
  const int32_t cyFpBase = (static_cast<int32_t>(EVE_TFT_H) << 15);
  const int32_t cxFpBase = (static_cast<int32_t>(EVE_TFT_W) << 15);

  uint8_t slitMask[EVE_TFT_W]{};
  if (blinkSlit) {
    for (uint8_t c = 0; c < EVE_TFT_W; ++c) {
      for (uint8_t r = 0; r < EVE_TFT_H; ++r) {
        if (getPix2Bit(packedBits, static_cast<uint16_t>(r) * EVE_TFT_W + c) != 0) {
          slitMask[c] = 1;
          break;
        }
      }
    }
  }

  uint16_t lineBuf[VIEW_W];
  tft_.startWrite();
  tft_.setAddrWindow(VIEW_X, VIEW_Y, VIEW_W, VIEW_H);

  for (int16_t vy = 0; vy < VIEW_H; ++vy) {
    const int16_t screenY = VIEW_Y + vy;
    const bool dimLine = useScanline && ((screenY % 3) == 0);
    int32_t lx_fp = lxRow0 + static_cast<int32_t>(vy) * dlx_dy;
    int32_t ly_fp = lyRow0 + static_cast<int32_t>(vy) * dly_dy;

    for (int16_t vx = 0; vx < VIEW_W; ++vx) {
      const int32_t lx4 = (lx_fp + 8192L) >> 14;
      const int32_t ly = (ly_fp + 32768L) >> 16;

      uint16_t outCol = COL_BG;
      if (ly >= -SHELL_RY - 3 && ly <= SHELL_RY) {
        if (ly >= -SHELL_RY && ly <= SHELL_RY) {
          const int16_t syIdx = static_cast<int16_t>(ly + SHELL_RY);
          const uint16_t sHw4 = shellHalfW4_[syIdx];
          const int32_t ax4 = (lx4 < 0) ? -lx4 : lx4;

          if (ax4 <= static_cast<int32_t>(sHw4)) {
            const int16_t vly = static_cast<int16_t>(ly - 1);
            bool inVisor = false;
            if (vly >= -VISOR_RY && vly <= VISOR_RY) {
              const int16_t vyIdx = static_cast<int16_t>(vly + VISOR_RY);
              const uint16_t vHw4 = visorHalfW4_[vyIdx];
              int32_t vlx4 = lx4 - visorOff4;
              if (vlx4 < 0) vlx4 = -vlx4;

              if (vlx4 <= static_cast<int32_t>(vHw4)) {
                inVisor = true;
                const bool onVisorRim =
                    (static_cast<int32_t>(vHw4) - vlx4 <= 7) ||
                    (vyIdx <= 1 || vyIdx >= VISOR_RY * 2 - 1 ||
                     static_cast<int32_t>(visorHalfW4_[vyIdx - 1]) < vlx4 ||
                     static_cast<int32_t>(visorHalfW4_[vyIdx + 1]) < vlx4);
                if (onVisorRim) {
                  outCol = visorRimCol;
                } else if (blinkSlit) {
                  const int32_t dSlit = ly_fp - eyeCy_fp;
                  if (dSlit >= -98304L && dSlit <= 98304L) {
                    const int32_t ex =
                        (cxFpBase + static_cast<int32_t>((static_cast<int64_t>(lx_fp - eyeCx_fp) * dex_dlx) >> 16)) >>
                        16;
                    if (ex >= 0 && ex < EVE_TFT_W && slitMask[ex]) {
                      outCol = (dSlit >= -32768L && dSlit <= 32768L) ? EVE_PAL_CYAN[3] : EVE_PAL_CYAN[2];
                    } else {
                      outCol = COL_VISOR_BG;
                    }
                  } else {
                    outCol = COL_VISOR_BG;
                  }
                } else {
                  const int32_t ex =
                      (cxFpBase + static_cast<int32_t>((static_cast<int64_t>(lx_fp - eyeCx_fp) * dex_dlx) >> 16)) >>
                      16;
                  const int32_t ey =
                      (cyFpBase + static_cast<int32_t>((static_cast<int64_t>(ly_fp - eyeCy_fp) * dey_dly) >> 16)) >>
                      16;
                  if (ex >= 0 && ex < EVE_TFT_W && ey >= 0 && ey < EVE_TFT_H) {
                    const uint8_t pix =
                        getPix2Bit(packedBits, static_cast<uint16_t>(ey) * EVE_TFT_W + static_cast<uint16_t>(ex));
                    if (pix == 0) {
                      outCol = COL_VISOR_BG;
                    } else {
                      const uint16_t c = EVE_PAL_CYAN[pix];
                      outCol = dimLine ? dimRgb565(c) : c;
                    }
                  } else {
                    outCol = COL_VISOR_BG;
                  }
                }
              }
            }

            if (!inVisor) {
              const bool onShellEdge =
                  (static_cast<int32_t>(sHw4) - ax4 <= 6) ||
                  (syIdx <= 1 || syIdx >= SHELL_RY * 2 - 1 ||
                   static_cast<int32_t>(shellHalfW4_[syIdx - 1]) < ax4 ||
                   static_cast<int32_t>(shellHalfW4_[syIdx + 1]) < ax4);
              if (onShellEdge) {
                outCol = COL_SHELL_EDGE;
              } else {
                uint8_t gi = static_cast<uint8_t>((syIdx * 7) / (SHELL_RY * 2));
                if (gi > 7) gi = 7;
                outCol = SHELL_GRAD[gi];
              }
            }
          }
        }

        // Crown pill cap di atas helm (tanpa antena tongkat)
        if (outCol == COL_BG && ly <= -49 && ly >= -54) {
          const int32_t ax4 = (lx4 < 0) ? -lx4 : lx4;
          const int32_t lim4 = (ly == -54 || ly == -49) ? 28 : 36;
          if (ax4 <= lim4) outCol = accentCol;
        }

        // Side headphone ear-cups + strip LED status (dengan 2.5D yaw parallax)
        if (outCol == COL_BG && ly >= -11 && ly <= 19) {
          const int32_t slx4 = lx4 + earShift2;
          const int32_t eax4 = (slx4 < 0) ? -slx4 : slx4;
          if (eax4 >= 232 && eax4 <= 272) {
            const bool roundedCorner = ((ly == -11 || ly == 19) && (eax4 > 264 || eax4 < 240));
            if (!roundedCorner) {
              if (ly >= -5 && ly <= 13 && eax4 >= 260 && eax4 <= 270) {
                outCol = accentCol;
              } else if (eax4 <= 252 && ly >= -8 && ly <= 16) {
                outCol = COL_EAR_MID;
              } else if (eax4 >= 268 || ly == -11 || ly == 19) {
                outCol = COL_EAR_OUT;
              } else {
                outCol = COL_EAR_DARK;
              }
            }
          }
        }
      }

      lineBuf[vx] = outCol;
      lx_fp += dlx_dx;
      ly_fp += dly_dx;
    }
    tft_.pushPixels(lineBuf, VIEW_W);
  }

  tft_.endWrite();
}

void TftUi::drawButton(int16_t x, int16_t y, int16_t w, int16_t h, const char *label,
                       TftTouchEvent ev, uint16_t fillCol, uint16_t strokeCol, uint16_t textCol,
                       uint8_t fontSize, uint8_t radius, bool registerHit) {
  if (registerHit && hitCount_ < MAX_HIT_RECTS && ev != TftTouchEvent::NONE) {
    hitRects_[hitCount_++] = {x, y, w, h, ev};
  }
  const bool pressed = (pressedEv_ == ev && ev != TftTouchEvent::NONE &&
                        static_cast<long>(pressedUntilMs_ - millis()) > 0L);

  tft_.fillRoundRect(x, y, w, h, radius, pressed ? strokeCol : fillCol);
  tft_.drawRoundRect(x, y, w, h, radius, strokeCol);
  tft_.setTextDatum(MC_DATUM);
  tft_.setTextColor(pressed ? COL_BG : textCol, pressed ? strokeCol : fillCol);
  tft_.drawString(label, x + w / 2, y + h / 2, fontSize);
  tft_.setTextDatum(TL_DATUM);
}

void TftUi::drawPinTimerText(int sec) {
  tft_.fillRect(108, 5, 134, 16, COL_BAR);
  tft_.setTextDatum(ML_DATUM);
  tft_.setTextColor(COL_TEXT_SUB, COL_BAR);
  char midTxt[24];
  snprintf(midTxt, sizeof(midTxt), "6 DIGIT | %ds", sec);
  tft_.drawString(midTxt, 108, 13, 1);
  tft_.setTextDatum(TL_DATUM);
}

void TftUi::drawTopBar(const TftUiState &state, bool fullBar, bool registerHit) {
  if (fullBar) {
    tft_.fillRect(0, 0, 320, 26, COL_BAR);
  }

  uint16_t pillCol = state.locked ? COL_PILL_RED : COL_PILL_GREEN;
  char pillTxt[20];
  if (state.screen == TftScreen::SYSTEM_INFO) {
    pillCol = COL_PILL_PURPLE;
    snprintf(pillTxt, sizeof(pillTxt), "INFO SISTEM");
  } else if (state.screen == TftScreen::PIN_ENTRY) {
    pillCol = COL_PILL_BLUE;
    snprintf(pillTxt, sizeof(pillTxt), "INPUT PIN");
  } else if (state.lockoutSec > 0 || state.expr == TftExpr::LOCKOUT) {
    pillCol = COL_PILL_RED;
    snprintf(pillTxt, sizeof(pillTxt), "LOCKOUT %ds", state.lockoutSec);
  } else if (!state.locked) {
    snprintf(pillTxt, sizeof(pillTxt), "TERBUKA %ds", state.unlockRemainingSec);
  } else {
    snprintf(pillTxt, sizeof(pillTxt), "TERKUNCI");
  }

  tft_.fillRoundRect(8, 4, 92, 18, 4, pillCol);
  tft_.setTextDatum(MC_DATUM);
  tft_.setTextColor(COL_TEXT_MAIN, pillCol);
  tft_.drawString(pillTxt, 54, 13, 1);

  tft_.setTextDatum(ML_DATUM);
  tft_.setTextColor(COL_TEXT_SUB, COL_BAR);
  char midTxt[24];
  if (state.screen == TftScreen::PIN_ENTRY) {
    if (fullBar) {
      drawButton(248, 4, 64, 18, "BATAL", TftTouchEvent::PIN_CANCEL, COL_BTN_RED_FILL,
                 COL_BTN_RED_EDGE, COL_TEXT_RED, 1, 4, registerHit);
    }
    drawPinTimerText(state.pinTimeoutRemSec);
  } else {
    if (!fullBar) {
      tft_.fillRect(104, 4, 160, 18, COL_BAR);
    }
    snprintf(midTxt, sizeof(midTxt), "W:%s S:%s C:%s", state.wifiOk ? "OK" : "--",
             state.mqttOk ? "OK" : "--", state.camOnline ? "OK" : "--");
    tft_.drawString(midTxt, 108, 13, 1);
    if (state.screen != TftScreen::SYSTEM_INFO) {
      const bool infoPressed =
          (pressedEv_ == TftTouchEvent::INFO_TOGGLE && pressedUntilMs_ != 0 &&
           static_cast<long>(pressedUntilMs_ - state.nowMs) > 0L);
      if (fullBar || infoPressed != lastInfoBtnPressed_) {
        drawButton(270, 4, 42, 18, "INFO", TftTouchEvent::INFO_TOGGLE, COL_BTN_INFO_FILL,
                   COL_BTN_INFO_EDGE, COL_TEXT_MAIN, 1, 4, registerHit);
        lastInfoBtnPressed_ = infoPressed;
      }
    }
  }
  tft_.setTextDatum(TL_DATUM);
}

void TftUi::drawFaceCaptionAndBar(const TftUiState &state) {
  tft_.fillRect(10, 155, 300, 23, COL_BG);
  tft_.setTextDatum(MC_DATUM);

  if (state.expr == TftExpr::VERIFYING) {
    char msg[36];
    snprintf(msg, sizeof(msg), "Verifikasi: %.14s (%d%%)",
             state.faceLabel[0] ? state.faceLabel : "Wajah", state.faceProgressPct);
    tft_.setTextColor(COL_TEXT_MAIN, COL_BG);
    tft_.drawString(msg, 160, 161, 2);
    tft_.drawRect(50, 170, 220, 7, COL_BTN_CYAN_EDGE);
    int16_t fw = static_cast<int16_t>(constrain(state.faceProgressPct, 0, 100) * 216 / 100);
    if (fw > 0) tft_.fillRect(52, 172, fw, 3, COL_BTN_CYAN_EDGE);
  } else {
    char cap[40];
    switch (state.expr) {
      case TftExpr::UNLOCKED:
        snprintf(cap, sizeof(cap), "Pintu Terbuka (%d dtk)", state.unlockRemainingSec);
        break;
      case TftExpr::INTRUDER:
        snprintf(cap, sizeof(cap), "Peringatan: Wajah Asing!");
        break;
      case TftExpr::BELL_RINGING:
        snprintf(cap, sizeof(cap), "Bel Berbunyi - Menunggu...");
        break;
      case TftExpr::ACCESS_DENIED:
        snprintf(cap, sizeof(cap), "Akses Ditolak Pemilik");
        break;
      case TftExpr::LOCKOUT:
        snprintf(cap, sizeof(cap), "Terkunci Sementara (%d dtk)", state.lockoutSec);
        break;
      case TftExpr::OFFLINE:
        snprintf(cap, sizeof(cap), "Mode Offline (PIN NVS Aktif)");
        break;
      case TftExpr::IDLE:
      default:
        snprintf(cap, sizeof(cap), "Siaga - Sentuh [PIN] atau [BEL]");
        break;
    }
    tft_.setTextColor(COL_TEXT_MAIN, COL_BG);
    tft_.drawString(cap, 160, 166, 2);
  }
  tft_.setTextDatum(TL_DATUM);
}

void TftUi::drawFaceButtons(const TftUiState &state, bool registerHit) {
  if (!state.locked) {
    drawButton(14, 184, 140, 44, "[ KUNCI ]", TftTouchEvent::LOCK_NOW, COL_BTN_RED_FILL,
               COL_BTN_RED_EDGE, COL_TEXT_RED, 2, 8, registerHit);
  } else if (state.lockoutSec > 0) {
    char lbl[20];
    snprintf(lbl, sizeof(lbl), "LOCKOUT %ds", state.lockoutSec);
    drawButton(14, 184, 140, 44, lbl, TftTouchEvent::LOCKED_OUT_TAP, COL_BTN_MUTED_FILL,
               COL_BTN_MUTED_EDGE, COL_TEXT_SUB, 2, 8, registerHit);
  } else {
    drawButton(14, 184, 140, 44, "[ PIN ]", TftTouchEvent::PIN_OPEN, COL_BTN_CYAN_FILL,
               COL_BTN_CYAN_EDGE, COL_TEXT_MAIN, 2, 8, registerHit);
  }

  drawButton(166, 184, 140, 44, "[ BEL ]", TftTouchEvent::BELL, COL_BTN_AMBER_FILL,
             COL_BTN_AMBER_EDGE, COL_TEXT_MAIN, 2, 8, registerHit);
}

void TftUi::rebuildFaceHitRects(const TftUiState &state) {
  hitCount_ = 0;
  hitRects_[hitCount_++] = {270, 4, 42, 18, TftTouchEvent::INFO_TOGGLE};
  TftTouchEvent leftEv = !state.locked ? TftTouchEvent::LOCK_NOW
                                       : ((state.lockoutSec > 0) ? TftTouchEvent::LOCKED_OUT_TAP
                                                                 : TftTouchEvent::PIN_OPEN);
  hitRects_[hitCount_++] = {14, 184, 140, 44, leftEv};
  hitRects_[hitCount_++] = {166, 184, 140, 44, TftTouchEvent::BELL};
}

void TftUi::drawPinScreen(const TftUiState &state, bool fullRedraw, uint32_t slotHash,
                          uint32_t msgHash, bool rebuildKeypad, TftTouchEvent prevPress,
                          TftTouchEvent curPress) {
  if (fullRedraw || slotHash != lastPinSlotHash_) {
    lastPinSlotHash_ = slotHash;
    const int16_t startX = 26, boxW = 38, boxH = 28, gap = 8, by = 32;
    for (uint8_t i = 0; i < 6; ++i) {
      int16_t x = startX + static_cast<int16_t>(i) * (boxW + gap);
      uint16_t edge = (i < state.pinLen) ? COL_BTN_CYAN_EDGE : COL_BTN_MUTED_EDGE;
      tft_.fillRoundRect(x, by, boxW, boxH, 5, COL_BAR);
      tft_.drawRoundRect(x, by, boxW, boxH, 5, edge);

      char ch[2] = {'_', '\0'};
      if (i < state.pinLen) {
        ch[0] = (i == state.pinLen - 1 && state.pinLastChar != '\0') ? state.pinLastChar : '*';
      }
      tft_.setTextDatum(MC_DATUM);
      tft_.setTextColor(COL_TEXT_MAIN, COL_BAR);
      tft_.drawString(ch, x + boxW / 2, by + boxH / 2 + 1, 4);
    }
    tft_.setTextDatum(TL_DATUM);
  }

  if (fullRedraw || msgHash != lastPinMsgHash_) {
    lastPinMsgHash_ = msgHash;
    tft_.fillRect(10, 62, 300, 18, COL_BG);
    tft_.setTextDatum(MC_DATUM);
    if (state.pinFeedback[0] != '\0') {
      tft_.setTextColor(COL_TEXT_RED, COL_BG);
      tft_.drawString(state.pinFeedback, 160, 71, 2);
    } else {
      char note[36];
      snprintf(note, sizeof(note), "Masukkan PIN (%u percobaan tersisa)", state.pinAttemptsLeft);
      tft_.setTextColor(COL_TEXT_SUB, COL_BG);
      tft_.drawString(note, 160, 71, 2);
    }
    tft_.setTextDatum(TL_DATUM);
  }

  const bool pressChanged = (prevPress != curPress);
  if (fullRedraw || rebuildKeypad || pressChanged) {
    static const char *const LABELS[4][3] = {
        {"1", "2", "3"},
        {"4", "5", "6"},
        {"7", "8", "9"},
        {"CLR", "0", "OK"},
    };
    static constexpr TftTouchEvent EVENTS[4][3] = {
        {TftTouchEvent::DIGIT_1, TftTouchEvent::DIGIT_2, TftTouchEvent::DIGIT_3},
        {TftTouchEvent::DIGIT_4, TftTouchEvent::DIGIT_5, TftTouchEvent::DIGIT_6},
        {TftTouchEvent::DIGIT_7, TftTouchEvent::DIGIT_8, TftTouchEvent::DIGIT_9},
        {TftTouchEvent::PIN_CLR, TftTouchEvent::DIGIT_0, TftTouchEvent::PIN_OK},
    };
    const int16_t kx0 = 12, colW = 92, gapX = 10, ky0 = 82, rowH = 33, gapY = 5;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 3; ++c) {
        TftTouchEvent ev = EVENTS[r][c];
        // Saat tidak rebuild penuh, hanya gambar ulang 1-2 tombol yang status tekannya berubah
        if (!fullRedraw && !rebuildKeypad && ev != prevPress && ev != curPress) {
          continue;
        }
        int16_t bx = kx0 + c * (colW + gapX);
        int16_t by = ky0 + r * (rowH + gapY);
        uint16_t fill = COL_BTN_CYAN_FILL, edge = COL_BTN_CYAN_EDGE, txt = COL_TEXT_MAIN;
        if (ev == TftTouchEvent::PIN_CLR) {
          fill = COL_BTN_RED_FILL;
          edge = COL_BTN_RED_EDGE;
          txt = COL_TEXT_RED;
        } else if (ev == TftTouchEvent::PIN_OK) {
          fill = COL_BTN_GREEN_FILL;
          edge = COL_BTN_GREEN_EDGE;
        }
        drawButton(bx, by, colW, rowH, LABELS[r][c], ev, fill, edge, txt, 2, 6,
                   fullRedraw || rebuildKeypad);
      }
    }
  }
}

void TftUi::drawInfoScreen(const TftUiState &state, bool fullRedraw, uint32_t bodyHash,
                           bool btnChanged) {
  if (fullRedraw || bodyHash != lastInfoHash_) {
    lastInfoHash_ = bodyHash;
    tft_.fillRect(10, 32, 300, 148, COL_BG);
    tft_.setTextColor(COL_TEXT_CYAN, COL_BG);
    tft_.drawString("SYSTEM INFO (ILI9341 320x240)", 16, 40, 2);

    tft_.setTextColor(COL_TEXT_MAIN, COL_BG);
    char line[44];
    snprintf(line, sizeof(line), "IP      : %.19s", state.ipStr);
    tft_.drawString(line, 16, 66, 2);

    snprintf(line, sizeof(line), "Link    : %s / %s", state.wifiOk ? "OK" : "OFF",
             state.mqttOk ? "WG OK" : "--");
    tft_.drawString(line, 16, 88, 2);

    snprintf(line, sizeof(line), "NVS PIN : %s", state.offlinePinReady ? "Salted SHA-256" : "--");
    tft_.drawString(line, 16, 110, 2);

    snprintf(line, sizeof(line), "Kamera  : %s", state.camOnline ? "ESP32-CAM Online" : "Offline");
    tft_.drawString(line, 16, 132, 2);

    snprintf(line, sizeof(line), "Touch   : %s", calibrated_ ? "Kalibrasi NVS OK" : "Default Preset");
    tft_.drawString(line, 16, 154, 2);
  }

  if (fullRedraw || btnChanged) {
    drawButton(14, 188, 140, 40, "[ KALIBRASI ]", TftTouchEvent::CALIBRATE, COL_BTN_AMBER_FILL,
               COL_BTN_AMBER_EDGE, COL_TEXT_MAIN, 2, 8);
    drawButton(166, 188, 140, 40, "[ TUTUP ]", TftTouchEvent::INFO_TOGGLE, COL_BTN_CYAN_FILL,
               COL_BTN_CYAN_EDGE, COL_TEXT_MAIN, 2, 8);
  }
}

void TftUi::render(const TftUiState &state, bool force) {
  const unsigned long now = state.nowMs;
  const bool screenChanged = force || (static_cast<uint8_t>(state.screen) != lastScreenRaw_);
  if (screenChanged) {
    lastScreenRaw_ = static_cast<uint8_t>(state.screen);
    lastTopHash_ = 0;
    lastCaptionHash_ = 0;
    lastBtnHash_ = 0;
    lastPinSlotHash_ = 0;
    lastPinMsgHash_ = 0;
    lastInfoHash_ = 0;
    lastPinTimerSec_ = 255;
    lastPinPressedEv_ = TftTouchEvent::NONE;
    lastInfoBtnPressed_ = false;
    pressedEv_ = TftTouchEvent::NONE;
    pressedUntilMs_ = 0;
    tft_.fillScreen(COL_BG);
  }

  const bool pressActive =
      (pressedEv_ != TftTouchEvent::NONE && static_cast<long>(pressedUntilMs_ - now) > 0L);
  const TftTouchEvent activePress = pressActive ? pressedEv_ : TftTouchEvent::NONE;

  // Hitung hash tiap region untuk menghindari flicker redraw penuh
  uint32_t topH = 2166136261UL;
  topH = fnvStep(topH, static_cast<uint8_t>(state.screen));
  topH = fnvStep(topH, state.locked ? 1 : 0);
  topH = fnvStep(topH, state.wifiOk ? 1 : 0);
  topH = fnvStep(topH, state.mqttOk ? 1 : 0);
  topH = fnvStep(topH, state.camOnline ? 1 : 0);
  topH = fnvStep(topH, !state.locked ? static_cast<uint8_t>(state.unlockRemainingSec) : 0);
  topH = fnvStep(topH, static_cast<uint8_t>(state.lockoutSec));
  topH = fnvStep(topH, (activePress == TftTouchEvent::INFO_TOGGLE || activePress == TftTouchEvent::PIN_CANCEL)
                           ? static_cast<uint8_t>(activePress)
                           : 0);

  uint32_t btnH = 2166136261UL;
  btnH = fnvStep(btnH, static_cast<uint8_t>(state.screen));
  btnH = fnvStep(btnH, state.locked ? 1 : 0);
  btnH = fnvStep(btnH, static_cast<uint8_t>(state.lockoutSec > 0 ? state.lockoutSec : 0));
  btnH = fnvStep(btnH, (state.screen == TftScreen::PIN_ENTRY) ? 0 : static_cast<uint8_t>(activePress));

  // Rebuild hitRects_ dengan koordinat bersih setiap kali chrome digambar ulang
  const bool needTopDraw = screenChanged || (topH != lastTopHash_);
  const bool needBtnDraw = screenChanged || (btnH != lastBtnHash_);

  if (state.screen == TftScreen::FACE) {
    if (needTopDraw) {
      drawTopBar(state, screenChanged, false);
      lastTopHash_ = topH;
    }
    if (needBtnDraw) {
      drawFaceButtons(state, false);
      lastBtnHash_ = btnH;
    }
    if (needTopDraw || needBtnDraw) {
      rebuildFaceHitRects(state);
    }

    if (brain_.expr != state.expr) {
      startFaceTransition(state.expr, now);
    }

    if (screenChanged || (now - lastFaceDrawMs_) >= FACE_RENDER_INTERVAL_MS) {
      lastFaceDrawMs_ = now;
      advanceBrain(now);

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

      const float breathY =
          sinf(brain_.breathPhase) * ((brain_.expr == TftExpr::OFFLINE) ? 1.0f : 0.7f);
      const uint8_t *spriteBits = decodedCur_;
      float effGx = brain_.gx;
      float effGy = brain_.gy + breathY;
      float scaleX = 1.0f;
      float scaleY = microScaleY;

      if (trans_.active) {
        float u = static_cast<float>(now - trans_.startMs) / static_cast<float>(trans_.durationMs);
        if (u < 0.44f) {
          float p = easeInCubic(u / 0.44f);
          spriteBits = decodedFrom_;
          effGx = lerpf(trans_.fromGx, 0.0f, p);
          effGy = lerpf(trans_.fromGy, 0.0f, p) + breathY * (1.0f - p);
          scaleX = 1.0f + 0.06f * p;
          scaleY = clampf(1.0f - 0.92f * p, 0.08f, 1.0f);
        } else if (u < 0.54f) {
          spriteBits = decodedFrom_;
          effGx = 0.0f;
          effGy = 0.0f;
          scaleX = 1.06f;
          scaleY = 0.08f;
        } else if (u < 1.0f) {
          float p = (u - 0.54f) / 0.46f;
          spriteBits = decodedCur_;
          effGx = brain_.gx * p;
          effGy = (brain_.gy + breathY) * p;
          scaleX = lerpf(1.06f, 1.0f, clampf(p, 0.0f, 1.0f));
          scaleY = clampf(0.08f + 0.92f * easeOutBack(p), 0.08f, 1.08f);
        } else {
          trans_.active = false;
        }
      }

      const float bobSin = sinf(brain_.headBobPhase);
      const float breathHeadX =
          (brain_.expr == TftExpr::UNLOCKED)
              ? bobSin * 3.5f
              : ((brain_.expr == TftExpr::OFFLINE) ? bobSin * 1.8f : sinf(brain_.headBobPhase * 0.65f) * 1.8f);
      const float breathHeadY =
          (brain_.expr == TftExpr::UNLOCKED)
              ? -fabsf(sinf(brain_.headBobPhase)) * 3.0f
              : ((brain_.expr == TftExpr::ACCESS_DENIED)
                     ? sinf(brain_.headBobPhase * 2.2f) * 1.4f
                     : sinf(brain_.breathPhase) * ((brain_.expr == TftExpr::OFFLINE) ? 2.2f : 1.8f));
      const float swayTilt = (brain_.expr == TftExpr::UNLOCKED)
                                 ? bobSin * 4.2f
                                 : ((brain_.expr == TftExpr::OFFLINE) ? sinf(brain_.headBobPhase * 0.85f) * 3.8f : 0.0f);
      float nodY = 0.0f;
      if (brain_.nodUntil > now) {
        float np = 1.0f - static_cast<float>(brain_.nodUntil - now) / 1050.0f;
        nodY = brain_.nodOffsetY * sinf(clampf(np, 0.0f, 1.0f) * 3.1415926f);
      }
      float bounceY = 0.0f;
      if (brain_.bounceStartAt > 0) {
        float bp = static_cast<float>(now - brain_.bounceStartAt) / static_cast<float>(brain_.bounceDur);
        if (bp < 1.0f) bounceY = brain_.bounceAmp * sinf(bp * 3.1415926f);
        else brain_.bounceStartAt = 0;
      }

      float shakeX = 0.0f;
      float shakeTilt = 0.0f;
      if (state.expr == TftExpr::LOCKOUT &&
          static_cast<long>(brain_.lockoutTremorUntil - now) > 0L) {
        const float dir = (((now / 50UL) % 2UL) == 0) ? -1.0f : 1.0f;
        shakeX = dir * 3.5f;
        shakeTilt = dir * 2.5f;
      }

      const float headX =
          160.0f + clampf(brain_.smoothVidHx + brain_.hx + breathHeadX + shakeX, -24.0f, 24.0f);
      const float headY =
          90.0f + clampf(brain_.smoothVidHy + brain_.hy + breathHeadY + nodY + bounceY, -8.0f, 7.0f);
      const float angleDeg =
          clampf(brain_.smoothVidTilt + brain_.headTilt + swayTilt + shakeTilt, -13.0f, 13.0f);

      const float yawShift = clampf(brain_.hx * 0.16f, -2.5f, 2.5f);
      const float eyeCx = clampf(effGx * 1.8f, -7.0f, 7.0f) + yawShift * 0.55f;
      const float eyeCy = 1.0f + clampf(effGy * 1.2f, -5.0f, 5.0f);

      blitRobotHeadViewport(spriteBits, headX, headY, angleDeg, brain_.headSx, brain_.headSy,
                            brain_.hx, eyeCx, eyeCy, scaleX, scaleY, state.expr, now);
    }

    uint32_t capH = 2166136261UL;
    capH = fnvStep(capH, static_cast<uint8_t>(state.expr));
    capH = fnvStep(capH, static_cast<uint8_t>(state.faceProgressPct));
    capH = fnvStep(capH, static_cast<uint8_t>(state.unlockRemainingSec));
    capH = fnvStep(capH, static_cast<uint8_t>(state.lockoutSec));
    capH = fnvStr(capH, state.faceLabel);
    if (screenChanged || capH != lastCaptionHash_) {
      lastCaptionHash_ = capH;
      drawFaceCaptionAndBar(state);
    }
    return;
  }

  // Background animasi tetap melangkah halus jika kembali ke layar FACE
  if (brain_.expr != state.expr) {
    startFaceTransition(state.expr, now);
  }

  if (state.screen == TftScreen::PIN_ENTRY) {
    uint32_t slotH = 2166136261UL;
    slotH = fnvStep(slotH, state.pinLen);
    slotH = fnvStep(slotH, static_cast<uint8_t>(state.pinLastChar));

    uint32_t msgH = 2166136261UL;
    msgH = fnvStep(msgH, state.pinAttemptsLeft);
    msgH = fnvStr(msgH, state.pinFeedback);

    const bool needRebuildHits = screenChanged || needTopDraw || needBtnDraw;
    if (needRebuildHits) {
      hitCount_ = 0;
      drawTopBar(state, true);
      lastTopHash_ = topH;
      lastPinTimerSec_ = static_cast<uint8_t>(state.pinTimeoutRemSec);
    } else if (static_cast<uint8_t>(state.pinTimeoutRemSec) != lastPinTimerSec_) {
      lastPinTimerSec_ = static_cast<uint8_t>(state.pinTimeoutRemSec);
      drawPinTimerText(state.pinTimeoutRemSec);
    }
    drawPinScreen(state, screenChanged, slotH, msgH, needRebuildHits, lastPinPressedEv_, activePress);
    lastPinPressedEv_ = activePress;
    if (needRebuildHits) lastBtnHash_ = btnH;
    return;
  }

  // TftScreen::SYSTEM_INFO
  uint32_t infoH = 2166136261UL;
  infoH = fnvStep(infoH, state.wifiOk ? 1 : 0);
  infoH = fnvStep(infoH, state.mqttOk ? 1 : 0);
  infoH = fnvStep(infoH, state.camOnline ? 1 : 0);
  infoH = fnvStep(infoH, state.offlinePinReady ? 1 : 0);
  infoH = fnvStep(infoH, calibrated_ ? 1 : 0);
  infoH = fnvStr(infoH, state.ipStr);

  const bool needRebuildHits = needTopDraw || needBtnDraw;
  if (needRebuildHits) {
    hitCount_ = 0;
    drawTopBar(state, true);
    lastTopHash_ = topH;
  }
  drawInfoScreen(state, screenChanged, infoH, needRebuildHits);
  if (needRebuildHits) lastBtnHash_ = btnH;
}

TftTouchEvent TftUi::pollTouch(unsigned long nowMs) {
  if ((nowMs - lastTouchPollMs_) < TOUCH_POLL_INTERVAL_MS) {
    return TftTouchEvent::NONE;
  }
  lastTouchPollMs_ = nowMs;

  if (tft_.getTouchRawZ() < TOUCH_Z_THRESHOLD) {
    touchWasDown_ = false;
    return TftTouchEvent::NONE;
  }

  uint16_t tx = 0, ty = 0;
  bool down = tft_.getTouch(&tx, &ty, TOUCH_Z_THRESHOLD);
  if (!down) {
    touchWasDown_ = false;
    return TftTouchEvent::NONE;
  }
  if (touchWasDown_ || (nowMs - lastTouchFireMs_) < TOUCH_DEBOUNCE_MS) {
    return TftTouchEvent::NONE;
  }
  touchWasDown_ = true;
  lastTouchFireMs_ = nowMs;

  const int16_t ix = static_cast<int16_t>(tx);
  const int16_t iy = static_cast<int16_t>(ty);
  for (int i = static_cast<int>(hitCount_) - 1; i >= 0; --i) {
    const HitRect &r = hitRects_[i];
    // Toleransi ±4px agar jari di layar sentuh resistif 2,4" tetap akurat
    if (ix >= (r.x - 4) && ix <= (r.x + r.w + 4) && iy >= (r.y - 4) && iy <= (r.y + r.h + 4)) {
      pressedEv_ = r.ev;
      pressedUntilMs_ = nowMs + 130UL;
      return r.ev;
    }
  }
  return TftTouchEvent::NONE;
}

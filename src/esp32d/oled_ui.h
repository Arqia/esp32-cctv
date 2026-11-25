#pragma once

#include <Arduino.h>
#include <U8g2lib.h>

#include "eve_frames_rle.h"

// Ubah ke 1 jika modul OLED 1,3" memakai chip SH1106; 0 untuk 0,96" SSD1306
#ifndef OLED_DRIVER_SH1106
#define OLED_DRIVER_SH1106 0
#endif

// Alamat I2C utama OLED (7-bit). Sistem otomatis mencoba fallback 0x3C <-> 0x3D saat boot
#ifndef OLED_I2C_ADDR
#define OLED_I2C_ADDR 0x3C
#endif

enum class OledScreen : uint8_t {
  FACE,
  PIN_ENTRY,
  SYSTEM_INFO,
};

enum class OledExpr : uint8_t {
  IDLE,
  VERIFYING,
  UNLOCKED,
  INTRUDER,
  BELL_RINGING,
  ACCESS_DENIED,
  LOCKOUT,
  OFFLINE,
};

struct OledUiState {
  OledScreen screen = OledScreen::FACE;
  OledExpr expr = OledExpr::IDLE;
  bool locked = true;
  bool alarm = false;
  bool wifiOk = false;
  bool mqttOk = false;
  bool camOnline = false;
  bool offlinePinReady = false;
  int unlockRemainingSec = 0;
  int lockoutSec = 0;
  int faceProgressPct = 0;
  char faceLabel[24] = "";
  char ipStr[20] = "-";
  uint8_t pinLen = 0;
  char pinLastChar = '\0';
  uint8_t pinAttemptsLeft = 3;
  char pinFeedback[24] = "";
  unsigned long nowMs = 0;
};

#if OLED_DRIVER_SH1106
using OledU8g2Display = U8G2_SH1106_128X64_NONAME_F_HW_I2C;
#else
using OledU8g2Display = U8G2_SSD1306_128X64_NONAME_F_HW_I2C;
#endif

class OledUi {
public:
  OledUi();

  bool begin(uint8_t sdaPin, uint8_t sclPin);
  void render(const OledUiState &state, bool force = false);

  bool isReady() const { return ready_; }
  uint8_t detectedAddress() const { return addr_; }
  const char *driverName() const { return OLED_DRIVER_SH1106 ? "SH1106" : "SSD1306"; }

private:
  static constexpr uint16_t EVE_PIXELS = EVE_OLED_W * EVE_OLED_H;
  static constexpr uint8_t QUEUE_CAP = 48;

  struct QueueItem {
    uint8_t src;
    uint16_t ms;
  };

  struct TransitionState {
    bool active = false;
    unsigned long startMs = 0;
    uint16_t durationMs = 220;
    uint8_t fromIdx = 0;
    int8_t fromDx = 0;
    int8_t fromDy = 0;
    float fromGx = 0.0f;
    float fromGy = 0.0f;
  };

  struct BrainState {
    OledExpr expr = OledExpr::IDLE;
    uint8_t curIdx = 0;
    uint8_t decodedIdx = 255;
    int8_t curDx = 0;
    int8_t curDy = 0;
    QueueItem queue[QUEUE_CAP]{};
    uint8_t qHead = 0;
    uint8_t qTail = 0;
    uint8_t qCount = 0;
    unsigned long nextStepAt = 0;
    uint8_t restCycleStep = 0;
    float gx = 0.0f;
    float gy = 0.0f;
    float targetGx = 0.0f;
    float targetGy = 0.0f;
    unsigned long gazeResetAt = 0;
    float breathPhase = 0.0f;
    unsigned long nextBehaviorAt = 0;
    unsigned long nextSubGazeAt = 0;
    uint8_t lastBehavior = 255;
    uint8_t repeatBehaviorCount = 0;
    unsigned long microBlinkStart = 0;
    uint16_t microBlinkDur = 140;
    unsigned long pendingDoubleBlinkAt = 0;
    unsigned long lockoutTremorUntil = 0;
    unsigned long nextTremorAt = 0;
    unsigned long lastTickMs = 0;
  };

  void clearQueue();
  void pushQueue(uint8_t src, uint16_t ms);
  void enqueueRange(uint8_t fromSrc, uint8_t toSrc, uint16_t fixedMs, uint16_t randMinMs = 0,
                    uint16_t randMaxMs = 0);
  void decodeFrame(uint8_t idx, uint8_t *dst);
  void loadCurrentIdx(uint8_t idx);
  void startFaceTransition(OledExpr nextExpr, unsigned long nowMs);
  void seedExpressionQueue(OledExpr expr, unsigned long nowMs);
  void triggerMicroBehavior(OledExpr expr, unsigned long nowMs);
  void advanceBrain(unsigned long nowMs);

  void blitEveSprite(const uint8_t *bits, int16_t ox, int16_t oy, int16_t yMin, int16_t yMax,
                     float scaleX, float scaleY);

  void drawTopBar(const OledUiState &state);
  void drawRobotFace(const OledUiState &state);
  void drawPinScreen(const OledUiState &state);
  void drawInfoScreen(const OledUiState &state);
  void drawCenteredText(int16_t baselineY, const char *text);

  OledU8g2Display u8g2_;
  bool ready_ = false;
  uint8_t addr_ = OLED_I2C_ADDR;
  unsigned long lastDrawMs_ = 0;
  uint32_t lastStaticHash_ = 0;

  TransitionState trans_;
  BrainState brain_;
  uint8_t decodedCur_[EVE_PIXELS]{};
  uint8_t decodedFrom_[EVE_PIXELS]{};
};

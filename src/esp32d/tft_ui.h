#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <TFT_eSPI.h>

#include "eve_tft_rle.h"

// Orientasi layar ILI9341 320x240 Landscape (1 = normal, 3 = terbalik 180 derajat)
#ifndef TFT_ROTATION
#define TFT_ROTATION 3
#endif

enum class TftScreen : uint8_t {
  FACE,
  PIN_ENTRY,
  SYSTEM_INFO,
};

enum class TftExpr : uint8_t {
  IDLE,
  VERIFYING,
  UNLOCKED,
  INTRUDER,
  BELL_RINGING,
  ACCESS_DENIED,
  LOCKOUT,
  OFFLINE,
};

enum class TftTouchEvent : uint8_t {
  NONE = 0,
  DIGIT_0,
  DIGIT_1,
  DIGIT_2,
  DIGIT_3,
  DIGIT_4,
  DIGIT_5,
  DIGIT_6,
  DIGIT_7,
  DIGIT_8,
  DIGIT_9,
  PIN_OPEN,
  PIN_OK,
  PIN_CLR,
  PIN_CANCEL,
  BELL,
  LOCK_NOW,
  INFO_TOGGLE,
  CALIBRATE,
  LOCKED_OUT_TAP,
};

struct TftUiState {
  TftScreen screen = TftScreen::FACE;
  TftExpr expr = TftExpr::IDLE;
  bool locked = true;
  bool alarm = false;
  bool wifiOk = false;
  bool mqttOk = false;
  bool camOnline = false;
  bool offlinePinReady = false;
  int unlockRemainingSec = 0;
  int lockoutSec = 0;
  int faceProgressPct = 0;
  int pinTimeoutRemSec = 15;
  char faceLabel[24] = "";
  char ipStr[20] = "-";
  uint8_t pinLen = 0;
  char pinLastChar = '\0';
  uint8_t pinAttemptsLeft = 3;
  char pinFeedback[24] = "";
  unsigned long nowMs = 0;
};

class TftUi {
public:
  TftUi();

  void begin(Preferences &prefs);
  void render(const TftUiState &state, bool force = false);
  TftTouchEvent pollTouch(unsigned long nowMs);
  void runTouchCalibration(Preferences &prefs);
  void printDiag();

  bool isCalibrated() const { return calibrated_; }

private:
  static constexpr uint16_t EVE_PACKED_BYTES = (EVE_TFT_W * EVE_TFT_H + 3) / 4;  // 2,520 B
  static constexpr uint8_t QUEUE_CAP = 48;
  static constexpr uint8_t MAX_HIT_RECTS = 16;

  static constexpr int16_t VIEW_X = 52;
  static constexpr int16_t VIEW_Y = 27;
  static constexpr int16_t VIEW_W = 216;
  static constexpr int16_t VIEW_H = 127;
  static constexpr int8_t SHELL_RY = 51;
  static constexpr int8_t VISOR_RY = 44;

  struct QueueItem {
    uint8_t src;
    uint16_t ms;
  };

  struct HitRect {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
    TftTouchEvent ev;
  };

  struct TransitionState {
    bool active = false;
    unsigned long startMs = 0;
    uint16_t durationMs = 220;
    uint8_t fromIdx = 0;
    int8_t fromDx = 0;
    int8_t fromDy = 0;
    float fromTiltDeg = 0.0f;
    float fromGx = 0.0f;
    float fromGy = 0.0f;
  };

  struct BrainState {
    TftExpr expr = TftExpr::IDLE;
    uint8_t curIdx = 0;
    uint8_t decodedIdx = 255;
    int8_t curDx = 0;
    int8_t curDy = 0;
    float curTiltDeg = 0.0f;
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
    float hx = 0.0f;
    float hy = 0.0f;
    float targetHx = 0.0f;
    float targetHy = 0.0f;
    float headTilt = 0.0f;
    float targetHeadTilt = 0.0f;
    float tiltBias = 0.0f;
    float headSx = 1.0f;
    float headSy = 1.0f;
    float smoothVidHx = 0.0f;
    float smoothVidHy = 0.0f;
    float smoothVidTilt = 0.0f;
    float breathPhase = 0.0f;
    float headBobPhase = 0.0f;
    float nodOffsetY = 0.0f;
    unsigned long nodUntil = 0;
    unsigned long bounceStartAt = 0;
    uint16_t bounceDur = 340;
    float bounceAmp = 0.0f;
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

  void loadTouchCalibration(Preferences &prefs);
  void initHeadGeometry();
  void clearQueue();
  void pushQueue(uint8_t src, uint16_t ms);
  void enqueueRange(uint8_t fromSrc, uint8_t toSrc, uint16_t fixedMs, uint16_t randMinMs = 0,
                    uint16_t randMaxMs = 0);
  void decodeFrame(uint8_t idx, uint8_t *dst);
  void loadCurrentIdx(uint8_t idx);
  void startFaceTransition(TftExpr nextExpr, unsigned long nowMs);
  void seedExpressionQueue(TftExpr expr, unsigned long nowMs);
  void triggerMicroBehavior(TftExpr expr, unsigned long nowMs);
  void advanceBrain(unsigned long nowMs);

  void blitRobotHeadViewport(const uint8_t *packedBits, float headX, float headY, float angleDeg,
                             float headSx, float headSy, float headYaw, float eyeCx, float eyeCy,
                             float eyeSx, float eyeSy, TftExpr expr, unsigned long nowMs);

  void drawTopBar(const TftUiState &state, bool fullBar = true, bool registerHit = true);
  void drawPinTimerText(int sec);
  void drawFaceCaptionAndBar(const TftUiState &state);
  void drawFaceButtons(const TftUiState &state, bool registerHit = true);
  void rebuildFaceHitRects(const TftUiState &state);
  void drawButton(int16_t x, int16_t y, int16_t w, int16_t h, const char *label, TftTouchEvent ev,
                  uint16_t fillCol, uint16_t strokeCol, uint16_t textCol, uint8_t fontSize = 2,
                  uint8_t radius = 7, bool registerHit = true);
  void drawPinScreen(const TftUiState &state, bool fullRedraw, uint32_t slotHash, uint32_t msgHash,
                     bool rebuildKeypad, TftTouchEvent prevPress, TftTouchEvent curPress);
  void drawInfoScreen(const TftUiState &state, bool fullRedraw, uint32_t bodyHash, bool btnChanged);

  TFT_eSPI tft_;
  uint16_t calData_[5]{300, 3550, 320, 3450, (TFT_ROTATION == 3) ? 4 : 7};
  bool calibrated_ = false;

  HitRect hitRects_[MAX_HIT_RECTS]{};
  uint8_t hitCount_ = 0;
  bool touchWasDown_ = false;
  unsigned long lastTouchPollMs_ = 0;
  unsigned long lastTouchFireMs_ = 0;
  TftTouchEvent pressedEv_ = TftTouchEvent::NONE;
  unsigned long pressedUntilMs_ = 0;

  unsigned long lastFaceDrawMs_ = 0;
  uint8_t lastScreenRaw_ = 255;
  uint32_t lastTopHash_ = 0;
  uint32_t lastCaptionHash_ = 0;
  uint32_t lastBtnHash_ = 0;
  uint32_t lastPinSlotHash_ = 0;
  uint32_t lastPinMsgHash_ = 0;
  uint32_t lastInfoHash_ = 0;
  uint8_t lastPinTimerSec_ = 255;
  TftTouchEvent lastPinPressedEv_ = TftTouchEvent::NONE;
  bool lastInfoBtnPressed_ = false;

  uint16_t shellHalfW4_[SHELL_RY * 2 + 1]{};
  uint16_t visorHalfW4_[VISOR_RY * 2 + 1]{};
  TransitionState trans_;
  BrainState brain_;
  uint8_t decodedCur_[EVE_PACKED_BYTES]{};
  uint8_t decodedFrom_[EVE_PACKED_BYTES]{};
};

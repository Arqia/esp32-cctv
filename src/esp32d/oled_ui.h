#pragma once

#include <Arduino.h>
#include <U8g2lib.h>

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
  void drawTopBar(const OledUiState &state);
  void drawRobotFace(const OledUiState &state);
  void drawPinScreen(const OledUiState &state);
  void drawInfoScreen(const OledUiState &state);
  void drawCenteredText(int16_t baselineY, const char *text);

  OledU8g2Display u8g2_;
  bool ready_ = false;
  uint8_t addr_ = OLED_I2C_ADDR;
  unsigned long lastDrawMs_ = 0;
};

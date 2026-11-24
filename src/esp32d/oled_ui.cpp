#include "oled_ui.h"

#include <Wire.h>
#include <cstdio>

namespace {

constexpr unsigned long RENDER_INTERVAL_MS = 50;

bool probeI2cAddress(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

void drawAngryEyebrow(OledU8g2Display &u8g2, int16_t x0, int16_t y0, int16_t x1, int16_t y1) {
  u8g2.drawLine(x0, y0, x1, y1);
  u8g2.drawLine(x0, y0 + 1, x1, y1 + 1);
}

void drawXMark(OledU8g2Display &u8g2, int16_t cx, int16_t cy, int16_t r) {
  u8g2.drawLine(cx - r, cy - r, cx + r, cy + r);
  u8g2.drawLine(cx - r + 1, cy - r, cx + r, cy + r - 1);
  u8g2.drawLine(cx - r, cy + r, cx + r, cy - r);
  u8g2.drawLine(cx - r + 1, cy + r, cx + r, cy - r + 1);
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

  // U8g2 membutuhkan alamat I2C dalam format 8-bit tergeser (addr << 1)
  u8g2_.setI2CAddress(static_cast<uint8_t>(addr_ << 1));
  u8g2_.begin();
  Wire.begin(sdaPin, sclPin);
  u8g2_.setFontMode(1);
  u8g2_.setDrawColor(1);

  ready_ = true;
  Serial.printf("[OLED] Aktif (%s @ 0x%02X, SDA=%u SCL=%u)\n", driverName(), addr_, sdaPin, sclPin);
  return true;
}

void OledUi::render(const OledUiState &state, bool force) {
  if (!ready_) return;
  if (!force && (state.nowMs - lastDrawMs_) < RENDER_INTERVAL_MS) return;
  lastDrawMs_ = state.nowMs;

  u8g2_.clearBuffer();
  drawTopBar(state);

  switch (state.screen) {
    case OledScreen::PIN_ENTRY:
      drawPinScreen(state);
      break;
    case OledScreen::SYSTEM_INFO:
      drawInfoScreen(state);
      break;
    case OledScreen::FACE:
    default:
      drawRobotFace(state);
      break;
  }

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

  // Garis pemisah y=15 menjaga zona atas (16 px) rapi di OLED dual-color kuning-biru
  u8g2_.drawHLine(0, 15, 128);
}

void OledUi::drawRobotFace(const OledUiState &state) {
  const int16_t leftEyeX = 40;
  const int16_t rightEyeX = 88;
  const int16_t eyeY = 33;

  switch (state.expr) {
    case OledExpr::VERIFYING: {
      u8g2_.drawRBox(leftEyeX - 11, eyeY - 9, 22, 16, 4);
      u8g2_.drawRBox(rightEyeX - 11, eyeY - 9, 22, 16, 4);
      u8g2_.setDrawColor(0);
      u8g2_.drawDisc(leftEyeX, eyeY - 1, 3);
      u8g2_.drawDisc(rightEyeX, eyeY - 1, 3);
      u8g2_.setDrawColor(1);

      u8g2_.setFont(u8g2_font_5x8_tf);
      char msg[28];
      snprintf(msg, sizeof(msg), "%.14s %d%%", state.faceLabel[0] ? state.faceLabel : "Verifikasi",
               state.faceProgressPct);
      drawCenteredText(50, msg);

      // Bar progres verifikasi 3 detik
      u8g2_.drawFrame(14, 54, 100, 7);
      int16_t fillW = static_cast<int16_t>(constrain(state.faceProgressPct, 0, 100) * 96 / 100);
      if (fillW > 0) {
        u8g2_.drawBox(16, 56, fillW, 3);
      }
      return;
    }

    case OledExpr::UNLOCKED: {
      // Mata senang (^ ^) dan senyum
      u8g2_.drawLine(leftEyeX - 10, eyeY + 2, leftEyeX, eyeY - 7);
      u8g2_.drawLine(leftEyeX, eyeY - 7, leftEyeX + 10, eyeY + 2);
      u8g2_.drawLine(rightEyeX - 10, eyeY + 2, rightEyeX, eyeY - 7);
      u8g2_.drawLine(rightEyeX, eyeY - 7, rightEyeX + 10, eyeY + 2);
      u8g2_.drawBox(54, 44, 20, 2);
      u8g2_.setFont(u8g2_font_6x10_tf);
      drawCenteredText(60, "PINTU TERBUKA");
      return;
    }

    case OledExpr::INTRUDER: {
      drawAngryEyebrow(u8g2_, leftEyeX - 12, eyeY - 12, leftEyeX + 10, eyeY - 6);
      drawAngryEyebrow(u8g2_, rightEyeX - 10, eyeY - 6, rightEyeX + 12, eyeY - 12);
      u8g2_.drawRBox(leftEyeX - 10, eyeY - 5, 20, 13, 3);
      u8g2_.drawRBox(rightEyeX - 10, eyeY - 5, 20, 13, 3);
      u8g2_.drawFrame(52, 46, 24, 3);
      u8g2_.setFont(u8g2_font_6x10_tf);
      drawCenteredText(60, "ORANG ASING!");
      return;
    }

    case OledExpr::BELL_RINGING: {
      const bool pulse = ((state.nowMs / 250UL) % 2UL) == 0;
      u8g2_.drawDisc(leftEyeX, eyeY - 1, pulse ? 10 : 8);
      u8g2_.drawDisc(rightEyeX, eyeY - 1, pulse ? 10 : 8);
      u8g2_.setDrawColor(0);
      u8g2_.drawDisc(leftEyeX - 3, eyeY - 4, 2);
      u8g2_.drawDisc(rightEyeX - 3, eyeY - 4, 2);
      u8g2_.setDrawColor(1);
      u8g2_.setFont(u8g2_font_6x10_tf);
      drawCenteredText(60, "BEL PINTU...");
      return;
    }

    case OledExpr::ACCESS_DENIED: {
      drawXMark(u8g2_, leftEyeX, eyeY - 1, 7);
      drawXMark(u8g2_, rightEyeX, eyeY - 1, 7);
      u8g2_.setFont(u8g2_font_6x10_tf);
      drawCenteredText(60, "AKSES DITOLAK");
      return;
    }

    case OledExpr::LOCKOUT: {
      drawXMark(u8g2_, leftEyeX, eyeY - 2, 8);
      drawXMark(u8g2_, rightEyeX, eyeY - 2, 8);
      u8g2_.setFont(u8g2_font_6x10_tf);
      char msg[24];
      snprintf(msg, sizeof(msg), "LOCKOUT %d dtk", state.lockoutSec);
      drawCenteredText(60, msg);
      return;
    }

    case OledExpr::OFFLINE: {
      u8g2_.drawBox(leftEyeX - 10, eyeY - 1, 20, 3);
      u8g2_.drawBox(rightEyeX - 10, eyeY - 1, 20, 3);
      u8g2_.setFont(u8g2_font_6x10_tf);
      drawCenteredText(60, "MODE OFFLINE");
      return;
    }

    case OledExpr::IDLE:
    default: {
      const unsigned long phase = state.nowMs % 4000UL;
      const bool blink = (phase >= 3750UL && phase <= 3900UL);
      if (blink) {
        u8g2_.drawBox(leftEyeX - 11, eyeY - 1, 22, 3);
        u8g2_.drawBox(rightEyeX - 11, eyeY - 1, 22, 3);
      } else {
        u8g2_.drawRBox(leftEyeX - 11, eyeY - 10, 22, 18, 5);
        u8g2_.drawRBox(rightEyeX - 11, eyeY - 10, 22, 18, 5);
      }
      u8g2_.setFont(u8g2_font_5x8_tf);
      drawCenteredText(60, "Ketik PIN | A:Bel");
      return;
    }
  }
}

void OledUi::drawPinScreen(const OledUiState &state) {
  const int16_t slotW = 16;
  const int16_t slotH = 18;
  const int16_t gap = 3;
  const int16_t startX = 8;  // 6*16 + 5*3 = 111 px -> terpusat di 128 px
  const int16_t boxY = 21;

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
    drawCenteredText(51, state.pinFeedback);
  } else {
    char msg[24];
    snprintf(msg, sizeof(msg), "Masukkan PIN (sisa %u)", state.pinAttemptsLeft);
    drawCenteredText(51, msg);
  }
  drawCenteredText(62, "*:Hps C:Clr #:OK D:Btl");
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

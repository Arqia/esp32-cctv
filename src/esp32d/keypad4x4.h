#pragma once

#include <Arduino.h>

class Keypad4x4 {
public:
  Keypad4x4(const uint8_t rowPins[4], const uint8_t colPins[4]) {
    for (uint8_t i = 0; i < 4; ++i) {
      rowPins_[i] = rowPins[i];
      colPins_[i] = colPins[i];
    }
  }

  void begin() {
    for (uint8_t c = 0; c < 4; ++c) {
      pinMode(colPins_[c], INPUT_PULLUP);
    }
    // Pertahankan baris idle dalam mode INPUT (high-Z) untuk mencegah short antar-baris
    for (uint8_t r = 0; r < 4; ++r) {
      pinMode(rowPins_[r], INPUT);
    }
    delay(1);
    bootStuckMask_ = scanRawMask();
    rawMaskLast_ = 0;
    stableMask_ = 0;
    lastChangeMs_ = 0;
  }

  uint16_t bootStuckMask() const { return bootStuckMask_; }

  // Mengembalikan karakter tombol tepat sekali per penekanan (edge-triggered per bit 16-tombol)
  char poll(unsigned long nowMs) {
    uint16_t mask = static_cast<uint16_t>(scanRawMask() & ~bootStuckMask_);
    if (mask != rawMaskLast_) {
      rawMaskLast_ = mask;
      lastChangeMs_ = nowMs;
      return '\0';
    }
    if ((nowMs - lastChangeMs_) < DEBOUNCE_MS) {
      return '\0';
    }
    if (mask != stableMask_) {
      uint16_t newlyPressed = static_cast<uint16_t>(mask & ~stableMask_);
      stableMask_ = mask;
      if (newlyPressed != 0) {
        return firstKeyFromMask(newlyPressed);
      }
    }
    return '\0';
  }

private:
  static constexpr unsigned long DEBOUNCE_MS = 25;

  static char firstKeyFromMask(uint16_t mask) {
    static constexpr char KEYMAP[16] = {
        '1', '2', '3', 'A',
        '4', '5', '6', 'B',
        '7', '8', '9', 'C',
        '*', '0', '#', 'D',
    };
    for (uint8_t bit = 0; bit < 16; ++bit) {
      if ((mask & (1U << bit)) != 0) {
        return KEYMAP[bit];
      }
    }
    return '\0';
  }

  uint16_t scanRawMask() const {
    uint16_t mask = 0;
    for (uint8_t r = 0; r < 4; ++r) {
      pinMode(rowPins_[r], OUTPUT);
      digitalWrite(rowPins_[r], LOW);
      delayMicroseconds(50);

      for (uint8_t c = 0; c < 4; ++c) {
        if (digitalRead(colPins_[c]) == LOW) {
          mask |= static_cast<uint16_t>(1U << (r * 4 + c));
        }
      }

      // Buang kapasitansi kabel pita sebentar lalu kembalikan ke high-Z
      pinMode(rowPins_[r], INPUT_PULLUP);
      delayMicroseconds(10);
      pinMode(rowPins_[r], INPUT);
    }
    return mask;
  }

  uint8_t rowPins_[4]{};
  uint8_t colPins_[4]{};
  uint16_t bootStuckMask_ = 0;
  uint16_t rawMaskLast_ = 0;
  uint16_t stableMask_ = 0;
  unsigned long lastChangeMs_ = 0;
};

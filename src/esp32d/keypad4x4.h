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
    rawLast_ = '\0';
    stableKey_ = '\0';
    lastChangeMs_ = 0;
  }

  // Mengembalikan karakter tombol tepat sekali per penekanan (edge-triggered) setelah debounce
  char poll(unsigned long nowMs) {
    char raw = scanRaw();
    if (raw != rawLast_) {
      rawLast_ = raw;
      lastChangeMs_ = nowMs;
      return '\0';
    }
    if ((nowMs - lastChangeMs_) < DEBOUNCE_MS) {
      return '\0';
    }
    if (raw != stableKey_) {
      char prev = stableKey_;
      stableKey_ = raw;
      if (raw != '\0' && prev == '\0') {
        return raw;
      }
    }
    return '\0';
  }

private:
  static constexpr unsigned long DEBOUNCE_MS = 35;

  char scanRaw() const {
    static constexpr char KEYMAP[4][4] = {
        {'1', '2', '3', 'A'},
        {'4', '5', '6', 'B'},
        {'7', '8', '9', 'C'},
        {'*', '0', '#', 'D'},
    };

    char detected = '\0';
    for (uint8_t r = 0; r < 4; ++r) {
      pinMode(rowPins_[r], OUTPUT);
      digitalWrite(rowPins_[r], LOW);
      delayMicroseconds(20);

      for (uint8_t c = 0; c < 4; ++c) {
        if (digitalRead(colPins_[c]) == LOW && detected == '\0') {
          detected = KEYMAP[r][c];
        }
      }

      pinMode(rowPins_[r], INPUT);
    }
    return detected;
  }

  uint8_t rowPins_[4]{};
  uint8_t colPins_[4]{};
  char rawLast_ = '\0';
  char stableKey_ = '\0';
  unsigned long lastChangeMs_ = 0;
};

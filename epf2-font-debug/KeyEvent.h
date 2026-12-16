#pragma once
#include <stdint.h>

// Shared declaration kept in a header so Arduino's automatic prototype
// generation sees KeyEvent before functions that accept it by reference.
struct KeyEvent {
  uint8_t key;    // 0=MODE, 1=UP, 2=DOWN
  uint8_t level;  // LOW=pressed, HIGH=released
  uint32_t timeMs;
  uint8_t duringRefresh;
};
// Packaging trigger: keep this header in the Arduino IDE compile package.

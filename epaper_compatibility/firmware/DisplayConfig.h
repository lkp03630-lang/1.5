#pragma once
#include <stdint.h>

// Stable IDs persisted in Preferences/NVS. Never persist C++ class names.
enum class DisplayColor : uint8_t { BW = 0, ThreeColor = 1, FourColor = 2 };
enum class DisplaySize : uint8_t { Inch154 = 0, Inch213 = 1, Inch290 = 2, Inch420 = 3 };

static constexpr uint16_t DISPLAY_CONFIG_VERSION = 1;
static constexpr uint32_t DISPLAY_CONFIG_MAGIC = 0x45504432UL; // "EPD2"

struct DisplayConfig {
  uint32_t magic = DISPLAY_CONFIG_MAGIC;
  uint16_t version = DISPLAY_CONFIG_VERSION;
  uint8_t size = static_cast<uint8_t>(DisplaySize::Inch290);
  uint8_t color = static_cast<uint8_t>(DisplayColor::BW);
  uint16_t panelId = 0;   // Stable ID from compiled registry
  uint16_t driverId = 0;  // Compiled driver ID, not a class-name string
  uint32_t crc32 = 0;     // Application must calculate/verify before use
};

enum class DisplayRefreshMode : uint8_t {
  FullOnly = 0,
  PartialPreferred = 1,
  FastDifferential = 2
};

struct DisplayRefreshProfile {
  DisplayRefreshMode mode;
  bool allowPartial;
  bool allowFastDifferential;
  bool requireTemperatureInRange;
  bool requirePreviousFrame;
};

// Conservative defaults. A per-panel validated profile may override these.
inline DisplayRefreshProfile defaultRefreshProfile(DisplayColor color) {
  switch (color) {
    case DisplayColor::BW:
      return {DisplayRefreshMode::PartialPreferred, true, false, true, false};
    case DisplayColor::ThreeColor:
    case DisplayColor::FourColor:
    default:
      return {DisplayRefreshMode::FullOnly, false, false, true, false};
  }
}

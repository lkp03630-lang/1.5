#pragma once
#include <stdint.h>

// Stable IDs persisted in Preferences/NVS. Never persist C++ class names.
enum class DisplayColor : uint8_t { BW = 0, ThreeColor = 1, FourColor = 2 };
enum class DisplaySize : uint8_t { Inch154 = 0, Inch213 = 1, Inch290 = 2, Inch420 = 3 };

// Driver API family is independent from the physical panel's pigment/color.
enum class DisplayDriverApiColor : uint8_t { BW = 0, ThreeColor = 1, FourColor = 2 };
enum class DisplayRenderingScope : uint8_t {
  NativePanel = 0,                 // Driver handles the panel's native color mode.
  MonochromeOnColorPanel = 1       // BW API drives monochrome content on a 3C/4C panel.
};

static constexpr uint16_t DISPLAY_CONFIG_VERSION = 1;
static constexpr uint32_t DISPLAY_CONFIG_MAGIC = 0x45504432UL; // "EPD2"

struct DisplayConfig {
  uint32_t magic = DISPLAY_CONFIG_MAGIC;
  uint16_t version = DISPLAY_CONFIG_VERSION;
  uint8_t size = static_cast<uint8_t>(DisplaySize::Inch290);
  uint8_t color = static_cast<uint8_t>(DisplayColor::BW); // Physical panel color.
  uint16_t panelId = 0;
  uint16_t driverId = 0;
  uint32_t crc32 = 0;
};

enum class DisplayRefreshMode : uint8_t {
  FullOnly = 0,
  PartialPreferred = 1,
  FastDifferential = 2
};

enum class CapabilityState : uint8_t {
  Unknown = 0,
  Supported = 1,
  NotSupported = 2
};

// Every capability belongs to one physical-panel + driver + rendering-scope
// relation. Never store these flags globally on a driver class.
struct DisplayPairCapabilities {
  CapabilityState partialWindowAddressing = CapabilityState::Unknown;
  CapabilityState partialRefresh = CapabilityState::Unknown;
  CapabilityState fastPartialRefresh = CapabilityState::Unknown;
  CapabilityState blackWhiteDifferential = CapabilityState::Unknown;
  CapabilityState colorPlanePartialRefresh = CapabilityState::Unknown;
};

inline DisplayRefreshMode resolveRefreshMode(
    const DisplayPairCapabilities& pair,
    DisplayColor physicalPanelColor,
    DisplayDriverApiColor driverApiColor,
    DisplayRenderingScope renderingScope,
    bool driverHasPartialUpdate,
    bool driverHasFastPartialUpdate) {

  // A BW driver on a physical color panel is a separate rendering path.
  // It must not inherit the partial-refresh capability of a true BW panel.
  const bool bwOnColorPanel =
      (physicalPanelColor == DisplayColor::ThreeColor ||
       physicalPanelColor == DisplayColor::FourColor) &&
      driverApiColor == DisplayDriverApiColor::BW &&
      renderingScope == DisplayRenderingScope::MonochromeOnColorPanel;

  if (bwOnColorPanel) {
    // Only an explicitly tested BW differential path may be enabled.
    if (driverHasPartialUpdate && driverHasFastPartialUpdate &&
        pair.blackWhiteDifferential == CapabilityState::Supported &&
        pair.fastPartialRefresh == CapabilityState::Supported)
      return DisplayRefreshMode::FastDifferential;

    if (driverHasPartialUpdate &&
        pair.blackWhiteDifferential == CapabilityState::Supported &&
        pair.partialRefresh == CapabilityState::Supported)
      return DisplayRefreshMode::PartialPreferred;

    return DisplayRefreshMode::FullOnly;
  }

  // Native BW, 3C or 4C paths use their own pair-specific capability record.
  if (driverHasPartialUpdate && driverHasFastPartialUpdate &&
      pair.fastPartialRefresh == CapabilityState::Supported)
    return DisplayRefreshMode::FastDifferential;

  if (driverHasPartialUpdate &&
      pair.partialRefresh == CapabilityState::Supported)
    return DisplayRefreshMode::PartialPreferred;

  return DisplayRefreshMode::FullOnly;
}

struct DisplayRefreshProfile {
  DisplayRefreshMode preferredMode;
  bool allowPartial;
  bool allowFastDifferential;
  bool requireTemperatureInRange;
  bool requirePreviousFrame;
};

// This is a preference only, NOT permission to perform a partial refresh.
// The resolver above must approve the exact panel+driver pair first.
inline DisplayRefreshProfile defaultRefreshProfile(DisplayColor physicalColor) {
  switch (physicalColor) {
    case DisplayColor::BW:
      return {DisplayRefreshMode::PartialPreferred, true, false, true, false};
    case DisplayColor::ThreeColor:
    case DisplayColor::FourColor:
    default:
      return {DisplayRefreshMode::FullOnly, false, false, true, false};
  }
}

// Final gate: combine preference with pair-specific capability resolution.
// This prevents a color-panel fallback from globally changing BW-panel behavior.
inline DisplayRefreshMode applyRefreshProfile(
    const DisplayRefreshProfile& profile,
    DisplayRefreshMode pairResolvedMode) {
  if (pairResolvedMode == DisplayRefreshMode::FullOnly) return DisplayRefreshMode::FullOnly;
  if (!profile.allowPartial) return DisplayRefreshMode::FullOnly;
  if (pairResolvedMode == DisplayRefreshMode::FastDifferential &&
      profile.allowFastDifferential)
    return DisplayRefreshMode::FastDifferential;
  return DisplayRefreshMode::PartialPreferred;
}

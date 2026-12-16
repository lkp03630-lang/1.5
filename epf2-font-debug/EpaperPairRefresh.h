#pragma once
#include <stdint.h>

// Pair-scoped refresh policy for the reader firmware.
// Physical panel pigment, driver API family and rendering path are independent.
enum class EpaperPhysicalColor : uint8_t { BW = 0, ThreeColor = 1, FourColor = 2, Unknown = 3 };
enum class EpaperDriverApiColor : uint8_t { BW = 0, ThreeColor = 1, FourColor = 2 };
enum class EpaperRenderingScope : uint8_t { NativePanel = 0, MonochromeOnColorPanel = 1 };
enum class EpaperCapability : uint8_t { Unknown = 0, Supported = 1, NotSupported = 2 };
enum class EpaperResolvedRefresh : uint8_t { FullOnly = 0, Partial = 1, FastDifferential = 2 };

struct EpaperPairCapabilities {
  EpaperCapability partialWindowAddressing;
  EpaperCapability partialRefresh;
  EpaperCapability fastPartialRefresh;
  EpaperCapability blackWhiteDifferential;
  EpaperCapability colorPlanePartialRefresh;

  EpaperPairCapabilities()
    : partialWindowAddressing(EpaperCapability::Unknown),
      partialRefresh(EpaperCapability::Unknown),
      fastPartialRefresh(EpaperCapability::Unknown),
      blackWhiteDifferential(EpaperCapability::Unknown),
      colorPlanePartialRefresh(EpaperCapability::Unknown) {}
};

inline EpaperResolvedRefresh resolveEpaperPairRefresh(
    const EpaperPairCapabilities& pair,
    EpaperPhysicalColor panelColor,
    EpaperDriverApiColor apiColor,
    EpaperRenderingScope renderingScope,
    bool driverHasPartialUpdate,
    bool driverHasFastPartialUpdate) {
  if (!driverHasPartialUpdate) return EpaperResolvedRefresh::FullOnly;

  const bool bwOnColor =
      panelColor != EpaperPhysicalColor::BW &&
      apiColor == EpaperDriverApiColor::BW &&
      renderingScope == EpaperRenderingScope::MonochromeOnColorPanel;

  if (bwOnColor) {
    // Never inherit BW-panel partial capability. Color-panel BW rendering
    // requires an explicit, pair-specific differential-refresh validation.
    if (pair.blackWhiteDifferential != EpaperCapability::Supported)
      return EpaperResolvedRefresh::FullOnly;
  } else if (pair.partialRefresh != EpaperCapability::Supported) {
    return EpaperResolvedRefresh::FullOnly;
  }

  if (pair.partialWindowAddressing != EpaperCapability::Supported)
    return EpaperResolvedRefresh::FullOnly;

  if (driverHasFastPartialUpdate &&
      pair.fastPartialRefresh == EpaperCapability::Supported &&
      (!bwOnColor || pair.blackWhiteDifferential == EpaperCapability::Supported))
    return EpaperResolvedRefresh::FastDifferential;

  return EpaperResolvedRefresh::Partial;
}

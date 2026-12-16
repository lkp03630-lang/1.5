#include "../../epf2-font-debug/EpaperPairRefresh.h"
#include <assert.h>

int main() {
  EpaperPairCapabilities bw;
  bw.partialWindowAddressing = EpaperCapability::Supported;
  bw.partialRefresh = EpaperCapability::Supported;

  // A genuine BW panel keeps its own partial-refresh capability.
  assert(resolveEpaperPairRefresh(
      bw, EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, true, false) ==
      EpaperResolvedRefresh::Partial);

  // The same BW API on the Hanshu 2.9 tri-color panel is full-only unless
  // that exact monochrome-on-color path has BW differential validation.
  assert(resolveEpaperPairRefresh(
      bw, EpaperPhysicalColor::ThreeColor, EpaperDriverApiColor::BW,
      EpaperRenderingScope::MonochromeOnColorPanel, true, false) ==
      EpaperResolvedRefresh::FullOnly);

  // Explicitly validated BW differential capability enables partial refresh
  // only for that panel+driver+rendering relation.
  bw.blackWhiteDifferential = EpaperCapability::Supported;
  assert(resolveEpaperPairRefresh(
      bw, EpaperPhysicalColor::ThreeColor, EpaperDriverApiColor::BW,
      EpaperRenderingScope::MonochromeOnColorPanel, true, false) ==
      EpaperResolvedRefresh::Partial);

  // Driver API declarations alone cannot authorize partial refresh.
  assert(resolveEpaperPairRefresh(
      EpaperPairCapabilities(), EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW, EpaperRenderingScope::NativePanel,
      true, true) == EpaperResolvedRefresh::FullOnly);
  return 0;
}

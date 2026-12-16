#include "../../epf2-font-debug/EpaperPanelRegistry.h"
#include <assert.h>

int main() {
  const EpaperPanelDriverRelation* hanshuT94 =
      findEpaperRelation(EpaperPanelId::Hanshu290ThreeColor, EpaperDriverId::GxEPD2_290_T94);
  const EpaperPanelDriverRelation* hanshuT94v2 =
      findEpaperRelation(EpaperPanelId::Hanshu290ThreeColor, EpaperDriverId::GxEPD2_290_T94_V2);
  assert(hanshuT94 && hanshuT94v2);
  assert(resolveEpaperRelationRefresh(*hanshuT94) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*hanshuT94v2) == EpaperResolvedRefresh::FullOnly);

  const EpaperPanelDriverRelation* weifengT5 =
      findEpaperRelation(EpaperPanelId::Weifeng290BlackWhite, EpaperDriverId::GxEPD2_290_T5);
  const EpaperPanelDriverRelation* weifengT5d =
      findEpaperRelation(EpaperPanelId::Weifeng290BlackWhite, EpaperDriverId::GxEPD2_290_T5D);
  assert(weifengT5 && weifengT5d);
  assert(weifengT5->physicalColor == EpaperPhysicalColor::BW);
  assert(weifengT5d->physicalColor == EpaperPhysicalColor::BW);
  assert(weifengT5->renderingScope == EpaperRenderingScope::NativePanel);
  assert(weifengT5d->renderingScope == EpaperRenderingScope::NativePanel);
  assert(resolveEpaperRelationRefresh(*weifengT5) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*weifengT5d) == EpaperResolvedRefresh::FullOnly);

  EpaperPairCapabilities bw;
  bw.partialWindowAddressing = EpaperCapability::Supported;
  bw.partialRefresh = EpaperCapability::Supported;
  assert(resolveEpaperPairRefresh(
      bw, EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, true, false) == EpaperResolvedRefresh::Partial);
  return 0;
}

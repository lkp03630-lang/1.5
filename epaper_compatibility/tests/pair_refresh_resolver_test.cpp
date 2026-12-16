#include "../../epf2-font-debug/EpaperPanelRegistry.h"
#include <assert.h>

#include <assert.h>

// Standalone resolver tests do not link the ESP32 DisplayAdapter runtime registry.
uint8_t epaperExternalRelationCount() { return 0; }
const EpaperPanelDriverRelation* epaperExternalRelationAt(uint8_t) { return 0; }
bool registerExternalEpaperRelation(uint16_t, uint16_t, const char*, EpaperPhysicalColor) {
  return false;
}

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
  assert(weifengT5->capabilities.partialWindowAddressing == EpaperCapability::Supported);
  assert(weifengT5->capabilities.partialRefresh == EpaperCapability::Supported);
  assert(weifengT5->capabilities.fastPartialRefresh == EpaperCapability::Unknown);
  assert(weifengT5d->capabilities.partialWindowAddressing == EpaperCapability::Supported);
  assert(weifengT5d->capabilities.partialRefresh == EpaperCapability::Supported);
  assert(weifengT5d->capabilities.fastPartialRefresh == EpaperCapability::Unknown);
  assert(resolveEpaperRelationRefresh(*weifengT5) == EpaperResolvedRefresh::Partial);
  assert(resolveEpaperRelationRefresh(*weifengT5d) == EpaperResolvedRefresh::Partial);

  EpaperPairCapabilities bw;
  bw.partialWindowAddressing = EpaperCapability::Supported;
  bw.partialRefresh = EpaperCapability::Supported;
  assert(resolveEpaperPairRefresh(
      bw, EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, true, false) == EpaperResolvedRefresh::Partial);
  const EpaperPanelDriverRelation* bw154 =
      findEpaperRelation(EpaperPanelId::GDEH0154D67_BW, EpaperDriverId::GxEPD2_154_D67);
  const EpaperPanelDriverRelation* bw213 =
      findEpaperRelation(EpaperPanelId::GDEM0213B74_BW, EpaperDriverId::GxEPD2_213_B74);
  const EpaperPanelDriverRelation* bw420 =
      findEpaperRelation(EpaperPanelId::GDEW042T2_BW, EpaperDriverId::GxEPD2_420);
  assert(bw154 && bw213 && bw420);
  assert(bw154->physicalColor == EpaperPhysicalColor::BW);
  assert(bw213->physicalColor == EpaperPhysicalColor::BW);
  assert(bw420->physicalColor == EpaperPhysicalColor::BW);
  assert(resolveEpaperRelationRefresh(*bw154) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw213) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw420) == EpaperResolvedRefresh::FullOnly);
  assert(bw154->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw213->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw420->capabilities.partialRefresh == EpaperCapability::Unknown);

  const EpaperPanelDriverRelation* bw154t8 =
      findEpaperRelation(EpaperPanelId::GDEW0154T8_BW, EpaperDriverId::GxEPD2_154_T8);
  const EpaperPanelDriverRelation* bw213b72 =
      findEpaperRelation(EpaperPanelId::GDEH0213B72_BW, EpaperDriverId::GxEPD2_213_B72);
  const EpaperPanelDriverRelation* bw420m01 =
      findEpaperRelation(EpaperPanelId::GDEW042M01_BW, EpaperDriverId::GxEPD2_420_M01);
  assert(bw154t8 && bw213b72 && bw420m01);
  assert(resolveEpaperRelationRefresh(*bw154t8) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw213b72) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw420m01) == EpaperResolvedRefresh::FullOnly);
  assert(bw154t8->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw213b72->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw420m01->capabilities.partialRefresh == EpaperCapability::Unknown);

  const EpaperPanelDriverRelation* bw154m09 =
      findEpaperRelation(EpaperPanelId::GDEW0154M09_BW, EpaperDriverId::GxEPD2_154_M09);
  const EpaperPanelDriverRelation* bw154m10 =
      findEpaperRelation(EpaperPanelId::GDEW0154M10_BW, EpaperDriverId::GxEPD2_154_M10);
  const EpaperPanelDriverRelation* bw213b73 =
      findEpaperRelation(EpaperPanelId::GDEH0213B73_BW, EpaperDriverId::GxEPD2_213_B73);
  const EpaperPanelDriverRelation* bw213bn =
      findEpaperRelation(EpaperPanelId::DEPG0213BN_BW, EpaperDriverId::GxEPD2_213_BN);
  const EpaperPanelDriverRelation* bw420t81 =
      findEpaperRelation(EpaperPanelId::GDEY042T81_BW, EpaperDriverId::GxEPD2_420_GDEY042T81);
  assert(bw154m09 && bw154m10 && bw213b73 && bw213bn && bw420t81);
  assert(resolveEpaperRelationRefresh(*bw154m09) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw154m10) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw213b73) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw213bn) == EpaperResolvedRefresh::FullOnly);
  assert(resolveEpaperRelationRefresh(*bw420t81) == EpaperResolvedRefresh::FullOnly);
  assert(bw154m09->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw154m10->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw213b73->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw213bn->capabilities.partialRefresh == EpaperCapability::Unknown);
  assert(bw420t81->capabilities.partialRefresh == EpaperCapability::Unknown);

  return 0;
}

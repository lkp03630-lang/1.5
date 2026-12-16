#pragma once
#include <stdint.h>
#include <string.h>
#include "EpaperPairRefresh.h"

// Stable IDs are persisted in NVS; never persist enum array positions from JSON.
enum class EpaperPanelId : uint16_t {
  Hanshu290ThreeColor = 0x2901,
  Weifeng290BlackWhite = 0x2902
};

enum class EpaperDriverId : uint16_t {
  GxEPD2_290_T94 = 0x9401,
  GxEPD2_290_T94_V2 = 0x9402,
  GxEPD2_290_T5 = 0x0501,
  GxEPD2_290_T5D = 0x0502
};

enum class EpaperRelationId : uint16_t {
  Hanshu_T94 = 0x2941,
  Hanshu_T94_V2 = 0x2942,
  Weifeng_T5 = 0x2951,
  Weifeng_T5D = 0x2952
};

struct EpaperPanelDriverRelation {
  EpaperRelationId relationId;
  EpaperPanelId panelId;
  EpaperDriverId driverId;
  const char* panelDisplayName;
  const char* driverDisplayName;
  EpaperPhysicalColor physicalColor;
  EpaperDriverApiColor driverApiColor;
  EpaperRenderingScope renderingScope;
  EpaperPairCapabilities capabilities;
  bool driverHasPartialUpdate;
  bool driverHasFastPartialUpdate;
  bool userReportedNormalDisplay;
};

// Keep each relation independent. In particular, HANSHU T94 restrictions
// must never modify the T94 driver's capabilities for another BW panel.
inline const EpaperPanelDriverRelation* epaperPanelDriverRelations(uint8_t& count) {
  static const EpaperPanelDriverRelation relations[] = {
    {
      EpaperRelationId::Hanshu_T94,
      EpaperPanelId::Hanshu290ThreeColor,
      EpaperDriverId::GxEPD2_290_T94,
      "汉塑三色", "T94",
      EpaperPhysicalColor::ThreeColor,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::MonochromeOnColorPanel,
      []() {
        EpaperPairCapabilities c;
        c.partialWindowAddressing = EpaperCapability::Unknown;
        c.partialRefresh = EpaperCapability::NotSupported;
        c.fastPartialRefresh = EpaperCapability::NotSupported;
        c.blackWhiteDifferential = EpaperCapability::NotSupported;
        c.colorPlanePartialRefresh = EpaperCapability::NotSupported;
        return c;
      }(),
      true, false, true
    },
    {
      EpaperRelationId::Hanshu_T94_V2,
      EpaperPanelId::Hanshu290ThreeColor,
      EpaperDriverId::GxEPD2_290_T94_V2,
      "汉塑三色", "T94_V2",
      EpaperPhysicalColor::ThreeColor,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::MonochromeOnColorPanel,
      []() {
        EpaperPairCapabilities c;
        c.partialWindowAddressing = EpaperCapability::Unknown;
        c.partialRefresh = EpaperCapability::NotSupported;
        c.fastPartialRefresh = EpaperCapability::NotSupported;
        c.blackWhiteDifferential = EpaperCapability::NotSupported;
        c.colorPlanePartialRefresh = EpaperCapability::NotSupported;
        return c;
      }(),
      true, false, true
    },
    {
      EpaperRelationId::Weifeng_T5,
      EpaperPanelId::Weifeng290BlackWhite,
      EpaperDriverId::GxEPD2_290_T5,
      "威锋黑白", "T5",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      []() {
        EpaperPairCapabilities c;
        c.partialWindowAddressing = EpaperCapability::Supported;
        c.partialRefresh = EpaperCapability::Supported;
        return c;
      }(),
      true, false, true
    },
    {
      EpaperRelationId::Weifeng_T5D,
      EpaperPanelId::Weifeng290BlackWhite,
      EpaperDriverId::GxEPD2_290_T5D,
      "威锋黑白", "T5D",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      []() {
        EpaperPairCapabilities c;
        c.partialWindowAddressing = EpaperCapability::Supported;
        c.partialRefresh = EpaperCapability::Supported;
        return c;
      }(),
      true, false, true
    }
  };
  count = static_cast<uint8_t>(sizeof(relations) / sizeof(relations[0]));
  return relations;
}

 
// Runtime SD extension registry is defined once in DisplayAdapter.cpp.
uint8_t epaperExternalRelationCount();
const EpaperPanelDriverRelation* epaperExternalRelationAt(uint8_t i);
bool registerExternalEpaperRelation(uint16_t panelId, uint16_t driverId,
                                    const char* panelName,
                                    EpaperPhysicalColor color);

inline const EpaperPanelDriverRelation* findEpaperRelation(
    EpaperPanelId panelId, EpaperDriverId driverId) {
  uint8_t count = 0;
  const EpaperPanelDriverRelation* relations = epaperPanelDriverRelations(count);
  for (uint8_t i = 0; i < count; ++i) {
    if (relations[i].panelId == panelId && relations[i].driverId == driverId)
      return &relations[i];
  }
  for (uint8_t i = 0; i < epaperExternalRelationCount(); ++i) {
    const EpaperPanelDriverRelation* ext = epaperExternalRelationAt(i);
    if (ext && ext->panelId == panelId && ext->driverId == driverId) return ext;
  }
  return 0;
}

inline EpaperResolvedRefresh resolveEpaperRelationRefresh(
    const EpaperPanelDriverRelation& relation) {
  return resolveEpaperPairRefresh(
      relation.capabilities, relation.physicalColor, relation.driverApiColor,
      relation.renderingScope, relation.driverHasPartialUpdate,
      relation.driverHasFastPartialUpdate);
}

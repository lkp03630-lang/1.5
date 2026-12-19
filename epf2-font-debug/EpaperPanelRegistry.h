#pragma once
#include <stdint.h>
#include <string.h>
#include "EpaperPairRefresh.h"

// Stable IDs are persisted in NVS; never persist enum array positions from JSON.
enum class EpaperPanelId : uint16_t {
  Hanshu290ThreeColor = 0x2901,
  Weifeng290BlackWhite = 0x2902,
  GDEH0154D67_BW = 0x1541,
  GDEM0213B74_BW = 0x2131,
  GDEW042T2_BW = 0x4201,
  GDEW0154T8_BW = 0x1542,
  GDEH0213B72_BW = 0x2132,
  GDEW042M01_BW = 0x4202,
  GDEW0154M09_BW = 0x1543,
  GDEW0154M10_BW = 0x1544,
  GDEH0213B73_BW = 0x2133,
  DEPG0213BN_BW = 0x2134,
  GDEY042T81_BW = 0x4203
};

enum class EpaperDriverId : uint16_t {
  GxEPD2_290_T94 = 0x9401,
  GxEPD2_290_T94_V2 = 0x9402,
  GxEPD2_290_T5 = 0x0501,
  GxEPD2_290_T5D = 0x0502,
  GxEPD2_154_D67 = 0x1541,
  GxEPD2_213_B74 = 0x2131,
  GxEPD2_420 = 0x4201,
  GxEPD2_154_T8 = 0x1542,
  GxEPD2_213_B72 = 0x2132,
  GxEPD2_420_M01 = 0x4202,
  GxEPD2_154_M09 = 0x1543,
  GxEPD2_154_M10 = 0x1544,
  GxEPD2_213_B73 = 0x2133,
  GxEPD2_213_BN = 0x2134,
  GxEPD2_420_GDEY042T81 = 0x4203
};

enum class EpaperRelationId : uint16_t {
  Hanshu_T94 = 0x2941,
  Hanshu_T94_V2 = 0x2942,
  Weifeng_T5 = 0x2951,
  Weifeng_T5D = 0x2952,
  GDEH0154D67 = 0x3154,
  GDEM0213B74 = 0x3213,
  GDEW042T2 = 0x3420,
  GDEW0154T8 = 0x3155,
  GDEH0213B72 = 0x3214,
  GDEW042M01 = 0x3421,
  GDEW0154M09 = 0x3156,
  GDEW0154M10 = 0x3157,
  GDEH0213B73 = 0x3215,
  DEPG0213BN = 0x3216,
  GDEY042T81 = 0x3422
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
      "2.9英寸三色屏", "T94",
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
      "2.9英寸三色屏", "T94_V2",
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
      "2.9英寸黑白屏", "T5",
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
      "2.9英寸黑白屏", "T5D",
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
      EpaperRelationId::GDEH0154D67,
      EpaperPanelId::GDEH0154D67_BW,
      EpaperDriverId::GxEPD2_154_D67,
      "1.54英寸黑白屏", "D67",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      EpaperPairCapabilities(),
      true, false, false
    },
    {
      EpaperRelationId::GDEM0213B74,
      EpaperPanelId::GDEM0213B74_BW,
      EpaperDriverId::GxEPD2_213_B74,
      "2.13英寸黑白屏", "B74",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      EpaperPairCapabilities(),
      true, false, false
    },
    {
      EpaperRelationId::GDEW042T2,
      EpaperPanelId::GDEW042T2_BW,
      EpaperDriverId::GxEPD2_420,
      "4.2英寸黑白屏", "T2",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      EpaperPairCapabilities(),
      true, false, false
    },
    {
      EpaperRelationId::GDEW0154T8,
      EpaperPanelId::GDEW0154T8_BW,
      EpaperDriverId::GxEPD2_154_T8,
      "1.54英寸黑白屏", "T8",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::GDEH0213B72,
      EpaperPanelId::GDEH0213B72_BW,
      EpaperDriverId::GxEPD2_213_B72,
      "2.13英寸黑白屏", "B72",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::GDEW042M01,
      EpaperPanelId::GDEW042M01_BW,
      EpaperDriverId::GxEPD2_420_M01,
      "4.2英寸黑白屏", "M01",
      EpaperPhysicalColor::BW,
      EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel,
      EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::GDEW0154M09,
      EpaperPanelId::GDEW0154M09_BW,
      EpaperDriverId::GxEPD2_154_M09,
      "1.54英寸黑白屏", "M09",
      EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::GDEW0154M10,
      EpaperPanelId::GDEW0154M10_BW,
      EpaperDriverId::GxEPD2_154_M10,
      "1.54英寸黑白屏", "M10",
      EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::GDEH0213B73,
      EpaperPanelId::GDEH0213B73_BW,
      EpaperDriverId::GxEPD2_213_B73,
      "2.13英寸黑白屏", "B73",
      EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::DEPG0213BN,
      EpaperPanelId::DEPG0213BN_BW,
      EpaperDriverId::GxEPD2_213_BN,
      "2.13英寸黑白屏", "BN",
      EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, EpaperPairCapabilities(),
      false, false, false
    },
    {
      EpaperRelationId::GDEY042T81,
      EpaperPanelId::GDEY042T81_BW,
      EpaperDriverId::GxEPD2_420_GDEY042T81,
      "4.2英寸黑白屏", "T81",
      EpaperPhysicalColor::BW, EpaperDriverApiColor::BW,
      EpaperRenderingScope::NativePanel, EpaperPairCapabilities(),
      false, false, false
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
                                    EpaperPhysicalColor color,
                                    const EpaperPairCapabilities& capabilities,
                                    bool driverHasFastPartialUpdate);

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

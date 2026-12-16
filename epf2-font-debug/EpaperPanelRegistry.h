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

 
// SD extension slots: metadata only. They can reference only driver IDs whose
// concrete C++ backend is already compiled into this firmware.
static EpaperPanelDriverRelation g_epaperExternalRelations[8];
static char g_epaperExternalPanelNames[8][25];
static char g_epaperExternalDriverNames[8][12];
static uint8_t g_epaperExternalRelationCount = 0;

inline uint8_t epaperExternalRelationCount() { return g_epaperExternalRelationCount; }
inline const EpaperPanelDriverRelation* epaperExternalRelationAt(uint8_t i) {
  return i < g_epaperExternalRelationCount ? &g_epaperExternalRelations[i] : 0;
}
inline bool registerExternalEpaperRelation(uint16_t panelId, uint16_t driverId,
                                           const char* panelName,
                                           EpaperPhysicalColor color) {
  if (panelId < 0x8000 || !panelName || !panelName[0] ||
      g_epaperExternalRelationCount >= 8) return false;
  const EpaperPanelDriverRelation* base = 0;
  uint8_t baseCount = 0;
  const EpaperPanelDriverRelation* builtins = epaperPanelDriverRelations(baseCount);
  for (uint8_t i = 0; i < baseCount; ++i)
    if ((uint16_t)builtins[i].driverId == driverId) { base = &builtins[i]; break; }
  if (!base) return false;
  for (uint8_t i = 0; i < baseCount; ++i)
    if ((uint16_t)builtins[i].panelId == panelId &&
        (uint16_t)builtins[i].driverId == driverId) return false;
  for (uint8_t i = 0; i < g_epaperExternalRelationCount; ++i)
    if ((uint16_t)g_epaperExternalRelations[i].panelId == panelId &&
        (uint16_t)g_epaperExternalRelations[i].driverId == driverId) return false;

  const uint8_t slot = g_epaperExternalRelationCount;
  EpaperPanelDriverRelation relation = *base;
  relation.relationId = (EpaperRelationId)(0x2F00 + slot);
  relation.panelId = (EpaperPanelId)panelId;
  relation.physicalColor = color;
  relation.renderingScope = color == EpaperPhysicalColor::BW
      ? EpaperRenderingScope::NativePanel
      : EpaperRenderingScope::MonochromeOnColorPanel;
  // SD records cannot grant refresh capability. Every new pair starts full-only.
  relation.capabilities = EpaperPairCapabilities();
  relation.driverHasFastPartialUpdate = false;
  relation.userReportedNormalDisplay = true;
  strncpy(g_epaperExternalPanelNames[slot], panelName,
          sizeof(g_epaperExternalPanelNames[slot]) - 1);
  g_epaperExternalPanelNames[slot][sizeof(g_epaperExternalPanelNames[slot]) - 1] = 0;
  const char* driverName = base->driverDisplayName;
  strncpy(g_epaperExternalDriverNames[slot], driverName,
          sizeof(g_epaperExternalDriverNames[slot]) - 1);
  g_epaperExternalDriverNames[slot][sizeof(g_epaperExternalDriverNames[slot]) - 1] = 0;
  relation.panelDisplayName = g_epaperExternalPanelNames[slot];
  relation.driverDisplayName = g_epaperExternalDriverNames[slot];
  g_epaperExternalRelations[slot] = relation;
  ++g_epaperExternalRelationCount;
  return true;
}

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

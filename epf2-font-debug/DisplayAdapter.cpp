#include <Arduino.h>
#include <new>
#include <string.h>
#include "DisplayAdapter.h"

// 与主程序硬件引脚定义保持一致。
#ifndef EPD_CS
#define EPD_CS 7
#define EPD_DC 3
#define EPD_RST 2
#define EPD_BUSY 10
#endif

namespace {
constexpr size_t maxSize(size_t a, size_t b) { return a > b ? a : b; }
constexpr size_t DISPLAY_STORAGE_SIZE = maxSize(
  maxSize(maxSize(sizeof(T5DisplayType), sizeof(T5DDisplayType)),
          maxSize(sizeof(T94V2DisplayType), maxSize(sizeof(T94DisplayType), sizeof(BW154D67DisplayType)))),
  maxSize(maxSize(sizeof(BW213B74DisplayType), sizeof(BW420DisplayType)),
          maxSize(sizeof(BW154T8DisplayType), maxSize(sizeof(BW213B72DisplayType), maxSize(sizeof(BW420M01DisplayType), maxSize(sizeof(BW154M09DisplayType), maxSize(sizeof(BW154M10DisplayType), maxSize(sizeof(BW213B73DisplayType), maxSize(sizeof(BW213BNDisplayType), sizeof(BW420GDEY042T81DisplayType))))))))));
constexpr size_t DISPLAY_STORAGE_ALIGN = maxSize(
  maxSize(maxSize(alignof(T5DisplayType), alignof(T5DDisplayType)),
          maxSize(alignof(T94V2DisplayType), maxSize(alignof(T94DisplayType), alignof(BW154D67DisplayType)))),
  maxSize(maxSize(alignof(BW213B74DisplayType), alignof(BW420DisplayType)),
          maxSize(alignof(BW154T8DisplayType), maxSize(alignof(BW213B72DisplayType), maxSize(alignof(BW420M01DisplayType), maxSize(alignof(BW154M09DisplayType), maxSize(alignof(BW154M10DisplayType), maxSize(alignof(BW213B73DisplayType), maxSize(alignof(BW213BNDisplayType), alignof(BW420GDEY042T81DisplayType))))))))));

alignas(DISPLAY_STORAGE_ALIGN) uint8_t displayStorage[DISPLAY_STORAGE_SIZE];

// Passive trace of the panel BUSY wait. The callback runs only while GxEPD2
// waits for BUSY to release; it reads GPIO10 and shared MISO GPIO13 without
// changing either pin's direction, pull configuration, or output latch.
volatile uint32_t busyTraceSamples = 0;
volatile int busyTraceFirstBusy = -1;
volatile int busyTraceLastBusy = -1;
volatile int busyTraceFirstMiso = -1;
volatile int busyTraceLastMiso = -1;

void resetBusyTrace() {
  busyTraceSamples = 0;
  busyTraceFirstBusy = -1;
  busyTraceLastBusy = -1;
  busyTraceFirstMiso = -1;
  busyTraceLastMiso = -1;
}

void sampleBusyTrace(const void*) {
  const int busy = digitalRead(10);
  const int miso = digitalRead(13);
  const uint32_t n = busyTraceSamples;
  if (n == 0) {
    busyTraceFirstBusy = busy;
    busyTraceFirstMiso = miso;
  }
  busyTraceLastBusy = busy;
  busyTraceLastMiso = miso;
  busyTraceSamples = n + 1;
}

void printBusyTrace(const char* operation, int busyBefore, int misoBefore) {
  Serial.printf("[BUSY TRACE] op=%s samples=%lu BUSY=%d/%d MISO13=%d/%d before=%d/%d after=%d/%d\\n",
                operation, (unsigned long)busyTraceSamples,
                (int)busyTraceFirstBusy, (int)busyTraceLastBusy,
                (int)busyTraceFirstMiso, (int)busyTraceLastMiso,
                busyBefore, misoBefore, digitalRead(10), digitalRead(13));
}

template <typename DisplayType>
void attachBusyTrace(DisplayType* d) {
  d->epd2.setBusyCallback(sampleBusyTrace);
}

}

extern int partialRefreshCount;
extern bool needFullRefresh;
extern volatile bool displayRefreshInProgress;
extern portMUX_TYPE keyEventMux;

namespace {
EpaperPanelDriverRelation externalRelations[8];
char externalPanelNames[8][25];
char externalDriverNames[8][12];
uint8_t externalRelationCount = 0;
}

uint8_t epaperExternalRelationCount() { return externalRelationCount; }

const EpaperPanelDriverRelation* epaperExternalRelationAt(uint8_t i) {
  return i < externalRelationCount ? &externalRelations[i] : 0;
}

bool registerExternalEpaperRelation(uint16_t panelId, uint16_t driverId,
                                    const char* panelName,
                                    EpaperPhysicalColor color,
                                    const EpaperPairCapabilities& capabilities,
                                    bool driverHasFastPartialUpdate) {
  if (panelId < 0x8000 || !panelName || !panelName[0] ||
      externalRelationCount >= 8) return false;
  const EpaperPanelDriverRelation* base = 0;
  uint8_t baseCount = 0;
  const EpaperPanelDriverRelation* builtins = epaperPanelDriverRelations(baseCount);
  for (uint8_t i = 0; i < baseCount; ++i)
    if ((uint16_t)builtins[i].driverId == driverId) { base = &builtins[i]; break; }
  if (!base) return false;
  for (uint8_t i = 0; i < baseCount; ++i)
    if ((uint16_t)builtins[i].panelId == panelId &&
        (uint16_t)builtins[i].driverId == driverId) return false;
  for (uint8_t i = 0; i < externalRelationCount; ++i)
    if ((uint16_t)externalRelations[i].panelId == panelId &&
        (uint16_t)externalRelations[i].driverId == driverId) return false;

  const uint8_t slot = externalRelationCount;
  EpaperPanelDriverRelation relation = *base;
  relation.relationId = (EpaperRelationId)(0x2F00 + slot);
  relation.panelId = (EpaperPanelId)panelId;
  relation.physicalColor = color;
  relation.renderingScope = color == EpaperPhysicalColor::BW
      ? EpaperRenderingScope::NativePanel
      : EpaperRenderingScope::MonochromeOnColorPanel;
  // V2 compatibility records grant only explicitly declared, pair-specific capabilities.
  // Never infer panel refresh support from the driver's generic API alone.
  relation.capabilities = capabilities;
  relation.driverHasFastPartialUpdate =
      base->driverHasFastPartialUpdate && driverHasFastPartialUpdate;
  relation.userReportedNormalDisplay = true;
  strncpy(externalPanelNames[slot], panelName, sizeof(externalPanelNames[slot]) - 1);
  externalPanelNames[slot][sizeof(externalPanelNames[slot]) - 1] = 0;
  strncpy(externalDriverNames[slot], base->driverDisplayName,
          sizeof(externalDriverNames[slot]) - 1);
  externalDriverNames[slot][sizeof(externalDriverNames[slot]) - 1] = 0;
  relation.panelDisplayName = externalPanelNames[slot];
  relation.driverDisplayName = externalDriverNames[slot];
  externalRelations[slot] = relation;
  ++externalRelationCount;
  return true;
}

DisplayAdapter::DisplayAdapter()
  : Adafruit_GFX(GxEPD2_290_T5D::WIDTH, GxEPD2_290_T5D::HEIGHT),
    _configured(false), _model(DISPLAY_DEFAULT_MODEL),
    _refreshMode(DISPLAY_DEFAULT_REFRESH), _rotation(0),
    _resolvedRefresh(EpaperResolvedRefresh::FullOnly) {}

DisplayAdapter::~DisplayAdapter() { destroyBackend(); }

void* DisplayAdapter::backend() { return displayStorage; }
const void* DisplayAdapter::backend() const { return displayStorage; }

void DisplayAdapter::destroyBackend() {
  if (!_configured) return;
  switch (_model) {
    case DISPLAY_MODEL_T5: reinterpret_cast<T5DisplayType*>(backend())->~T5DisplayType(); break;
    case DISPLAY_MODEL_T5D: reinterpret_cast<T5DDisplayType*>(backend())->~T5DDisplayType(); break;
    case DISPLAY_MODEL_T94: reinterpret_cast<T94DisplayType*>(backend())->~T94DisplayType(); break;
    case DISPLAY_MODEL_T94_V2: reinterpret_cast<T94V2DisplayType*>(backend())->~T94V2DisplayType(); break;
    case DISPLAY_MODEL_154_D67: reinterpret_cast<BW154D67DisplayType*>(backend())->~BW154D67DisplayType(); break;
    case DISPLAY_MODEL_213_B74: reinterpret_cast<BW213B74DisplayType*>(backend())->~BW213B74DisplayType(); break;
    case DISPLAY_MODEL_420: reinterpret_cast<BW420DisplayType*>(backend())->~BW420DisplayType(); break;
    case DISPLAY_MODEL_154_T8: reinterpret_cast<BW154T8DisplayType*>(backend())->~BW154T8DisplayType(); break;
    case DISPLAY_MODEL_213_B72: reinterpret_cast<BW213B72DisplayType*>(backend())->~BW213B72DisplayType(); break;
    case DISPLAY_MODEL_420_M01: reinterpret_cast<BW420M01DisplayType*>(backend())->~BW420M01DisplayType(); break;
    case DISPLAY_MODEL_154_M09: reinterpret_cast<BW154M09DisplayType*>(backend())->~BW154M09DisplayType(); break;
    case DISPLAY_MODEL_154_M10: reinterpret_cast<BW154M10DisplayType*>(backend())->~BW154M10DisplayType(); break;
    case DISPLAY_MODEL_213_B73: reinterpret_cast<BW213B73DisplayType*>(backend())->~BW213B73DisplayType(); break;
    case DISPLAY_MODEL_213_BN: reinterpret_cast<BW213BNDisplayType*>(backend())->~BW213BNDisplayType(); break;
    case DISPLAY_MODEL_420_GDEY042T81: reinterpret_cast<BW420GDEY042T81DisplayType*>(backend())->~BW420GDEY042T81DisplayType(); break;
    default: break;
  }
  _configured = false;
}

bool DisplayAdapter::configure(uint8_t model, uint8_t refreshMode) {
  // Resolve legacy menu model IDs through exact panel-driver relations.
  // This prevents driver-level partial flags from bypassing pair capabilities.
  switch (model) {
    case DISPLAY_MODEL_T5:
      return configureRelation(EpaperPanelId::Weifeng290BlackWhite,
                               EpaperDriverId::GxEPD2_290_T5, refreshMode);
    case DISPLAY_MODEL_T5D:
      return configureRelation(EpaperPanelId::Weifeng290BlackWhite,
                               EpaperDriverId::GxEPD2_290_T5D, refreshMode);
    case DISPLAY_MODEL_T94:
      return configureRelation(EpaperPanelId::Hanshu290ThreeColor,
                               EpaperDriverId::GxEPD2_290_T94, refreshMode);
    case DISPLAY_MODEL_T94_V2:
      return configureRelation(EpaperPanelId::Hanshu290ThreeColor,
                               EpaperDriverId::GxEPD2_290_T94_V2, refreshMode);
    case DISPLAY_MODEL_154_D67:
      return configureRelation(EpaperPanelId::GDEH0154D67_BW,
                               EpaperDriverId::GxEPD2_154_D67, refreshMode);
    case DISPLAY_MODEL_213_B74:
      return configureRelation(EpaperPanelId::GDEM0213B74_BW,
                               EpaperDriverId::GxEPD2_213_B74, refreshMode);
    case DISPLAY_MODEL_420:
      return configureRelation(EpaperPanelId::GDEW042T2_BW,
                               EpaperDriverId::GxEPD2_420, refreshMode);
    case DISPLAY_MODEL_154_T8:
      return configureRelation(EpaperPanelId::GDEW0154T8_BW,
                               EpaperDriverId::GxEPD2_154_T8, refreshMode);
    case DISPLAY_MODEL_213_B72:
      return configureRelation(EpaperPanelId::GDEH0213B72_BW,
                               EpaperDriverId::GxEPD2_213_B72, refreshMode);
    case DISPLAY_MODEL_420_M01:
      return configureRelation(EpaperPanelId::GDEW042M01_BW,
                               EpaperDriverId::GxEPD2_420_M01, refreshMode);
    case DISPLAY_MODEL_154_M09:
      return configureRelation(EpaperPanelId::GDEW0154M09_BW, EpaperDriverId::GxEPD2_154_M09, refreshMode);
    case DISPLAY_MODEL_154_M10:
      return configureRelation(EpaperPanelId::GDEW0154M10_BW, EpaperDriverId::GxEPD2_154_M10, refreshMode);
    case DISPLAY_MODEL_213_B73:
      return configureRelation(EpaperPanelId::GDEH0213B73_BW, EpaperDriverId::GxEPD2_213_B73, refreshMode);
    case DISPLAY_MODEL_213_BN:
      return configureRelation(EpaperPanelId::DEPG0213BN_BW, EpaperDriverId::GxEPD2_213_BN, refreshMode);
    case DISPLAY_MODEL_420_GDEY042T81:
      return configureRelation(EpaperPanelId::GDEY042T81_BW, EpaperDriverId::GxEPD2_420_GDEY042T81, refreshMode);
    default:
      return false;
  }
}

bool DisplayAdapter::configureRelation(EpaperPanelId panelId, EpaperDriverId driverId,
                                          uint8_t refreshMode) {
  const EpaperPanelDriverRelation* relation = findEpaperRelation(panelId, driverId);
  if (!relation) return false;
  // Never alias T94_V2 to T94 or T5 to T5D; only construct exact compiled backends.
  uint8_t backendModel;
  switch (driverId) {
    case EpaperDriverId::GxEPD2_290_T94: backendModel = DISPLAY_MODEL_T94; break;
    case EpaperDriverId::GxEPD2_290_T94_V2: backendModel = DISPLAY_MODEL_T94_V2; break;
    case EpaperDriverId::GxEPD2_290_T5: backendModel = DISPLAY_MODEL_T5; break;
    case EpaperDriverId::GxEPD2_290_T5D: backendModel = DISPLAY_MODEL_T5D; break;
    case EpaperDriverId::GxEPD2_154_D67: backendModel = DISPLAY_MODEL_154_D67; break;
    case EpaperDriverId::GxEPD2_213_B74: backendModel = DISPLAY_MODEL_213_B74; break;
    case EpaperDriverId::GxEPD2_420: backendModel = DISPLAY_MODEL_420; break;
    case EpaperDriverId::GxEPD2_154_T8: backendModel = DISPLAY_MODEL_154_T8; break;
    case EpaperDriverId::GxEPD2_213_B72: backendModel = DISPLAY_MODEL_213_B72; break;
    case EpaperDriverId::GxEPD2_420_M01: backendModel = DISPLAY_MODEL_420_M01; break;
    case EpaperDriverId::GxEPD2_154_M09: backendModel = DISPLAY_MODEL_154_M09; break;
    case EpaperDriverId::GxEPD2_154_M10: backendModel = DISPLAY_MODEL_154_M10; break;
    case EpaperDriverId::GxEPD2_213_B73: backendModel = DISPLAY_MODEL_213_B73; break;
    case EpaperDriverId::GxEPD2_213_BN: backendModel = DISPLAY_MODEL_213_BN; break;
    case EpaperDriverId::GxEPD2_420_GDEY042T81: backendModel = DISPLAY_MODEL_420_GDEY042T81; break;
    default: return false;
  }
  return configurePair(backendModel, refreshMode, relation->physicalColor,
                       relation->driverApiColor, relation->renderingScope,
                       relation->capabilities, relation->driverHasPartialUpdate,
                       relation->driverHasFastPartialUpdate);
}

bool DisplayAdapter::configurePair(uint8_t model, uint8_t refreshMode,
                                   EpaperPhysicalColor physicalColor,
                                   EpaperDriverApiColor driverApiColor,
                                   EpaperRenderingScope renderingScope,
                                   const EpaperPairCapabilities& pairCapabilities,
                                   bool driverHasPartialUpdate,
                                   bool driverHasFastPartialUpdate) {
  if (model != DISPLAY_MODEL_T5 && model != DISPLAY_MODEL_T5D &&
      model != DISPLAY_MODEL_T94 && model != DISPLAY_MODEL_T94_V2 &&
      model != DISPLAY_MODEL_154_D67 && model != DISPLAY_MODEL_213_B74 &&
      model != DISPLAY_MODEL_420 && model != DISPLAY_MODEL_154_T8 &&
      model != DISPLAY_MODEL_213_B72 && model != DISPLAY_MODEL_420_M01 &&
      model != DISPLAY_MODEL_154_M09 && model != DISPLAY_MODEL_154_M10 &&
      model != DISPLAY_MODEL_213_B73 && model != DISPLAY_MODEL_213_BN &&
      model != DISPLAY_MODEL_420_GDEY042T81) return false;
  if (refreshMode > DISPLAY_REFRESH_FORCE_FULL) return false;
  destroyBackend();
  _model = model;
  _refreshMode = refreshMode;
  _resolvedRefresh = resolveEpaperPairRefresh(
      pairCapabilities, physicalColor, driverApiColor, renderingScope,
      driverHasPartialUpdate, driverHasFastPartialUpdate);
  switch (_model) {
    case DISPLAY_MODEL_T5:
      new (backend()) T5DisplayType(GxEPD2_290_T5(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      break;
    case DISPLAY_MODEL_T5D:
      new (backend()) T5DDisplayType(GxEPD2_290_T5D(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      break;
    case DISPLAY_MODEL_T94:
      new (backend()) T94DisplayType(GxEPD2_290_T94(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      break;
    case DISPLAY_MODEL_T94_V2:
      new (backend()) T94V2DisplayType(GxEPD2_290_T94_V2(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      break;
    case DISPLAY_MODEL_154_D67:
      new (backend()) BW154D67DisplayType(GxEPD2_154_D67(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_154_D67::WIDTH; HEIGHT = GxEPD2_154_D67::HEIGHT;
      break;
    case DISPLAY_MODEL_213_B74:
      new (backend()) BW213B74DisplayType(GxEPD2_213_B74(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_213_B74::WIDTH; HEIGHT = GxEPD2_213_B74::HEIGHT;
      break;
    case DISPLAY_MODEL_420:
      new (backend()) BW420DisplayType(GxEPD2_420(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_420::WIDTH; HEIGHT = GxEPD2_420::HEIGHT;
      break;
    case DISPLAY_MODEL_154_T8:
      new (backend()) BW154T8DisplayType(GxEPD2_154_T8(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_154_T8::WIDTH; HEIGHT = GxEPD2_154_T8::HEIGHT;
      break;
    case DISPLAY_MODEL_213_B72:
      new (backend()) BW213B72DisplayType(GxEPD2_213_B72(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_213_B72::WIDTH; HEIGHT = GxEPD2_213_B72::HEIGHT;
      break;
    case DISPLAY_MODEL_420_M01:
      new (backend()) BW420M01DisplayType(GxEPD2_420_M01(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_420_M01::WIDTH; HEIGHT = GxEPD2_420_M01::HEIGHT;
      break;
    case DISPLAY_MODEL_154_M09:
      new (backend()) BW154M09DisplayType(GxEPD2_154_M09(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_154_M09::WIDTH; HEIGHT = GxEPD2_154_M09::HEIGHT;
      break;
    case DISPLAY_MODEL_154_M10:
      new (backend()) BW154M10DisplayType(GxEPD2_154_M10(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_154_M10::WIDTH; HEIGHT = GxEPD2_154_M10::HEIGHT;
      break;
    case DISPLAY_MODEL_213_B73:
      new (backend()) BW213B73DisplayType(GxEPD2_213_B73(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_213_B73::WIDTH_VISIBLE; HEIGHT = GxEPD2_213_B73::HEIGHT;
      break;
    case DISPLAY_MODEL_213_BN:
      new (backend()) BW213BNDisplayType(GxEPD2_213_BN(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_213_BN::WIDTH_VISIBLE; HEIGHT = GxEPD2_213_BN::HEIGHT;
      break;
    case DISPLAY_MODEL_420_GDEY042T81:
      new (backend()) BW420GDEY042T81DisplayType(GxEPD2_420_GDEY042T81(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
      WIDTH = GxEPD2_420_GDEY042T81::WIDTH; HEIGHT = GxEPD2_420_GDEY042T81::HEIGHT;
      break;
    default: return false;
  }
  if (_model == DISPLAY_MODEL_T5 || _model == DISPLAY_MODEL_T5D ||
      _model == DISPLAY_MODEL_T94 || _model == DISPLAY_MODEL_T94_V2) {
    WIDTH = GxEPD2_290_T5D::WIDTH;
    HEIGHT = GxEPD2_290_T5D::HEIGHT;
  }
  _configured = true;
  Adafruit_GFX::setRotation(_rotation);
  return true;
}

const char* DisplayAdapter::profileName() const {
  switch (_model) {
    case DISPLAY_MODEL_T5: return supportsPartial() ? "T5 (PARTIAL)" : "T5 (FULL ONLY)";
    case DISPLAY_MODEL_T5D: return supportsPartial() ? "T5D (PARTIAL)" : "T5D (FULL ONLY)";
    case DISPLAY_MODEL_T94: return supportsPartial() ? "T94 (PARTIAL)" : "T94 (FULL ONLY)";
    case DISPLAY_MODEL_T94_V2: return supportsPartial() ? "T94_V2 (PARTIAL)" : "T94_V2 (FULL ONLY)";
    case DISPLAY_MODEL_154_D67: return "1.54 D67 (FULL ONLY)";
    case DISPLAY_MODEL_213_B74: return "2.13 B74 (FULL ONLY)";
    case DISPLAY_MODEL_420_M01: return "4.2 M01 (FULL ONLY)";
    case DISPLAY_MODEL_154_M09: return "1.54 M09 (FULL ONLY)";
    case DISPLAY_MODEL_154_M10: return "1.54 M10 (FULL ONLY)";
    case DISPLAY_MODEL_213_B73: return "2.13 B73 (FULL ONLY)";
    case DISPLAY_MODEL_213_BN: return "2.13 BN (FULL ONLY)";
    case DISPLAY_MODEL_420_GDEY042T81: return "4.2 T81 (FULL ONLY)";
    case DISPLAY_MODEL_154_T8: return "1.54 T8 (FULL ONLY)";
    case DISPLAY_MODEL_213_B72: return "2.13 B72 (FULL ONLY)";
    case DISPLAY_MODEL_420: return "4.2 420 (FULL ONLY)";
    default: return "unknown";
  }
}

bool DisplayAdapter::shouldUseFullRefresh(bool forceFull, bool needFull, int partialCount) const {
  (void)partialCount;
  // Pair-specific capabilities decide whether partial refresh is legal.
  // Explicit full requests remain authoritative; no periodic full-refresh injection.
  if (forceFull || needFull || _refreshMode == DISPLAY_REFRESH_FORCE_FULL) return true;
  return _resolvedRefresh == EpaperResolvedRefresh::FullOnly;
}

void DisplayAdapter::init(uint32_t bitrate, bool initial, uint16_t resetDuration, bool pulldown) {
  if (!_configured) return;
  switch (_model) {
    case DISPLAY_MODEL_T5: reinterpret_cast<T5DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_T5D: reinterpret_cast<T5DDisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_T94: reinterpret_cast<T94DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_T94_V2: reinterpret_cast<T94V2DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_154_D67: reinterpret_cast<BW154D67DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_213_B74: reinterpret_cast<BW213B74DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_420: reinterpret_cast<BW420DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_154_T8: reinterpret_cast<BW154T8DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_213_B72: reinterpret_cast<BW213B72DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_420_M01: reinterpret_cast<BW420M01DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_154_M09: reinterpret_cast<BW154M09DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_154_M10: reinterpret_cast<BW154M10DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_213_B73: reinterpret_cast<BW213B73DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_213_BN: reinterpret_cast<BW213BNDisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    case DISPLAY_MODEL_420_GDEY042T81: reinterpret_cast<BW420GDEY042T81DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown); break;
    default: break;
  }
  // All configured backends wrap GxEPD2_EPD and expose epd2.setBusyCallback().
  switch (_model) {
    case DISPLAY_MODEL_T5: attachBusyTrace(reinterpret_cast<T5DisplayType*>(backend())); break;
    case DISPLAY_MODEL_T5D: attachBusyTrace(reinterpret_cast<T5DDisplayType*>(backend())); break;
    case DISPLAY_MODEL_T94: attachBusyTrace(reinterpret_cast<T94DisplayType*>(backend())); break;
    case DISPLAY_MODEL_T94_V2: attachBusyTrace(reinterpret_cast<T94V2DisplayType*>(backend())); break;
    case DISPLAY_MODEL_154_D67: attachBusyTrace(reinterpret_cast<BW154D67DisplayType*>(backend())); break;
    case DISPLAY_MODEL_213_B74: attachBusyTrace(reinterpret_cast<BW213B74DisplayType*>(backend())); break;
    case DISPLAY_MODEL_420: attachBusyTrace(reinterpret_cast<BW420DisplayType*>(backend())); break;
    case DISPLAY_MODEL_154_T8: attachBusyTrace(reinterpret_cast<BW154T8DisplayType*>(backend())); break;
    case DISPLAY_MODEL_213_B72: attachBusyTrace(reinterpret_cast<BW213B72DisplayType*>(backend())); break;
    case DISPLAY_MODEL_420_M01: attachBusyTrace(reinterpret_cast<BW420M01DisplayType*>(backend())); break;
    case DISPLAY_MODEL_154_M09: attachBusyTrace(reinterpret_cast<BW154M09DisplayType*>(backend())); break;
    case DISPLAY_MODEL_154_M10: attachBusyTrace(reinterpret_cast<BW154M10DisplayType*>(backend())); break;
    case DISPLAY_MODEL_213_B73: attachBusyTrace(reinterpret_cast<BW213B73DisplayType*>(backend())); break;
    case DISPLAY_MODEL_213_BN: attachBusyTrace(reinterpret_cast<BW213BNDisplayType*>(backend())); break;
    case DISPLAY_MODEL_420_GDEY042T81: attachBusyTrace(reinterpret_cast<BW420GDEY042T81DisplayType*>(backend())); break;
    default: break;
  }
}

void DisplayAdapter::setRotation(uint8_t r) {
  _rotation = r & 3;
  Adafruit_GFX::setRotation(_rotation);
  if (!_configured) return;
  switch (_model) {
    case DISPLAY_MODEL_T5: reinterpret_cast<T5DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_T5D: reinterpret_cast<T5DDisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_T94: reinterpret_cast<T94DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_T94_V2: reinterpret_cast<T94V2DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_154_D67: reinterpret_cast<BW154D67DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_213_B74: reinterpret_cast<BW213B74DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_420: reinterpret_cast<BW420DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_154_T8: reinterpret_cast<BW154T8DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_213_B72: reinterpret_cast<BW213B72DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_420_M01: reinterpret_cast<BW420M01DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_154_M09: reinterpret_cast<BW154M09DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_154_M10: reinterpret_cast<BW154M10DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_213_B73: reinterpret_cast<BW213B73DisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_213_BN: reinterpret_cast<BW213BNDisplayType*>(backend())->setRotation(_rotation); break;
    case DISPLAY_MODEL_420_GDEY042T81: reinterpret_cast<BW420GDEY042T81DisplayType*>(backend())->setRotation(_rotation); break;
    default: break;
  }
}

#define DISPLAY_FORWARD_VOID(method, ...) \
  do { if (!_configured) return; \
    switch (_model) { \
      case DISPLAY_MODEL_T5: reinterpret_cast<T5DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_T5D: reinterpret_cast<T5DDisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_T94: reinterpret_cast<T94DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_T94_V2: reinterpret_cast<T94V2DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_154_D67: reinterpret_cast<BW154D67DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_213_B74: reinterpret_cast<BW213B74DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_420: reinterpret_cast<BW420DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_154_T8: reinterpret_cast<BW154T8DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_213_B72: reinterpret_cast<BW213B72DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_420_M01: reinterpret_cast<BW420M01DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_154_M09: reinterpret_cast<BW154M09DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_154_M10: reinterpret_cast<BW154M10DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_213_B73: reinterpret_cast<BW213B73DisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_213_BN: reinterpret_cast<BW213BNDisplayType*>(backend())->method(__VA_ARGS__); break; \
      case DISPLAY_MODEL_420_GDEY042T81: reinterpret_cast<BW420GDEY042T81DisplayType*>(backend())->method(__VA_ARGS__); break; \
      default: break; \
    } \
  } while (0)

void DisplayAdapter::setFullWindow() { DISPLAY_FORWARD_VOID(setFullWindow); }
void DisplayAdapter::setPartialWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h) { DISPLAY_FORWARD_VOID(setPartialWindow, x, y, w, h); }
void DisplayAdapter::firstPage() { DISPLAY_FORWARD_VOID(firstPage); }

bool DisplayAdapter::nextPage() {
  if (!_configured) return false;
  const int busyBefore = digitalRead(10);
  const int misoBefore = digitalRead(13);
  resetBusyTrace();
  bool more = false;
  switch (_model) {
    case DISPLAY_MODEL_T5: more = reinterpret_cast<T5DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_T5D: more = reinterpret_cast<T5DDisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_T94: more = reinterpret_cast<T94DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_T94_V2: more = reinterpret_cast<T94V2DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_154_D67: more = reinterpret_cast<BW154D67DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_213_B74: more = reinterpret_cast<BW213B74DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_420: more = reinterpret_cast<BW420DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_154_T8: more = reinterpret_cast<BW154T8DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_213_B72: more = reinterpret_cast<BW213B72DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_420_M01: more = reinterpret_cast<BW420M01DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_154_M09: more = reinterpret_cast<BW154M09DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_154_M10: more = reinterpret_cast<BW154M10DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_213_B73: more = reinterpret_cast<BW213B73DisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_213_BN: more = reinterpret_cast<BW213BNDisplayType*>(backend())->nextPage(); break;
    case DISPLAY_MODEL_420_GDEY042T81: more = reinterpret_cast<BW420GDEY042T81DisplayType*>(backend())->nextPage(); break;
    default: break;
  }
  printBusyTrace("nextPage", busyBefore, misoBefore);
  return more;
}

void DisplayAdapter::powerOff() {
  if (!_configured) return;
  const int busyBefore = digitalRead(10);
  const int misoBefore = digitalRead(13);
  resetBusyTrace();
  DISPLAY_FORWARD_VOID(powerOff);
  printBusyTrace("powerOff", busyBefore, misoBefore);
}
void DisplayAdapter::fillScreen(uint16_t c) { DISPLAY_FORWARD_VOID(fillScreen, c); }
void DisplayAdapter::drawPixel(int16_t x, int16_t y, uint16_t c) { DISPLAY_FORWARD_VOID(drawPixel, x, y, c); }
void DisplayAdapter::drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) { DISPLAY_FORWARD_VOID(drawFastHLine, x, y, w, c); }
void DisplayAdapter::drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) { DISPLAY_FORWARD_VOID(drawFastVLine, x, y, h, c); }
void DisplayAdapter::drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t c) { DISPLAY_FORWARD_VOID(drawLine, x0, y0, x1, y1, c); }
void DisplayAdapter::drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) { DISPLAY_FORWARD_VOID(drawRect, x, y, w, h, c); }
void DisplayAdapter::fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) { DISPLAY_FORWARD_VOID(fillRect, x, y, w, h, c); }
void DisplayAdapter::fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, uint16_t c) { DISPLAY_FORWARD_VOID(fillTriangle, x0, y0, x1, y1, x2, y2, c); }
#undef DISPLAY_FORWARD_VOID

bool beginDisplayRefresh(bool forceFull) {
  extern DisplayAdapter display;
  const bool doFull = display.shouldUseFullRefresh(forceFull, needFullRefresh, partialRefreshCount);
  Serial.printf("\n[DISPLAY] profile=%s partial=%d forceFull=%d needFull=%d count=%d full=%d\n",
                display.profileName(), display.supportsPartial(), forceFull, needFullRefresh, partialRefreshCount, doFull);
  if (doFull) {
    display.setFullWindow();
    partialRefreshCount = 0;
    needFullRefresh = false;
  } else {
    display.setPartialWindow(0, 0, display.width(), display.height());
    partialRefreshCount++;
  }
  portENTER_CRITICAL(&keyEventMux);
  displayRefreshInProgress = true;
  portEXIT_CRITICAL(&keyEventMux);
  return doFull;
}

void endDisplayRefresh() {
  portENTER_CRITICAL(&keyEventMux);
  displayRefreshInProgress = false;
  portEXIT_CRITICAL(&keyEventMux);
}

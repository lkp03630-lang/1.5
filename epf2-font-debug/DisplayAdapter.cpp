#include <Arduino.h>
#include <new>
#include "DisplayAdapter.h"

// 与主程序硬件引脚定义保持一致。
#ifndef EPD_CS
#define EPD_CS 7
#define EPD_DC 3
#define EPD_RST 2
#define EPD_BUSY 10
#endif

namespace {
constexpr size_t DISPLAY_STORAGE_SIZE =
  sizeof(T5DisplayType) > sizeof(T5DDisplayType) ? (sizeof(T5DisplayType) > sizeof(T94DisplayType) ? sizeof(T5DisplayType) : sizeof(T94DisplayType)) : (sizeof(T5DDisplayType) > sizeof(T94DisplayType) ? sizeof(T5DDisplayType) : sizeof(T94DisplayType));
constexpr size_t DISPLAY_STORAGE_ALIGN =
  alignof(T5DisplayType) > alignof(T5DDisplayType) ? (alignof(T5DisplayType) > alignof(T94DisplayType) ? alignof(T5DisplayType) : alignof(T94DisplayType)) : (alignof(T5DDisplayType) > alignof(T94DisplayType) ? alignof(T5DDisplayType) : alignof(T94DisplayType));
alignas(DISPLAY_STORAGE_ALIGN) uint8_t displayStorage[DISPLAY_STORAGE_SIZE];
}

extern int partialRefreshCount;
extern bool needFullRefresh;
extern volatile bool displayRefreshInProgress;
extern portMUX_TYPE keyEventMux;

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
  if (_model == DISPLAY_MODEL_T5D)
    reinterpret_cast<T5DDisplayType*>(backend())->~T5DDisplayType();
  else if (_model == DISPLAY_MODEL_T5)
    reinterpret_cast<T5DisplayType*>(backend())->~T5DisplayType();
  else
    reinterpret_cast<T94DisplayType*>(backend())->~T94DisplayType();
  _configured = false;
}

bool DisplayAdapter::configure(uint8_t model, uint8_t refreshMode) {
  // Legacy menu compatibility: T5/T5D are native BW panels.
  // T94 is reserved for the user-reported Hanshu 2.9 three-color panel and
  // must remain full-refresh-only; never treat it as a generic BW panel.
  EpaperPairCapabilities caps;
  if (model == DISPLAY_MODEL_T94) {
    caps.partialWindowAddressing = EpaperCapability::Unknown;
    caps.partialRefresh = EpaperCapability::NotSupported;
    caps.fastPartialRefresh = EpaperCapability::NotSupported;
    caps.blackWhiteDifferential = EpaperCapability::NotSupported;
    caps.colorPlanePartialRefresh = EpaperCapability::NotSupported;
    return configurePair(model, refreshMode, EpaperPhysicalColor::ThreeColor,
                         EpaperDriverApiColor::BW, EpaperRenderingScope::MonochromeOnColorPanel,
                         caps, true, false);
  }
  caps.partialWindowAddressing = EpaperCapability::Supported;
  caps.partialRefresh = EpaperCapability::Supported;
  return configurePair(model, refreshMode, EpaperPhysicalColor::BW,
                       EpaperDriverApiColor::BW, EpaperRenderingScope::NativePanel,
                       caps, true, model == DISPLAY_MODEL_T5);
}

bool DisplayAdapter::configureRelation(EpaperPanelId panelId, EpaperDriverId driverId,
                                          uint8_t refreshMode) {
  const EpaperPanelDriverRelation* relation = findEpaperRelation(panelId, driverId);
  if (!relation) return false;
  // Never alias T94_V2 to T94 or T5 to T5D; only construct exact compiled backends.
  uint8_t backendModel;
  switch (driverId) {
    case EpaperDriverId::GxEPD2_290_T94: backendModel = DISPLAY_MODEL_T94; break;
    case EpaperDriverId::GxEPD2_290_T5: backendModel = DISPLAY_MODEL_T5; break;
    case EpaperDriverId::GxEPD2_290_T5D: backendModel = DISPLAY_MODEL_T5D; break;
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
  if (model != DISPLAY_MODEL_T5 && model != DISPLAY_MODEL_T5D && model != DISPLAY_MODEL_T94) return false;
  if (refreshMode > DISPLAY_REFRESH_FORCE_FULL) return false;
  destroyBackend();
  _model = model;
  _refreshMode = refreshMode;
  _resolvedRefresh = resolveEpaperPairRefresh(
      pairCapabilities, physicalColor, driverApiColor, renderingScope,
      driverHasPartialUpdate, driverHasFastPartialUpdate);
  if (_model == DISPLAY_MODEL_T5) {
    new (backend()) T5DisplayType(GxEPD2_290_T5(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
  } else if (_model == DISPLAY_MODEL_T5D) {
    new (backend()) T5DDisplayType(GxEPD2_290_T5D(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
  } else {
    new (backend()) T94DisplayType(GxEPD2_290_T94(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
  }
  _configured = true;
  Adafruit_GFX::setRotation(_rotation);
  return true;
}

const char* DisplayAdapter::profileName() const {
  if (_model == DISPLAY_MODEL_T5) return supportsPartial() ? "T5 (PARTIAL)" : "T5 (FULL ONLY)";
  if (_model == DISPLAY_MODEL_T5D) return supportsPartial() ? "T5D (PARTIAL)" : "T5D (FULL ONLY)";
  return supportsPartial() ? "T94 (PARTIAL)" : "T94 (FULL ONLY)";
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
  if (_model == DISPLAY_MODEL_T5)
    reinterpret_cast<T5DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown);
  else if (_model == DISPLAY_MODEL_T5D)
    reinterpret_cast<T5DDisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown);
  else
    reinterpret_cast<T94DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown);
}

void DisplayAdapter::setRotation(uint8_t r) {
  _rotation = r & 3;
  Adafruit_GFX::setRotation(_rotation);
  if (!_configured) return;
  if (_model == DISPLAY_MODEL_T5) reinterpret_cast<T5DisplayType*>(backend())->setRotation(_rotation);
  else if (_model == DISPLAY_MODEL_T5D) reinterpret_cast<T5DDisplayType*>(backend())->setRotation(_rotation);
  else reinterpret_cast<T94DisplayType*>(backend())->setRotation(_rotation);
}

#define DISPLAY_FORWARD_VOID(method, ...) \
  do { if (!_configured) return; \
    if (_model == DISPLAY_MODEL_T5) reinterpret_cast<T5DisplayType*>(backend())->method(__VA_ARGS__); \
    else if (_model == DISPLAY_MODEL_T5D) reinterpret_cast<T5DDisplayType*>(backend())->method(__VA_ARGS__); \
    else reinterpret_cast<T94DisplayType*>(backend())->method(__VA_ARGS__); \
  } while (0)

void DisplayAdapter::setFullWindow() { DISPLAY_FORWARD_VOID(setFullWindow); }
void DisplayAdapter::setPartialWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h) { DISPLAY_FORWARD_VOID(setPartialWindow, x, y, w, h); }
void DisplayAdapter::firstPage() { DISPLAY_FORWARD_VOID(firstPage); }
bool DisplayAdapter::nextPage() {
  if (!_configured) return false;
  if (_model == DISPLAY_MODEL_T5) return reinterpret_cast<T5DisplayType*>(backend())->nextPage();
  if (_model == DISPLAY_MODEL_T5D) return reinterpret_cast<T5DDisplayType*>(backend())->nextPage();
  return reinterpret_cast<T94DisplayType*>(backend())->nextPage();
}
void DisplayAdapter::powerOff() { DISPLAY_FORWARD_VOID(powerOff); }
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

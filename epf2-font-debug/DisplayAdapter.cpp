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
  sizeof(T5DDisplayType) > sizeof(T94DisplayType) ? sizeof(T5DDisplayType) : sizeof(T94DisplayType);
constexpr size_t DISPLAY_STORAGE_ALIGN =
  alignof(T5DDisplayType) > alignof(T94DisplayType) ? alignof(T5DDisplayType) : alignof(T94DisplayType);
alignas(DISPLAY_STORAGE_ALIGN) uint8_t displayStorage[DISPLAY_STORAGE_SIZE];
}

extern int partialRefreshCount;
extern bool needFullRefresh;
extern volatile bool displayRefreshInProgress;
extern portMUX_TYPE keyEventMux;

DisplayAdapter::DisplayAdapter()
  : Adafruit_GFX(GxEPD2_290_T5D::WIDTH, GxEPD2_290_T5D::HEIGHT),
    _configured(false), _model(DISPLAY_DEFAULT_MODEL),
    _refreshMode(DISPLAY_DEFAULT_REFRESH), _rotation(0) {}

DisplayAdapter::~DisplayAdapter() { destroyBackend(); }

void* DisplayAdapter::backend() { return displayStorage; }
const void* DisplayAdapter::backend() const { return displayStorage; }

void DisplayAdapter::destroyBackend() {
  if (!_configured) return;
  if (_model == DISPLAY_MODEL_T5D)
    reinterpret_cast<T5DDisplayType*>(backend())->~T5DDisplayType();
  else
    reinterpret_cast<T94DisplayType*>(backend())->~T94DisplayType();
  _configured = false;
}

bool DisplayAdapter::configure(uint8_t model, uint8_t refreshMode) {
  if (model != DISPLAY_MODEL_T5D && model != DISPLAY_MODEL_T94) return false;
  if (refreshMode > DISPLAY_REFRESH_FORCE_FULL) return false;
  destroyBackend();
  _model = model;
  _refreshMode = refreshMode;
  if (_model == DISPLAY_MODEL_T5D) {
    new (backend()) T5DDisplayType(GxEPD2_290_T5D(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
  } else {
    new (backend()) T94DisplayType(GxEPD2_290_T94(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
  }
  _configured = true;
  Adafruit_GFX::setRotation(_rotation);
  return true;
}

const char* DisplayAdapter::profileName() const {
  return _model == DISPLAY_MODEL_T5D ? "T5D BLACK/WHITE" : "T94 THREE-COLOR (BW DRAW / FULL REFRESH)";
}

bool DisplayAdapter::shouldUseFullRefresh(bool forceFull, bool needFull, int partialCount) const {
  // 用户明确请求全刷、页面切换要求全刷、T94 三色屏、强制全刷模式均优先。
  if (forceFull || needFull || _model == DISPLAY_MODEL_T94 || _refreshMode == DISPLAY_REFRESH_FORCE_FULL) return true;
  // 优先局刷模式：保留显式全刷请求，但不按 10 次局刷周期自动插入全刷。
  if (_refreshMode == DISPLAY_REFRESH_PREFER_PARTIAL && _model == DISPLAY_MODEL_T5D) return false;
  // 自动模式：T5D 沿用原来的 10 次局刷后转全刷策略。
  return partialCount >= FULL_REFRESH_INTERVAL;
}

void DisplayAdapter::init(uint32_t bitrate, bool initial, uint16_t resetDuration, bool pulldown) {
  if (!_configured) return;
  if (_model == DISPLAY_MODEL_T5D)
    reinterpret_cast<T5DDisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown);
  else
    reinterpret_cast<T94DisplayType*>(backend())->init(bitrate, initial, resetDuration, pulldown);
}

void DisplayAdapter::setRotation(uint8_t r) {
  _rotation = r & 3;
  Adafruit_GFX::setRotation(_rotation);
  if (!_configured) return;
  if (_model == DISPLAY_MODEL_T5D) reinterpret_cast<T5DDisplayType*>(backend())->setRotation(_rotation);
  else reinterpret_cast<T94DisplayType*>(backend())->setRotation(_rotation);
}

#define DISPLAY_FORWARD_VOID(method, ...) \
  do { if (!_configured) return; \
    if (_model == DISPLAY_MODEL_T5D) reinterpret_cast<T5DDisplayType*>(backend())->method(__VA_ARGS__); \
    else reinterpret_cast<T94DisplayType*>(backend())->method(__VA_ARGS__); \
  } while (0)

void DisplayAdapter::setFullWindow() { DISPLAY_FORWARD_VOID(setFullWindow); }
void DisplayAdapter::setPartialWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h) { DISPLAY_FORWARD_VOID(setPartialWindow, x, y, w, h); }
void DisplayAdapter::firstPage() { DISPLAY_FORWARD_VOID(firstPage); }
bool DisplayAdapter::nextPage() {
  if (!_configured) return false;
  return _model == DISPLAY_MODEL_T5D ? reinterpret_cast<T5DDisplayType*>(backend())->nextPage()
                                     : reinterpret_cast<T94DisplayType*>(backend())->nextPage();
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

#pragma once

#include <Arduino.h>
#include <Adafruit_GFX.h>
#include "DisplayConfig.h"
#include "EpaperPairRefresh.h"
#include "EpaperPanelRegistry.h"

// 统一绘图门面：同时满足 GxEPD2 分页接口和 U8g2 的 Adafruit_GFX& 要求。
// 内部仅构造当前型号的一个后端，避免两份 framebuffer 同时占用 RAM。
class DisplayAdapter : public Adafruit_GFX {
public:
  DisplayAdapter();
  ~DisplayAdapter();

  bool configure(uint8_t model, uint8_t refreshMode);
  bool configureRelation(EpaperPanelId panelId, EpaperDriverId driverId, uint8_t refreshMode);
  bool configurePair(uint8_t model, uint8_t refreshMode,
                     EpaperPhysicalColor physicalColor,
                     EpaperDriverApiColor driverApiColor,
                     EpaperRenderingScope renderingScope,
                     const EpaperPairCapabilities& pairCapabilities,
                     bool driverHasPartialUpdate,
                     bool driverHasFastPartialUpdate);
  bool isConfigured() const { return _configured; }
  uint8_t model() const { return _model; }
  uint8_t refreshMode() const { return _refreshMode; }
  bool supportsPartial() const { return _resolvedRefresh != EpaperResolvedRefresh::FullOnly; }
  const char* profileName() const;
  bool shouldUseFullRefresh(bool forceFull, bool needFull, int partialCount) const;

  void init(uint32_t serial_diag_bitrate = 0, bool initial = true,
            uint16_t reset_duration = 10, bool pulldown_rst_mode = false);
  void setRotation(uint8_t rotation);
  void setFullWindow();
  void setPartialWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h);
  void firstPage();
  bool nextPage();
  void powerOff();
  // Read-only BUSY/MISO sampling inside GxEPD2 busy waits; never changes pin modes or levels.
  void fillScreen(uint16_t color);

  void drawPixel(int16_t x, int16_t y, uint16_t color) override;
  void drawFastHLine(int16_t x, int16_t y, int16_t w, uint16_t color) override;
  void drawFastVLine(int16_t x, int16_t y, int16_t h, uint16_t color) override;
  void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t color) override;
  void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override;
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) override;
  void fillTriangle(int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                    int16_t x2, int16_t y2, uint16_t color);

private:
  void destroyBackend();
  void* backend();
  const void* backend() const;
  bool _configured;
  uint8_t _model;
  uint8_t _refreshMode;
  uint8_t _rotation;
  EpaperResolvedRefresh _resolvedRefresh;
};

bool beginDisplayRefresh(bool forceFull = false);
void endDisplayRefresh();

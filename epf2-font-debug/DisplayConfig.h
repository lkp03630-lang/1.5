#pragma once

#include <Arduino.h>
#include <GxEPD2_BW.h>
// GxEPD2_BW.h 会从库内 epd/ 子目录按 __has_include 自动引入驱动头文件。
// 不要直接写 <GxEPD2_290_T5D.h> 这种根目录路径。

// 屏幕配置持久化在独立的 Preferences namespace: displaycfg
// 增加屏幕时，在此增加型号枚举及对应后端，不改变阅读器主体。
enum DisplayModel : uint8_t {
  DISPLAY_MODEL_T5D = 0,
  DISPLAY_MODEL_T94 = 1,
  DISPLAY_MODEL_T5 = 2,
  DISPLAY_MODEL_154_D67 = 3,
  DISPLAY_MODEL_213_B74 = 4,
  DISPLAY_MODEL_420 = 5,
  DISPLAY_MODEL_154_T8 = 6,
  DISPLAY_MODEL_213_B72 = 7,
  DISPLAY_MODEL_420_M01 = 8
};

enum DisplayRefreshMode : uint8_t {
  DISPLAY_REFRESH_AUTO = 0,
  DISPLAY_REFRESH_PREFER_PARTIAL = 1,
  DISPLAY_REFRESH_FORCE_FULL = 2
};

static constexpr const char* DISPLAY_CONFIG_NAMESPACE = "displaycfg";
static constexpr uint8_t DISPLAY_CONFIG_VERSION = 2;
static constexpr uint8_t DISPLAY_DEFAULT_MODEL = DISPLAY_MODEL_T5D;
static constexpr uint8_t DISPLAY_DEFAULT_REFRESH = DISPLAY_REFRESH_AUTO;

#define MAX_DISPLAY_BUFFER_SIZE 65536ul
#ifndef MAX_HEIGHT
#define MAX_HEIGHT(EPD) \
  (EPD::HEIGHT <= MAX_DISPLAY_BUFFER_SIZE / (EPD::WIDTH / 8) \
    ? EPD::HEIGHT \
    : MAX_DISPLAY_BUFFER_SIZE / (EPD::WIDTH / 8))
#endif

using T5DisplayType = GxEPD2_BW<GxEPD2_290_T5, MAX_HEIGHT(GxEPD2_290_T5)>;
using T5DDisplayType = GxEPD2_BW<GxEPD2_290_T5D, MAX_HEIGHT(GxEPD2_290_T5D)>;
using T94DisplayType = GxEPD2_BW<GxEPD2_290_T94, MAX_HEIGHT(GxEPD2_290_T94)>;
using BW154D67DisplayType = GxEPD2_BW<GxEPD2_154_D67, MAX_HEIGHT(GxEPD2_154_D67)>;
using BW213B74DisplayType = GxEPD2_BW<GxEPD2_213_B74, MAX_HEIGHT(GxEPD2_213_B74)>;
using BW420DisplayType = GxEPD2_BW<GxEPD2_420, MAX_HEIGHT(GxEPD2_420)>;
using BW154T8DisplayType = GxEPD2_BW<GxEPD2_154_T8, MAX_HEIGHT(GxEPD2_154_T8)>;
using BW213B72DisplayType = GxEPD2_BW<GxEPD2_213_B72, MAX_HEIGHT(GxEPD2_213_B72)>;
using BW420M01DisplayType = GxEPD2_BW<GxEPD2_420_M01, MAX_HEIGHT(GxEPD2_420_M01)>;

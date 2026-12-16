#pragma once
#include "DisplayConfig.h"

// This header deliberately contains IDs/metadata only. The actual GxEPD2
// template instances must be compiled in a .cpp/.ino factory because each
// display class has a different C++ type.

enum class DisplayDriverId : uint16_t {
  None = 0,
  // 1.54 BW
  GxEPD2_154 = 101, GxEPD2_154_D67, GxEPD2_154_T8, GxEPD2_154_M09,
  GxEPD2_154_M10, GxEPD2_154_GDEY0154D67,
  // 2.13 BW
  GxEPD2_213 = 201, GxEPD2_213_B72, GxEPD2_213_B73, GxEPD2_213_B74,
  GxEPD2_213_flex, GxEPD2_213_M21, GxEPD2_213_T5D, GxEPD2_213_BN,
  GxEPD2_213_GDEY0213B74,
  // 2.9 BW
  GxEPD2_290 = 301, GxEPD2_290_T5, GxEPD2_290_T5D, GxEPD2_290_I6FD,
  GxEPD2_290_T94, GxEPD2_290_T94_V2, GxEPD2_290_BS, GxEPD2_290_M06,
  GxEPD2_290_GDEY029T94, GxEPD2_290_GDEY029T71H,
  // 4.2 BW
  GxEPD2_420 = 401, GxEPD2_420_M01, GxEPD2_420_GDEY042T81,
  GxEPD2_420_GYE042A87, GxEPD2_420_SE0420NQ04,
  // 3-color
  GxEPD2_154c = 501, GxEPD2_154_Z90c,
  GxEPD2_213c = 511, GxEPD2_213_Z19c, GxEPD2_213_Z98c,
  GxEPD2_290c = 521, GxEPD2_290_Z13c, GxEPD2_290_C90c,
  GxEPD2_420c = 531, GxEPD2_420c_Z21, GxEPD2_420c_GDEY042Z98,
  // 4-color
  GxEPD2_154c_GDEM0154F51H = 601,
  GxEPD2_213c_GDEY0213F51,
  GxEPD2_290c_GDEY029F51H,
  GxEPD2_420c_GDEY0420F51
};

enum class CompatibilityLevel : uint8_t {
  Candidate = 0,
  OfficialPanelEntry = 1,
  HardwareTestPending = 2,
  HardwareVerified = 3
};

struct DisplayRegistryEntry {
  uint16_t panelId;
  DisplayDriverId driverId;
  DisplaySize size;
  DisplayColor physicalPanelColor;
  DisplayDriverApiColor driverApiColor;
  DisplayRenderingScope renderingScope;
  uint16_t width;
  uint16_t visibleWidth;
  uint16_t height;
  CompatibilityLevel level;
  bool hasPartialUpdate;       // Driver-class declaration only
  bool hasFastPartialUpdate;   // Driver-class declaration only
  DisplayPairCapabilities pairCapabilities; // Validated for this exact panel+driver+render path
  bool hardwareVerified;
};

// Safety rules:
// 1. Never auto-probe multiple unverified panel drivers on a bare panel.
// 2. Do not infer compatibility from controller, resolution, or diagonal size.
// 3. Do not expose a driver until its factory branch is compiled and tested.
// 4. Unknown IDs/config versions -> return to the screen setup menu.
// 5. Only CompatibilityLevel::HardwareVerified may be silently auto-selected.

// Integration point to implement in the reader's DisplayFactory.cpp:
// bool createDisplay(DisplayDriverId id);
// Each case constructs the exact GxEPD2_<...> template and calls the
// corresponding GxEPD2_BW / GxEPD2_3C / GxEPD2_4C wrapper.
// Do not try to return unlike template types from one C++ function; use a
// common virtual adapter or a tagged union of adapter pointers.


// Important integration rule:
// - HANSHU_290_3C + T94/T94_V2: physicalPanelColor=ThreeColor,
//   driverApiColor=BW, renderingScope=MonochromeOnColorPanel;
//   pair capabilities disable partial refresh, so this pair is full-only.
// - A genuine BW panel using the same BW driver has its OWN registry edge and
//   pairCapabilities. Its validated partial refresh remains enabled.
// Never use a global "if driver is BW then disable partial" condition.

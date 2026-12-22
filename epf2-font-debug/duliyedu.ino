// Build 403 precheck follow-up: validate GPIO13 LOW hold expression without whitespace assumptions.
// Build 400 GPIO13 sleep-pad reset validation is paired with prebuild_check.py.
// Build 408 follow-up: RTC power-domain validation ignores comments.
#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <GxEPD2_BW.h>
#include "DisplayConfig.h"
#include "DisplayAdapter.h"
#include "KeyEvent.h"
#include "WqyEpf2Font.h"
#include <U8g2_for_Adafruit_GFX.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>
#include <time.h>

// CI supplies BuildInfo.h with the exact GitHub Actions run number.
// Local Arduino IDE builds remain clearly identifiable as "local".
#if __has_include("BuildInfo.h")
#include "BuildInfo.h"
#endif
#ifndef FIRMWARE_BUILD
#define FIRMWARE_BUILD "local"
#endif

// ==================== 硬件引脚 ====================
#define EPD_SCK 4
#define EPD_MISO 13
#define EPD_MOSI 6
#define EPD_CS 7
#define EPD_DC 3
#define EPD_RST 2
#define EPD_BUSY 10
#define SD_CS 18

#define KEY_MODE 1
#define KEY_UP 12
#define KEY_DOWN 0

// 三键统一消抖；短按不额外等待，长按与方向键连发由统一状态机判定。
#define KEY_DEBOUNCE_MS 35
#define KEY_LONG_PRESS_MS 550
// On the main home screen, a deliberate 3-second MODE hold starts Wi-Fi.
#define WIFI_MANUAL_START_HOLD_MS 3000
// 方向键先保留清晰的单击窗口；持续按住较久才进入低速连发。
#define KEY_REPEAT_START_MS 700
#define KEY_REPEAT_INITIAL_MS 260
#define KEY_REPEAT_FAST_MS 180
#define KEY_REPEAT_ACCEL_AFTER 3

// ==================== 驱动与全局对象 ====================
DisplayAdapter display;
U8G2_FOR_ADAFRUIT_GFX u8g2Fonts;
Preferences prefs;
int partialRefreshCount = 0;

// Temporary hardware-isolation build: suppress software RGB pulses while
// retaining display refresh and UART diagnostics. If the observed lamp still
// flashes, it is not being caused by pulseWorkLed()/GPIO8 activity requests.
#define GPIO8_WORK_LED_ISOLATION_TEST 1

// GPIO8 is the DevKitM-1 addressable RGB work indicator.
static TaskHandle_t workLedPulseTaskHandle = nullptr;
static volatile bool workLedShutdownRequested = false;
static volatile bool workLedShutdownComplete = false;
static void workLedPulseTask(void *parameter) {
  (void)parameter;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (workLedShutdownRequested) {
      rgbLedWrite(8, 0, 0, 0);
      workLedShutdownComplete = true;
      vTaskSuspend(nullptr);
    }
    rgbLedWrite(8, 18, 0, 0);
    vTaskDelay(pdMS_TO_TICKS(55));
    rgbLedWrite(8, 0, 0, 0);
    Serial.println("[LED] activity pulse completed (GPIO8 RGB off)");
    if (workLedShutdownRequested) {
      workLedShutdownComplete = true;
      vTaskSuspend(nullptr);
    }
    (void)ulTaskNotifyTake(pdTRUE, 0);
  }
}
static void pulseWorkLed() {
#if GPIO8_WORK_LED_ISOLATION_TEST
  // Deliberately suppress all normal-operation GPIO8 activity pulses.
  return;
#else
  if (workLedPulseTaskHandle && !workLedShutdownRequested)
    xTaskNotifyGive(workLedPulseTaskHandle);
#endif
}

// USB CDC diagnostic heartbeat: runs independently of setup()/loop() progress.
static TaskHandle_t usbDiagHeartbeatTaskHandle = nullptr;
static volatile uint8_t usbDiagSetupStage = 0;
static void usbDiagHeartbeatTask(void *parameter) {
  (void)parameter;
  uint32_t beat = 0;
  for (;;) {
    ++beat;
    Serial.printf("[USB-ALIVE] beat=%lu stage=%u millis=%lu\n",
                  (unsigned long)beat,
                  (unsigned int)usbDiagSetupStage,
                  (unsigned long)millis());
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

// ==================== 模式与字体 ====================
enum Mode { FILE_LIST,
            READER };
Mode currentMode = FILE_LIST;
bool needFullRefresh = true;
bool needRefresh = false;

#define REQUEST_FULL_REFRESH() \
  do { \
    Serial.printf("[FULL REQUEST] function=%s line=%d\n", __func__, __LINE__); \
    needFullRefresh = true; \
  } while (0)
unsigned long lastKeyTime = 0;

// 两阶段省电：非首页空闲5分钟返回首页并浅睡眠；首页空闲5分钟进入深度睡眠。
#define TIMEOUT_RETURN_MENU 300000
#define TIMEOUT_DEEP_SLEEP 300000
unsigned long lastActivityTime = 0;
bool isSleeping = false;
bool isLowPower = false;

#define FONT_READER u8g2_font_wqy16_t_gb2312
#define FONT_MAIN u8g2_font_wqy16_t_gb2312
#define FONT_SMALL u8g2_font_wqy14_t_gb2312
#define FONT_TINY u8g2_font_wqy12_t_gb2312

#define READER_INTRO_CHARS 18
#define READER_BODY_CHARS 18
#define READER_LINES_PER_PAGE 7
#define MAX_FILES 50

// ==================== 阅读器核心变量 ====================
File txtFile;
String currentFileName;
int currentPage = 0, totalPages = 5000;
String fileList[MAX_FILES + 3];
int fileCount = 0;
int selectedFileIndex = 0;
bool displaySettingsMode = false;
bool keyTestMode = false;
uint32_t keyTestPressCount[3] = {0, 0, 0};
uint32_t keyTestRepeatCount[3] = {0, 0, 0};
// Hardware diagnostics: raw GPIO transitions (ISR), accepted stable edges, and filtered bounce edges.
uint32_t keyStableDownCount[3] = {0, 0, 0};
uint32_t keyStableUpCount[3] = {0, 0, 0};
uint32_t keyBounceCount[3] = {0, 0, 0};
uint8_t keyTestLastKey = 0xFF;
uint32_t keyTestLastHeldMs = 0;
bool keyTestLastLong = false;
uint8_t displaySettingsCategory = 0; // 左侧分类：型号、刷新、信息、更换
uint8_t displaySettingsPopup = 0; // 0=无弹窗，1=屏幕/驱动选择，2=刷新方式
uint8_t displayPopupSelected = 0;
uint8_t displayPopupScroll = 0;
bool displaySavePrompt = false;
uint8_t displaySavePromptChoice = 0; // 0=取消，1=保存并断电更换
bool displayChangeNotice = false; // 保存成功后保持提示，等待更换屏幕后手动重启
uint16_t pendingDisplayPanelId = (uint16_t)EpaperPanelId::Weifeng290BlackWhite;
uint16_t pendingDisplayDriverId = (uint16_t)EpaperDriverId::GxEPD2_290_T5D;
uint8_t pendingDisplayRefresh = DISPLAY_DEFAULT_REFRESH;
uint8_t displayRotation = 1; // 1=横屏（默认），0=竖屏
bool sdCardAvailable = false;
bool sdCardMountFailed = false;

String currentPath = "/";

// Settings menu is generated from the compatibility relation registry.
// Only drivers with an actual compiled DisplayAdapter backend are selectable.
static bool displayMenuBackendAvailable(EpaperDriverId driverId) {
  return driverId == EpaperDriverId::GxEPD2_290_T5 ||
         driverId == EpaperDriverId::GxEPD2_290_T5D ||
         driverId == EpaperDriverId::GxEPD2_290_T94 ||
         driverId == EpaperDriverId::GxEPD2_290_T94_V2 ||
         driverId == EpaperDriverId::GxEPD2_154_D67 ||
         driverId == EpaperDriverId::GxEPD2_213_B74 ||
         driverId == EpaperDriverId::GxEPD2_420 ||
         driverId == EpaperDriverId::GxEPD2_154_T8 ||
         driverId == EpaperDriverId::GxEPD2_213_B72 ||
         driverId == EpaperDriverId::GxEPD2_420_M01 ||
         driverId == EpaperDriverId::GxEPD2_154_M09 ||
         driverId == EpaperDriverId::GxEPD2_154_M10 ||
         driverId == EpaperDriverId::GxEPD2_213_B73 ||
         driverId == EpaperDriverId::GxEPD2_213_BN ||
         driverId == EpaperDriverId::GxEPD2_420_GDEY042T81;
}
static const EpaperPanelDriverRelation** displayMenuRelations(uint8_t& count) {
  static const EpaperPanelDriverRelation* items[24];
  count = 0;
  uint8_t relationCount = 0;
  const EpaperPanelDriverRelation* all = epaperPanelDriverRelations(relationCount);
  for (uint8_t i = 0; i < relationCount && count < 24; ++i) {
    if (displayMenuBackendAvailable(all[i].driverId)) items[count++] = &all[i];
  }
  for (uint8_t i = 0; i < epaperExternalRelationCount() && count < 24; ++i) {
    const EpaperPanelDriverRelation* ext = epaperExternalRelationAt(i);
    if (ext && displayMenuBackendAvailable(ext->driverId)) items[count++] = ext;
  }
  return items;
}
static int displayMenuSelectedIndex() {
  uint8_t count = 0;
  const EpaperPanelDriverRelation** items = displayMenuRelations(count);
  for (uint8_t i = 0; i < count; ++i) {
    if ((uint16_t)items[i]->panelId == pendingDisplayPanelId &&
        (uint16_t)items[i]->driverId == pendingDisplayDriverId) return i;
  }
  return count ? 0 : -1;
}
static bool displayMenuSelectIndex(uint8_t index) {
  uint8_t count = 0;
  const EpaperPanelDriverRelation** items = displayMenuRelations(count);
  if (index >= count) return false;
  pendingDisplayPanelId = (uint16_t)items[index]->panelId;
  pendingDisplayDriverId = (uint16_t)items[index]->driverId;
  return true;
}

static const EpaperPanelDriverRelation* pendingDisplayRelation() {
  return findEpaperRelation((EpaperPanelId)pendingDisplayPanelId,
                            (EpaperDriverId)pendingDisplayDriverId);
}
static bool pendingDisplaySupportsPartial() {
  const EpaperPanelDriverRelation* relation = pendingDisplayRelation();
  return relation && resolveEpaperRelationRefresh(*relation) != EpaperResolvedRefresh::FullOnly;
}
static void setFallbackUiFont(uint8_t fontSize) {
  if (fontSize <= 12) u8g2Fonts.setFont(FONT_TINY);
  else if (fontSize <= 14) u8g2Fonts.setFont(FONT_SMALL);
  else u8g2Fonts.setFont(FONT_MAIN);
}
static uint8_t readerFontSize = 16;
static int measureMainText(const char* text, uint8_t fontSize = 16) {
  if (!text) return 0;
  setFallbackUiFont(fontSize);
  if (wqyEpf2.ready() && wqyEpf2.setSize(fontSize))
    return wqyEpf2.measureUtf8(u8g2Fonts, text);
  return u8g2Fonts.getUTF8Width(text);
}
static int drawMainText(const char* text, int16_t x, int16_t baseline, uint8_t fontSize = 16) {
  if (!text) return x;
  setFallbackUiFont(fontSize);
  if (wqyEpf2.ready() && wqyEpf2.setSize(fontSize))
    return wqyEpf2.drawUtf8(display, u8g2Fonts, text, x, baseline);
  setFallbackUiFont(fontSize);
  u8g2Fonts.setCursor(x, baseline);
  u8g2Fonts.print(text);
  return x + u8g2Fonts.getUTF8Width(text);
}

// Fit labels against the same EPF2/U8g2 font used for drawing.
static String fitUiText(const String& source, int maxWidth, uint8_t fontSize = 16) {
  String out;
  int offset = 0;
  while (offset < (int)source.length()) {
    const uint8_t c = (uint8_t)source[offset];
    const int bytes = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
    if (offset + bytes > (int)source.length()) break;
    String next = out + source.substring(offset, offset + bytes);
    if (measureMainText(next.c_str(), fontSize) > maxWidth) {
      if (measureMainText((out + "…").c_str(), fontSize) <= maxWidth) out += "…";
      return out;
    }
    out = next;
    offset += bytes;
  }
  return out;
}

enum EReaderIcon16 : uint8_t {
  READER_ICON_BOOK, READER_ICON_FOLDER, READER_ICON_BOOKSHELF,
  READER_ICON_SETTINGS, READER_ICON_DISPLAY, READER_ICON_FONT,
  READER_ICON_CHAPTERS, READER_ICON_BOOKMARK, READER_ICON_BACK, READER_ICON_WIFI
};

// Small vector-style monochrome icons: no bitmap buffer, SD access, or extra RAM.
static void drawReaderIcon36Core(uint8_t icon, int16_t x, int16_t y) {
  const uint16_t k = GxEPD_BLACK;
  // Balanced outline pictograms; wrapper adds a slight offset stroke for ~1.5px weight.
  switch (icon) {
    case READER_ICON_BOOK:
      display.drawRoundRect(x + 4, y + 2, 17, 21, 2, k);
      display.drawFastVLine(x + 8, y + 4, 17, k);
      display.drawFastHLine(x + 11, y + 8, 7, k);
      display.drawFastHLine(x + 11, y + 12, 7, k);
      display.drawFastHLine(x + 11, y + 16, 6, k);
      break;
    case READER_ICON_FOLDER:
      display.drawRoundRect(x + 2, y + 7, 21, 15, 2, k);
      display.drawRoundRect(x + 4, y + 4, 10, 6, 1, k);
      display.drawFastHLine(x + 5, y + 13, 15, k);
      break;
    case READER_ICON_BOOKSHELF:
      display.drawFastHLine(x + 2, y + 21, 21, k);
      display.drawRoundRect(x + 3, y + 7, 5, 13, 1, k);
      display.drawRoundRect(x + 10, y + 3, 5, 17, 1, k);
      display.drawRoundRect(x + 17, y + 8, 5, 12, 1, k);
      break;
    case READER_ICON_SETTINGS:
      display.drawCircle(x + 12, y + 12, 9, k);
      display.drawCircle(x + 12, y + 12, 4, k);
      for (int8_t a = 0; a < 8; ++a) {
        const float angle = a * 0.785398f;
        const int16_t x1 = x + 12 + (int16_t)(9 * cosf(angle));
        const int16_t y1 = y + 12 + (int16_t)(9 * sinf(angle));
        const int16_t x2 = x + 12 + (int16_t)(11 * cosf(angle));
        const int16_t y2 = y + 12 + (int16_t)(11 * sinf(angle));
        display.drawLine(x1, y1, x2, y2, k);
      }
      break;
    case READER_ICON_DISPLAY:
      display.drawRoundRect(x + 1, y + 3, 22, 15, 2, k);
      display.drawFastHLine(x + 4, y + 6, 16, k);
      display.drawFastVLine(x + 11, y + 18, 3, k);
      display.drawFastHLine(x + 7, y + 22, 10, k);
      break;
    case READER_ICON_FONT:
      display.drawLine(x + 2, y + 22, x + 10, y + 2, k);
      display.drawLine(x + 10, y + 2, x + 18, y + 22, k);
      display.drawFastHLine(x + 6, y + 15, 9, k);
      display.drawLine(x + 14, y + 22, x + 20, y + 7, k);
      display.drawLine(x + 20, y + 7, x + 23, y + 22, k);
      break;
    case READER_ICON_CHAPTERS:
      for (int8_t r = 0; r < 3; ++r) {
        display.drawRoundRect(x + 2, y + 3 + r * 7, 5, 5, 1, k);
        display.drawFastHLine(x + 10, y + 5 + r * 7, 12, k);
      }
      break;
    case READER_ICON_BOOKMARK:
      display.drawRoundRect(x + 5, y + 2, 14, 21, 2, k);
      display.drawLine(x + 5, y + 16, x + 12, y + 22, k);
      display.drawLine(x + 12, y + 22, x + 19, y + 16, k);
      break;
    case READER_ICON_BACK:
      display.drawLine(x + 3, y + 11, x + 12, y + 3, k);
      display.drawLine(x + 3, y + 11, x + 12, y + 19, k);
      display.drawFastHLine(x + 3, y + 11, 19, k);
      break;
    case READER_ICON_WIFI:
      display.drawLine(x + 3, y + 9, x + 12, y + 3, k);
      display.drawLine(x + 12, y + 3, x + 21, y + 9, k);
      display.drawLine(x + 6, y + 13, x + 12, y + 9, k);
      display.drawLine(x + 12, y + 9, x + 18, y + 13, k);
      display.drawLine(x + 9, y + 17, x + 12, y + 15, k);
      display.drawLine(x + 12, y + 15, x + 15, y + 17, k);
      display.fillCircle(x + 12, y + 21, 1, k);
      break;
  }
}
static void drawReaderIcon36(uint8_t icon, int16_t x, int16_t y) {
  drawReaderIcon36Core(icon, x, y);
  drawReaderIcon36Core(icon, x + 1, y + 1);
}
static uint8_t classifyFileIcon(const String& displayName, const String& fullPath, bool isDir) {
  if (displayName == "..") return READER_ICON_BACK;
  if (fullPath == "@systemfolders") return READER_ICON_BOOKSHELF;
  if (fullPath == "@displaycfg" || fullPath == "@keytest") return READER_ICON_SETTINGS;
  if (fullPath == "@fontcfg") return READER_ICON_FONT;
  if (fullPath == "@wificfg") return READER_ICON_WIFI;
  if (fullPath == "/fonts") return READER_ICON_FONT;
  if (fullPath == "/index") return READER_ICON_CHAPTERS;
  if (fullPath == "/system") return READER_ICON_BOOKMARK;
  if (fullPath == "/epaper") return READER_ICON_DISPLAY;
  return isDir ? READER_ICON_FOLDER : READER_ICON_BOOK;
}

// 书签与询问
bool askContinueReading = false;
int continueChoice = 0;
int savedBookmarkPage = 0;
String savedBookmarkTitle;
static bool bookmarkDirty = false;
static uint32_t bookmarkDirtyAt = 0;
static String bookmarkPendingValue;
bool popupDrawn = false;
bool popupNeedsFullRefresh = true;
unsigned long popupStartTime = 0;

// 章节缓存：每轮最多读4KiB，并以4ms时间片让出主循环，避免扫描阻塞按键与阅读刷新。
#define CHAPTER_WINDOW 32
#define ASYNC_SCAN_BYTES_PER_LOOP 4096
#define ASYNC_SCAN_BUDGET_US 4000
#define SPARSE_STEP 256
static uint8_t asyncScanBuffer[ASYNC_SCAN_BYTES_PER_LOOP];
static size_t asyncScanBufferLength = 0;
static size_t asyncScanBufferOffset = 0;
static int32_t asyncScanBufferStartPos = 0;
#define SPARSE_MAX 512

int winPages[CHAPTER_WINDOW];
int winPositions[CHAPTER_WINDOW];
int winScreenLines[CHAPTER_WINDOW];
int winStart = 0, winCount = 0;
int chapterCount = 0, chapterTotal = 0;
int selectedChapterIndex = 0;
bool showingChapters = false;
bool readingMenuMode = false;
uint8_t readingMenuSelected = 0;
String readingMenuMessage;
bool fontSettingsMode = false;
uint8_t fontSettingsSelected = 0;
static bool wifiSettingsMode = false;
static uint8_t wifiEditField = 0, wifiEditPos = 0;
static bool wifiModeTapPending = false;
static uint32_t wifiModeTapAt = 0;
static const uint32_t WIFI_MODE_DOUBLE_TAP_MS = 800;
static String wifiSsid, wifiPassword;
static bool wifiNtpConfigured = false;
static bool wifiTimezoneLookupAttempted = false;
static String wifiIanaTimezone = "UTC";
static String wifiPosixTimezone = "UTC0";
static bool wifiTimeSyncReported = false;
// True only while a user-requested Wi-Fi/NTP session is active.
// Once time sync succeeds, Wi-Fi is shut down and automatic reconnect is suppressed.
static bool wifiManualSessionActive = false;
static uint32_t wifiLastTimeCheck = 0;
static uint32_t wifiGotIpMillis = 0;
static bool wifiConnectionTimeReported = false;
static uint32_t wifiLastAttempt = 0;
static uint8_t wifiCharMode = 0; // 0=lowercase, 1=uppercase, 2=symbols
static bool wifiCharComboLatched = false;
static bool wifiDeleteComboLatched = false;
static const char WIFI_EDIT_LOWER[] = " abcdefghijklmnopqrstuvwxyz0123456789";
static const char WIFI_EDIT_UPPER[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
static const char WIFI_EDIT_SYMBOLS[] = " 0123456789-_.@!#$%&*+?=:/[]{}()<>~^|%";
static void saveWifiCredentials();
static void startWifiConnection();
static void serviceWifiAndClock();
static void displayWifiSettings();

static const uint8_t READER_FONT_SIZES[5] = {12,13,14,15,16};
static char activeFontPath[96] = "/fonts/WQY_GB2312_MultiSize.epf";
static char installedFontPaths[8][96] = {};
static char installedFontNames[8][32] = {};
static uint8_t installedFontCount = 0;
// 当前阅读页是否没有绘制出任何正文行；空白页仍可通过 MODE 长按返回首页。
bool readerContentEmpty = false;
int g_chapterListStartIndex = -1;
bool g_cachePartial = false;

int sparsePages[SPARSE_MAX];
int sparseCount = 0;
int g_cacheHeaderLen = 0;

int readerJumpOffset = -1;
int g_introEndLine = -1;
bool g_hasIntro = false;
bool chapterRefresh = false;

// 异步扫描
bool asyncScanRunning = false;
int asyncScanTotalLines = 0;
int asyncScanScreenLines = 0;
int asyncScanFilePos = 0;
long asyncScanFileSize = 0;
uint32_t asyncScanFileSignature = 0;
int asyncScanIntroLine = -1;
int asyncScanChapterCount = 0;
int lastSavedChapterCount = 0;
int asyncScanLogicLine = 0;
int asyncScanIntroEndLine = 0;
bool asyncScanFoundIntro = false;
bool asyncScanComplete = false;
bool readerWaitingForScan = false;
// Once the reader receives any accepted key press, keep indexing silently in the background.
bool scanStatusSuppressedByActivity = false;

// ==================== 按键中断事件队列 ====================
// 刷新期间中断只记录事件；刷新完成后在主循环处理。
// 每条事件记录发生时是否处于屏幕刷新窗口，用于合并刷新期间同方向的重复短按。
#define KEY_EVENT_QUEUE_SIZE 256
volatile KeyEvent keyEventQueue[KEY_EVENT_QUEUE_SIZE];
volatile uint8_t keyEventHead = 0;
volatile uint8_t keyEventTail = 0;
volatile bool keyEventOverflow = false;
portMUX_TYPE keyEventMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t keyEdgeCount = 0; // 成功入队的中断采样数
volatile uint32_t keyEdgeCountByKey[3] = { 0, 0, 0 };
volatile uint32_t keyIrqCountByKey[3] = { 0, 0, 0 }; // 仅DOWN保留CHANGE ISR
volatile uint32_t keyPollTransitionCountByKey[3] = { 0, 0, 0 }; // MODE/UP独立轮询检测到的电平变化
volatile uint32_t keySameLevelSampleCount[3] = { 0, 0, 0 }; // 连续两次ISR采样电平相同
volatile uint32_t keyQueueOverflowCount = 0;
volatile uint8_t keyLastIsrLevel[3] = { HIGH, HIGH, HIGH };
volatile bool keyHasIsrSample[3] = { false, false, false };
uint32_t lastPrintedKeyEdgeCount = 0;
// 由显示函数在同步刷新开始/结束时维护。
volatile bool displayRefreshInProgress = false;

struct KeyTrack {
  bool down;
  bool longTriggered;
  uint32_t downAt;
  uint32_t lastEdgeAt;
  uint16_t repeatCount;
};
KeyTrack modeKeyTrack = { false, false, 0, 0, 0 };
KeyTrack upKeyTrack = { false, false, 0, 0, 0 };
KeyTrack downKeyTrack = { false, false, 0, 0, 0 };

// ==================== 按键稳定边沿缓存 ====================
// 每个按键保留一个尚未确认的边沿，达到稳定时间后再交给原按键逻辑。
struct PendingKeyEdge {
  bool valid;
  KeyEvent event;
};

PendingKeyEdge pendingKeyEdges[3] = {};
static const uint32_t DISPLAY_MODE_LONG_PRESS_MS = KEY_LONG_PRESS_MS;
static bool orientationComboLatched = false;
static const uint32_t ORIENTATION_COMBO_WINDOW_MS = 350;
void stopAsyncScan();
void startAsyncScan();

static void toggleDisplayOrientation() {
  displayRotation = (displayRotation == 1) ? 0 : 1;
  Preferences orientationPrefs;
  orientationPrefs.begin(DISPLAY_CONFIG_NAMESPACE, false);
  orientationPrefs.putUChar("rotation", displayRotation);
  orientationPrefs.end();
  display.setRotation(displayRotation);
  if (currentMode == READER && currentFileName.length() > 0 && sdCardAvailable) {
    stopAsyncScan();
    asyncScanFileSize = 0;
    asyncScanFilePos = asyncScanLogicLine = 0;
    asyncScanScreenLines = asyncScanTotalLines = 0;
    asyncScanIntroLine = -1;
    asyncScanChapterCount = 0;
    asyncScanFoundIntro = false;
    asyncScanComplete = false;
    readerWaitingForScan = false;
    chapterTotal = chapterCount = 0;
    winCount = winStart = sparseCount = 0;
    g_introEndLine = -1;
    g_hasIntro = false;
    totalPages = 1;
    currentPage = 0;
    readerJumpOffset = -1;
    startAsyncScan();
  }
  lastActivityTime = millis();
  needFullRefresh = true;
  needRefresh = true;
  Serial.printf("[DISPLAY] orientation=%s rotation=%u\n",
                displayRotation == 1 ? "landscape" : "portrait",
                displayRotation);
}

static unsigned long lastPopupKeyTime = 0;
// 继续阅读弹窗确认后，屏蔽刷新期间残留的 MODE 操作
bool suppressPopupModePress = false;
void IRAM_ATTR recordKeyEdge(uint8_t key, uint8_t pin) {
  uint8_t level = gpio_get_level((gpio_num_t)pin);
  uint32_t eventTime = (uint32_t)(esp_timer_get_time() / 1000ULL);

  portENTER_CRITICAL_ISR(&keyEventMux);
  if (key < 3) {
    keyIrqCountByKey[key] = keyIrqCountByKey[key] + 1;

    // CHANGE ISR may be re-entered without a real GPIO level transition.
    // Count these samples for diagnosis, but never let them consume queue slots.
    if (keyHasIsrSample[key] && keyLastIsrLevel[key] == level) {
      keySameLevelSampleCount[key] = keySameLevelSampleCount[key] + 1;
      portEXIT_CRITICAL_ISR(&keyEventMux);
      return;
    }

    keyLastIsrLevel[key] = level;
    keyHasIsrSample[key] = true;
  }

  uint8_t next = (uint8_t)((keyEventHead + 1) % KEY_EVENT_QUEUE_SIZE);
  if (next != keyEventTail) {
    keyEventQueue[keyEventHead].key = key;
    keyEventQueue[keyEventHead].level = level;
    keyEventQueue[keyEventHead].timeMs = eventTime;
    keyEventQueue[keyEventHead].duringRefresh = displayRefreshInProgress ? 1 : 0;
    keyEventHead = next;
    keyEdgeCount = keyEdgeCount + 1;
    if (key < 3) keyEdgeCountByKey[key] = keyEdgeCountByKey[key] + 1;
  } else {
    keyEventOverflow = true;
    keyQueueOverflowCount = keyQueueOverflowCount + 1;
  }
  portEXIT_CRITICAL_ISR(&keyEventMux);
}

// 设置页刷新边界：刷新期间的按键边沿保留时间戳，刷新结束后继续判定短按或长按。
// E-paper refreshes can block for seconds. Never clear the key queue or
// held-state trackers at refresh boundaries: doing so loses MODE/UP edges.
void resetDisplaySettingsKeyTiming() {
  // Intentionally retained as a compatibility hook; no state is discarded.
}
void onDisplayRefreshBegin() {}
void onDisplayRefreshEnd() {}

// =====================================================
// 按键状态监测：每5秒输出一次
// 不改变按键中断、消抖和按键处理逻辑
// =====================================================
void reportKeyMonitor() {
  static uint32_t lastReportTime = 0;
  static uint32_t lastModeCount = 0, lastUpCount = 0, lastDownCount = 0;
  const uint32_t now = millis();
  if ((uint32_t)(now - lastReportTime) < 1000) return;
  lastReportTime = now;

  uint32_t modeCount, upCount, downCount;
  uint32_t irq[3], same[3], overflowCount;
  portENTER_CRITICAL(&keyEventMux);
  modeCount = keyEdgeCountByKey[0];
  upCount = keyEdgeCountByKey[1];
  downCount = keyEdgeCountByKey[2];
  for (uint8_t i = 0; i < 3; ++i) {
    irq[i] = keyIrqCountByKey[i];
    same[i] = keySameLevelSampleCount[i];
  }
  overflowCount = keyQueueOverflowCount;
  portEXIT_CRITICAL(&keyEventMux);

  Serial.printf("[KEY MONITOR] GPIO M=%d UP=%d DOWN=%d | RAW M=%lu(+%lu) UP=%lu(+%lu) DOWN=%lu(+%lu) | STABLE M=%lu/%lu UP=%lu/%lu DOWN=%lu/%lu | BOUNCE M=%lu UP=%lu DOWN=%lu\n",
    digitalRead(KEY_MODE), digitalRead(KEY_UP), digitalRead(KEY_DOWN),
    (unsigned long)modeCount, (unsigned long)(modeCount-lastModeCount),
    (unsigned long)upCount, (unsigned long)(upCount-lastUpCount),
    (unsigned long)downCount, (unsigned long)(downCount-lastDownCount),
    (unsigned long)keyStableDownCount[0], (unsigned long)keyStableUpCount[0],
    (unsigned long)keyStableDownCount[1], (unsigned long)keyStableUpCount[1],
    (unsigned long)keyStableDownCount[2], (unsigned long)keyStableUpCount[2],
    (unsigned long)keyBounceCount[0], (unsigned long)keyBounceCount[1],
    (unsigned long)keyBounceCount[2]);
  Serial.printf("[KEY SOURCE] ISR DOWN=%lu | M_POLL_TRANSITIONS=%lu UP_POLL_TRANSITIONS=%lu DOWN_POLL_TRANSITIONS=%lu | SAME_SAMPLE DOWN=%lu | QUEUE_OVERFLOW=%lu\n",
    (unsigned long)irq[2],
    (unsigned long)keyPollTransitionCountByKey[0],
    (unsigned long)keyPollTransitionCountByKey[1],
    (unsigned long)keyPollTransitionCountByKey[2],
    (unsigned long)same[2],
    (unsigned long)overflowCount);

  lastModeCount = modeCount;
  lastUpCount = upCount;
  lastDownCount = downCount;
}

void IRAM_ATTR onModeKeyChange() {
  recordKeyEdge(0, KEY_MODE);
}
void IRAM_ATTR onUpKeyChange() {
  recordKeyEdge(1, KEY_UP);
}

// 三个按键由同一个独立任务每2ms轮询，降低任务切换开销并统一事件入队。
static TaskHandle_t keyPollTaskHandle = nullptr;

static void keyPollTask(void *parameter) {
  (void)parameter;
  const uint8_t keys[3] = { 0, 1, 2 };
  const uint8_t pins[3] = { KEY_MODE, KEY_UP, KEY_DOWN };
  uint8_t lastLevel[3];
  for (uint8_t i = 0; i < 3; ++i)
    lastLevel[i] = (uint8_t)gpio_get_level((gpio_num_t)pins[i]);

  for (;;) {
    for (uint8_t i = 0; i < 3; ++i) {
      const uint8_t level = (uint8_t)gpio_get_level((gpio_num_t)pins[i]);
      if (level == lastLevel[i]) continue;
      const uint32_t eventTime = (uint32_t)(esp_timer_get_time() / 1000ULL);
      portENTER_CRITICAL(&keyEventMux);
      const uint8_t next = (uint8_t)((keyEventHead + 1) % KEY_EVENT_QUEUE_SIZE);
      if (next != keyEventTail) {
        keyEventQueue[keyEventHead].key = keys[i];
        keyEventQueue[keyEventHead].level = level;
        keyEventQueue[keyEventHead].timeMs = eventTime;
        keyEventQueue[keyEventHead].duringRefresh = displayRefreshInProgress ? 1 : 0;
        keyEventHead = next;
        keyEdgeCount++;
        keyEdgeCountByKey[keys[i]]++;
        keyPollTransitionCountByKey[keys[i]]++;
      } else {
        keyEventOverflow = true;
        keyQueueOverflowCount++;
      }
      portEXIT_CRITICAL(&keyEventMux);
      lastLevel[i] = level;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

bool popKeyEvent(KeyEvent &event) {
  bool available = false;
  portENTER_CRITICAL(&keyEventMux);
  if (keyEventTail != keyEventHead) {
    event.key = keyEventQueue[keyEventTail].key;
    event.level = keyEventQueue[keyEventTail].level;
    event.timeMs = keyEventQueue[keyEventTail].timeMs;
    event.duringRefresh = keyEventQueue[keyEventTail].duringRefresh;
    keyEventTail = (uint8_t)((keyEventTail + 1) % KEY_EVENT_QUEUE_SIZE);
    available = true;
  }
  portEXIT_CRITICAL(&keyEventMux);
  return available;
}

File asyncScanFile;
File asyncScanCacheFile;
String asyncScanLineBuffer;
static constexpr size_t MAX_BOOK_LINE_BYTES = 1024;
bool asyncScanLineTruncated = false;
int32_t asyncScanLineStartPos = 0;

// Bounded line reader: consume the complete physical line but retain at most 1 KiB.
static bool readBoundedBookLine(File& file, String& line) {
  line = "";
  bool any = false;
  bool truncated = false;
  while (file.available()) {
    const int value = file.read();
    if (value < 0) break;
    any = true;
    if (value == '\n') break;
    if (line.length() < MAX_BOOK_LINE_BYTES) line += (char)value;
    else truncated = true;
  }
  if (truncated) line += "…";
  return any;
}
uint8_t asyncScanCheckpointBatches = 0;

// ==================== 前置声明 ====================
void displayFileList();
void displayReaderContent();
void displayChapterList();
void displayAskContinue();
void displayKeyTest();
void displayReaderMenu();
void displayFontSettings();
void applyDirectionalRepeat(uint8_t key, uint16_t repeatCount);
void shortModePress();
void handleUpKey();
void handleDownKey();
void handleKey(char k);
void enterSleep();
void enterDeepSleep();
static bool isMainHomeScreen();
void initSDCard();
void stopAsyncScan();
void startAsyncScan();
void scanBookBatch();

// ==================== 基础工具函数 ====================
static const int READER_LINE_HEIGHT = 18;
static const int READER_LEFT_MARGIN = 8;
static const int READER_RIGHT_MARGIN = 8;
static bool readerUsesLegacyCharWrap() {
  return !wqyEpf2.ready() && displayRotation == 1;
}
int readerCharsPerLine() { return readerUsesLegacyCharWrap() ? READER_BODY_CHARS : 0; }
int readerLinesPerPage() {
  if (displayRotation == 1) {
    // Restore the established seven-row landscape reading layout.
    // Keep the footer in its existing overlay/status position; do not reduce
    // the page capacity on 128px-high 2.9-inch panels.
    return READER_LINES_PER_PAGE;
  }
  return max(1, (display.height() - 12) / READER_LINE_HEIGHT);
}
int readerIntroCharsPerLine() { return readerUsesLegacyCharWrap() ? READER_INTRO_CHARS : 0; }
static int readerTextWidth(int leftMargin) {
  return max(1, display.width() - leftMargin - READER_RIGHT_MARGIN);
}
static bool isPortraitLayout() { return display.height() > display.width(); }
static uint32_t readerLayoutSignature() {
  uint32_t sig = 2166136261UL;
  const uint32_t values[] = {
    (uint32_t)display.width(), (uint32_t)display.height(),
    (uint32_t)displayRotation, wqyEpf2.ready() ? 1UL : 0UL,
    (uint32_t)readerFontSize, (uint32_t)READER_LINE_HEIGHT, (uint32_t)READER_LEFT_MARGIN,
    (uint32_t)READER_RIGHT_MARGIN,
    readerUsesLegacyCharWrap() ? READER_BODY_CHARS : 0UL, 4UL
  };
  for (uint8_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
    uint32_t v = values[i];
    for (uint8_t b = 0; b < 4; ++b) { sig ^= (uint8_t)(v >> (b * 8)); sig *= 16777619UL; }
  }
  return sig;
}
static int utf8BytesAt(const String &line, int offset) {
  const int len = line.length();
  const uint8_t a = (uint8_t)line[offset];
  if (a < 0x80) return 1;
  if (a >= 0xC2 && a <= 0xDF && offset + 1 < len) {
    const uint8_t b = (uint8_t)line[offset + 1];
    return (b >= 0x80 && b <= 0xBF) ? 2 : 1;
  }
  if (a >= 0xE0 && a <= 0xEF && offset + 2 < len) {
    const uint8_t b = (uint8_t)line[offset + 1], c = (uint8_t)line[offset + 2];
    if (b < 0x80 || b > 0xBF || c < 0x80 || c > 0xBF) return 1;
    if ((a == 0xE0 && b < 0xA0) || (a == 0xED && b >= 0xA0)) return 1;
    return 3;
  }
  if (a >= 0xF0 && a <= 0xF4 && offset + 3 < len) {
    const uint8_t b = (uint8_t)line[offset + 1], c = (uint8_t)line[offset + 2], d = (uint8_t)line[offset + 3];
    if (b < 0x80 || b > 0xBF || c < 0x80 || c > 0xBF || d < 0x80 || d > 0xBF) return 1;
    if ((a == 0xF0 && b < 0x90) || (a == 0xF4 && b > 0x8F)) return 1;
    return 4;
  }
  return 1;
}
static bool nextWrappedRange(const String &line, int start, int maxWidth,
                             bool legacyCharMode, int maxChars, int &end, int &next) {
  // Set the reader font once per physical line. Calling measureMainText()
  // for every UTF-8 glyph repeatedly reset the fallback font and EPF2 size.
  setFallbackUiFont(readerFontSize);
  const bool useEpf2Measure = wqyEpf2.ready() && wqyEpf2.setSize(readerFontSize);
  const int len = line.length();
  if (start >= len) { end = next = len; return false; }
  int offset = start, count = 0, width = 0;
  int lastSpaceStart = -1, lastSpaceEnd = -1;
  bool previousWasSpace = false;
  while (offset < len) {
    const uint8_t c = (uint8_t)line[offset];
    const int bytes = utf8BytesAt(line, offset);
    if (legacyCharMode && count >= maxChars) break;
    // Avoid allocating a temporary Arduino String for every UTF-8 character.
    // Reader wrapping measures thousands of glyphs on long pages; a tiny stack
    // buffer keeps the hot path deterministic and reduces heap fragmentation.
    char piece[5] = {0, 0, 0, 0, 0};
    for (int i = 0; i < bytes && i < 4; ++i) piece[i] = line[offset + i];
    const int pieceWidth = useEpf2Measure
      ? wqyEpf2.measureUtf8(u8g2Fonts, piece)
      : u8g2Fonts.getUTF8Width(piece);
    if (count > 0 && width + pieceWidth > maxWidth) {
      if (lastSpaceStart >= start) { end = lastSpaceStart; next = lastSpaceEnd; }
      else { end = offset; next = offset; }
      if (end <= start) { end = offset + bytes; next = end; }
      return true;
    }
    width += pieceWidth;
    ++count;
    const bool isSpace = (bytes == 1 && (c == ' ' || c == '\t'));
    if (isSpace) {
      if (!previousWasSpace) lastSpaceStart = offset;
      lastSpaceEnd = offset + bytes;
    }
    previousWasSpace = isSpace;
    offset += bytes;
  }
  end = next = offset;
  return true;
}
static int wrappedScreenLines(const String &line, int maxChars, int maxWidth, bool legacyCharMode) {
  if (line.length() == 0) return 1;
  int count = 0, offset = 0, end = 0, next = 0;
  while (offset < (int)line.length()) {
    if (!nextWrappedRange(line, offset, maxWidth, legacyCharMode, maxChars, end, next)) break;
    ++count;
    if (next <= offset) break;
    offset = next;
  }
  return max(1, count);
}
void waitRefresh() { /* 黑白屏极速，无需死等 */
}

void skipBOM(File &f) {
  f.seek(0);
  if (f.size() >= 3) {
    uint8_t b0 = f.read();
    uint8_t b1 = f.read();
    uint8_t b2 = f.read();
    if (!(b0 == 0xEF && b1 == 0xBB && b2 == 0xBF)) f.seek(0);
  }
}

bool isChapterTitleLine(const String &line) {
  // Inspect a trimmed view without allocating/copying an Arduino String for
  // every physical line in a multi-megabyte book scan.
  int first = 0;
  int last = line.length();
  while (first < last && (uint8_t)line[first] <= ' ') ++first;
  while (last > first && (uint8_t)line[last - 1] <= ' ') --last;
  if (first >= last) return false;

  if (last - first >= 3 &&
      (uint8_t)line[first] == 0xE7 &&
      (uint8_t)line[first + 1] == 0xAC &&
      (uint8_t)line[first + 2] == 0xAC) {
    int pos = line.indexOf("章", first);
    if (pos < first || pos >= last) pos = line.indexOf("节", first);
    if (pos < first || pos >= last) pos = line.indexOf("回", first);
    if (pos < first || pos >= last) pos = line.indexOf("卷", first);
    // Keep the established UTF-8 byte-offset rule for chapter-number labels.
    if (pos > first + 1 && pos - first <= 32) return true;
  }
  if (last - first >= 7) {
    static const char chapter[] = "chapter";
    bool match = true;
    for (uint8_t i = 0; i < 7; ++i) {
      char c = line[first + i];
      if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
      if (c != chapter[i]) { match = false; break; }
    }
    if (match) return true;
  }
  return false;
}

String readChapterTitleAt(long pos) {
  if (!txtFile) return "";
  long savedPos = txtFile.position();
  txtFile.seek(pos);
  String line = txtFile.readStringUntil('\n');
  line.replace("\r", "");
  line.trim();
  txtFile.seek(savedPos);
  return line;
}

String safeTruncate(String str, int maxWidth) {
  while (str.length() > 0 && measureMainText(str.c_str()) > maxWidth) {
    int len = str.length();
    if ((str[len - 1] & 0x80) == 0) str.remove(len - 1);
    else if ((str[len - 1] & 0xC0) == 0x80) {
      if (len >= 3 && (str[len - 3] & 0xF0) == 0xE0) str.remove(len - 3);
      else if (len >= 2 && (str[len - 2] & 0xE0) == 0xC0) str.remove(len - 2);
      else str.remove(len - 1);
    } else str.remove(len - 1);
  }
  return str;
}

// ==================== SD 卡书签存储（NVS 保留为回退备份） ====================
static const char *BOOKMARK_DIR = "/system";
static const char *BOOKMARK_PATH = "/system/reading.cfg";
static const char *BOOKMARK_TMP_PATH = "/system/reading.tmp";

static String readerPageFirstSentence;
static bool readerPageFirstSentenceComplete = false;
static int bookmarkPageNumber(const String &value) {
  const int sep = value.indexOf('#');
  if (sep <= 0) return -1;
  const int titleSep = value.indexOf('|', sep + 1);
  String pageText = titleSep >= 0 ? value.substring(sep + 1, titleSep)
                                  : value.substring(sep + 1);
  pageText.trim();
  if (!pageText.length()) return -1;
  for (size_t i = 0; i < pageText.length(); ++i)
    if (pageText[i] < '0' || pageText[i] > '9') return -1;
  return pageText.toInt();
}
static String cleanBookmarkTitle(String title) {
  title.replace("\r", " ");
  title.replace("\n", " ");
  title.replace("|", " ");
  title.trim();
  if (title.length() > 120) {
    title.remove(120);
    while (title.length()) {
      const uint8_t tail = (uint8_t)title[title.length() - 1];
      if ((tail & 0xC0) == 0x80) title.remove(title.length() - 1);
      else {
        if (tail >= 0xC0) title.remove(title.length() - 1);
        break;
      }
    }
  }
  return title;
}
static void appendBookmarkSentence(const String &line) {
  if (readerPageFirstSentenceComplete || !line.length()) return;
  if (readerPageFirstSentence.length()) {
    const uint8_t last = (uint8_t)readerPageFirstSentence[readerPageFirstSentence.length() - 1];
    const uint8_t first = (uint8_t)line[0];
    const bool lastAsciiWord = (last >= 'A' && last <= 'Z') ||
                               (last >= 'a' && last <= 'z') ||
                               (last >= '0' && last <= '9');
    const bool firstAsciiWord = (first >= 'A' && first <= 'Z') ||
                                (first >= 'a' && first <= 'z') ||
                                (first >= '0' && first <= '9');
    if (lastAsciiWord && firstAsciiWord) readerPageFirstSentence += ' ';
  }
  readerPageFirstSentence += line;
  const char* punctuation[] = {"。", "！", "？", "；", "!", "?", ";", "."};
  int cut = -1;
  for (uint8_t i = 0; i < sizeof(punctuation) / sizeof(punctuation[0]); ++i) {
    const int p = readerPageFirstSentence.indexOf(punctuation[i]);
    if (p >= 0) {
      const int end = p + strlen(punctuation[i]);
      if (cut < 0 || end < cut) cut = end;
    }
  }
  if (cut >= 0) {
    readerPageFirstSentence.remove(cut);
    readerPageFirstSentenceComplete = true;
  } else if (readerPageFirstSentence.length() > 120) {
    readerPageFirstSentence = cleanBookmarkTitle(readerPageFirstSentence);
    readerPageFirstSentenceComplete = true;
  }
}
String readLegacyBookmark() {
  prefs.begin("reading", true);
  String value = prefs.getString("bm", "");
  prefs.end();
  return value;
}

bool isValidBookmark(const String &value) {
  return bookmarkPageNumber(value) >= 0;
}

String readSdBookmark() {
  if (!sdCardAvailable || !SD.exists(BOOKMARK_PATH)) return "";
  File f = SD.open(BOOKMARK_PATH, FILE_READ);
  if (!f) return "";
  String value = f.readStringUntil('\n');
  f.close();
  value.trim();
  return isValidBookmark(value) ? value : "";
}

bool writeSdBookmark(const String &value) {
  if (!sdCardAvailable || !isValidBookmark(value)) return false;
  if (!SD.exists(BOOKMARK_DIR) && !SD.mkdir(BOOKMARK_DIR)) return false;

  if (SD.exists(BOOKMARK_TMP_PATH)) SD.remove(BOOKMARK_TMP_PATH);
  File tmp = SD.open(BOOKMARK_TMP_PATH, FILE_WRITE);
  if (!tmp) return false;
  size_t written = tmp.println(value);
  tmp.flush();
  tmp.close();
  if (written == 0) {
    SD.remove(BOOKMARK_TMP_PATH);
    return false;
  }

  File check = SD.open(BOOKMARK_TMP_PATH, FILE_READ);
  if (!check) {
    SD.remove(BOOKMARK_TMP_PATH);
    return false;
  }
  String verify = check.readStringUntil('\n');
  check.close();
  verify.trim();
  if (verify != value) {
    SD.remove(BOOKMARK_TMP_PATH);
    return false;
  }

  if (SD.exists(BOOKMARK_PATH) && !SD.remove(BOOKMARK_PATH)) {
    SD.remove(BOOKMARK_TMP_PATH);
    return false;
  }
  if (!SD.rename(BOOKMARK_TMP_PATH, BOOKMARK_PATH)) {
    SD.remove(BOOKMARK_TMP_PATH);
    return false;
  }
  return readSdBookmark() == value;
}

void migrateBookmarkToSD() {
  if (!sdCardAvailable) return;
  // 已有 SD 书签时以 SD 为准，避免用旧 NVS 覆盖较新的阅读进度。
  if (SD.exists(BOOKMARK_PATH)) {
    Serial.println("[BOOKMARK] SD bookmark already exists; keep it");
    return;
  }
  String legacy = readLegacyBookmark();
  if (legacy.length() == 0) return;
  if (!isValidBookmark(legacy)) {
    Serial.println("[BOOKMARK] legacy NVS value invalid; keep NVS backup");
    return;
  }
  if (writeSdBookmark(legacy))
    Serial.println("[BOOKMARK] migrated NVS -> SD and verified; NVS backup retained");
  else
    Serial.println("[BOOKMARK] migration failed; continue using NVS fallback");
}

String loadBookmark() {
  String value = readSdBookmark();
  if (value.length() > 0) return value;
  // SD 卡不可用、文件缺失或文件损坏时，回退读取旧 NVS 书签。
  return readLegacyBookmark();
}

void clearBookmark() {
  bookmarkDirty = false;
  bookmarkDirtyAt = 0;
  bookmarkPendingValue = "";
  if (sdCardAvailable) {
    if (SD.exists(BOOKMARK_TMP_PATH)) SD.remove(BOOKMARK_TMP_PATH);
    if (SD.exists(BOOKMARK_PATH)) SD.remove(BOOKMARK_PATH);
  }
  // 暂时保留 NVS 备份，直到 SD 迁移经过实际使用验证。
  prefs.begin("reading", false);
  prefs.remove("bm");
  prefs.end();
}

void saveBookmark() {
  if (!currentFileName.length() || currentPage < 0) return;
  String title = cleanBookmarkTitle(readerPageFirstSentence);
  if (!title.length()) title = currentFileName;
  savedBookmarkTitle = title;
  savedBookmarkPage = currentPage;
  bookmarkPendingValue = currentFileName + "#" + String(currentPage) + "|" + title;
  bookmarkDirty = true;
  bookmarkDirtyAt = millis();
  Serial.printf("[BOOKMARK] queued page=%d title=%s; deferred write=3000ms\n",
                currentPage, title.c_str());
}

static void flushBookmarkPending() {
  if (!bookmarkDirty || !bookmarkPendingValue.length()) return;
  const String value = bookmarkPendingValue;
  bookmarkDirty = false;
  bookmarkDirtyAt = 0;
  bookmarkPendingValue = "";
  if (sdCardAvailable && writeSdBookmark(value)) {
    prefs.begin("reading", false);
    prefs.putString("bm", value);
    prefs.end();
    Serial.println("[BOOKMARK] deferred SD+NVS write complete");
    return;
  }
  prefs.begin("reading", false);
  prefs.putString("bm", value);
  prefs.end();
  Serial.println("[BOOKMARK] SD unavailable/write failed; NVS fallback complete");
}

void serviceBookmarkFlush() {
  if (!bookmarkDirty ||
      (uint32_t)(millis() - bookmarkDirtyAt) < 3000 ||
      displayRefreshInProgress) return;
  flushBookmarkPending();
}

void flushBookmarkNow() {
  flushBookmarkPending();
}

// ==================== 休眠控制 ====================
static bool isMainHomeScreen() {
  return currentMode == FILE_LIST && currentPath == "/" &&
         !displaySettingsMode && !keyTestMode && !fontSettingsMode &&
         !wifiSettingsMode && !displaySavePrompt && !displayChangeNotice &&
         !askContinueReading && !showingChapters && !readingMenuMode;
}

static bool keyActivityPending() {
  bool queued = false;
  portENTER_CRITICAL(&keyEventMux);
  queued = keyEventHead != keyEventTail;
  portEXIT_CRITICAL(&keyEventMux);
  if (queued || modeKeyTrack.down || upKeyTrack.down || downKeyTrack.down) return true;
  for (uint8_t i = 0; i < 3; ++i)
    if (pendingKeyEdges[i].valid) return true;
  return false;
}

void enterSleep() {
  if (isSleeping) return;
  isSleeping = true;
  Serial.printf("[SLEEP] entering GPIO light sleep; wake pins MODE=%d UP=%d DOWN=%d\\n",
                KEY_MODE, KEY_UP, KEY_DOWN);
  // SD.end() invalidates open File handles. Persist the partial chapter index
  // and close both scanner handles before unmounting the card for light sleep.
  if (asyncScanRunning) {
    Serial.printf("[SCAN SLEEP] checkpoint begin bytes=%ld/%ld chapters=%d batches=%u\n",
                  (long)asyncScanFilePos, (long)asyncScanFileSize,
                  asyncScanChapterCount, (unsigned)asyncScanCheckpointBatches);
    stopAsyncScan();
    Serial.printf("[SCAN SLEEP] checkpoint closed; resume position=%ld chapters=%d complete=%d\n",
                  (long)asyncScanFilePos, asyncScanChapterCount,
                  asyncScanComplete ? 1 : 0);
  }
  display.powerOff();
  delay(50);
  pinMode(KEY_DOWN, INPUT_PULLUP);
  pinMode(KEY_MODE, INPUT_PULLUP);
  pinMode(KEY_UP, INPUT_PULLUP);
  rgbLedWrite(8, 0, 0, 0);
  // Keep the BOOT strap pin as an input during light sleep; do not drive it HIGH.
  pinMode(9, INPUT_PULLUP);

  esp_err_t wakeCfg = ESP_OK;
  wakeCfg |= gpio_wakeup_enable((gpio_num_t)KEY_MODE, GPIO_INTR_LOW_LEVEL);
  wakeCfg |= gpio_wakeup_enable((gpio_num_t)KEY_UP, GPIO_INTR_LOW_LEVEL);
  wakeCfg |= gpio_wakeup_enable((gpio_num_t)KEY_DOWN, GPIO_INTR_LOW_LEVEL);
  if (wakeCfg == ESP_OK) wakeCfg = esp_sleep_enable_gpio_wakeup();
  if (wakeCfg != ESP_OK) {
    Serial.printf("[SLEEP] GPIO wake configuration failed: %d; abort light sleep\\n", (int)wakeCfg);
    isSleeping = false;
    isLowPower = false;
    setCpuFrequencyMhz(160);
    lastActivityTime = millis();  // Start the home deep-sleep countdown only after this failed attempt.
    REQUEST_FULL_REFRESH();
    return;
  }
  // Release the SD-backed font handle and card before sleeping; RAM state is retained.
  wqyEpf2.end();
  SD.end();
  sdCardAvailable = false;
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  const esp_err_t sleepResult = esp_light_sleep_start();
  const esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
  Serial.printf("[SLEEP WAKE 1/5] returned result=%d cause=%d levels M=%d UP=%d DOWN=%d GPIO12=%d millis=%lu\\n",
                (int)sleepResult, (int)wakeCause,
                digitalRead(KEY_MODE), digitalRead(KEY_UP), digitalRead(KEY_DOWN),
                digitalRead(12), (unsigned long)millis());
  if (sleepResult != ESP_OK)
    Serial.printf("[SLEEP] light sleep failed: %d\\n", (int)sleepResult);

  setCpuFrequencyMhz(160);
  Serial.printf("[SLEEP WAKE 2/5] CPU restored freq=160 GPIO12=%d millis=%lu\\n",
                digitalRead(12), (unsigned long)millis());
  SPI.begin(EPD_SCK, EPD_MISO, EPD_MOSI, EPD_CS);
  Serial.printf("[SLEEP WAKE 3/5] SPI.begin returned; GPIO12=%d\\n", digitalRead(12));
  display.init(115200, true, 10, false);
  display.setRotation(displayRotation);
  Serial.printf("[SLEEP WAKE 4/5] display.init returned size=%dx%d rotation=%d GPIO12=%d\\n",
                display.width(), display.height(), displayRotation, digitalRead(12));
  initSDCard();
  Serial.printf("[SLEEP WAKE 5/5] SD recovery available=%d mountFailed=%d GPIO12=%d\\n",
                sdCardAvailable ? 1 : 0, sdCardMountFailed ? 1 : 0, digitalRead(12));
  if (wifiSsid.length() && wifiPassword.length()) WiFi.reconnect();
  isSleeping = false;
  isLowPower = false;
  lastActivityTime = millis();
  REQUEST_FULL_REFRESH();
  Serial.printf("[SLEEP] light-sleep wake recovery complete; home timer reset=%lu; SD=%d\\n",
                (unsigned long)lastActivityTime, sdCardAvailable ? 1 : 0);
}

static void displayDeepSleepNotice() {
  Serial.println("[SLEEP NOTICE] prepare text and refresh");
  const int w = display.width();
  const int h = display.height();
  const bool portrait = h > w;
  const time_t now = time(nullptr);
  char dateText[20] = "时间尚未同步";
  char clockText[16] = "--:--:--";
  if (now >= 1700000000) {
    struct tm localInfo;
    localtime_r(&now, &localInfo);
    strftime(dateText, sizeof(dateText), "%Y-%m-%d", &localInfo);
    strftime(clockText, sizeof(clockText), "%H:%M:%S", &localInfo);
  }

  Serial.println("[SLEEP NOTICE] beginDisplayRefresh enter");
  beginDisplayRefresh(true);
  Serial.println("[SLEEP NOTICE] beginDisplayRefresh returned; firstPage enter");
  display.firstPage();
  Serial.println("[SLEEP NOTICE] firstPage returned; drawing page");
  uint16_t noticePass = 0;
  while (true) {
    ++noticePass;
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    const char* title = "即将进入深度睡眠";
    const char* prompt = "按 MODE 或 DOWN 键唤醒";
    const char* footer = "屏幕画面将保留，按键后重新启动";
    if (portrait) {
      drawMainText(title, (w - measureMainText(title, 14)) / 2, 67, 14);
      display.drawFastHLine(8, 82, w - 16, GxEPD_BLACK);
      drawMainText(dateText, (w - measureMainText(dateText, 12)) / 2, 111, 12);
      drawMainText(clockText, (w - measureMainText(clockText, 16)) / 2, 151, 16);
      drawMainText(prompt, max(2, (w - measureMainText(prompt, 10)) / 2), 198, 10);
      drawMainText(footer, max(2, (w - measureMainText(footer, 10)) / 2), 224, 10);
    } else {
      drawMainText(title, (w - measureMainText(title, 14)) / 2, 27, 14);
      display.drawFastHLine(12, 35, w - 24, GxEPD_BLACK);
      drawMainText(dateText, (w - measureMainText(dateText, 12)) / 2, 57, 12);
      drawMainText(clockText, (w - measureMainText(clockText, 16)) / 2, 82, 16);
      drawMainText(prompt, max(2, (w - measureMainText(prompt, 12)) / 2), 105, 12);
      drawMainText("按键唤醒后返回首页", (w - measureMainText("按键唤醒后返回首页", 10)) / 2, 122, 10);
    }
    Serial.printf("[SLEEP NOTICE] nextPage enter pass=%u\n", (unsigned)noticePass);
    const bool morePages = display.nextPage();
    Serial.printf("[SLEEP NOTICE] nextPage returned pass=%u more=%d\n",
                  (unsigned)noticePass, morePages ? 1 : 0);
    if (!morePages) break;
  }
  Serial.println("[SLEEP NOTICE] endDisplayRefresh enter");
  endDisplayRefresh();
  Serial.printf("[SLEEP] deep-sleep notice shown; passes=%u date=%s time=%s\n",
                (unsigned)noticePass, dateText, clockText);
}

void enterDeepSleep() {
  if (isSleeping) return;
  flushBookmarkNow();
  pinMode(KEY_MODE, INPUT_PULLUP);
  pinMode(KEY_DOWN, INPUT_PULLUP);
  if (digitalRead(KEY_MODE) == LOW || digitalRead(KEY_DOWN) == LOW) {
    Serial.println("[SLEEP] deep sleep deferred: wake key is still held");
    lastActivityTime = millis();
    return;
  }

  const uint64_t wakeMask = (1ULL << KEY_MODE) | (1ULL << KEY_DOWN);
  const esp_err_t wakeCfg =
      esp_deep_sleep_enable_gpio_wakeup(wakeMask, ESP_GPIO_WAKEUP_GPIO_LOW);
  if (wakeCfg != ESP_OK) {
    Serial.printf("[SLEEP] deep GPIO wake configuration failed: %d; stay awake\n",
                  (int)wakeCfg);
    lastActivityTime = millis();
    return;
  }

  isSleeping = true;
  Serial.printf("[SLEEP] entering DEEP sleep; wake=MODE(GPIO%d)|DOWN(GPIO%d); UP(GPIO%d) is not a deep-wake source\n",
                KEY_MODE, KEY_DOWN, KEY_UP);
  // Ask the RGB worker to finish its current 55 ms pulse and transmit the
  // black frame itself. This avoids suspending it while the red frame is active.
  workLedShutdownRequested = true;
  workLedShutdownComplete = false;
  if (workLedPulseTaskHandle) {
    xTaskNotifyGive(workLedPulseTaskHandle);
    const uint32_t ledWaitStart = millis();
    while (!workLedShutdownComplete && (millis() - ledWaitStart) < 250) {
      vTaskDelay(pdMS_TO_TICKS(1));
    }
    vTaskSuspend(workLedPulseTaskHandle);
  }
  // Repeat the all-black frame from the sleep-control context after the worker
  // has stopped; leave GPIO8 under the RGB driver rather than changing its mode.
  rgbLedWrite(8, 0, 0, 0);
  delay(3);
  // GPIO9 is the board's BOOT strap input, not a confirmed LED output.
  // Preserve its pull-up and never force/hold it as an output during sleep.
  pinMode(9, INPUT_PULLUP);
  Serial.printf("[LED] deep-sleep RGB shutdown: worker_ack=%u; black frame resent; GPIO9=BOOT_INPUT\\n",
                workLedShutdownComplete ? 1 : 0);

  // Suspend the unified sampler before the sleep-only GPIO state is applied.
  Serial.println("[SLEEP STEP 1] before suspending unified key poll task");
  Serial.flush();
  if (keyPollTaskHandle) {
    vTaskSuspend(keyPollTaskHandle);
    Serial.println("[SLEEP STEP 2] unified key poll task suspended");
  } else {
    Serial.println("[SLEEP STEP 2] unified key poll task handle is null");
  }
  Serial.flush();

  Serial.printf("[SLEEP STEP 5] before GPIO%d sleep input; level=%d\\n",
                KEY_UP, digitalRead(KEY_UP));
  Serial.flush();
  // GPIO12 is the UP key during normal operation. Do not force it LOW or
  // hold it as an assumed LED-off state; keep the key pad pulled HIGH.
  pinMode(KEY_UP, INPUT_PULLUP);
  Serial.printf("[SLEEP STEP 6] GPIO%d INPUT_PULLUP; level=%d\\n",
                KEY_UP, digitalRead(KEY_UP));
  Serial.flush();
  Serial.println("[LED] deep-sleep GPIO12 released to INPUT_PULLUP (not held LOW)");

  Serial.println("[SLEEP STEP 8] before sleep notice draw");
  Serial.flush();
  displayDeepSleepNotice();
  Serial.println("[SLEEP DEEP] notice draw call returned; panel powerOff enter");
  display.powerOff();
  Serial.println("[SLEEP DEEP] panel powerOff returned");
  delay(50);


  if (asyncScanRunning) stopAsyncScan();
  if (txtFile) txtFile.close();
  wqyEpf2.end();

  // Restore the complete peripheral-pin shutdown sequence from the known-good
  // firmware before deep sleep. The panel/SD board can keep its indicator lit
  // if SPI chip-select and bus pins are left floating after powerOff()/SD.end().
  if (sdCardAvailable) {
    SD.end();
  }

  // Deselect BOTH SPI devices before ending the shared bus or releasing MISO.
  // The SD card and e-paper controller must not keep driving the shared GPIO13 line.
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(EPD_DC, OUTPUT);
  digitalWrite(EPD_DC, HIGH);
  SPI.end();

  // Diagnostic isolation for D5: GPIO10 is the panel BUSY input and remains
  // driver-controlled through refresh/powerOff. After panel shutdown and SPI.end(),
  // only drive LOW if the line already reads LOW; otherwise leave it as pulldown input.
  // Preload the LOW latch before switching direction to avoid a HIGH output glitch.
  // Hold the resulting sleep state and release it during the next setup().
  const int gpio10BeforeSleepDrive = digitalRead(EPD_BUSY);
  if (gpio10BeforeSleepDrive == LOW) {
    digitalWrite(EPD_BUSY, LOW);
    pinMode(EPD_BUSY, OUTPUT);
  } else {
    pinMode(EPD_BUSY, INPUT_PULLDOWN);
  }
  const int gpio10AfterSleepDrive = digitalRead(EPD_BUSY);
  const esp_err_t gpio10Hold = gpio_hold_en(GPIO_NUM_10);
  const char* gpio10SleepMode = (gpio10BeforeSleepDrive == LOW) ? "OUTPUT_LOW" : "INPUT_PULLDOWN";
  Serial.printf("[SLEEP GPIO10 LOW HOLD] before=%d after=%d mode=%s hold=%d\\n",
                gpio10BeforeSleepDrive, gpio10AfterSleepDrive, gpio10SleepMode, (int)gpio10Hold);

  // GPIO13 is shared SPI MISO. Only after both chip-selects are inactive and
  // SPI is stopped, release its hold/pulls and leave it high-impedance in sleep.
  const esp_err_t gpio13HoldRelease = gpio_hold_dis(GPIO_NUM_13);
  const esp_err_t gpio13Pull = gpio_set_pull_mode(GPIO_NUM_13, GPIO_FLOATING);
  pinMode(13, INPUT);
  Serial.printf("[SLEEP GPIO13 INPUT] hold_release=%d pull=%d mode=INPUT\\n",
                (int)gpio13HoldRelease, (int)gpio13Pull);
  // Isolation test: after the panel is fully powered off, release EPD reset
  // as a floating input. Do not alter any other deep-sleep GPIO state.
  const esp_err_t gpio2HoldRelease = gpio_hold_dis(GPIO_NUM_2);
  const esp_err_t gpio2Pull = gpio_set_pull_mode(GPIO_NUM_2, GPIO_FLOATING);
  pinMode(EPD_RST, INPUT);
  Serial.printf("[SLEEP GPIO2 INPUT] hold_release=%d pull=%d mode=INPUT level=%d\\n",
                (int)gpio2HoldRelease, (int)gpio2Pull, digitalRead(EPD_RST));
  pinMode(EPD_SCK, OUTPUT);
  digitalWrite(EPD_SCK, HIGH);
  pinMode(EPD_MOSI, OUTPUT);
  digitalWrite(EPD_MOSI, HIGH);
  // Explicitly latch the idle-high SPI/CS lines so no non-wake peripheral
  // pin floats or changes state while the ESP32-C3 is in deep sleep.
  const esp_err_t holdSdCs = gpio_hold_en(GPIO_NUM_18);
  const esp_err_t holdEpdCs = gpio_hold_en(GPIO_NUM_7);
  const esp_err_t holdEpdDc = gpio_hold_en(GPIO_NUM_3);
  const esp_err_t holdEpdSck = gpio_hold_en(GPIO_NUM_4);
  const esp_err_t holdEpdMosi = gpio_hold_en(GPIO_NUM_6);
  Serial.printf("[SLEEP GPIO ISOLATION] wake inputs untouched: MODE=%d DOWN=%d; held idle: SD_CS=%d EPD_CS=%d DC=%d SCK=%d MOSI=%d GPIO13_INPUT=1\\n",
                KEY_MODE, KEY_DOWN, (int)holdSdCs, (int)holdEpdCs,
                (int)holdEpdDc, (int)holdEpdSck, (int)holdEpdMosi);

  sdCardAvailable = false;
  WiFi.mode(WIFI_OFF);

  // GPIO8 carries the addressable RGB data line; retain its transmitted
  // black/idle state. GPIO12 was independently confirmed to control the
  // first indicator lamp (active HIGH), so drive it LOW after all display
  // and SPI activity has ended, then hold LOW throughout deep sleep.
  pinMode(8, OUTPUT);
  digitalWrite(8, LOW);
  gpio_hold_dis(GPIO_NUM_12);
  const esp_err_t gpio12Pull = gpio_set_pull_mode(GPIO_NUM_12, GPIO_FLOATING);
  digitalWrite(KEY_UP, LOW);
  pinMode(KEY_UP, OUTPUT);
  digitalWrite(KEY_UP, LOW);
  const esp_err_t gpio12Hold = gpio_hold_en(GPIO_NUM_12);
  Serial.printf("[SLEEP GPIO12 LOW] pull=%d mode=OUTPUT level=%d hold=%d (UP wake disabled)\\n",
                (int)gpio12Pull, digitalRead(KEY_UP), (int)gpio12Hold);
  // GPIO9 is the BOOT strap input: keep its pull-up, but do not drive or hold it.
  const esp_err_t hold8 = gpio_hold_en(GPIO_NUM_8);
  gpio_deep_sleep_hold_en();

  // ESP32-C3 deep-sleep applies the target's default AUTO power-domain
  // policy and powers down domains not required by enabled wake sources.
  // Keep MODE(GPIO1) and DOWN(GPIO0) wake sources configured; do not force
  // RTC domains that are not exposed by this ESP32-C3 target.
  Serial.println("[SLEEP POWER DOMAIN] ESP32-C3 default AUTO; GPIO wake sources retained");

  Serial.printf("[SLEEP] GPIO hold enabled: GPIO8=%d; GPIO12=OUTPUT_LOW held; deep_hold=1; GPIO9=INPUT_PULLUP\\n",
                (int)hold8);

  // Stop all diagnostic TX before deep sleep. The heartbeat task was the
  // remaining once-per-second serial producer visible during the sleep notice;
  // on boards/adapters with a TX indicator this can look like an LED still flashing.
  if (usbDiagHeartbeatTaskHandle) vTaskSuspend(usbDiagHeartbeatTaskHandle);
  Serial.println("[SLEEP] diagnostics stopped; closing USB serial before deep sleep");
  Serial.flush();
  Serial.end();
  esp_deep_sleep_start();

  // Deep-sleep start should not return. If the platform reports otherwise,
  // restart cleanly instead of continuing with closed SD/font handles.
  Serial.println("[SLEEP] deep-sleep start unexpectedly returned; restarting");
  ESP.restart();
}
// ==================== 统一章节索引 / 可恢复后台扫描 ====================
// 新索引统一存放在 /index/；文件名编码规则与旧 /.cache_*.ch 保持一致。
String chapterCachePath(const String &filePath) {
  String p = "/index/";
  for (size_t i = 0; i < filePath.length(); ++i) {
    char c = filePath[i];
    p += (c == '/') ? '_' : c;
  }
  p += ".ch";
  return p;
}

// 旧版本索引路径，仅用于兼容迁移。
String legacyChapterCachePath(const String &filePath) {
  String p = "/.cache";
  for (size_t i = 0; i < filePath.length(); ++i) {
    char c = filePath[i];
    p += (c == '/') ? '_' : c;
  }
  p += ".ch";
  return p;
}

// 将旧索引复制到 /index/。复制完成后按文件长度校验；旧文件保留作安全备份。
bool migrateLegacyChapterCache(const String &filePath) {
  String newPath = chapterCachePath(filePath);
  String oldPath = legacyChapterCachePath(filePath);
  if (SD.exists(newPath)) return true;
  if (!SD.exists(oldPath)) return false;
  if (!SD.exists("/index") && !SD.mkdir("/index")) return false;

  File src = SD.open(oldPath, FILE_READ);
  if (!src) return false;
  size_t expectedSize = src.size();
  File dst = SD.open(newPath, FILE_WRITE);
  if (!dst) {
    src.close();
    return false;
  }

  uint8_t buffer[512];
  bool ok = true;
  while (src.available()) {
    int n = src.read(buffer, sizeof(buffer));
    if (n <= 0 || dst.write(buffer, (size_t)n) != (size_t)n) {
      ok = false;
      break;
    }
  }
  dst.flush();
  dst.close();
  src.close();

  File verify = SD.open(newPath, FILE_READ);
  bool verified = verify && verify.size() == expectedSize;
  if (verify) verify.close();
  if (!ok || !verified) {
    SD.remove(newPath);
    return false;
  }
  return true;
}

// 优先使用新目录；迁移失败时仍允许从旧目录读取/续写，避免丢失已有扫描进度。
String resolveChapterCachePath(const String &filePath) {
  String newPath = chapterCachePath(filePath);
  if (SD.exists(newPath)) return newPath;
  String oldPath = legacyChapterCachePath(filePath);
  if (SD.exists(oldPath)) return oldPath;
  return newPath;
}

// 首次升级时清除旧章节索引与阅读进度；绝不触碰 TXT/EPUB 等书籍文件。
// cleanver 写入 NVS，保证清理只执行一次。
static String cacheEntryPath(const String &dirPath, String name) {
  name.trim();
  if (name.startsWith(dirPath + "/")) return name;
  while (name.startsWith("/")) name.remove(0, 1);
  return dirPath == "/" ? "/" + name : dirPath + "/" + name;
}

void clearOldReadingDataOnce() {
  prefs.begin("reading", false);
  int cleanVersion = prefs.getInt("cleanver", 0);
  prefs.end();
  if (cleanVersion >= 1) return;

  // SD 未挂载时绝不写完成标记；下次启动必须重试。
  bool cleanupComplete = sdCardAvailable;
  if (sdCardAvailable) {
    // 删除旧版根目录 /.cache_*.ch 索引。
    File root = SD.open("/");
    if (!root || !root.isDirectory()) {
      cleanupComplete = false;
      Serial.println("[CACHE RESET] cannot open SD root; retry next boot");
      if (root) root.close();
    } else {
      while (true) {
        File entry = root.openNextFile();
        if (!entry) break;
        String name = entry.name();
        bool isDir = entry.isDirectory();
        entry.close();
        String fullPath = cacheEntryPath("/", name);
        if (!isDir && fullPath.startsWith("/.cache") && fullPath.endsWith(".ch")) {
          if (SD.remove(fullPath))
            Serial.printf("[CACHE RESET] removed %s\n", fullPath.c_str());
          else {
            cleanupComplete = false;
            Serial.printf("[CACHE RESET] failed %s\n", fullPath.c_str());
          }
        }
      }
      root.close();
    }

    // 删除统一目录 /index/ 下的章节索引文件；目录不存在视为无需清理。
    if (SD.exists("/index")) {
      File indexDir = SD.open("/index");
      if (!indexDir || !indexDir.isDirectory()) {
        cleanupComplete = false;
        Serial.println("[CACHE RESET] cannot open /index; retry next boot");
        if (indexDir) indexDir.close();
      } else {
        while (true) {
          File entry = indexDir.openNextFile();
          if (!entry) break;
          String name = entry.name();
          bool isDir = entry.isDirectory();
          entry.close();
          String fullPath = cacheEntryPath("/index", name);
          if (!isDir && fullPath.endsWith(".ch")) {
            if (SD.remove(fullPath))
              Serial.printf("[CACHE RESET] removed %s\n", fullPath.c_str());
            else {
              cleanupComplete = false;
              Serial.printf("[CACHE RESET] failed %s\n", fullPath.c_str());
            }
          }
        }
        indexDir.close();
      }
    }
  }

  // 清除 SD 书签与 NVS 回退书签；SD 不可用时保留重试条件。
  clearBookmark();

  if (cleanupComplete) {
    prefs.begin("reading", false);
    prefs.putInt("cleanver", 1);
    prefs.end();
    Serial.println("[READING RESET] old chapter indexes and bookmarks cleared once");
  } else {
    Serial.println("[READING RESET] incomplete; will retry after SD is available");
  }
}

void writeScanHeader(File &f, bool complete) {
  if (!f) return;
  char header[200];
  int n = snprintf(header, sizeof(header),
                   "# v8 size=%010ld count=%010ld pos=%010ld logic=%010ld lines=%010ld intro=%010ld found=%d state=%d layout=%08lX source=%08lX\n",
                   (long)asyncScanFileSize, (long)asyncScanChapterCount,
                   (long)asyncScanFilePos, (long)asyncScanLogicLine,
                   (long)asyncScanScreenLines, (long)asyncScanIntroLine,
                   asyncScanFoundIntro ? 1 : 0, complete ? 0 : 1,
                   (unsigned long)readerLayoutSignature(),
                   (unsigned long)asyncScanFileSignature);
  if (n > 0) {
    f.seek(0);
    f.write((const uint8_t *)header, n);
    f.flush();
    g_cacheHeaderLen = n;
  }
}

void stopAsyncScan() {
  if (asyncScanRunning) {
    if (asyncScanCacheFile) writeScanHeader(asyncScanCacheFile, false);
  }
  asyncScanRunning = false;
  asyncScanLineBuffer = "";
  asyncScanBufferLength = 0;
  asyncScanBufferOffset = 0;
  asyncScanBufferStartPos = 0;
  if (asyncScanFile) asyncScanFile.close();
  if (asyncScanCacheFile) asyncScanCacheFile.close();
}

int countUtf8Chars(const String &line) {
  int count = 0;
  for (int i = 0; i < line.length();) {
    uint8_t c = (uint8_t)line[i];
    int b = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
    if (i + b > line.length()) break;
    i += b;
    count++;
  }
  return count;
}

// Pixel-width wrapping is implemented by the shared wrapper above.

bool ensureWindow(int i) {
  if (i < 0 || i >= chapterTotal) return false;
  if (winCount > 0 && i >= winStart && i < winStart + winCount) return true;
  if (asyncScanRunning && asyncScanCacheFile) asyncScanCacheFile.flush();
  String cachePath = resolveChapterCachePath(currentFileName);
  File f = SD.open(cachePath, FILE_READ);
  if (!f) return false;
  f.readStringUntil('\n');
  int headerLen = f.position();
  int start = i - CHAPTER_WINDOW / 2;
  if (start < 0) start = 0;
  if (start + CHAPTER_WINDOW > chapterTotal) start = max(0, chapterTotal - CHAPTER_WINDOW);
  int count = min(CHAPTER_WINDOW, chapterTotal - start);
  f.seek(headerLen + (long)start * 16);
  int loaded = 0;
  for (int k = 0; k < count; k++) {
    int32_t page, pos, screenLine, logicLine;
    if (f.read((uint8_t *)&page, 4) != 4) break;
    if (f.read((uint8_t *)&pos, 4) != 4) break;
    if (f.read((uint8_t *)&screenLine, 4) != 4) break;
    if (f.read((uint8_t *)&logicLine, 4) != 4) break;
    winPages[k] = page;
    winPositions[k] = pos;
    winScreenLines[k] = screenLine;
    loaded++;
  }
  f.close();
  winStart = start;
  winCount = loaded;
  return (i >= winStart && i < winStart + winCount);
}

int getChapterPage(int i) {
  return ensureWindow(i) ? winPages[i - winStart] : 0;
}
int getChapterPos(int i) {
  return ensureWindow(i) ? winPositions[i - winStart] : 0;
}
int getChapterScreenLine(int i) {
  return ensureWindow(i) ? winScreenLines[i - winStart] : 0;
}

void loadSparseIndex() {
  sparseCount = 0;
  if (chapterTotal <= 0) return;
  String cachePath = resolveChapterCachePath(currentFileName);
  File f = SD.open(cachePath, FILE_READ);
  if (!f) return;
  f.readStringUntil('\n');
  g_cacheHeaderLen = f.position();
  for (int i = 0; i < chapterTotal && sparseCount < SPARSE_MAX; i += SPARSE_STEP) {
    f.seek(g_cacheHeaderLen + (long)i * 16);
    int32_t page = 0;
    if (f.read((uint8_t *)&page, 4) != 4) break;
    sparsePages[sparseCount++] = page;
  }
  f.close();
}

// Fingerprint three bounded regions of the source TXT. This is a lightweight
// cache-staleness heuristic, not a complete content hash: edits outside sampled
// regions may not be detected.
static bool calculateChapterSourceSignature(File &src, uint32_t &signature) {
  if (!src) return false;
  const uint32_t fileSize = (uint32_t)src.size();
  uint32_t hash = 2166136261UL;
  for (uint8_t b = 0; b < 4; ++b) {
    hash ^= (uint8_t)(fileSize >> (b * 8));
    hash *= 16777619UL;
  }

  const uint32_t sampleSize = 128;
  uint32_t offsets[3] = {
    0,
    (fileSize > sampleSize) ? (fileSize / 2 - min(fileSize / 2, sampleSize / 2)) : 0,
    (fileSize > sampleSize) ? (fileSize - sampleSize) : 0
  };
  uint8_t buffer[sampleSize];
  for (uint8_t region = 0; region < 3; ++region) {
    uint32_t offset = offsets[region];
    if (offset > fileSize) return false;
    uint32_t amount = min(sampleSize, fileSize - offset);
    if (!src.seek(offset)) return false;
    int got = amount ? src.read(buffer, amount) : 0;
    if (got < 0 || (uint32_t)got != amount) return false;
    for (uint32_t i = 0; i < amount; ++i) {
      hash ^= buffer[i];
      hash *= 16777619UL;
    }
  }
  signature = hash;
  return true;
}

bool loadChapterCache(const String &filePath) {
  migrateLegacyChapterCache(filePath);
  String cachePath = resolveChapterCachePath(filePath);
  if (!SD.exists(cachePath)) return false;
  File f = SD.open(cachePath, FILE_READ);
  if (!f) return false;
  String header = f.readStringUntil('\n');
  long cachedSize = 0, cachedCount = 0, savedPos = 0, savedLogic = 0, savedLines = 0, savedIntro = -1;
  int found = 0, state = 1;
  unsigned long savedLayout = 0, savedSource = 0;
  const bool headerParsed = header.startsWith("# v8 ") &&
    sscanf(header.c_str(), "# v8 size=%ld count=%ld pos=%ld logic=%ld lines=%ld intro=%ld found=%d state=%d layout=%lx source=%lx",
           &cachedSize, &cachedCount, &savedPos, &savedLogic, &savedLines,
           &savedIntro, &found, &state, &savedLayout, &savedSource) == 10;
  const bool layoutMatches = headerParsed &&
    savedLayout == (unsigned long)readerLayoutSignature();
  bool valid = headerParsed && layoutMatches &&
    (state == 0 || state == 1) && (found == 0 || found == 1) &&
    savedLogic >= 0 && savedLines >= 0;
  File src = SD.open(filePath, FILE_READ);
  long actualSize = src ? src.size() : -1;
  uint32_t actualSource = 0;
  const bool sourceReadable = src && calculateChapterSourceSignature(src, actualSource);
  if (src) src.close();
  valid = valid && sourceReadable && savedSource == (unsigned long)actualSource;
  long headerLen = f.position();
  long required = headerLen + cachedCount * 16;
  const bool sizeMatches = cachedSize == actualSize;
  const bool countValid = cachedCount >= 0 && cachedCount <= 131072;
  const bool positionValid = savedPos >= 0 && savedPos <= actualSize;
  const bool cacheLengthValid = headerLen > 0 && f.size() >= required;
  if (!valid || !sourceReadable || savedSource != (unsigned long)actualSource ||
      !sizeMatches || !countValid || !positionValid || !cacheLengthValid) {
    Serial.printf("[SCAN CACHE REJECT] header=%d layout=%d savedLayout=%08lX currentLayout=%08lX sourceReadable=%d sourceMatch=%d sizeMatch=%d countValid=%d posValid=%d lengthValid=%d cachedSize=%ld actualSize=%ld count=%ld pos=%ld cacheBytes=%ld required=%ld\n",
                  headerParsed ? 1 : 0, layoutMatches ? 1 : 0,
                  savedLayout, (unsigned long)readerLayoutSignature(),
                  sourceReadable ? 1 : 0,
                  (savedSource == (unsigned long)actualSource) ? 1 : 0,
                  sizeMatches ? 1 : 0, countValid ? 1 : 0,
                  positionValid ? 1 : 0, cacheLengthValid ? 1 : 0,
                  cachedSize, actualSize, cachedCount, savedPos,
                  (long)f.size(), required);
    Serial.printf("[SCAN LAYOUT] width=%d height=%d rotation=%u epf2Ready=%d fontSize=%u lineHeight=%d margins=%d/%d legacyWrap=%d\n",
                  display.width(), display.height(), (unsigned)displayRotation,
                  wqyEpf2.ready() ? 1 : 0, (unsigned)readerFontSize,
                  READER_LINE_HEIGHT, READER_LEFT_MARGIN, READER_RIGHT_MARGIN,
                  readerUsesLegacyCharWrap() ? 1 : 0);
    f.close();
    return false;
  }
  f.close();

  g_cacheHeaderLen = headerLen;
  asyncScanFileSize = actualSize;
  asyncScanFileSignature = actualSource;
  asyncScanChapterCount = cachedCount;
  asyncScanFilePos = savedPos;
  asyncScanLogicLine = savedLogic;
  asyncScanScreenLines = savedLines;
  asyncScanTotalLines = savedLines;
  asyncScanIntroLine = savedIntro;
  asyncScanFoundIntro = (found != 0);
  asyncScanComplete = (state == 0);
  g_cachePartial = !asyncScanComplete;
  chapterTotal = chapterCount = cachedCount;
  totalPages = max(1, (asyncScanScreenLines + readerLinesPerPage() - 1) / readerLinesPerPage());
  g_introEndLine = asyncScanFoundIntro ? asyncScanIntroLine : -1;
  g_hasIntro = asyncScanFoundIntro;
  winCount = 0;
  winStart = 0;
  loadSparseIndex();
  return true;
}

void startAsyncScan() {
  if (asyncScanRunning || asyncScanComplete || !sdCardAvailable || currentFileName.length() == 0) return;
  // 优先把旧缓存迁移到 /index；若迁移失败则沿用旧文件继续扫描。
  if (!SD.exists("/index")) SD.mkdir("/index");
  migrateLegacyChapterCache(currentFileName);
  String cachePath = resolveChapterCachePath(currentFileName);

  if (!SD.exists(cachePath) || asyncScanFileSize <= 0) {
    File src0 = SD.open(currentFileName, FILE_READ);
    if (!src0) return;
    asyncScanFileSize = src0.size();
    if (!calculateChapterSourceSignature(src0, asyncScanFileSignature)) {
      src0.close();
      Serial.printf("[SCAN] source fingerprint failed: %s\n", currentFileName.c_str());
      return;
    }
    src0.close();
    asyncScanChapterCount = 0;
    asyncScanFilePos = 0;
    asyncScanLogicLine = 0;
    asyncScanScreenLines = 0;
    asyncScanTotalLines = 0;
    asyncScanIntroLine = -1;
    asyncScanFoundIntro = false;
    asyncScanComplete = false;
    chapterTotal = chapterCount = 0;
    winCount = 0;
    winStart = 0;
    sparseCount = 0;
    if (SD.exists(cachePath)) SD.remove(cachePath);
    File create = SD.open(cachePath, FILE_WRITE);
    if (!create) return;
    writeScanHeader(create, false);
    create.close();
  }

  asyncScanCacheFile = SD.open(cachePath, "r+");
  if (!asyncScanCacheFile) return;
  asyncScanCacheFile.seek(g_cacheHeaderLen + (long)asyncScanChapterCount * 16);

  asyncScanFile = SD.open(currentFileName, FILE_READ);
  if (!asyncScanFile) {
    asyncScanCacheFile.close();
    return;
  }
  if (asyncScanFilePos <= 0) skipBOM(asyncScanFile);
  else asyncScanFile.seek(asyncScanFilePos);
  asyncScanLineBuffer = "";
  asyncScanLineBuffer.reserve(MAX_BOOK_LINE_BYTES);
  asyncScanLineTruncated = false;
  asyncScanCheckpointBatches = 0;
  asyncScanBufferLength = 0;
  asyncScanBufferOffset = 0;
  asyncScanBufferStartPos = 0;

  asyncScanLineStartPos = asyncScanFile.position();
  asyncScanRunning = true;
  asyncScanComplete = false;
  g_cachePartial = true;
}

void processScannedLine(const String &line, int32_t lineStartPos) {
  if (!asyncScanFoundIntro && isChapterTitleLine(line)) {
    asyncScanFoundIntro = true;
    asyncScanIntroLine = asyncScanLogicLine;
    g_introEndLine = asyncScanIntroLine;
    g_hasIntro = true;
  }

  if (isChapterTitleLine(line) && asyncScanChapterCount < 131072) {
    int32_t rec[4];
    rec[0] = asyncScanScreenLines / readerLinesPerPage();
    rec[1] = lineStartPos;
    rec[2] = asyncScanScreenLines;
    rec[3] = asyncScanLogicLine;
    asyncScanCacheFile.write((const uint8_t *)rec, sizeof(rec));
    asyncScanChapterCount++;
    chapterTotal = chapterCount = asyncScanChapterCount;
  }

  const int maxChars = readerUsesLegacyCharWrap()
    ? (asyncScanFoundIntro ? READER_BODY_CHARS : READER_INTRO_CHARS) : 0;
  asyncScanScreenLines += wrappedScreenLines(
    line, maxChars, readerTextWidth(READER_LEFT_MARGIN), readerUsesLegacyCharWrap());
  asyncScanLogicLine++;
}

void scanBookBatch() {
  if (!asyncScanRunning) return;
  const uint32_t scanBatchStartedUs = micros();
  static uint32_t scanWorkWindowUs = 0;
  if (!asyncScanFile || !asyncScanCacheFile) {
    stopAsyncScan();
    return;
  }

  // Read ahead in a modest block, then process only a short CPU slice per loop.
  // Unprocessed bytes remain buffered across calls; line offsets stay absolute.
  if (asyncScanBufferOffset >= asyncScanBufferLength) {
    asyncScanBufferOffset = 0;
    asyncScanBufferLength = 0;
    const int availableBytes = asyncScanFile.available();
    const size_t want = availableBytes > 0
      ? (size_t)min((int)ASYNC_SCAN_BYTES_PER_LOOP, availableBytes) : 0;
    const int got = want ? asyncScanFile.read(asyncScanBuffer, want) : 0;
    if (got < 0) {
      Serial.printf("[SCAN] SD read error=%d; preserving checkpoint for resume\n", got);
      stopAsyncScan();
      return;
    }
    if (want > 0 && got == 0) return;
    if (got > 0) {
      asyncScanBufferLength = (size_t)got;
      asyncScanBufferStartPos = (int32_t)(asyncScanFile.position() - got);
    }
  }

  const int oldChapterCount = asyncScanChapterCount;
  const int oldIntroLine = g_introEndLine;
  uint16_t processedBytes = 0;
  while (asyncScanBufferOffset < asyncScanBufferLength) {
    if (processedBytes && (processedBytes & 0x1F) == 0 &&
        (uint32_t)(micros() - scanBatchStartedUs) >= ASYNC_SCAN_BUDGET_US) break;

    const size_t i = asyncScanBufferOffset++;
    const uint8_t c = asyncScanBuffer[i];
    ++processedBytes;
    if (c == '\n') {
      if (asyncScanLineTruncated) asyncScanLineBuffer += "…";
      processScannedLine(asyncScanLineBuffer, asyncScanLineStartPos);
      asyncScanLineBuffer = "";
      asyncScanLineTruncated = false;
      asyncScanLineStartPos = asyncScanBufferStartPos + (int32_t)i + 1;
      asyncScanFilePos = asyncScanLineStartPos;
    } else if (c == '\r') {
      continue;
    } else if (asyncScanLineBuffer.length() < MAX_BOOK_LINE_BYTES) {
      asyncScanLineBuffer += (char)c;
    } else {
      asyncScanLineTruncated = true;
    }
  }

  const bool bufferDrained = asyncScanBufferOffset >= asyncScanBufferLength;
  if (bufferDrained) {
    asyncScanBufferOffset = 0;
    asyncScanBufferLength = 0;
  }
  const bool scanFinished = bufferDrained && !asyncScanFile.available();
  if (scanFinished && (asyncScanLineBuffer.length() > 0 || asyncScanLineTruncated)) {
    if (asyncScanLineTruncated) asyncScanLineBuffer += "…";
    processScannedLine(asyncScanLineBuffer, asyncScanLineStartPos);
    asyncScanLineBuffer = "";
    asyncScanLineTruncated = false;
    asyncScanFilePos = asyncScanFile.size();
  }
  if (scanFinished) asyncScanFilePos = asyncScanFile.size();

  const bool chapterCountChanged = (asyncScanChapterCount != oldChapterCount);
  asyncScanTotalLines = asyncScanScreenLines;
  totalPages = max(1, (asyncScanScreenLines + readerLinesPerPage() - 1) / readerLinesPerPage());

  if (readerWaitingForScan && currentMode == READER && !showingChapters &&
      (long)(currentPage + 1) * readerLinesPerPage() <= asyncScanScreenLines) {
    readerWaitingForScan = false;
    needRefresh = true;
  }
  if (chapterCountChanged) {
    winCount = 0;
    winStart = 0;
    if (showingChapters && chapterTotal == 1) {
      selectedChapterIndex = 0;
      g_chapterListStartIndex = -1;
      needRefresh = true;
    }
  }
  if (oldIntroLine != g_introEndLine && currentMode == READER && !showingChapters)
    needRefresh = true;

  scanWorkWindowUs += (uint32_t)(micros() - scanBatchStartedUs);
  if (bufferDrained) asyncScanCheckpointBatches++;
  if (asyncScanCheckpointBatches >= 8 || scanFinished) {
    writeScanHeader(asyncScanCacheFile, scanFinished);
    asyncScanCacheFile.seek(g_cacheHeaderLen + (long)asyncScanChapterCount * 16);
    asyncScanCheckpointBatches = 0;
    Serial.printf("[SCAN PROGRESS] bytes=%ld/%ld pages=%d chapters=%d complete=%d work_ms=%lu\n",
                  (long)asyncScanFilePos, asyncScanFileSize,
                  max(1, (asyncScanScreenLines + readerLinesPerPage() - 1) / readerLinesPerPage()),
                  asyncScanChapterCount, scanFinished ? 1 : 0,
                  (unsigned long)(scanWorkWindowUs / 1000UL));
    scanWorkWindowUs = 0;
  }

  if (scanFinished) {
    asyncScanFile.close();
    asyncScanCacheFile.close();
    asyncScanRunning = false;
    asyncScanComplete = true;
    g_cachePartial = false;
    chapterTotal = chapterCount = asyncScanChapterCount;
    totalPages = max(1, (asyncScanScreenLines + readerLinesPerPage() - 1) / readerLinesPerPage());
    if (currentPage >= totalPages) {
      currentPage = max(0, totalPages - 1);
      needRefresh = true;
    }
    winCount = 0;
    winStart = 0;
    loadSparseIndex();
    if (showingChapters) needRefresh = true;
  }
}

// ==================== 界面显示 ====================
static String currentDateTimeLabel() {
  const time_t now = time(nullptr);
  if (now < 1700000000) {
    if (!wifiSsid.length() || !wifiPassword.length()) return "请设置Wi-Fi";
    if (WiFi.status() != WL_CONNECTED) return "Wi-Fi未连接";
    return "正在校时";
  }
  struct tm localInfo;
  localtime_r(&now, &localInfo);
  char value[24];
  strftime(value, sizeof(value), "%Y-%m-%d %H:%M", &localInfo);
  return String(value);
}

void displayFileList() {
  const int w = display.width(), h = display.height();
  // 横屏保持两列；竖屏切换为单列六行。
  const bool portrait = isPortraitLayout();
  const int cols = portrait ? 1 : 2;
  const int rows = portrait ? 6 : 3;
  const int marginX = portrait ? 6 : 8;
  const int startY = portrait ? 30 : 25;
  const int gapX = portrait ? 0 : 8;
  const int rowH = (h - startY - (portrait ? 14 : 3)) / rows;
  const int cellW = (w - marginX * 2 - gapX) / cols;
  const int maxDisplay = cols * rows;

  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    String titleStr = "";
    if (currentPath == "/") titleStr = currentDateTimeLabel();
    else if (currentPath == "@systemfolders") titleStr = "系统文件夹";
    else {
      int lastSlash = currentPath.lastIndexOf('/');
      titleStr = currentPath.substring(lastSlash + 1);
      if (titleStr.length() == 0) titleStr = "根目录";
    }
    titleStr = safeTruncate(titleStr, portrait ? (w - 12) : 150);
    drawMainText(titleStr.c_str(), 6, 15);

    const String tip = (currentPath == "/") ? "M短按打开 长按功能" : "M短按打开/上级 长按返回";
    const int tipWidth = measureMainText(tip.c_str(), 12);
    if (!portrait) drawMainText(tip.c_str(), w - tipWidth - 6, 18, 12);
    display.drawFastHLine(0, 22, w, GxEPD_BLACK);
    if (portrait) drawMainText(tip.c_str(), 4, h - 3, 12);

    if (fileCount == 0) {
      u8g2Fonts.setFont(FONT_MAIN);
      if (sdCardMountFailed) drawMainText("SD卡未识别，请检查供电/卡", 8, 62);
      else drawMainText("空空如也...", 12, 62);
    } else {
      const int startIndex = (selectedFileIndex / maxDisplay) * maxDisplay;
      const int endIndex = min(startIndex + maxDisplay, fileCount);
      for (int i = startIndex; i < endIndex; ++i) {
        const int pos = i - startIndex;
        const int col = pos % cols;
        const int row = pos / cols;
        const int x = marginX + col * (cellW + gapX);
        const int y = startY + row * rowH;

        String item = fileList[i];
        const int sep = item.indexOf('|');
        String displayStr = (sep >= 0) ? item.substring(0, sep) : item;
        String fullPath = (sep >= 0) ? item.substring(sep + 1) : "";
        const bool isDir = (displayStr == ".." || displayStr.endsWith("/"));

        if (!isDir) {
          int authorPos = displayStr.indexOf("+作者");
          if (authorPos < 0) authorPos = displayStr.indexOf(" 作者：");
          if (authorPos < 0) authorPos = displayStr.indexOf(" 作者:");
          if (authorPos < 0) authorPos = displayStr.indexOf("作者：");
          if (authorPos < 0) authorPos = displayStr.indexOf("作者:");
          if (authorPos > 0) displayStr = displayStr.substring(0, authorPos);
          displayStr.replace(".txt", "");
          displayStr.replace(".TXT", "");
          displayStr.trim();
        }

        // 选中态仅用短黑色标记，不绘制方框/卡片边框。
        // 选中项使用原有竖向黑色标记；底部短横线属于下方的项目分隔线，不在此处绘制。
        if (i == selectedFileIndex) display.fillRect(x, y + 4, 3, portrait ? 34 : 24, GxEPD_BLACK);
        const uint8_t icon = classifyFileIcon(displayStr, fullPath, isDir);
        drawReaderIcon36(icon, x + 1, y + max(0, (rowH - 24) / 2));
        const int textX = x + (portrait ? 34 : 38);
        const int maxW = cellW - (portrait ? 38 : 42);
        // 书名统一按12px字库测量和绘制，避免外部EPF2与U8g2宽度不一致。
        u8g2Fonts.setFont(FONT_TINY);
        String lines[2] = { "", "" };
        int lineCount = 0, lineWidth = 0, offset = 0;
        while (offset < (int)displayStr.length() && lineCount < 2) {
          const unsigned char ch0 = (unsigned char)displayStr[offset];
          const int bytes = (ch0 < 0x80) ? 1 : ((ch0 & 0xE0) == 0xC0 ? 2 : ((ch0 & 0xF0) == 0xE0 ? 3 : 4));
          String ch = displayStr.substring(offset, min((int)displayStr.length(), offset + bytes));
          const int cw = measureMainText(ch.c_str(), 12);
          if (lineWidth + cw > maxW) {
            if (lineCount == 1) lines[1] += "…";
            else { ++lineCount; lineWidth = 0; continue; }
            break;
          }
          lines[lineCount] += ch;
          lineWidth += cw;
          offset += bytes;
        }

        // 名称在图标右侧的文字区域垂直居中；单行与双行分别计算起始基线。
        const int firstBaseline = portrait
          ? ((lineCount == 0) ? (y + 24) : (y + 15))
          : ((lineCount == 0) ? (y + 23) : (y + 16));
        for (int k = 0; k <= lineCount; ++k) {
          if (lines[k].length())
            drawMainText(lines[k].c_str(), textX, firstBaseline + k * 12, 12);
        }
        // 首页项目之间不绘制底部分隔线，保持两列图标区域干净。
      }
    }
  } while (display.nextPage());
  endDisplayRefresh();
  waitRefresh();
}
static const char* displayRefreshLabel(uint8_t mode, bool partialAllowed) {
  if (mode == DISPLAY_REFRESH_FORCE_FULL) return "强制全刷";
  if (mode == DISPLAY_REFRESH_PREFER_PARTIAL && partialAllowed) return "优先局刷";
  return partialAllowed ? "自动（按屏幕能力）" : "自动（仅全刷）";
}

static void displaySettingsSingleClick() {
  if (displaySavePrompt) return;
  if (displaySettingsPopup == 1) {
    uint8_t count = 0;
    displayMenuRelations(count);
    if (count && displayPopupSelected < count) {
      displayMenuSelectIndex(displayPopupSelected);
      if (!pendingDisplaySupportsPartial() &&
          pendingDisplayRefresh == DISPLAY_REFRESH_PREFER_PARTIAL)
        pendingDisplayRefresh = DISPLAY_REFRESH_AUTO;
    }
    displaySettingsPopup = 0;
  } else if (displaySettingsPopup == 2) {
    const bool partialAllowed = pendingDisplaySupportsPartial();
    if (partialAllowed) {
      pendingDisplayRefresh = displayPopupSelected;
    } else {
      pendingDisplayRefresh = displayPopupSelected == 0
          ? DISPLAY_REFRESH_AUTO : DISPLAY_REFRESH_FORCE_FULL;
    }
    displaySettingsPopup = 0;
  } else if (displaySettingsCategory == 0) {
    uint8_t count = 0;
    displayMenuRelations(count);
    int current = displayMenuSelectedIndex();
    displayPopupSelected = current < 0 ? 0 : (uint8_t)current;
    // Keep the currently configured pair visible as soon as the popup opens.
    // The popup shows three rows, so center later selections in that window.
    displayPopupScroll = displayPopupSelected >= 3
        ? displayPopupSelected - 2 : 0;
    displaySettingsPopup = 1;
  } else if (displaySettingsCategory == 1) {
    const bool partialAllowed = pendingDisplaySupportsPartial();
    displayPopupSelected = partialAllowed
        ? pendingDisplayRefresh
        : (pendingDisplayRefresh == DISPLAY_REFRESH_FORCE_FULL ? 1 : 0);
    displayPopupScroll = 0;
    displaySettingsPopup = 2;
  } else if (displaySettingsCategory == 4) {
    // 显式返回入口：退出屏幕设置，回到文件列表。
    displaySettingsMode = false;
    displaySettingsPopup = 0;
    displaySavePrompt = false;
    currentPath = "/";
    scanFilesInDirectory(currentPath);
  }
  needRefresh = true;
}

static void moveDisplaySettingsSelection(int direction) {
  if (displaySavePrompt) {
    displaySavePromptChoice = (uint8_t)((displaySavePromptChoice + 2 + (direction < 0 ? 1 : 1)) % 2);
    needRefresh = true;
    return;
  }
  if (displaySettingsPopup == 1) {
    uint8_t count = 0;
    displayMenuRelations(count);
    if (count) {
      displayPopupSelected = (uint8_t)((displayPopupSelected + count +
          (direction < 0 ? count - 1 : 1)) % count);
      const uint8_t visible = 3;
      if (displayPopupSelected < displayPopupScroll)
        displayPopupScroll = displayPopupSelected;
      else if (displayPopupSelected >= displayPopupScroll + visible)
        displayPopupScroll = displayPopupSelected - visible + 1;
    }
  } else if (displaySettingsPopup == 2) {
    const bool partialAllowed = pendingDisplaySupportsPartial();
    const uint8_t count = partialAllowed ? 3 : 2;
    displayPopupSelected = (uint8_t)((displayPopupSelected + count +
        (direction < 0 ? count - 1 : 1)) % count);
  } else {
    displaySettingsCategory = (uint8_t)((displaySettingsCategory + 5 +
        (direction < 0 ? 4 : 1)) % 5);
  }
  needRefresh = true;
}

static void displayDisplaySettingsPortrait() {
  const int w = display.width(), h = display.height();
  const bool partialAllowed = pendingDisplaySupportsPartial();
  const EpaperPanelDriverRelation* relation = pendingDisplayRelation();
  const char* categories[5] = {"屏幕型号", "刷新方式", "屏幕信息", "更换屏幕", "返回上级"};
  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    drawMainText("屏幕设置", (w - measureMainText("屏幕设置", 14)) / 2, 17, 14);
    display.drawFastHLine(0, 25, w, GxEPD_BLACK);
    // 竖屏分类采用单列纵向导航，避免16px中文字在双列中被裁切。
    const int tabY[5] = {43, 61, 79, 97, 115};
    for (uint8_t i = 0; i < 5; ++i) {
      if (i == displaySettingsCategory) display.fillRect(4, tabY[i] - 13, 3, 16, GxEPD_BLACK);
      drawMainText(categories[i], 11, tabY[i], 14);
    }
    display.drawFastHLine(0, 126, w, GxEPD_BLACK);
    const int x = 7, maxW = w - 14;
    if (displaySettingsCategory == 0) {
      drawMainText("屏幕型号", x, 146, 14);
      String panel = relation ? String(relation->panelDisplayName) : String("未识别");
      panel.replace("英寸", " 英寸");
      drawMainText(fitUiText(panel, maxW, 14).c_str(), x, 169, 14);
      drawMainText("驱动", x, 193, 14);
      String driver = relation ? String(relation->driverDisplayName) : String("未知");
      drawMainText(fitUiText(driver, maxW, 14).c_str(), x, 216, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("MODE：更改型号与驱动", x, 241, 12);
    } else if (displaySettingsCategory == 1) {
      drawMainText("当前刷新策略", x, 146, 14);
      drawMainText(fitUiText(String(displayRefreshLabel(pendingDisplayRefresh, partialAllowed)), maxW, 14).c_str(), x, 172, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText(partialAllowed ? "该组合允许局部刷新" : "该组合仅允许全屏刷新", x, 200, 12);
      drawMainText("MODE：选择刷新策略", x, 225, 12);
    } else if (displaySettingsCategory == 2) {
      drawMainText("当前配置", x, 146, 14);
      String panel = relation ? String(relation->panelDisplayName) : String("未知屏幕");
      panel.replace("英寸", " 英寸");
      drawMainText(fitUiText(panel, maxW, 14).c_str(), x, 171, 14);
      u8g2Fonts.setFont(FONT_TINY);
      String driver = relation ? String("驱动：") + relation->driverDisplayName : String("驱动：未知");
      drawMainText(fitUiText(driver, maxW, 12).c_str(), x, 196, 12);
      drawMainText(partialAllowed ? "刷新能力：支持局刷" : "刷新能力：全刷", x, 219, 12);
    } else if (displaySettingsCategory == 3) {
      drawMainText("更换电子纸", x, 146, 14);
      drawMainText("保存后关闭电源", x, 172, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("断开 USB 和外部供电", x, 198, 12);
      drawMainText("MODE：确认更换流程", x, 223, 12);
    } else {
      drawMainText("返回文件列表", x, 146, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("短按 M 返回上一级", x, 172, 12);
      drawMainText("不保存当前临时选择", x, 196, 12);
    }

    if (displaySettingsPopup == 1 || displaySettingsPopup == 2) {
      const int boxX = 4, boxY = 4, boxW = w - 8, boxH = h - 8;
      display.fillRect(boxX, boxY, boxW, boxH, GxEPD_WHITE);
      display.drawRect(boxX, boxY, boxW, boxH, GxEPD_BLACK);
      const char* popupTitle = displaySettingsPopup == 1 ? "选择屏幕型号与驱动" : "选择刷新方式";
      String titleFit = fitUiText(popupTitle, boxW - 12, 14);
      drawMainText(titleFit.c_str(), (w - measureMainText(titleFit.c_str(), 14)) / 2, 20, 14);
      display.drawFastHLine(boxX + 4, 27, boxW - 8, GxEPD_BLACK);
      if (displaySettingsPopup == 1) {
        uint8_t count = 0;
        const EpaperPanelDriverRelation** items = displayMenuRelations(count);
        u8g2Fonts.setFont(FONT_TINY);
        for (uint8_t row = 0; row < 4 && displayPopupScroll + row < count; ++row) {
          const uint8_t idx = displayPopupScroll + row;
          const int y = 55 + row * 48;
          if (idx == displayPopupSelected) display.drawRect(boxX + 3, y - 17, boxW - 6, 43, GxEPD_BLACK);
          String panel = items[idx]->panelDisplayName; panel.replace("英寸", " 英寸");
          drawMainText(fitUiText(panel, boxW - 16, 12).c_str(), boxX + 8, y, 12);
          String driver = String("驱动：") + items[idx]->driverDisplayName;
          drawMainText(fitUiText(driver, boxW - 16, 12).c_str(), boxX + 8, y + 17, 12);
        }
        u8g2Fonts.setFont(FONT_TINY);
        drawMainText("UP/DOWN滚动  MODE确认", boxX + 7, h - 12, 12);
      } else {
        const char* labels[3] = {"自动（按屏幕能力）", "优先局刷", "强制全刷"};
        const uint8_t count = partialAllowed ? 3 : 2;
        for (uint8_t row = 0; row < count; ++row) {
          const uint8_t mode = partialAllowed ? row : (row == 0 ? 0 : 2);
          const int y = 65 + row * 42;
          if (row == displayPopupSelected) display.drawRect(boxX + 4, y - 17, boxW - 8, 25, GxEPD_BLACK);
          drawMainText(fitUiText(labels[mode], boxW - 18, 14).c_str(), boxX + 9, y, 14);
        }
        u8g2Fonts.setFont(FONT_TINY);
        drawMainText(partialAllowed ? "UP/DOWN选择  MODE确认" : "此屏幕组合不支持局刷", boxX + 7, h - 12, 12);
      }
    }

    if (displaySavePrompt) {
      const int dialogW = w - 12, dialogH = 150;
      const int dialogX = 6, dialogY = (h - dialogH) / 2;
      display.fillRect(dialogX, dialogY, dialogW, dialogH, GxEPD_WHITE);
      display.drawRect(dialogX, dialogY, dialogW, dialogH, GxEPD_BLACK);
      String title = fitUiText("确认保存并更换屏幕？", dialogW - 12, 14);
      drawMainText(title.c_str(), (w - measureMainText(title.c_str(), 14)) / 2, dialogY + 27, 14);
      const char* cancelText = displaySavePromptChoice == 0 ? "> 取消" : "  取消";
      const char* saveText = displaySavePromptChoice == 1 ? "> 保存并校验" : "  保存并校验";
      drawMainText(cancelText, 22, dialogY + 62, 12);
      drawMainText(saveText, 22, dialogY + 87, 12);
      drawMainText("UP/DOWN选择", 10, dialogY + 119, 12);
      drawMainText("短按M确认", 10, dialogY + 136, 12);
    }
  } while (display.nextPage());
  endDisplayRefresh();
  waitRefresh();
}

void displayDisplaySettings() {
  if (isPortraitLayout()) { displayDisplaySettingsPortrait(); return; }
  const int w = display.width();
  const int h = display.height();
  const int leftW = 92;
  const int dividerX = leftW;
  const int rightX = leftW + 8;
  const bool partialAllowed = pendingDisplaySupportsPartial();
  const EpaperPanelDriverRelation* relation = pendingDisplayRelation();

  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    const char* title = "屏幕设置";
    const int titleWidth = measureMainText(title);
    drawMainText(title, (w - titleWidth) / 2, 17);
    u8g2Fonts.setFont(FONT_TINY);
    const char* hintTop = "MODE进入/确认";
    const int hintTopWidth = measureMainText(hintTop, 12);
    drawMainText(hintTop, w - hintTopWidth - 5, 17, 12);
    display.drawFastHLine(0, 25, w, GxEPD_BLACK);
    display.drawFastVLine(dividerX, 29, h - 31, GxEPD_BLACK);

    const char* categories[5] = {"屏幕型号", "刷新方式", "屏幕信息", "更换屏幕", "返回上级"};
    // Avoid reverse-video Chinese glyphs: the EPF2 renderer is monochrome
    // black-on-white. Mark the active row with a larger solid bar instead.
    u8g2Fonts.setFont(FONT_MAIN);
    for (uint8_t i = 0; i < 5; ++i) {
      const int y = 40 + i * 18;
      if (i == displaySettingsCategory)
        display.fillRect(2, y - 14, 4, 18, GxEPD_BLACK);
      drawMainText(categories[i], 10, y);
    }
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);

    // 右侧始终显示当前分类摘要；提高标题字号，操作提示仍保留小字。
    u8g2Fonts.setFont(FONT_SMALL);
    if (displaySettingsCategory == 0) {
      const int colGap = 8;
      const int colW = (w - rightX - 5 - colGap) / 2;
      const int driverX = rightX + colW + colGap;
      drawMainText("屏幕型号", rightX, 42, 14);
      drawMainText("驱动", driverX, 42, 14);
      String panel = relation ? String(relation->panelDisplayName) : String("未识别");
      panel.replace("英寸", " 英寸");
      panel = fitUiText(panel, colW, 12);
      String driver = relation ? String(relation->driverDisplayName) : String("未知");
      driver = fitUiText(driver, w - driverX - 5, 12);
      drawMainText(panel.c_str(), rightX, 66, 12);
      drawMainText(driver.c_str(), driverX, 66, 12);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("MODE：更改型号与驱动", rightX, 105, 12);
    } else if (displaySettingsCategory == 1) {
      drawMainText("当前刷新策略", rightX, 42, 14);
      String refresh = displayRefreshLabel(pendingDisplayRefresh, partialAllowed);
      refresh = fitUiText(refresh, w - rightX - 5, 14);
      drawMainText(refresh.c_str(), rightX, 64, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText(partialAllowed ? "该组合允许局部刷新" : "该组合仅允许全屏刷新", rightX, 88, 12);
      drawMainText("MODE：选择刷新策略", rightX, 107, 12);
    } else if (displaySettingsCategory == 2) {
      drawMainText("当前配置", rightX, 42, 14);
      String panel = relation ? String(relation->panelDisplayName) : String("未知屏幕");
      panel.replace("英寸", " 英寸");
      panel = fitUiText(panel, w - rightX - 5, 14);
      drawMainText(panel.c_str(), rightX, 61, 14);
      u8g2Fonts.setFont(FONT_TINY);
      String driver = relation ? String("驱动：") + relation->driverDisplayName : String("驱动：未知");
      driver = fitUiText(driver, w - rightX - 5, 12);
      drawMainText(driver.c_str(), rightX, 81, 12);
      drawMainText(partialAllowed ? "刷新能力：支持局刷" : "刷新能力：全刷", rightX, 99, 12);
    } else if (displaySettingsCategory == 3) {
      drawMainText("更换电子纸", rightX, 42, 14);
      drawMainText("保存后关闭电源", rightX, 64, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("断开 USB 和外部供电", rightX, 84, 12);
      drawMainText("MODE：确认更换流程", rightX, 103, 12);
    } else {
      drawMainText("返回文件列表", rightX, 42, 14);
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("短按 M 返回上一级", rightX, 65, 12);
      drawMainText("不保存当前临时选择", rightX, 86, 12);
    }

    if (displaySettingsPopup == 1 || displaySettingsPopup == 2) {
      const int boxX = 6, boxY = 5, boxW = w - 12, boxH = h - 10;
      display.fillRect(boxX, boxY, boxW, boxH, GxEPD_WHITE);
      display.drawRect(boxX, boxY, boxW, boxH, GxEPD_BLACK);
      const char* popupTitle = displaySettingsPopup == 1 ? "选择屏幕型号与驱动" : "选择刷新方式";
      drawMainText(popupTitle, (w - measureMainText(popupTitle, 14)) / 2, 20, 14);
      display.drawFastHLine(boxX + 4, 25, boxW - 8, GxEPD_BLACK);
      u8g2Fonts.setFont(FONT_SMALL);
      if (displaySettingsPopup == 1) {
        uint8_t count = 0;
        const EpaperPanelDriverRelation** items = displayMenuRelations(count);
        const int innerX = boxX + 8;
        const int innerW = boxW - 16;
        const int gap = 8;
        const int panelW = (innerW - gap) * 5 / 8;
        const int driverX = innerX + panelW + gap;
        drawMainText("屏幕型号", innerX, 36, 12);
        drawMainText("驱动", driverX, 36, 12);
        for (uint8_t row = 0; row < 3 && displayPopupScroll + row < count; ++row) {
          const uint8_t idx = displayPopupScroll + row;
          const int y = 56 + row * 21;
          if (idx == displayPopupSelected)
            display.drawRect(boxX + 4, y - 14, boxW - 8, 19, GxEPD_BLACK);
          String panel = items[idx]->panelDisplayName;
          panel.replace("英寸", " 英寸");
          panel = fitUiText(panel, panelW, 12);
          String driver = String(items[idx]->driverDisplayName);
          driver = fitUiText(driver, innerW - panelW - gap, 12);
          drawMainText(panel.c_str(), innerX, y, 12);
          drawMainText(driver.c_str(), driverX, y, 12);
        }
        u8g2Fonts.setFont(FONT_TINY);
        drawMainText("UP/DOWN滚动  MODE确认", boxX + 10, h - 12, 12);
      } else {
        const char* refreshLabels[3] = {"自动（按屏幕能力）", "优先局刷", "强制全刷"};
        const uint8_t count = partialAllowed ? 3 : 2;
        for (uint8_t row = 0; row < count; ++row) {
          const uint8_t mode = partialAllowed ? row : (row == 0 ? 0 : 2);
          const int y = 48 + row * 24;
          if (row == displayPopupSelected) display.drawRect(boxX + 4, y - 14, boxW - 8, 21, GxEPD_BLACK);
          String label = refreshLabels[mode];
          label = fitUiText(label, w - 28, 14);
          drawMainText(label.c_str(), boxX + 12, y, 14);
        }
        const char* popupHint = partialAllowed ? "UP/DOWN选择  MODE确认" : "此屏幕组合不支持局刷";
        drawMainText(popupHint, boxX + 10, h - 12, 12);
      }
    }

    if (displaySavePrompt) {
      const int dialogW = min(230, w - 16);
      const int dialogH = min(104, h - 8);
      const int dialogX = (w - dialogW) / 2;
      const int dialogY = (h - dialogH) / 2;
      const int centerX = w / 2;
      display.fillRect(dialogX, dialogY, dialogW, dialogH, GxEPD_WHITE);
      display.drawRect(dialogX, dialogY, dialogW, dialogH, GxEPD_BLACK);
      const char* promptTitle = "确认保存并更换屏幕？";
      drawMainText(promptTitle, centerX - measureMainText(promptTitle, 14) / 2, dialogY + 25, 14);
      const char* cancelText = displaySavePromptChoice == 0 ? "> 取消" : "  取消";
      const int cancelWidth = measureMainText(cancelText, 12);
      drawMainText(cancelText, centerX - cancelWidth / 2, dialogY + 51, 12);
      const char* saveText = displaySavePromptChoice == 1 ? "> 保存并校验" : "  保存并校验";
      const int saveWidth = measureMainText(saveText, 12);
      drawMainText(saveText, centerX - saveWidth / 2, dialogY + 72, 12);
      const char* hintLine = "UP/DOWN选择  短按M确认";
      const int hintWidth = measureMainText(hintLine, 12);
      drawMainText(hintLine, centerX - hintWidth / 2, dialogY + 91, 12);
    }
  } while (display.nextPage());
  endDisplayRefresh();
  waitRefresh();
}
void showDisplayChangeNotice() {
  // 保存成功后清屏并显示更换屏幕提示；不自动重启，等待用户更换面板后手动重新上电。
  displayChangeNotice = true;
  displaySavePrompt = false;
  displaySettingsMode = false;
  needRefresh = false;
  needFullRefresh = false;

  const int w = display.width();
  const int h = display.height();
  beginDisplayRefresh(true);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    // 断电更换提示：分行居中，明确禁止带电插拔。
    const char *noticeLines[] = {
      "设置保存成功",
      "请先关闭电源！",
      "断开USB和外部供电后",
      "再更换屏幕",
      "更换完成后重新上电"
    };
    const int lineSpacing = 18;
    const int firstBaseline = h / 2 - 2 * lineSpacing;
    for (uint8_t i = 0; i < 5; ++i) {
      const int textWidth = measureMainText(noticeLines[i], 14);
      const int x = (w - textWidth) / 2;
      const int y = firstBaseline + (int)i * lineSpacing;
      drawMainText(noticeLines[i], x, y, 14);
    }
  } while (display.nextPage());
  endDisplayRefresh();
  display.powerOff();
  Serial.println("[DISPLAY CFG] saved and verified; screen cleared; waiting for panel replacement and manual restart");
}

static bool legacyDisplayModelToPair(uint8_t model, uint16_t& panelId, uint16_t& driverId) {
  switch (model) {
    case DISPLAY_MODEL_T5: panelId=(uint16_t)EpaperPanelId::Weifeng290BlackWhite; driverId=(uint16_t)EpaperDriverId::GxEPD2_290_T5; return true;
    case DISPLAY_MODEL_T5D: panelId=(uint16_t)EpaperPanelId::Weifeng290BlackWhite; driverId=(uint16_t)EpaperDriverId::GxEPD2_290_T5D; return true;
    case DISPLAY_MODEL_T94: panelId=(uint16_t)EpaperPanelId::Hanshu290ThreeColor; driverId=(uint16_t)EpaperDriverId::GxEPD2_290_T94; return true;
    case DISPLAY_MODEL_T94_V2: panelId=(uint16_t)EpaperPanelId::Hanshu290ThreeColor; driverId=(uint16_t)EpaperDriverId::GxEPD2_290_T94_V2; return true;
    default: return false;
  }
}

static uint8_t pairToLegacyDisplayModel(uint16_t panelId, uint16_t driverId) {
  if (panelId==(uint16_t)EpaperPanelId::Weifeng290BlackWhite && driverId==(uint16_t)EpaperDriverId::GxEPD2_290_T5) return DISPLAY_MODEL_T5;
  if (panelId==(uint16_t)EpaperPanelId::Weifeng290BlackWhite && driverId==(uint16_t)EpaperDriverId::GxEPD2_290_T5D) return DISPLAY_MODEL_T5D;
  if (panelId==(uint16_t)EpaperPanelId::Hanshu290ThreeColor && driverId==(uint16_t)EpaperDriverId::GxEPD2_290_T94) return DISPLAY_MODEL_T94;
  if (panelId==(uint16_t)EpaperPanelId::Hanshu290ThreeColor && driverId==(uint16_t)EpaperDriverId::GxEPD2_290_T94_V2) return DISPLAY_MODEL_T94_V2;
  return 0xFF;
}

void saveDisplaySettingsAndPrepareReplacement() {
  const uint16_t panelId = pendingDisplayPanelId;
  const uint16_t driverId = pendingDisplayDriverId;
  if (!findEpaperRelation((EpaperPanelId)panelId, (EpaperDriverId)driverId) ||
      !displayMenuBackendAvailable((EpaperDriverId)driverId)) {
    Serial.println("[DISPLAY CFG] unsupported/uncompiled panel-driver pair; save cancelled");
    displaySavePrompt=false; needRefresh=true; return;
  }
  Preferences cfg;
  if (!cfg.begin(DISPLAY_CONFIG_NAMESPACE, false)) {
    Serial.println("[DISPLAY CFG] NVS open failed; settings were not saved");
    displaySavePrompt = false;
    needRefresh = true;
    return;
  }
  size_t vw = cfg.putUChar("cfgver", DISPLAY_CONFIG_VERSION);
  size_t pw = cfg.putUShort("panel", panelId);
  size_t dw = cfg.putUShort("driver", driverId);
  const uint8_t legacyModel = pairToLegacyDisplayModel(panelId, driverId);
  size_t mw = cfg.putUChar("model", legacyModel); // legacy fallback
  size_t rw = cfg.putUChar("refresh", pendingDisplayRefresh);
  uint8_t sv = cfg.getUChar("cfgver", 0xFF);
  uint16_t sp = cfg.getUShort("panel", 0xFFFF);
  uint16_t sd = cfg.getUShort("driver", 0xFFFF);
  uint8_t sm = cfg.getUChar("model", 0xFF);
  uint8_t sr = cfg.getUChar("refresh", 0xFF);
  cfg.end();
  Serial.printf("[DISPLAY CFG] write=%u/%u/%u/%u/%uB readback=%u/%04X/%04X/%u/%u\n",
                (unsigned)vw, (unsigned)pw, (unsigned)dw, (unsigned)mw, (unsigned)rw,
                (unsigned)sv, sp, sd, (unsigned)sm, (unsigned)sr);
  if (vw == 0 || pw == 0 || dw == 0 || mw == 0 || rw == 0 ||
      sv != DISPLAY_CONFIG_VERSION || sp != panelId || sd != driverId ||
      sm != legacyModel || sr != pendingDisplayRefresh) {
    Serial.println("[DISPLAY CFG] SAVE VERIFY FAILED; replacement cancelled");
    displaySavePrompt = false;
    needRefresh = true;
    return;
  }
  Serial.println("[DISPLAY CFG] stable pair saved; showing panel replacement notice");
  showDisplayChangeNotice();
}
void displayReaderContent() {
  if (!txtFile || !sdCardAvailable) return;
  const uint32_t pageRenderStartedAt = millis();

  int w = display.width();
  int h = display.height();
  const int lineHeight = READER_LINE_HEIGHT;
  const int topMargin = 0;
  const bool legacyCharWrap = readerUsesLegacyCharWrap();
  const int bodyChars = legacyCharWrap ? READER_BODY_CHARS : 0;
  const int bodyLeft = READER_LEFT_MARGIN;
  const int introChars = legacyCharWrap ? READER_INTRO_CHARS : 0;
  const int introLeft = READER_LEFT_MARGIN;
  const int bodyWidth = readerTextWidth(bodyLeft);
  const int introWidth = readerTextWidth(introLeft);
  const int linesPerPage = readerLinesPerPage();

  // Indexing is advisory: never gate reading on how far the background scan has progressed.
  // Pages beyond the current index are rendered from the book file; the scanner keeps running.
  readerWaitingForScan = false;

  int skipScreenLines = 0;
  int drawnLines = 0;
  int renderedTextLines = 0;
  uint32_t pageReadBytes = 0;
  uint32_t pageReadLines = 0;
  uint32_t pageDrawElapsedMs = 0;
  uint32_t pageNextPageElapsedMs = 0;
  uint32_t pageBookReadUs = 0, pageWrapUs = 0, pageTextDrawUs = 0;
  int jumpPos = -1;
  bool isBodyFromJump = false;
  bool isBodyFromChapterIndex = false;
  if (readerJumpOffset >= 0) {
    jumpPos = readerJumpOffset;
    skipScreenLines = 0;
    isBodyFromJump = true;
    readerJumpOffset = -1;
  } else {
    jumpPos = -1;
    skipScreenLines = currentPage * linesPerPage;
    if (chapterTotal > 0 && currentPage > 10) {
      const int targetScreenLine = currentPage * linesPerPage;
      int lo = 0, hi = chapterTotal - 1, bestIdx = -1;
      while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const int chapterLine = getChapterScreenLine(mid);
        const int chapterPos = getChapterPos(mid);
        if (chapterLine <= targetScreenLine && chapterPos > 0) {
          bestIdx = mid;
          lo = mid + 1;
        } else hi = mid - 1;
      }
      // 目标页仍在第一章之前的序言区时，从文件头读取，不跳过序言。
      if (bestIdx >= 0) {
        const int cpos = getChapterPos(bestIdx);
        const int cScreenLine = getChapterScreenLine(bestIdx);
        if (cpos > 0) {
          jumpPos = cpos;
          skipScreenLines = max(0, targetScreenLine - cScreenLine);
          isBodyFromChapterIndex = true;
        }
      }
    }
  }

  Serial.printf(
    "[READER PAGE] page=%d chapterRefresh=%d isBodyFromJump=%d isBodyFromChapterIndex=%d\n",
    currentPage + 1,
    chapterRefresh ? 1 : 0,
    isBodyFromJump ? 1 : 0,
    isBodyFromChapterIndex ? 1 : 0);

  bool doFull = beginDisplayRefresh(chapterRefresh || isBodyFromJump);
  Serial.printf("[READER PAGE RESULT] page=%d selected=%s\n",
                currentPage + 1, doFull ? "FULL" : "PARTIAL");
  if (doFull) chapterRefresh = false;

  wqyEpf2.resetTimingStats();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_READER);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    int y = topMargin;
    int globalScreenLine = 0;
    readerPageFirstSentence = "";
    readerPageFirstSentenceComplete = false;
    drawnLines = 0;
    renderedTextLines = 0;
    pageReadBytes = 0;
    pageReadLines = 0;
    const uint32_t pageDrawStartedAt = millis();
    if (jumpPos >= 0) txtFile.seek(jumpPos);
    else skipBOM(txtFile);

    int logicLineNum = 0;
    bool isBodyMode = (isBodyFromJump || isBodyFromChapterIndex);
    int loopCounter = 0;

    while (txtFile.available() && drawnLines < linesPerPage) {
      loopCounter++;
      if (loopCounter % 100 == 0) {
        yield();
        delay(1);
      }

      String rawLine;
      const uint32_t bookReadStarted = micros();
      readBoundedBookLine(txtFile, rawLine);
      pageBookReadUs += (uint32_t)(micros() - bookReadStarted);
      pageReadLines++;
      pageReadBytes += rawLine.length();
      rawLine.replace("\r", "");
      if (isBodyFromJump || isBodyFromChapterIndex) isBodyMode = true;
      else if (g_hasIntro && logicLineNum >= g_introEndLine) isBodyMode = true;

      int maxChars = isBodyMode ? bodyChars : introChars;
      int maxWidth = isBodyMode ? bodyWidth : introWidth;
      int leftMargin = isBodyMode ? bodyLeft : introLeft;

      if (rawLine.length() == 0) {
        globalScreenLine++;
        if (globalScreenLine > skipScreenLines && drawnLines < linesPerPage) {
          y += lineHeight;
          drawnLines++;
        }
        logicLineNum++;
        continue;
      }

      int offset = 0, end = 0, next = 0;
      const int len = rawLine.length();
      while (offset < len) {
        const uint32_t wrapStarted = micros();
        const bool wrapped = nextWrappedRange(rawLine, offset, maxWidth, legacyCharWrap, maxChars, end, next);
        pageWrapUs += (uint32_t)(micros() - wrapStarted);
        if (!wrapped) break;
        String sub = rawLine.substring(offset, end);
        globalScreenLine++;
        if (globalScreenLine > skipScreenLines && drawnLines < linesPerPage) {
          const uint32_t textDrawStarted = micros();
          if (readerPageFirstSentence.length() < 120) appendBookmarkSentence(sub);
          drawMainText(sub.c_str(), leftMargin, y + 16, readerFontSize);
          pageTextDrawUs += (uint32_t)(micros() - textDrawStarted);
          renderedTextLines++;
          y += lineHeight;
          drawnLines++;
        }
        if (next <= offset) break;
        offset = next;
      }
      logicLineNum++;
    }

    if (drawnLines == 0) {
      drawMainText("到底了，请按UP键返回", 10, 30);
    }

    int percent;
    if (totalPages > 0) percent = (currentPage + 1) * 100 / totalPages;
    else percent = 0;
    if (percent > 100) percent = 100;
    if (percent < 0) percent = 0;

    String percentStr = (asyncScanRunning && !scanStatusSuppressedByActivity) ? "~" + String(percent) + "%" : String(percent) + "%";
    const int pw = measureMainText(percentStr.c_str(), 12);
    drawMainText(percentStr.c_str(), w - pw - 1, h - 3, 12);
    pageDrawElapsedMs += millis() - pageDrawStartedAt;

    // GxEPD2 may perform the panel transfer and BUSY wait in nextPage().
    // Measure it separately so a slow full refresh is not mistaken for slow
    // SD/font rendering.
    const uint32_t nextPageStartedAt = millis();
    const bool hasMorePages = display.nextPage();
    pageNextPageElapsedMs += millis() - nextPageStartedAt;
    if (!hasMorePages) break;
  } while (true);

  endDisplayRefresh();
  readerContentEmpty = (renderedTextLines == 0);
  Serial.printf("[READER READ] page=%d size=%lu lines=%lu bytes=%lu drawn=%d text=%d empty=%d elapsed=%lu ms\n",
                currentPage + 1, (unsigned long)txtFile.size(),
                (unsigned long)pageReadLines, (unsigned long)pageReadBytes,
                drawnLines, renderedTextLines, readerContentEmpty ? 1 : 0,
                (unsigned long)(millis() - pageRenderStartedAt));
  Serial.printf("[READER TIMING] page=%d render=%lu ms nextPage=%lu ms total=%lu ms\n",
                currentPage + 1,
                (unsigned long)pageDrawElapsedMs,
                (unsigned long)pageNextPageElapsedMs,
                (unsigned long)(millis() - pageRenderStartedAt));
  const WqyEpf2Font::TimingStats fontTiming = wqyEpf2.timingStats();
  Serial.printf("[READER DETAIL] bookSD=%lu us wrap=%lu us textDraw=%lu us fontSD=%lu us glyphLookup=%lu us pixelDraw=%lu us\n",
                (unsigned long)pageBookReadUs, (unsigned long)pageWrapUs,
                (unsigned long)pageTextDrawUs, (unsigned long)fontTiming.sdReadUs,
                (unsigned long)fontTiming.glyphLookupUs,
                (unsigned long)fontTiming.pixelDrawUs);
  txtFile.seek(0);
  waitRefresh();
}

void displayChapterList() {
  int w = display.width();
  if (selectedChapterIndex < 0) selectedChapterIndex = 0;
  if (chapterTotal > 0 && selectedChapterIndex >= chapterTotal) selectedChapterIndex = chapterTotal - 1;

  const bool portrait = isPortraitLayout();
  const int headerH = 20;
  const int firstItemY = 38;
  const int lineH = 18;
  const int maxDisplay = max(1, min(portrait ? 13 : 5, (display.height() - 16 - firstItemY) / lineH + 1));
  int startIndex = (g_chapterListStartIndex >= 0) ? g_chapterListStartIndex : selectedChapterIndex - (maxDisplay / 2);
  if (startIndex < 0) startIndex = 0;
  if (startIndex + maxDisplay > chapterTotal) startIndex = max(0, chapterTotal - maxDisplay);
  if (selectedChapterIndex < startIndex) startIndex = selectedChapterIndex;
  else if (selectedChapterIndex >= startIndex + maxDisplay) startIndex = selectedChapterIndex - maxDisplay + 1;
  g_chapterListStartIndex = startIndex;
  int endIndex = min(startIndex + maxDisplay, chapterTotal);

  u8g2Fonts.begin(display);
  u8g2Fonts.setFont(FONT_MAIN);
  String titleBuf[14];
  for (int i = startIndex; i < endIndex; i++) {
    int pos = getChapterPos(i);
    if (pos > 0 || i == 0) titleBuf[i - startIndex] = safeTruncate(readChapterTitleAt(pos), w - 20);
    else titleBuf[i - startIndex] = "正在获取...";
    yield();
  }

  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    String chapterHeader = (asyncScanRunning && !scanStatusSuppressedByActivity) ? ("目录  扫描中 " + String(chapterTotal) + "章") : "目录";
    chapterHeader = safeTruncate(chapterHeader, w - 20);
    drawMainText(chapterHeader.c_str(), 10, headerH);

    if (chapterTotal == 0) {
      drawMainText(asyncScanRunning ? "目录正在生成..." : "暂无可识别章节", 10, firstItemY);
    } else {
      for (int i = startIndex; i < endIndex; i++) {
        int y = firstItemY + (i - startIndex) * lineH;
        String chapterLabel = String(i == selectedChapterIndex ? "> " : "  ") +
                              titleBuf[i - startIndex];
        drawMainText(chapterLabel.c_str(), 10, y);
      }
    }
    const char* chapterBackHint = "短按M选章节 长按M返回";
    const int hintWidth = measureMainText(chapterBackHint, 12);
    drawMainText(chapterBackHint, w - hintWidth - 6, display.height() - 3, 12);
  } while (display.nextPage());
  endDisplayRefresh();
  waitRefresh();
}

static void displayWifiSettings() {
  const int w = display.width(), h = display.height();
  const bool portrait = isPortraitLayout();
  const int leftW = portrait ? w - 16 : (w / 2) - 12;
  const int rightX = portrait ? 8 : (w / 2) + 10;
  const int y1 = portrait ? 50 : 48;
  const int y2 = portrait ? 101 : 88;
  beginDisplayRefresh(); display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE); u8g2Fonts.begin(display);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK); u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    drawMainText("Wi-Fi设置", (w - measureMainText("Wi-Fi设置", 16)) / 2, 19, 16);
    display.drawFastHLine(4, 27, w - 8, GxEPD_BLACK);
    // 左右两栏均放大显示；左侧编辑，右侧状态和操作提示。
    drawMainText("网络名称", 9, y1, 14);
    const uint8_t ssidWindow = portrait ? 18 : 13;
    uint8_t ssidStart = 0;
    if (wifiEditField == 0 && wifiEditPos >= ssidWindow)
      ssidStart = wifiEditPos - ssidWindow + 1;
    String ssidView = wifiSsid;
    if (ssidView.length() > ssidWindow)
      ssidView = ssidView.substring(ssidStart, ssidStart + ssidWindow);
    drawMainText(ssidView.c_str(), 9, y1 + 18, 16);
    if (wifiEditField == 0) {
      String beforeCursor = ssidView.substring(0,
        wifiEditPos >= ssidStart ? wifiEditPos - ssidStart : 0);
      int cursorX = 9 + measureMainText(beforeCursor.c_str(), 16);
      int cursorW = measureMainText("W", 16);
      display.drawFastHLine(cursorX, y1 + 22, cursorW, GxEPD_BLACK);
      display.drawRoundRect(5, y1 - 17, leftW, 39, 3, GxEPD_BLACK);
      display.drawFastHLine(9, y1 + 21, leftW - 8, GxEPD_BLACK);
    }
    drawMainText("密码", 9, y2, 14);
    // Show the password while editing; uppercase, lowercase and symbols remain distinguishable.
    // Keep a compact visible window and scroll it to follow the edit cursor.
    const uint8_t passwordWindow = portrait ? 18 : 13;
    uint8_t passwordStart = 0;
    String passwordView;
    if (wifiEditField == 1) {
      // Reveal only while editing; mask the saved password when SSID is selected.
      passwordView = wifiPassword;
      if (wifiEditPos >= passwordWindow) passwordStart = wifiEditPos - passwordWindow + 1;
      if (passwordView.length() > passwordWindow)
        passwordView = passwordView.substring(passwordStart, passwordStart + passwordWindow);
    } else {
      for (uint16_t i = 0; i < wifiPassword.length() && i < passwordWindow; ++i)
        passwordView += '*';
    }
    drawMainText(passwordView.c_str(), 9, y2 + 18, 16);
    if (wifiEditField == 1) {
      String beforeCursor = passwordView.substring(0,
        wifiEditPos >= passwordStart ? wifiEditPos - passwordStart : 0);
      int cursorX = 9 + measureMainText(beforeCursor.c_str(), 16);
      int cursorW = measureMainText("W", 16);
      display.drawFastHLine(cursorX, y2 + 22, cursorW, GxEPD_BLACK);
    }
    if (wifiEditField == 1) {
      display.drawRoundRect(5, y2 - 17, leftW, 39, 3, GxEPD_BLACK);
      display.drawFastHLine(9, y2 + 21, leftW - 8, GxEPD_BLACK);
    }
    if (!portrait) display.drawFastVLine(w / 2, 34, h - 39, GxEPD_BLACK);
    // Keep connection details above a dedicated, non-overlapping shortcut area.
    const int infoY = portrait ? 151 : 41;
    drawMainText("连接状态", rightX, infoY, 12);
    const char* status = WiFi.status() == WL_CONNECTED ? "已连接" :
      ((!wifiSsid.length() || !wifiPassword.length()) ? "缺少密码" : "连接中/未连接");
    drawMainText(status, rightX, infoY + 16, 12);
    if (WiFi.status() == WL_CONNECTED) {
      String ip = WiFi.localIP().toString();
      drawMainText(ip.c_str(), rightX, infoY + 31, 10);
    } else {
      drawMainText(wifiPassword.length() ? "等待连接/校时" : "请先输入密码", rightX, infoY + 31, 10);
    }
    if (portrait) {
      drawMainText("U/D选字符 U+D切模式", 8, h - 49, 10);
      drawMainText("M双击切换字段", 8, h - 36, 10);
      drawMainText("M单击移位 M+DOWN删除", 8, h - 23, 10);
      drawMainText("长按M保存", 8, h - 7, 10);
    } else {
      display.drawFastHLine(rightX, h - 40, w - rightX - 6, GxEPD_BLACK);
      drawMainText("U/D选字符 U+D切模式", rightX, h - 29, 10);
      drawMainText("M双击切字段 M单击移位", rightX, h - 17, 10);
      drawMainText("M+DOWN删除 长按M保存", rightX, h - 5, 10);
      drawMainText("单击M移位  长按M保存", 8, h - 4, 10);
    }
  } while (display.nextPage());
  endDisplayRefresh();
}

void displayFontSettings() {
  const int w = display.width(), h = display.height();
  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    drawMainText("字体设置", (w - measureMainText("字体设置", 16)) / 2, 19, 16);
    display.drawFastHLine(4, 27, w - 8, GxEPD_BLACK);
    const int y1 = isPortraitLayout() ? 76 : 50;
    const int y2 = isPortraitLayout() ? 126 : 78;
    if (fontSettingsSelected == 0) display.fillRect(4, y1 - 13, 3, 17, GxEPD_BLACK);
    drawMainText("字体", 12, y1, 14);
    String name = "未发现兼容字体";
    for (uint8_t i = 0; i < installedFontCount; ++i)
      if (strcmp(installedFontPaths[i], activeFontPath) == 0) name = installedFontNames[i];
    name = fitUiText(name, w - 88, 12);
    drawMainText(name.c_str(), w - measureMainText(name.c_str(), 12) - 10, y1, 12);
    if (fontSettingsSelected == 1) display.fillRect(4, y2 - 13, 3, 17, GxEPD_BLACK);
    drawMainText("字号", 12, y2, 14);
    String size = String(readerFontSize) + " px";
    drawMainText(size.c_str(), w - measureMainText(size.c_str(), 14) - 12, y2, 14);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    drawMainText("UP/DOWN选择项目", 8, h - 25, 12);
    drawMainText("短按M切换  长按M返回", 8, h - 8, 12);
  } while (display.nextPage());
  endDisplayRefresh();
}

void displayReaderMenu() {
  const int w = display.width();
  const int h = display.height();
  const bool portrait = isPortraitLayout();
  const char* options[5] = {"章节目录", "保存书签", "返回首页", "字体设置", "继续阅读"};
  const uint8_t icons[5] = {READER_ICON_CHAPTERS, READER_ICON_BOOKMARK,
                            READER_ICON_BACK, READER_ICON_FONT, READER_ICON_BOOK};
  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    const String header = readingMenuMessage.length()
        ? fitUiText(readingMenuMessage, w - 14, 12) : String("阅读菜单");
    const uint8_t headerSize = readingMenuMessage.length() ? 12 : 16;
    drawMainText(header.c_str(), (w - measureMainText(header.c_str(), headerSize)) / 2,
                 19, headerSize);
    display.drawFastHLine(5, 26, w - 10, GxEPD_BLACK);
    if (portrait) {
      for (uint8_t i = 0; i < 5; ++i) {
        const int rowY = 62 + i * 40;
        if (i == readingMenuSelected) display.drawRoundRect(5, rowY - 23, w - 10, 31, 3, GxEPD_BLACK);
        drawReaderIcon36(icons[i], 9, rowY - 21);
        drawMainText(options[i], 39, rowY, 15);
      }
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("UP/DOWN选择  M确认", 7, h - 18, 11);
      drawMainText("长按M返回", 7, h - 4, 11);
    } else {
      const int cellW = (w - 14) / 2;
      for (uint8_t i = 0; i < 5; ++i) {
        const int col = (i == 1 || i == 3) ? 1 : 0;
        const int row = (i == 4) ? 2 : (i >= 2 ? 1 : 0);
        const int cellX = 5 + col * (cellW + 4);
        const int rowY = 48 + row * 29;
        if (i == readingMenuSelected) display.drawRoundRect(cellX, rowY - 20, cellW, 24, 2, GxEPD_BLACK);
        drawReaderIcon36(icons[i], cellX + 3, rowY - 19);
        drawMainText(options[i], cellX + 31, rowY, 13);
      }
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText("UP/DOWN选择  M短按确认  M长按返回", 6, h - 3, 10);
    }
  } while (display.nextPage());
  endDisplayRefresh();
}
void displayKeyTest() {
  const int w = display.width();
  const int h = display.height();
  beginDisplayRefresh();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_TINY);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    const char* title = "按键硬件诊断";
    drawMainText(title, (w - measureMainText(title)) / 2, 14);
    display.drawFastHLine(4, 19, w - 8, GxEPD_BLACK);

    const char* names[3] = {"M", "UP", "DOWN"};
    const uint8_t pins[3] = {KEY_MODE, KEY_UP, KEY_DOWN};
    uint32_t raw[3];
    portENTER_CRITICAL(&keyEventMux);
    for (uint8_t i = 0; i < 3; ++i) raw[i] = keyEdgeCountByKey[i];
    portEXIT_CRITICAL(&keyEventMux);

    if (isPortraitLayout()) {
      // 竖屏诊断信息拆成三张纵向信息行，避免横向长串超出128px。
      for (uint8_t i = 0; i < 3; ++i) {
        const int y = 42 + i * 52;
        u8g2Fonts.setCursor(6, y);
        u8g2Fonts.print(String(names[i]) + " GPIO:" + String(digitalRead(pins[i])) +
                        " 原始:" + String(raw[i]));
        u8g2Fonts.setCursor(6, y + 14);
        u8g2Fonts.print("稳定:" + String(keyStableDownCount[i]) + "/" +
                        String(keyStableUpCount[i]) + " 抖动:" + String(keyBounceCount[i]));
        u8g2Fonts.setCursor(6, y + 28);
        u8g2Fonts.print("触发:" + String(keyTestPressCount[i]) +
                        " 连发:" + String(keyTestRepeatCount[i]));
        if (i < 2) display.drawFastHLine(6, y + 34, w - 12, GxEPD_BLACK);
      }
      String last = keyTestLastKey <= 2
        ? String("最近:") + names[keyTestLastKey] + (keyTestLastLong ? " 长按 " : " 短按 ") +
          String(keyTestLastHeldMs) + "ms" : String("最近:暂无");
      u8g2Fonts.setCursor(6, h - 21); u8g2Fonts.print(fitUiText(last, w - 12));
      u8g2Fonts.setCursor(6, h - 7); u8g2Fonts.print("串口115200；M长按退出");
    } else {
      // 横屏保留原来的紧凑诊断表格。
      for (uint8_t i = 0; i < 3; ++i) {
        const int y = 33 + i * 23;
        String first = String(names[i]) + " 原始:" + String(raw[i]) +
          " 稳定:" + String(keyStableDownCount[i]) + "/" + String(keyStableUpCount[i]) +
          " 抖动:" + String(keyBounceCount[i]);
        String second = String("触发:") + String(keyTestPressCount[i]) +
          " 连发:" + String(keyTestRepeatCount[i]) + " GPIO:" + String(digitalRead(pins[i]));
        u8g2Fonts.setCursor(6, y); u8g2Fonts.print(first);
        u8g2Fonts.setCursor(6, y + 11); u8g2Fonts.print(second);
        if (i < 2) display.drawFastHLine(6, y + 14, w - 12, GxEPD_BLACK);
      }
      String last = keyTestLastKey <= 2
        ? String("最近:") + names[keyTestLastKey] + (keyTestLastLong ? " 长按 " : " 短按 ") +
          String(keyTestLastHeldMs) + "ms" : String("最近:暂无");
      u8g2Fonts.setCursor(6, h - 21); u8g2Fonts.print(last);
      u8g2Fonts.setCursor(6, h - 7); u8g2Fonts.print("串口115200波特；M长按退出");
    }
  } while (display.nextPage());
  endDisplayRefresh();
}

void displayAskContinue() {
  int w = display.width(), h = display.height();
  const bool portrait = isPortraitLayout();
  int cardX = portrait ? 6 : 20;
  int cardW = portrait ? (w - 12) : (w - 40);
  int cardH = portrait ? 166 : (h - 20);
  int cardY = (h - cardH) / 2;
  char titleStr[] = "继续阅读", infoStr[32];
  sprintf(infoStr, "读到第 %d 页", savedBookmarkPage + 1);
  if (popupNeedsFullRefresh) {
  beginDisplayRefresh(true);
  popupNeedsFullRefresh = false;
} else {
  beginDisplayRefresh();
}

  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    display.drawRect(cardX, cardY, cardW, cardH, GxEPD_BLACK);
    display.drawRect(cardX + 1, cardY + 1, cardW - 2, cardH - 2, GxEPD_BLACK);

    u8g2Fonts.begin(display);
    u8g2Fonts.setFontMode(0);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    String bookmarkTitleLine = fitUiText(savedBookmarkTitle, cardW - 16, 10);

    int titleW = measureMainText(titleStr);
    drawMainText(titleStr, (w - titleW) / 2, cardY + 22);

    int infoW = measureMainText(infoStr);
    drawMainText(infoStr, (w - infoW) / 2, cardY + 46);
    if (bookmarkTitleLine.length()) {
      u8g2Fonts.setFont(FONT_TINY);
      drawMainText(bookmarkTitleLine.c_str(), cardX + 8, cardY + 65, 10);
      u8g2Fonts.setFont(FONT_MAIN);
    }

    const char* continueLabel = continueChoice == 0 ? "> 继续" : "  继续";
    const char* homeLabel = continueChoice == 1 ? "> 首页" : "  首页";
    if (portrait) {
      drawMainText(continueLabel, (w - measureMainText(continueLabel)) / 2, cardY + 101);
      drawMainText(homeLabel, (w - measureMainText(homeLabel)) / 2, cardY + 127);
    } else {
      const int optY = cardY + 87;
      drawMainText(continueLabel, w / 2 - 55 - measureMainText(continueLabel) / 2, optY);
      drawMainText(homeLabel, w / 2 + 55 - measureMainText(homeLabel) / 2, optY);
    }
    const char* tipStr = "UP/DOWN选择 短按M确认";
    String tipFit = fitUiText(tipStr, cardW - 12, 12);
    const int tipW = measureMainText(tipFit.c_str(), 12);
    drawMainText(tipFit.c_str(), (w - tipW) / 2, cardY + cardH - 8, 12);
  } while (display.nextPage());

  endDisplayRefresh();
  waitRefresh();
}

// ==================== 文件操作 ====================
// /epaper/compatibility.csv is intentionally tiny and bounded. Format:
// EPAPER_COMPAT_V1
// panelHex;driverHex;displayName;BW|3C|4C;confirmed(1)
// Only confirmed rows are admitted; all SD-added relations are FULL ONLY.
static bool parseHex16(const String& value, uint16_t& out) {
  if (value.length() < 1 || value.length() > 4) return false;
  char* end = 0;
  unsigned long parsed = strtoul(value.c_str(), &end, 16);
  if (!end || *end || parsed == 0 || parsed > 0xFFFF) return false;
  out = (uint16_t)parsed;
  return true;
}
static void loadSdEpaperCompatibility() {
  if (!sdCardAvailable || !SD.exists("/epaper/compatibility.csv")) return;
  File f = SD.open("/epaper/compatibility.csv", FILE_READ);
  if (!f) return;
  if (f.size() == 0 || f.size() > 2048) {
    Serial.println("[EPAPER SD] rejected: file size must be 1..2048 bytes");
    f.close(); return;
  }
  String header = f.readStringUntil('\n');
  header.trim();
  const bool schemaV1 = header == "EPAPER_COMPAT_V1";
  const bool schemaV2 = header == "EPAPER_COMPAT_V2";
  if (!schemaV1 && !schemaV2) {
    Serial.println("[EPAPER SD] rejected: unsupported header/schema");
    f.close(); return;
  }
  uint8_t accepted = 0;
  while (f.available() && accepted < 8) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length() || line[0] == '#') continue;
    String fields[10];
    uint8_t field = 0;
    int start = 0;
    uint8_t separatorCount = 0;
    for (int i = 0; i < line.length(); ++i)
      if (line[i] == ';') ++separatorCount;
    const uint8_t expectedFields = schemaV2 ? 10 : 5;
    if (separatorCount != expectedFields - 1) continue;
    while (field < expectedFields) {
      int sep = line.indexOf(';', start);
      if (sep < 0) { fields[field++] = line.substring(start); break; }
      fields[field++] = line.substring(start, sep);
      start = sep + 1;
    }
    if (field != expectedFields) continue;
    fields[2].trim();
    if (fields[2].length() == 0 || fields[2].length() > 24 ||
        fields[2].indexOf(';') >= 0 || fields[4] != "1") continue;
    uint16_t panelId = 0, driverId = 0;
    if (!parseHex16(fields[0], panelId) || panelId < 0x8000 ||
        !parseHex16(fields[1], driverId)) continue;
    EpaperPhysicalColor color = EpaperPhysicalColor::Unknown;
    if (fields[3] == "BW") color = EpaperPhysicalColor::BW;
    else if (fields[3] == "3C") color = EpaperPhysicalColor::ThreeColor;
    else if (fields[3] == "4C") color = EpaperPhysicalColor::FourColor;
    else continue;
    // Never trust a driver ID from SD unless this exact backend exists in firmware.
    if (!displayMenuBackendAvailable((EpaperDriverId)driverId)) continue;
    EpaperPairCapabilities pairCaps;
    bool fastPartial = false;
    if (schemaV2) {
      auto parseCapability = [](const String& value) -> EpaperCapability {
        if (value == "Y") return EpaperCapability::Supported;
        if (value == "N") return EpaperCapability::NotSupported;
        return EpaperCapability::Unknown;
      };
      pairCaps.partialWindowAddressing = parseCapability(fields[5]);
      pairCaps.partialRefresh = parseCapability(fields[6]);
      pairCaps.blackWhiteDifferential = parseCapability(fields[7]);
      pairCaps.fastPartialRefresh = parseCapability(fields[8]);
      pairCaps.colorPlanePartialRefresh = parseCapability(fields[9]);
      fastPartial = fields[8] == "Y";
    }
    // V1 remains full-only. V2 can enable only the exact capabilities explicitly validated for this panel/driver pair.
    if (registerExternalEpaperRelation(panelId, driverId, fields[2].c_str(), color,
                                       pairCaps, fastPartial)) {
      ++accepted;
      Serial.printf("[EPAPER SD] registered panel=%04X driver=%04X color=%s partial=%s schema=V%u\n",
                    panelId, driverId, fields[3].c_str(),
                    (schemaV2 && fields[6] == "Y" && fields[5] == "Y" &&
                     (color == EpaperPhysicalColor::BW || fields[7] == "Y")) ? "eligible" : "full-only",
                    schemaV2 ? 2 : 1);
    }
  }
  f.close();
  Serial.printf("[EPAPER SD] accepted %u external relation(s)\n", accepted);
}

// 先挂载 SD 并读取可选的屏幕兼容关系表；此阶段不打开长期驻留的字体文件。
static bool mountSDCardForRegistry() {
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  delay(50);
  if (!SD.begin(SD_CS)) {
    sdCardAvailable = false;
    return false;
  }
  sdCardAvailable = true;
  loadSdEpaperCompatibility();
  return true;
}

// 电子纸驱动完成 SPI 初始化后再挂载 SD，并打开 EPF2 字体文件。

static void scanInstalledFonts() {
  installedFontCount = 0;
  if (!sdCardAvailable || !SD.exists("/fonts")) return;
  String paths[8], names[8];
  uint8_t count = 0;
  File dir = SD.open("/fonts", FILE_READ);
  if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return; }
  while (true) {
    File entry = dir.openNextFile();
    if (!entry) break;
    if (!entry.isDirectory() && count < 8) {
      String name = String(entry.name()), lower = name;
      lower.toLowerCase();
      if (lower.endsWith(".epf") || lower.endsWith(".epf2") || lower.endsWith(".epf2m")) {
        paths[count] = name.startsWith("/") ? name : String("/fonts/") + name;
        int slash = name.lastIndexOf('/');
        names[count] = slash >= 0 ? name.substring(slash + 1) : name;
        ++count;
      }
    }
    entry.close();
  }
  dir.close();
  for (uint8_t i = 0; i < count; ++i) {
    if (wqyEpf2.begin(paths[i].c_str(), 16)) {
      strlcpy(installedFontPaths[installedFontCount], paths[i].c_str(), sizeof(installedFontPaths[0]));
      strlcpy(installedFontNames[installedFontCount], names[i].c_str(), sizeof(installedFontNames[0]));
      ++installedFontCount;
    } else Serial.printf("[FONT SCAN] incompatible: %s\n", paths[i].c_str());
  }
  if (installedFontCount) {
    bool found = false;
    for (uint8_t i = 0; i < installedFontCount; ++i)
      if (strcmp(installedFontPaths[i], activeFontPath) == 0) found = true;
    if (!found) strlcpy(activeFontPath, installedFontPaths[0], sizeof(activeFontPath));
    if (!wqyEpf2.begin(activeFontPath, readerFontSize)) {
      strlcpy(activeFontPath, installedFontPaths[0], sizeof(activeFontPath));
      wqyEpf2.begin(activeFontPath, readerFontSize);
    }
  }
  Serial.printf("[FONT SCAN] valid=%u path=%s size=%u\n", installedFontCount, activeFontPath, readerFontSize);
}

void initSDCard() {
  // Battery startup can ramp more slowly than USB. Retry the SD mount after
  // the shared SPI bus and card supply have settled instead of treating one
  // transient failure as an empty card.
  sdCardAvailable = false;
  sdCardMountFailed = true;
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  delay(120);
  for (uint8_t attempt = 1; attempt <= 4; ++attempt) {
    digitalWrite(SD_CS, HIGH);
    delay(80);
    Serial.printf("[SD INIT] mount attempt=%u/4\\n", attempt);
    if (SD.begin(SD_CS)) {
      File root = SD.open("/");
      const bool rootReady = root && root.isDirectory();
      if (root) root.close();
      if (rootReady) {
        sdCardAvailable = true;
        sdCardMountFailed = false;
        Serial.printf("[SD INIT] mounted successfully on attempt=%u\\n", attempt);
        break;
      }
      Serial.printf("[SD INIT] root directory check failed attempt=%u\\n", attempt);
      SD.end();
    } else {
      Serial.printf("[SD INIT] SD.begin failed attempt=%u\\n", attempt);
    }
    delay(180);
  }
  if (!sdCardAvailable) {
    Serial.println("[SD INIT] ERROR: card not mounted; file list will show SD error, not empty");
    return;
  }
  Preferences fp; fp.begin("readerfont", true);
  String savedPath = fp.getString("path", "/fonts/WQY_GB2312_MultiSize.epf");
  readerFontSize = fp.getUChar("size", 16); fp.end();
  if (readerFontSize < 12 || readerFontSize > 16) readerFontSize = 16;
  strlcpy(activeFontPath, savedPath.c_str(), sizeof(activeFontPath));
  if (!wqyEpf2.begin(activeFontPath, readerFontSize)) {
    strlcpy(activeFontPath, "/fonts/WQY_GB2312_MultiSize.epf", sizeof(activeFontPath));
    wqyEpf2.begin(activeFontPath, readerFontSize);
  }
  if (!wqyEpf2.ready()) wqyEpf2.begin("/fonts/U8G2_WQY_GB2312_16px.epf", readerFontSize);
  if (!wqyEpf2.ready()) wqyEpf2.begin("/U8G2_WQY_GB2312_16px.epf", 16);
}

// 这些目录由固件内部使用，不作为首页普通入口显示；目录内容仍由固件正常读写。
static bool isInternalRootDirectory(const String &name) {
  String normalized = name;
  normalized.toLowerCase();
  return normalized == "fonts" || normalized == "index" ||
         normalized == "system" || normalized == "epaper";
}

static bool isSupportedBookTextFile(const String& name) {
  const int dot = name.lastIndexOf('.');
  if (dot < 0) return true;
  String ext = name.substring(dot);
  ext.toLowerCase();
  return ext == ".txt";
}

void scanFilesInDirectory(String path) {
  fileCount = 0;
  if (!sdCardAvailable && path != "@systemfolders") {
    Serial.printf("[FILE SCAN] skipped: SD unavailable path=%s\\n", path.c_str());
    return;
  }

  // 系统目录集中放在一个入口中，避免占据首页空间，同时仍可从设备上直接查找。
  if (path == "@systemfolders") {
    fileList[fileCount++] = "..|/";
    struct SystemFolderEntry {
      const char* label;
      const char* path;
    };
    static const SystemFolderEntry folders[] = {
      {"字体文件夹/", "/fonts"},
      {"章节索引/", "/index"},
      {"阅读记录/", "/system"},
      {"屏幕配置/", "/epaper"},
      {"按键测试", "@keytest"}
    };
    for (uint8_t i = 0; i < sizeof(folders) / sizeof(folders[0]) &&
                         fileCount < MAX_FILES; ++i) {
      fileList[fileCount++] = String(folders[i].label) + "|" + folders[i].path;
    }
    selectedFileIndex = 0;
    return;
  }

  if (path.length() > 1 && path.endsWith("/")) path = path.substring(0, path.length() - 1);
  File dir = SD.open(path);
  if (!dir) return;
  while (true) {
    File entry = dir.openNextFile();
    if (!entry) break;
    if (fileCount < MAX_FILES) {
      String name = entry.name();
      name.trim();
      if (name.startsWith("/")) name = name.substring(1);
      // Windows creates this metadata directory on removable media; it is not user content.
      const bool isOsMetadataDir = entry.isDirectory() &&
          (name.equalsIgnoreCase("System Volume Information") ||
           name.equalsIgnoreCase("$RECYCLE.BIN"));
      if (isOsMetadataDir || name.startsWith(".") ||
          (path == "/" && entry.isDirectory() && isInternalRootDirectory(name)) ||
          (!entry.isDirectory() && !isSupportedBookTextFile(name))) {
        entry.close();
        continue;
      }
      String fullPath = (path == "/") ? "/" + name : path + "/" + name;
      fileList[fileCount] = (entry.isDirectory() ? name + "/" : name) + "|" + fullPath;
      fileCount++;
    }
    entry.close();
  }
  dir.close();
  // 根目录固定追加入口：系统文件夹与屏幕设置；内部目录本身不混入普通书籍列表。
  if (path == "/" && fileCount < MAX_FILES + 3) {
    fileList[fileCount++] = "系统文件夹/|@systemfolders";
  }
  if (path == "/" && fileCount < MAX_FILES + 2) {
    fileList[fileCount++] = "屏幕设置|@displaycfg";
  }
  if (path == "/" && fileCount < MAX_FILES + 2) {
    fileList[fileCount++] = "字体设置|@fontcfg";
  }
  if (path == "/" && fileCount < MAX_FILES + 3) fileList[fileCount++] = "Wi-Fi设置|@wificfg";
  selectedFileIndex = 0;
}

void openSelectedFile() {
  if (fileCount <= 0 || selectedFileIndex < 0 || selectedFileIndex >= fileCount) {
    Serial.printf("[BOOK SELECT] invalid selection index=%d count=%d\n",
                  selectedFileIndex, fileCount);
    return;
  }
  String entry = fileList[selectedFileIndex];
  int sep = entry.indexOf('|');
  String displayName = (sep != -1) ? entry.substring(0, sep) : entry;
  String fullPath = (sep != -1) ? entry.substring(sep + 1) : "";

  if (fullPath == "@systemfolders") {
    currentPath = "@systemfolders";
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    return;
  }

  if (fullPath == "@keytest") {
    keyTestMode = true;
    keyTestPressCount[0] = keyTestPressCount[1] = keyTestPressCount[2] = 0;
    keyTestRepeatCount[0] = keyTestRepeatCount[1] = keyTestRepeatCount[2] = 0;
    for (uint8_t i = 0; i < 3; ++i) {
      keyStableDownCount[i] = keyStableUpCount[i] = keyBounceCount[i] = 0;
    }
    keyTestLastKey = 0xFF;
    keyTestLastHeldMs = 0;
    keyTestLastLong = false;
    REQUEST_FULL_REFRESH();
    return;
  }

  if (fullPath == "@wificfg") { wifiSettingsMode = true; wifiEditField = 0; wifiEditPos = 0; REQUEST_FULL_REFRESH(); return; }
  if (fullPath == "@fontcfg") {
    fontSettingsMode = true;
    fontSettingsSelected = 0;
    scanInstalledFonts();
    REQUEST_FULL_REFRESH();
    return;
  }
  if (fullPath == "@displaycfg") {
    Preferences cfg;
    cfg.begin(DISPLAY_CONFIG_NAMESPACE, true);
    pendingDisplayPanelId = cfg.getUShort("panel", 0xFFFF);
    pendingDisplayDriverId = cfg.getUShort("driver", 0xFFFF);
    if (pendingDisplayPanelId == 0xFFFF || pendingDisplayDriverId == 0xFFFF ||
        !findEpaperRelation((EpaperPanelId)pendingDisplayPanelId,
                            (EpaperDriverId)pendingDisplayDriverId)) {
      uint8_t legacyModel = cfg.getUChar("model", DISPLAY_DEFAULT_MODEL);
      if (!legacyDisplayModelToPair(legacyModel, pendingDisplayPanelId, pendingDisplayDriverId)) {
        pendingDisplayPanelId = (uint16_t)EpaperPanelId::Weifeng290BlackWhite;
        pendingDisplayDriverId = (uint16_t)EpaperDriverId::GxEPD2_290_T5D;
      }
    }
    pendingDisplayRefresh = cfg.getUChar("refresh", DISPLAY_DEFAULT_REFRESH);
    cfg.end();
    displaySettingsMode = true;
    displaySettingsCategory = 0;
    displaySettingsPopup = 0;
    displayPopupSelected = 0;
    displayPopupScroll = 0;
    displaySavePrompt = false;
    displaySavePromptChoice = 0;
    REQUEST_FULL_REFRESH();
    return;
  }

  if (displayName == "..") {
    if (currentPath == "@systemfolders") currentPath = "/";
    else {
      int slash = currentPath.lastIndexOf('/');
      currentPath = (slash <= 0) ? "/" : currentPath.substring(0, slash);
    }
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    return;
  }
  stopAsyncScan();
  // 系统文件夹可能尚未由固件创建（例如首次放入字体前），进入时按需创建。
  if (currentPath == "@systemfolders" && !SD.exists(fullPath)) {
    if (!SD.mkdir(fullPath)) return;
  }
  Serial.printf("[BOOK SELECT] name=%s path=%s\n", displayName.c_str(), fullPath.c_str());
  File file = SD.open(fullPath, FILE_READ);
  if (!file) {
    Serial.printf("[BOOK OPEN FAIL] path=%s\n", fullPath.c_str());
    return;
  }
  Serial.printf("[BOOK OPEN] path=%s directory=%d size=%lu\n",
                fullPath.c_str(), file.isDirectory() ? 1 : 0,
                (unsigned long)file.size());
  if (file.isDirectory()) {
    file.close();
    currentPath = fullPath;
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    return;
  }

  if (!isSupportedBookTextFile(displayName)) {
    file.close();
    Serial.printf("[BOOK OPEN REJECT] unsupported format: %s\n", displayName.c_str());
    return;
  }
  if (txtFile) txtFile.close();
  fontSettingsMode = false;
  txtFile = file;
  currentFileName = fullPath;
  winCount = 0;
  winStart = 0;
  sparseCount = 0;
  chapterTotal = chapterCount = 0;
  g_introEndLine = -1;
  g_hasIntro = false;
  g_cachePartial = false;
  asyncScanFileSize = 0;
  asyncScanFileSignature = 0;
  asyncScanFilePos = 0;
  asyncScanLogicLine = 0;
  asyncScanScreenLines = 0;
  asyncScanTotalLines = 0;
  asyncScanIntroLine = -1;
  asyncScanChapterCount = 0;
  asyncScanFoundIntro = false;
  asyncScanComplete = false;
  readerWaitingForScan = false;
  showingChapters = false;
  readingMenuMode = false;
  readingMenuSelected = 0;
  readingMenuMessage = "";

  currentPage = 0;
  readerJumpOffset = -1;
  chapterRefresh = false;
  askContinueReading = false;
  continueChoice = 0;
  savedBookmarkPage = 0;
  savedBookmarkTitle = "";
  popupDrawn = false;
  popupNeedsFullRefresh = true;
  String bookmark = loadBookmark();
  int markSep = bookmark.indexOf('#');
  if (markSep > 0 && bookmark.substring(0, markSep) == currentFileName) {
    int markPage = bookmarkPageNumber(bookmark);
    if (markPage >= 0) {
      const int titleSep = bookmark.indexOf('|', markSep + 1);
      if (titleSep >= 0) savedBookmarkTitle = cleanBookmarkTitle(bookmark.substring(titleSep + 1));
      savedBookmarkPage = markPage;
      askContinueReading = true;
      popupStartTime = millis();
    }
  }

  currentMode = READER;
  scanStatusSuppressedByActivity = false;
  readerContentEmpty = false;
  setCpuFrequencyMhz(80);
  const bool initialSeekOk = txtFile.seek(0);
  if (!initialSeekOk) {
    Serial.printf("[BOOK READY FAIL] initial seek failed path=%s size=%lu\n",
                  currentFileName.c_str(), (unsigned long)txtFile.size());
    txtFile.close();
    currentMode = FILE_LIST;
    currentFileName = "";
    readerContentEmpty = true;
    askContinueReading = false;
    REQUEST_FULL_REFRESH();
    return;
  }
  const bool chapterCacheLoaded = loadChapterCache(currentFileName);
  Serial.printf("[BOOK READY] path=%s size=%lu seek=1 cache=%d cachedPages=%d chapters=%d\n",
                currentFileName.c_str(), (unsigned long)txtFile.size(),
                chapterCacheLoaded ? 1 : 0, totalPages, chapterTotal);
  if (!asyncScanComplete) {
    startAsyncScan();
    Serial.printf("[BOOK SCAN] running=%d complete=%d\n",
                  asyncScanRunning ? 1 : 0, asyncScanComplete ? 1 : 0);
  }

  if (!askContinueReading) REQUEST_FULL_REFRESH();
}

void handleModeLongPress() {
  if (wifiSettingsMode) {
    wifiModeTapPending = false;
    saveWifiCredentials(); wifiSettingsMode = false; startWifiConnection(); REQUEST_FULL_REFRESH(); return;
  }
  if (fontSettingsMode) { fontSettingsMode = false; REQUEST_FULL_REFRESH(); return; }
  if (keyTestMode) {
    keyTestMode = false;
    currentPath = "@systemfolders";
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    return;
  }

  if (displaySettingsMode) {
    if (!displaySavePrompt) {
      displaySettingsPopup = 0;
      displaySavePrompt = true;
      displaySavePromptChoice = 0;
      REQUEST_FULL_REFRESH();
    }
    return;
  }

  if (currentMode == READER) {
    if (readingMenuMode) {
      readingMenuMode = false;
      readingMenuMessage = "";
      REQUEST_FULL_REFRESH();
    } else if (showingChapters) {
      showingChapters = false;
      g_chapterListStartIndex = -1;
      REQUEST_FULL_REFRESH();
    } else {
      stopAsyncScan();
      saveBookmark();
      showingChapters = false;
      readingMenuMode = false;
      currentMode = FILE_LIST;
      REQUEST_FULL_REFRESH();
    }
    return;
  }

  if (currentMode == FILE_LIST) {
    if (currentPath != "/") {
      int slash = currentPath.lastIndexOf('/');
      currentPath = (slash <= 0) ? "/" : currentPath.substring(0, slash);
      scanFilesInDirectory(currentPath);
    } else {
      currentPath = "@systemfolders";
      scanFilesInDirectory(currentPath);
    }
    REQUEST_FULL_REFRESH();
  }
}

void confirmContinuePopup(bool longPress) {
  suppressPopupModePress = true;
  askContinueReading = false;
  readingMenuMode = false;

  if (longPress) {
    currentMode = FILE_LIST;
    REQUEST_FULL_REFRESH();
  } else {
    readerJumpOffset = -1;
    g_introEndLine = asyncScanFoundIntro ? asyncScanIntroLine : -1;
    g_hasIntro = asyncScanFoundIntro;

    if (continueChoice == 0) {
      currentPage = savedBookmarkPage;
    } else {
      currentPage = 0;
      clearBookmark();
    }

    currentMode = READER;
    setCpuFrequencyMhz(80);
    txtFile.seek(0);
    REQUEST_FULL_REFRESH();
    startAsyncScan();
  }
}

void applyChapterHoldRepeat(uint8_t key, uint16_t repeatCount) {
  if (!showingChapters || chapterTotal <= 0 || repeatCount == 0) return;
  if (repeatCount > 100) repeatCount = 100;
  const int step = repeatCount % chapterTotal;
  if (key == 1) {
    selectedChapterIndex = (selectedChapterIndex + chapterTotal - step) % chapterTotal;
  } else {
    selectedChapterIndex = (selectedChapterIndex + step) % chapterTotal;
  }
  g_chapterListStartIndex = -1;
  REQUEST_FULL_REFRESH();
}


void processKeyEvent(const KeyEvent &event) {
  if (displayChangeNotice) return;
  uint8_t keyIndex = event.key;
  if (keyIndex > 2) return;

  KeyTrack *track = (event.key == 0) ? &modeKeyTrack : (event.key == 1) ? &upKeyTrack
                                                                        : &downKeyTrack;

  // 弹窗确认后，忽略屏幕刷新期间捕获的 MODE 按键操作。
  // DOWN 和 UP 成对屏蔽，避免释放事件落入普通短按分支。
  if (event.key == 0 && suppressPopupModePress) {
    if (event.duringRefresh) {
      modeKeyTrack.down = false;
      modeKeyTrack.repeatCount = 0;

      if (event.level == HIGH) {
        suppressPopupModePress = false;
      }
      return;
    }

    // 刷新结束后发生的新按键，恢复正常处理。
    suppressPopupModePress = false;
  }

  if (event.level == (track->down ? LOW : HIGH)) return;

  if (track->lastEdgeAt != 0 &&
      (uint32_t)(event.timeMs - track->lastEdgeAt) < KEY_DEBOUNCE_MS) return;

  track->lastEdgeAt = event.timeMs;

  Serial.printf(
    "[KEY ACCEPT] key=%u level=%s time=%lu refresh=%u\n",
    event.key,
    event.level == LOW ? "DOWN" : "UP",
    (unsigned long)event.timeMs,
    event.duringRefresh);

  if (event.level == LOW) {
    keyStableDownCount[event.key]++;
    track->down = true;
    track->longTriggered = false;
    track->downAt = event.timeMs;
    track->repeatCount = 0;
    lastActivityTime = event.timeMs;
    if (currentMode == READER && asyncScanRunning) scanStatusSuppressedByActivity = true;

    if (isLowPower) {
      isLowPower = false;
      setCpuFrequencyMhz(160);
    }

    if (askContinueReading) popupStartTime = event.timeMs;

    // Wi-Fi页面用 U+D 组合键切换字符集；不触发方向键导航或长按连发。
    if (wifiSettingsMode && !wifiCharComboLatched &&
        upKeyTrack.down && downKeyTrack.down) {
      const uint32_t delta = (uint32_t)abs((int32_t)(upKeyTrack.downAt - downKeyTrack.downAt));
      if (delta <= ORIENTATION_COMBO_WINDOW_MS) {
        wifiCharComboLatched = true;
        wifiCharMode = (wifiCharMode + 1) % 3;
        upKeyTrack.longTriggered = true;
        downKeyTrack.longTriggered = true;
        upKeyTrack.repeatCount = downKeyTrack.repeatCount = 0;
        REQUEST_FULL_REFRESH();
        Serial.printf("[WIFI UI] character set=%s (U+D)\\n",
                      wifiCharMode == 0 ? "lowercase" : wifiCharMode == 1 ? "uppercase" : "symbols");
      }
    }

    // Wi-Fi页面 M+DOWN 删除光标前一个字符；组合键释放时消费两个边沿。
    if (wifiSettingsMode && !wifiDeleteComboLatched &&
        modeKeyTrack.down && downKeyTrack.down) {
      const uint32_t delta = (uint32_t)abs((int32_t)(modeKeyTrack.downAt - downKeyTrack.downAt));
      if (delta <= ORIENTATION_COMBO_WINDOW_MS) {
        wifiDeleteComboLatched = true;
        modeKeyTrack.longTriggered = true;
        downKeyTrack.longTriggered = true;
        modeKeyTrack.repeatCount = downKeyTrack.repeatCount = 0;
        String &field = wifiEditField == 0 ? wifiSsid : wifiPassword;
        if (wifiEditPos > 0 && wifiEditPos <= field.length()) {
          field.remove(wifiEditPos - 1, 1);
          --wifiEditPos;
          Serial.printf("[WIFI UI] deleted character before cursor; field=%s length=%u\\n",
                        wifiEditField == 0 ? "SSID" : "password",
                        (unsigned)field.length());
        } else {
          Serial.println("[WIFI UI] delete ignored; cursor is at start");
        }
        REQUEST_FULL_REFRESH();
      }
    }

    // M+UP 始终保留为屏幕方向切换组合键；Wi-Fi字段切换使用 MODE 双击。
    if (!keyTestMode && !askContinueReading && !displaySettingsMode && !fontSettingsMode &&
        !orientationComboLatched && modeKeyTrack.down && upKeyTrack.down) {
      const uint32_t delta = (uint32_t)abs((int32_t)(modeKeyTrack.downAt - upKeyTrack.downAt));
      if (delta <= ORIENTATION_COMBO_WINDOW_MS) {
        orientationComboLatched = true;
        modeKeyTrack.longTriggered = true;
        upKeyTrack.longTriggered = true;
        toggleDisplayOrientation();
      }
    }

    // 方向键按下时只记录状态，不立即执行导航动作。
    // 单击统一在稳定释放后执行一次；长按只由 handleKeys() 连发，
    // 避免“按下单击 + 长按首个节拍”叠加成两次翻页。
    return;
  }

  if (!track->down) return;
  keyStableUpCount[event.key]++;

  const bool longAlreadyTriggered = track->longTriggered;
  track->down = false;
  track->longTriggered = false;
  uint32_t heldMs = (uint32_t)(event.timeMs - track->downAt);
  if (heldMs < KEY_DEBOUNCE_MS) return;

  // Wi-Fi U+D 组合键的两个释放边沿均被消费，不触发字符移动。
  if (wifiCharComboLatched && (event.key == 1 || event.key == 2)) {
    if (!upKeyTrack.down && !downKeyTrack.down) wifiCharComboLatched = false;
    return;
  }

  // Wi-Fi M+DOWN 删除组合键的两个释放边沿均被消费，不触发保存或字符移动。
  if (wifiDeleteComboLatched && (event.key == 0 || event.key == 2)) {
    if (!modeKeyTrack.down && !downKeyTrack.down) wifiDeleteComboLatched = false;
    return;
  }

  // 方向切换组合键的两个释放边沿均被消费，不再触发 M 短按或 U 翻页。
  if (orientationComboLatched && (event.key == 0 || event.key == 1)) {
    if (!modeKeyTrack.down && !upKeyTrack.down) orientationComboLatched = false;
    return;
  }

  if (keyTestMode) {
    keyTestLastKey = event.key;
    keyTestLastHeldMs = heldMs;
    keyTestLastLong = heldMs >= KEY_LONG_PRESS_MS;
    if (event.key == 0) {
      keyTestPressCount[0]++;
      if (keyTestLastLong && !longAlreadyTriggered) handleModeLongPress();
      else needRefresh = true;
    } else {
      keyTestPressCount[event.key]++;
      if (heldMs >= KEY_REPEAT_START_MS) {
        const uint32_t repeatElapsed = heldMs - KEY_REPEAT_START_MS;
        uint32_t target = 1;
        if (repeatElapsed <= KEY_REPEAT_INITIAL_MS * KEY_REPEAT_ACCEL_AFTER)
          target += repeatElapsed / KEY_REPEAT_INITIAL_MS;
        else {
          target += KEY_REPEAT_ACCEL_AFTER;
          target += (repeatElapsed - KEY_REPEAT_INITIAL_MS * KEY_REPEAT_ACCEL_AFTER) /
                    KEY_REPEAT_FAST_MS;
        }
        if (target > track->repeatCount)
          keyTestRepeatCount[event.key]++;
      }
      needRefresh = true;
    }
    return;
  }

  if (askContinueReading) {
    if (event.key == 1) {
      if ((unsigned long)(event.timeMs - lastPopupKeyTime) > 250) {
        lastPopupKeyTime = event.timeMs;
        if (continueChoice > 0) {
          continueChoice--;
          displayAskContinue();
        }
      }
    } else if (event.key == 2) {
      if ((unsigned long)(event.timeMs - lastPopupKeyTime) > 250) {
        lastPopupKeyTime = event.timeMs;
        if (continueChoice < 1) {
          continueChoice++;
          displayAskContinue();
        }
      }
    } else {
      confirmContinuePopup(heldMs >= DISPLAY_MODE_LONG_PRESS_MS);
    }
    return;
  }

  if (displaySettingsMode) {
    if (event.key == 1 || event.key == 2) {
      // 设置页方向键也在稳定释放后只执行一次；长按由统一连发逻辑处理。
      if (heldMs < KEY_REPEAT_START_MS)
        moveDisplaySettingsSelection(event.key == 1 ? -1 : 1);
      return;
    }
    if (event.key == 0) {
      if (heldMs >= DISPLAY_MODE_LONG_PRESS_MS) {
        if (!longAlreadyTriggered && !displaySavePrompt) handleModeLongPress();
      } else if (longAlreadyTriggered) {
        // 长按动作已在达到阈值时执行，松开时不再补发短按。
      } else if (displaySavePrompt) {
        if (displaySavePromptChoice == 1) saveDisplaySettingsAndPrepareReplacement();
        else { displaySavePrompt = false; needRefresh = true; }
      } else {
        displaySettingsSingleClick();
      }
    } else if (event.key == 1 || event.key == 2) {
      // 方向键已在稳定按下边沿处理，松开时不重复执行。
    }
    return;
  }

  if (event.key == 0) {
    if (heldMs >= KEY_LONG_PRESS_MS) {
      if (!longAlreadyTriggered) {
        if (isMainHomeScreen() && heldMs >= WIFI_MANUAL_START_HOLD_MS) {
          Serial.println("[WIFI] MODE ultra-hold released; starting manual connection");
          startWifiConnection();
        } else {
          handleModeLongPress();
        }
      }
    } else if (!longAlreadyTriggered) {
      if (wifiSettingsMode) {
        if (wifiModeTapPending &&
            (uint32_t)(event.timeMs - wifiModeTapAt) <= WIFI_MODE_DOUBLE_TAP_MS) {
          wifiModeTapPending = false;
          wifiEditField = (wifiEditField + 1) % 2;
          wifiEditPos = 0;
          REQUEST_FULL_REFRESH();
          Serial.printf("[WIFI UI] edit field=%s (MODE double-tap)\\n",
                        wifiEditField == 0 ? "SSID" : "password");
        } else {
          wifiModeTapPending = true;
          wifiModeTapAt = event.timeMs;
        }
      } else {
        handleKey('M');
      }
    }
    return;
  }

  // 短按只在稳定释放后执行一次；达到长按连发阈值后不再补发短按。
  if (heldMs < KEY_REPEAT_START_MS && !longAlreadyTriggered) {
    if (event.key == 1) handleKey('U');
    else if (event.key == 2) handleKey('D');
  }
  // 松开时绝不补发刷新阻塞期间错过的次数，避免一次释放后连续翻页。
  track->repeatCount = 0;
}

// 将新边沿放入稳定边沿缓存。
// 若新边沿与候选边沿相反，且两者间隔达到消抖时间，则确认前一个边沿。
void stageKeyEvent(const KeyEvent &event) {
  if (event.key > 2) return;

  PendingKeyEdge &pending = pendingKeyEdges[event.key];
  const uint32_t debounceMs = KEY_DEBOUNCE_MS;

  if (!pending.valid) {
    pending.event = event;
    pending.valid = true;
    return;
  }

  // 相同电平不是新的状态变化，视为一次抖动/重复边沿。
  if (pending.event.level == event.level) {
    keyBounceCount[event.key]++;
    return;
  }

  const uint32_t gap = (uint32_t)(event.timeMs - pending.event.timeMs);

  // 前一个电平持续时间足够，先确认前一个边沿。
  // 时间不足则将其视为机械触点抖动，不提交前一个边沿。
  if (gap >= debounceMs) {
    processKeyEvent(pending.event);
  } else {
    keyBounceCount[event.key]++;
  }

  // 当前边沿成为新的候选边沿，重新开始稳定计时。
  pending.event = event;
  pending.valid = true;
}

// 将已经稳定达到消抖时间的候选边沿交给原按键处理函数。
void processStableKeyEdges(uint32_t now) {
  for (uint8_t i = 0; i < 3; i++) {
    PendingKeyEdge &pending = pendingKeyEdges[i];
    if (!pending.valid) continue;

    const uint32_t debounceMs = KEY_DEBOUNCE_MS;

    if ((uint32_t)(now - pending.event.timeMs) >= debounceMs) {
      KeyEvent stableEvent = pending.event;
      pending.valid = false;
      processKeyEvent(stableEvent);
    }
  }
}

void handleKeys() {
  if (askContinueReading && !popupDrawn) {
    popupDrawn = true;
    displayAskContinue();
    popupStartTime = millis();
  }

  // 先收集按键边沿，不直接执行按键动作
  KeyEvent event;
  while (popKeyEvent(event)) {
    stageKeyEvent(event);
  }

  // 只有电平稳定达到消抖时间，才交给按键处理函数
  uint32_t now = millis();
  processStableKeyEdges(now);

  // Wi-Fi中MODE单击延迟一个双击窗口：超时才移动字符光标，双击则切换SSID/密码。
  if (wifiSettingsMode && wifiModeTapPending &&
      (uint32_t)(now - wifiModeTapAt) > WIFI_MODE_DOUBLE_TAP_MS) {
    wifiModeTapPending = false;
    handleKey('M');
  }

  // 首页根目录将 MODE 超长按专用于手动启动 Wi-Fi；
  // 普通长按动作延后到释放时决定，避免 550ms 先触发原动作。
  const bool wifiUltraHoldContext = isMainHomeScreen();
  const uint32_t modeHoldMs = (uint32_t)(now - modeKeyTrack.downAt);
  if (modeKeyTrack.down && !modeKeyTrack.longTriggered) {
    if (wifiUltraHoldContext && modeHoldMs >= WIFI_MANUAL_START_HOLD_MS) {
      modeKeyTrack.longTriggered = true;
      Serial.println("[WIFI] MODE ultra-hold detected; starting manual connection");
      startWifiConnection();
    } else if (!wifiUltraHoldContext && modeHoldMs >= KEY_LONG_PRESS_MS) {
      modeKeyTrack.longTriggered = true;
      if (askContinueReading) confirmContinuePopup(true);
      else handleModeLongPress();
    }
  }

  uint32_t edgeCountSnapshot;
  uint32_t modeEdges, upEdges, downEdges;

  portENTER_CRITICAL(&keyEventMux);
  edgeCountSnapshot = keyEdgeCount;
  modeEdges = keyEdgeCountByKey[0];
  upEdges = keyEdgeCountByKey[1];
  downEdges = keyEdgeCountByKey[2];
  portEXIT_CRITICAL(&keyEventMux);

  if (edgeCountSnapshot - lastPrintedKeyEdgeCount >= 20) {
    lastPrintedKeyEdgeCount = edgeCountSnapshot;

    Serial.printf(
      "[KEY EDGE] total=%lu MODE=%lu UP=%lu DOWN=%lu\n",
      (unsigned long)edgeCountSnapshot,
      (unsigned long)modeEdges,
      (unsigned long)upEdges,
      (unsigned long)downEdges);
  }

  if (!askContinueReading) {
    KeyTrack* repeatTracks[2] = { &upKeyTrack, &downKeyTrack };
    for (uint8_t key = 1; key <= 2; ++key) {
      KeyTrack* track = repeatTracks[key - 1];
      if (!track->down || track->longTriggered) continue;
      const uint32_t heldMs = (uint32_t)(now - track->downAt);
      if (heldMs < KEY_REPEAT_START_MS) continue;

      const uint32_t repeatElapsed = heldMs - KEY_REPEAT_START_MS;
      uint32_t target = 1;
      if (repeatElapsed <= KEY_REPEAT_INITIAL_MS * KEY_REPEAT_ACCEL_AFTER) {
        target += repeatElapsed / KEY_REPEAT_INITIAL_MS;
      } else {
        target += KEY_REPEAT_ACCEL_AFTER;
        target += (repeatElapsed - KEY_REPEAT_INITIAL_MS * KEY_REPEAT_ACCEL_AFTER) /
                  KEY_REPEAT_FAST_MS;
      }
      if (target > 100) target = 100;
      if (target > track->repeatCount) {
        // 刷新期间错过的节拍只跳过，不集中补发，避免连续翻页/刷新。
        if (keyTestMode) {
          keyTestRepeatCount[key]++;
        } else if (displaySettingsMode) {
          moveDisplaySettingsSelection(key == 1 ? -1 : 1);
        } else if (wifiSettingsMode || fontSettingsMode) {
          handleKey(key == 1 ? 'U' : 'D');
        } else {
          applyDirectionalRepeat(key, 1);
        }
        track->repeatCount = (uint16_t)target;
      }
    }
  }

  if (askContinueReading && (uint32_t)(millis() - popupStartTime) > 5000) {
    askContinueReading = false;
    currentMode = FILE_LIST;
    REQUEST_FULL_REFRESH();
  }

  bool overflowed = false;
  portENTER_CRITICAL(&keyEventMux);
  overflowed = keyEventOverflow;
  keyEventOverflow = false;
  portEXIT_CRITICAL(&keyEventMux);
  if (overflowed) {
    // 队列已丢失部分边沿，清除候选边沿，避免将过期事件继续提交。
    for (uint8_t i = 0; i < 3; i++) {
      pendingKeyEdges[i].valid = false;
    }

    if (digitalRead(KEY_MODE) == HIGH) {
      modeKeyTrack.down = false;
      modeKeyTrack.longTriggered = false;
      modeKeyTrack.repeatCount = 0;
    }

    if (digitalRead(KEY_UP) == HIGH) {
      upKeyTrack.down = false;
      upKeyTrack.longTriggered = false;
      upKeyTrack.repeatCount = 0;
    }

    if (digitalRead(KEY_DOWN) == HIGH) {
      downKeyTrack.down = false;
      downKeyTrack.longTriggered = false;
      downKeyTrack.repeatCount = 0;
    }
  }
}

void shortModePress() {
  if (keyTestMode) {
    needRefresh = true;
    return;
  }
  if (currentMode == FILE_LIST) {
    openSelectedFile();
    return;
  }
  if (currentMode == READER) {
    if (readingMenuMode) {
      switch (readingMenuSelected) {
        case 0: {
          int currentChapter = 0;
          for (int i = 0; i < chapterTotal; ++i) {
            if (getChapterScreenLine(i) <= currentPage * readerLinesPerPage()) currentChapter = i;
            else break;
          }
          selectedChapterIndex = currentChapter;
          g_chapterListStartIndex = -1;
          readingMenuMode = false;
          readingMenuMessage = "";
          showingChapters = true;
          REQUEST_FULL_REFRESH();
          break;
        }
        case 1:
          saveBookmark();
          readingMenuMessage = savedBookmarkTitle.length()
              ? String("已保存：") + savedBookmarkTitle : String("书签已保存");
          REQUEST_FULL_REFRESH();
          break;
        case 2:
          readingMenuMode = false;
          readingMenuMessage = "";
          stopAsyncScan();
          saveBookmark();
          showingChapters = false;
          if (txtFile) txtFile.close();
          currentMode = FILE_LIST;
          currentPath = "/";
          scanFilesInDirectory(currentPath);
          REQUEST_FULL_REFRESH();
          break;
        case 3:
          readingMenuMode = false;
          fontSettingsMode = true;
          fontSettingsSelected = 0;
          scanInstalledFonts();
          REQUEST_FULL_REFRESH();
          break;
        default:
          readingMenuMode = false;
          readingMenuMessage = "";
          REQUEST_FULL_REFRESH();
          break;
      }
    } else if (showingChapters) {
      handleKey('M');
    } else {
      readingMenuSelected = 0;
      readingMenuMessage = "";
      readingMenuMode = true;
      REQUEST_FULL_REFRESH();
    }
  }
}

void handleKey(char k) {
  if (keyTestMode) return;
  if (displaySettingsMode) {
    // 设置页按键统一由 processKeyEvent() 处理，避免普通导航逻辑介入。
    return;
  }

  if (wifiSettingsMode) {
    if (k == 'U' || k == 'D') {
      String &field = wifiEditField == 0 ? wifiSsid : wifiPassword;
      const uint8_t limit = wifiEditField == 0 ? 32 : 63;
      if (wifiEditPos >= field.length() && field.length() < limit) field += ' ';
      if (wifiEditPos < field.length()) {
        const char* charSet = wifiCharMode == 0 ? WIFI_EDIT_LOWER :
                              wifiCharMode == 1 ? WIFI_EDIT_UPPER : WIFI_EDIT_SYMBOLS;
        int n = strlen(charSet), idx = 0;
        while (idx < n && charSet[idx] != field[wifiEditPos]) ++idx;
        if (idx >= n) idx = 0;
        idx = (idx + (k == 'U' ? 1 : n - 1)) % n;
        field.setCharAt(wifiEditPos, charSet[idx]);
      }
    } else if (k == 'M') {
      uint8_t limit = wifiEditField == 0 ? 32 : 63;
      if (wifiEditPos < limit - 1) ++wifiEditPos;
      else { wifiEditField = (wifiEditField + 1) % 2; wifiEditPos = 0; }
    }
    REQUEST_FULL_REFRESH(); return;
  }
  if (fontSettingsMode) {
    if (k == 'U' || k == 'D') fontSettingsSelected = (fontSettingsSelected + 1) % 2;
    else if (k == 'M') {
      if (fontSettingsSelected == 0 && installedFontCount > 1) {
        uint8_t current = 0;
        for (uint8_t i = 0; i < installedFontCount; ++i)
          if (strcmp(installedFontPaths[i], activeFontPath) == 0) current = i;
        uint8_t next = (current + 1) % installedFontCount;
        if (wqyEpf2.begin(installedFontPaths[next], readerFontSize)) {
          strlcpy(activeFontPath, installedFontPaths[next], sizeof(activeFontPath));
          Preferences fp; fp.begin("readerfont", false); fp.putString("path", activeFontPath); fp.end();
        }
      } else if (fontSettingsSelected == 1) {
        uint8_t i = 0;
        while (i < 4 && READER_FONT_SIZES[i] != readerFontSize) ++i;
        readerFontSize = READER_FONT_SIZES[(i + 1) % 5];
        if (wqyEpf2.ready()) wqyEpf2.setSize(readerFontSize);
        Preferences fp; fp.begin("readerfont", false); fp.putUChar("size", readerFontSize); fp.end();
      }
    }
    REQUEST_FULL_REFRESH();
    return;
  }
  if (readingMenuMode) {
    if (k == 'U') readingMenuSelected = (readingMenuSelected + 4) % 5;
    else if (k == 'D') readingMenuSelected = (readingMenuSelected + 1) % 5;
    else if (k == 'M') shortModePress();
    REQUEST_FULL_REFRESH();
    return;
  }

  if (showingChapters) {
    if (k == 'U') {
      if (chapterTotal > 0) {
        if (selectedChapterIndex > 0) selectedChapterIndex--;
        else selectedChapterIndex = chapterTotal - 1;
        g_chapterListStartIndex = -1;
        REQUEST_FULL_REFRESH();
      }
    } else if (k == 'D') {
      if (chapterTotal > 0) {
        if (selectedChapterIndex < chapterTotal - 1) selectedChapterIndex++;
        else {
          if (asyncScanRunning) selectedChapterIndex = chapterTotal - 1;
          else selectedChapterIndex = 0;
        }
        g_chapterListStartIndex = -1;
        REQUEST_FULL_REFRESH();
      }
    } else if (k == 'M') {
      if (chapterTotal > 0 && selectedChapterIndex < chapterTotal && ensureWindow(selectedChapterIndex)) {
        int targetPos = winPositions[selectedChapterIndex - winStart];
        int exactScreenLine = winScreenLines[selectedChapterIndex - winStart];
        readerJumpOffset = targetPos;
        currentPage = exactScreenLine / readerLinesPerPage();
        showingChapters = false;
        g_chapterListStartIndex = -1;
        REQUEST_FULL_REFRESH();
        chapterRefresh = true;
        readerWaitingForScan = false;
      }
    }
    return;
  }

  if (k == 'M') shortModePress();
  else if (k == 'U') handleUpKey();
  else if (k == 'D') handleDownKey();
}

void applyDirectionalRepeat(uint8_t key, uint16_t repeatCount) {
  if (repeatCount == 0) return;
  if (repeatCount > 100) repeatCount = 100;
  if (readingMenuMode) {
    const uint8_t step = repeatCount % 5;
    readingMenuSelected = (uint8_t)((readingMenuSelected + (key == 1 ? 5 - step : step)) % 5);
    needRefresh = true;
    return;
  }
  if (showingChapters) {
    applyChapterHoldRepeat(key, repeatCount);
    return;
  }
  if (currentMode == FILE_LIST) {
    if (fileCount <= 0) return;
    const int step = repeatCount % fileCount;
    if (key == 1) {
      selectedFileIndex = (selectedFileIndex + fileCount - step) % fileCount;
    } else {
      selectedFileIndex = (selectedFileIndex + step) % fileCount;
    }
    needRefresh = true;
    return;
  }
  if (currentMode == READER) {
    if (key == 1) currentPage = max(0, currentPage - (int)repeatCount);
    else {
      currentPage += repeatCount;
      if (asyncScanComplete && totalPages > 0)
        currentPage = min(currentPage, totalPages - 1);
    }
    needRefresh = true;
  }
}

void handleUpKey() {
  if (currentMode == READER && !showingChapters) {
    if (currentPage > 0) currentPage--;
    else currentPage = 0;
    needRefresh = true;
    return;
  }
  if (currentMode == FILE_LIST) {
    if (fileCount > 0) {
      if (selectedFileIndex > 0) selectedFileIndex--;
      else selectedFileIndex = fileCount - 1;
      needRefresh = true;
    }
  }
}

void handleDownKey() {
  if (currentMode == READER && !showingChapters) {
    if (asyncScanComplete && totalPages > 0 && currentPage >= totalPages - 1) {
      return;
    }
    currentPage++;
    needRefresh = true;
    return;
  }
  if (currentMode == FILE_LIST && fileCount > 0) {
    if (selectedFileIndex < fileCount - 1) selectedFileIndex++;
    else selectedFileIndex = 0;
    needRefresh = true;
  }
}

void updateDisplay() {
  if (displayChangeNotice || askContinueReading) return;
  if (needRefresh || needFullRefresh) {
    // Pulse asynchronously; the display refresh and key processing remain unblocked.
    pulseWorkLed();
    switch (currentMode) {
      case FILE_LIST:
        if (keyTestMode) displayKeyTest();
        else if (displaySettingsMode) displayDisplaySettings();
        else if (fontSettingsMode) displayFontSettings();
        else if (wifiSettingsMode) displayWifiSettings();
        else displayFileList();
        break;
      case READER:
        if (fontSettingsMode) displayFontSettings();
        else if (wifiSettingsMode) displayWifiSettings();
        else if (readingMenuMode) displayReaderMenu();
        else if (showingChapters) displayChapterList();
        else displayReaderContent();
        break;
    }
    // Both refresh requests are consumed by the completed synchronous draw.
    // Leaving needFullRefresh set permanently blocks the background chapter scanner.
    needRefresh = false;
    needFullRefresh = false;
  }
}

// Show the firmware build on the e-paper immediately after panel initialization.
// The normal bookshelf screen is drawn later, after SD/font initialization and file scan.
static void displayBootVersionSplash() {
  const String versionText = String("duliyedu Build") + FIRMWARE_BUILD;
  pulseWorkLed();
  beginDisplayRefresh(true);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_MAIN);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    const int textWidth = measureMainText(versionText.c_str());
    const int16_t x = (int16_t)max(0, (display.width() - textWidth) / 2);
    const int16_t y = (int16_t)(display.height() / 2 + 6);
    drawMainText(versionText.c_str(), x, y);
  } while (display.nextPage());
  endDisplayRefresh();
  delay(1200);
}

static void saveWifiCredentials() {
  wifiSsid.trim(); wifiPassword.trim();
  Preferences p;
  if (!p.begin("readerwifi", false)) {
    Serial.println("[WIFI CFG] ERROR: NVS namespace open failed");
    return;
  }
  const size_t ssidWritten = p.putString("ssid", wifiSsid);
  const size_t passWritten = p.putString("pass", wifiPassword);
  const String verifySsid = p.getString("ssid", "");
  const String verifyPass = p.getString("pass", "");
  p.end();
  const bool verified = verifySsid == wifiSsid && verifyPass == wifiPassword;
  Serial.printf("[WIFI CFG] save %s ssid=%s password=%s (value hidden)\\n",
                verified ? "verified" : "FAILED",
                verifySsid.c_str(), verifyPass.length() ? "present" : "empty");
  if (ssidWritten == 0 || passWritten == 0 || !verified)
    Serial.printf("[WIFI CFG] write sizes ssid=%u password=%u\\n",
                  (unsigned)ssidWritten, (unsigned)passWritten);
}

// Report the actual station disconnect reason and DHCP result; credentials stay private.
static void onReaderWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    Serial.printf("[WIFI EVENT] disconnected reason=%u status=%d\\n",
                  (unsigned int)info.wifi_sta_disconnected.reason, (int)WiFi.status());
    wifiNtpConfigured = false;
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    Serial.printf("[WIFI EVENT] got_ip=%s gateway=%s rssi=%d\\n",
                  WiFi.localIP().toString().c_str(),
                  WiFi.gatewayIP().toString().c_str(), WiFi.RSSI());
    wifiNtpConfigured = false;
    wifiTimezoneLookupAttempted = false;
    wifiTimeSyncReported = false;
    wifiConnectionTimeReported = false;
    wifiLastTimeCheck = 0;
    wifiGotIpMillis = millis();
    needRefresh = true;
  } else if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    Serial.println("[WIFI EVENT] associated with access point; waiting for DHCP");
  }
}

static void startWifiConnection() {
  if (!wifiSsid.length() || !wifiPassword.length()) {
    Serial.printf("[WIFI] credentials incomplete: ssid=%u password=%u; open Wi-Fi settings\\n",
                  wifiSsid.length() ? 1 : 0, wifiPassword.length() ? 1 : 0);
    return;
  }
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  wifiManualSessionActive = true;
  // Do not tear down an existing station session before starting/restarting.
  WiFi.begin(wifiSsid.c_str(), wifiPassword.c_str());
  wifiLastAttempt = millis(); wifiNtpConfigured = false; wifiTimezoneLookupAttempted = false; wifiTimeSyncReported = false;
  wifiConnectionTimeReported = false; wifiGotIpMillis = 0;
  Serial.printf("[WIFI] connecting ssid=%s\\n", wifiSsid.c_str());
}
static String posixTimezoneForIana(const String &iana) {
  if (iana == "Europe/Paris" || iana == "Europe/Berlin" || iana == "Europe/Rome" ||
      iana == "Europe/Madrid" || iana == "Europe/Amsterdam" || iana == "Europe/Brussels")
    return "CET-1CEST,M3.5.0,M10.5.0/3";
  if (iana == "Europe/London") return "GMT0BST,M3.5.0/1,M10.5.0";
  if (iana == "Asia/Shanghai" || iana == "Asia/Hong_Kong" || iana == "Asia/Singapore")
    return "CST-8";
  if (iana == "Asia/Tokyo" || iana == "Asia/Seoul") return "JST-9";
  if (iana == "Asia/Kolkata") return "IST-5:30";
  if (iana == "America/New_York") return "EST5EDT,M3.2.0,M11.1.0";
  if (iana == "America/Chicago") return "CST6CDT,M3.2.0,M11.1.0";
  if (iana == "America/Denver") return "MST7MDT,M3.2.0,M11.1.0";
  if (iana == "America/Los_Angeles") return "PST8PDT,M3.2.0,M11.1.0";
  if (iana == "Australia/Sydney") return "AEST-10AEDT,M10.1.0,M4.1.0/3";
  if (iana == "Pacific/Auckland") return "NZST-12NZDT,M9.5.0,M4.1.0/3";
  if (iana == "UTC" || iana == "Etc/UTC") return "UTC0";
  return "";
}

static void detectNetworkTimezone() {
  if (wifiTimezoneLookupAttempted || WiFi.status() != WL_CONNECTED) return;
  wifiTimezoneLookupAttempted = true;
  WiFiClientSecure client;
  client.setInsecure(); // HTTPS endpoint; certificate validation is unavailable in this firmware.
  HTTPClient http;
  http.setConnectTimeout(3500);
  http.setTimeout(3500);
  if (!http.begin(client, "https://ipapi.co/timezone/")) {
    Serial.println("[TZ] timezone lookup could not start; using saved timezone");
    return;
  }
  const int code = http.GET();
  if (code == HTTP_CODE_OK) {
    String detected = http.getString();
    detected.trim();
    const String posix = posixTimezoneForIana(detected);
    if (posix.length()) {
      wifiIanaTimezone = detected;
      wifiPosixTimezone = posix;
      Preferences clockPrefs; clockPrefs.begin("readerclock", false);
      clockPrefs.putString("iana", wifiIanaTimezone);
      clockPrefs.putString("posix", wifiPosixTimezone);
      clockPrefs.end();
      Serial.printf("[TZ] detected region timezone=%s\\n", wifiIanaTimezone.c_str());
    } else {
      Serial.printf("[TZ] unsupported timezone=%s; retaining saved timezone\\n", detected.c_str());
    }
  } else {
    Serial.printf("[TZ] lookup failed HTTP=%d; retaining saved timezone\\n", code);
  }
  http.end();
}

static void serviceWifiAndClock() {
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiTimezoneLookupAttempted) detectNetworkTimezone();
    if (!wifiNtpConfigured) {
      configTzTime(wifiPosixTimezone.c_str(), "pool.ntp.org", "time.google.com");
      wifiNtpConfigured = true;
      Serial.printf("[WIFI] connected ip=%s; timezone=%s and NTP configured\\n",
                    WiFi.localIP().toString().c_str(), wifiIanaTimezone.c_str());
      needRefresh = true;
    }
    if (!wifiTimeSyncReported &&
        (uint32_t)(millis() - wifiLastTimeCheck) >= 3000) {
      wifiLastTimeCheck = millis();
      const time_t now = time(nullptr);
      if (now >= 1700000000) {
        struct tm localInfo;
        localtime_r(&now, &localInfo);
        char stamp[24];
        strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &localInfo);
        Serial.printf("[NTP] current network time %s: %s\\n", wifiIanaTimezone.c_str(), stamp);
        wifiTimeSyncReported = true;
        if (!wifiConnectionTimeReported && wifiGotIpMillis != 0) {
          const time_t connectedAt = now - (time_t)((uint32_t)(millis() - wifiGotIpMillis) / 1000UL);
          struct tm connectedInfo;
          localtime_r(&connectedAt, &connectedInfo);
          char connectedStamp[24];
          strftime(connectedStamp, sizeof(connectedStamp), "%Y-%m-%d %H:%M:%S", &connectedInfo);
          Serial.printf("[WIFI] actual IP connection time %s: %s\\n", wifiIanaTimezone.c_str(), connectedStamp);
          wifiConnectionTimeReported = true;
        }
        // A valid epoch confirms that SNTP has supplied usable network time.
        // Stop the radio only after logging the actual DHCP/IP connection time.
        wifiManualSessionActive = false;
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(true, false);  // radio off; keep saved AP credentials
        WiFi.mode(WIFI_OFF);
        Serial.println("[WIFI] NTP sync complete; Wi-Fi radio turned off; credentials retained");
        needRefresh = true;
      } else {
        Serial.println("[NTP] waiting for valid network time");
      }
    }
  } else if (wifiManualSessionActive && wifiSsid.length() && wifiPassword.length() &&
             (uint32_t)(millis() - wifiLastAttempt) > 30000) {
    const bool reconnectStarted = WiFi.reconnect();
    if (!reconnectStarted) WiFi.begin(wifiSsid.c_str(), wifiPassword.c_str());
    wifiLastAttempt = millis();
    Serial.printf("[WIFI] reconnect requested=%u; status=%d (saved credentials retained)\\n",
                  reconnectStarted ? 1 : 0, (int)WiFi.status());
  }
}

void setup() {
  // Passive snapshots only: do not drive pins or alter retained states.
  const esp_reset_reason_t bootResetReason = esp_reset_reason();
  const esp_sleep_wakeup_cause_t bootWakeCause = esp_sleep_get_wakeup_cause();
  const int bootGpio8BeforeRelease = gpio_get_level(GPIO_NUM_8);
  const int bootGpio9BeforeRelease = gpio_get_level(GPIO_NUM_9);
  const int bootGpio12BeforeRelease = gpio_get_level(GPIO_NUM_12);

  // Release GPIO holds latched by the previous deep-sleep session before
  // restoring normal key and RGB operation after wake/reset.
  gpio_deep_sleep_hold_dis();
  gpio_hold_dis(GPIO_NUM_8);
  gpio_hold_dis(GPIO_NUM_9);
  gpio_hold_dis(GPIO_NUM_12);
  gpio_hold_dis(GPIO_NUM_18);
  gpio_hold_dis(GPIO_NUM_7);
  gpio_hold_dis(GPIO_NUM_3);
  gpio_hold_dis(GPIO_NUM_4);
  gpio_hold_dis(GPIO_NUM_6);
  gpio_hold_dis(GPIO_NUM_13);
  gpio_hold_dis(GPIO_NUM_10);
  const int bootGpio8AfterRelease = gpio_get_level(GPIO_NUM_8);
  const int bootGpio9AfterRelease = gpio_get_level(GPIO_NUM_9);
  const int bootGpio12AfterRelease = gpio_get_level(GPIO_NUM_12);
  Serial.begin(115200);
  const String firmwareVersion = String("duliyedu Build") + FIRMWARE_BUILD;
  Serial.printf("[FIRMWARE] %s\n", firmwareVersion.c_str());
  // UART0 (CDCOnBoot=Disabled): route diagnostics through the onboard CH340/CP2102 bridge.
  const uint32_t serialWaitStart = millis();
  while (!Serial && (uint32_t)(millis() - serialWaitStart) < 1800) delay(10);
  delay(50);
  Serial.println();
  Serial.println("[BOOT] ESP32-C3 key diagnostic firmware");
  Serial.println("[BOOT] Serial=115200; key pins MODE=1 UP=12 DOWN=0; INPUT_PULLUP");
  Serial.printf("[BOOT-DIAG] reset_reason=%d wake_cause=%d\n",
                (int)bootResetReason, (int)bootWakeCause);
  Serial.printf("[BOOT-DIAG] GPIO before_hold_release: 8=%d 9=%d 12=%d\n",
                bootGpio8BeforeRelease, bootGpio9BeforeRelease, bootGpio12BeforeRelease);
  Serial.printf("[BOOT-DIAG] GPIO after_hold_release: 8=%d 9=%d 12=%d\n",
                bootGpio8AfterRelease, bootGpio9AfterRelease, bootGpio12AfterRelease);
  Serial.println("[BOOT] startup target=main home");
  Serial.println("[POWER] 5 min away from home -> return home + light sleep; home idle 5 min -> deep sleep");
  const BaseType_t usbDiagTaskCreated = xTaskCreate(
      usbDiagHeartbeatTask, "usbDiagBeat", 3072, nullptr, 1, &usbDiagHeartbeatTaskHandle);
  Serial.printf("[USB-DIAG] heartbeat task %s\n", usbDiagTaskCreated == pdPASS ? "started" : "FAILED");

  // Clear any retained WS2812 color, then start the short-pulse worker.
  rgbLedWrite(8, 0, 0, 0);
#if GPIO8_WORK_LED_ISOLATION_TEST
  workLedPulseTaskHandle = nullptr;
  Serial.println("[LED TEST] GPIO8 activity pulses DISABLED for lamp isolation");
#else
  const BaseType_t ledTaskCreated = xTaskCreate(
      workLedPulseTask, "workLedPulse", 2048, nullptr, 1,
      &workLedPulseTaskHandle);
  if (ledTaskCreated != pdPASS) {
    workLedPulseTaskHandle = nullptr;
    Serial.println("[LED] pulse task creation failed; indicator stays off");
  }
#endif

  pinMode(KEY_MODE, INPUT_PULLUP);
  pinMode(KEY_UP, INPUT_PULLUP);
  pinMode(KEY_DOWN, INPUT_PULLUP);
  Serial.printf("[BOOT-DIAG] GPIO12 after INPUT_PULLUP: level=%d elapsed_ms=%lu\n",
                gpio_get_level(GPIO_NUM_12), (unsigned long)millis());
  // All three keys share one 2ms polling task; GPIO polarity remains INPUT_PULLUP.
  const BaseType_t pollTaskCreated = xTaskCreate(
      keyPollTask, "keyPoll", 2048, nullptr, 2, &keyPollTaskHandle);
  Serial.printf("[KEY] unified polling task %s\n",
                pollTaskCreated == pdPASS ? "started" : "FAILED");
  delay(5);
  Serial.printf("[BOOT-DIAG] GPIO12 after key task start: level=%d elapsed_ms=%lu\n",
                gpio_get_level(GPIO_NUM_12), (unsigned long)millis());
  usbDiagSetupStage = 1;

  // SD compatibility records are read before resolving a persisted external panel ID.
  // Do not open the long-lived EPF2 font handle until after the display driver initializes SPI.
  SPI.begin(EPD_SCK, EPD_MISO, EPD_MOSI, EPD_CS);
  mountSDCardForRegistry();
  usbDiagSetupStage = 2;

  uint8_t displayModel = DISPLAY_DEFAULT_MODEL;
  uint8_t displayRefresh = DISPLAY_DEFAULT_REFRESH;
  uint16_t displayPanelId = 0xFFFF, displayDriverId = 0xFFFF;
  Preferences displayPrefs;
  displayPrefs.begin(DISPLAY_CONFIG_NAMESPACE, false);
  displayRefresh = displayPrefs.getUChar("refresh", DISPLAY_DEFAULT_REFRESH);
  displayRotation = displayPrefs.getUChar("rotation", 1);
  if (displayRotation != 0 && displayRotation != 1) displayRotation = 1;
  displayPanelId = displayPrefs.getUShort("panel", 0xFFFF);
  displayDriverId = displayPrefs.getUShort("driver", 0xFFFF);
  if (displayRefresh > DISPLAY_REFRESH_FORCE_FULL)
    displayRefresh = DISPLAY_DEFAULT_REFRESH;

  // Migrate only when stable IDs are absent. Preserve unknown future IDs for later firmware versions.
  if (displayPanelId == 0xFFFF || displayDriverId == 0xFFFF) {
    displayModel = displayPrefs.getUChar("model", DISPLAY_DEFAULT_MODEL);
    // Migrate only legacy IDs that have an explicit panel/driver mapping.
    // Do not reject T94_V2 (or future mapped legacy IDs) by enum ordering.
    if (!legacyDisplayModelToPair(displayModel, displayPanelId, displayDriverId)) {
      displayModel = DISPLAY_DEFAULT_MODEL;
      legacyDisplayModelToPair(displayModel, displayPanelId, displayDriverId);
    }
    displayPrefs.putUShort("panel", displayPanelId);
    displayPrefs.putUShort("driver", displayDriverId);
  } else {
    uint8_t legacyModel = pairToLegacyDisplayModel(displayPanelId, displayDriverId);
    displayModel = (legacyModel == 0xFF) ? DISPLAY_DEFAULT_MODEL : legacyModel;
  }
  displayPrefs.putUChar("cfgver", DISPLAY_CONFIG_VERSION);
  displayPrefs.putUChar("model", displayModel);
  displayPrefs.putUChar("refresh", displayRefresh);
  displayPrefs.end();

  bool displayConfigured = display.configureRelation(
      (EpaperPanelId)displayPanelId, (EpaperDriverId)displayDriverId, displayRefresh);
  if (!displayConfigured) {
    Serial.printf("[DISPLAY] unsupported pair %04X/%04X; fallback to T5D\n",
                  displayPanelId, displayDriverId);
    displayPanelId = (uint16_t)EpaperPanelId::Weifeng290BlackWhite;
    displayDriverId = (uint16_t)EpaperDriverId::GxEPD2_290_T5D;
    display.configureRelation((EpaperPanelId)displayPanelId,
                              (EpaperDriverId)displayDriverId,
                              DISPLAY_REFRESH_AUTO);
  }
  Serial.printf("[DISPLAY] pair=%04X/%04X model=%u selected=%s refreshMode=%u\n",
                displayPanelId, displayDriverId, displayModel,
                display.profileName(), display.refreshMode());
  usbDiagSetupStage = 3;
  display.init(115200, true, 10, false);
  display.setRotation(displayRotation);
  displayBootVersionSplash();
  usbDiagSetupStage = 4;

  // GxEPD2 may reconfigure the shared SPI bus during init. Re-mount SD afterward
  // so book files, chapter indexes, and the persistent EPF2 file handle use the final bus setup.
  SD.end();
  sdCardAvailable = false;
  initSDCard();
  usbDiagSetupStage = 5;

  prefs.begin("reading", false);
  int nvsVer = prefs.getInt("nvs_ver", 0);
  if (nvsVer < 2) {
    prefs.clear();
    prefs.putInt("nvs_ver", 2);
  }
  prefs.end();

  // 清理旧缓存/书签后从 TXT 原文重新扫描，不再迁移旧阅读进度。
  clearOldReadingDataOnce();

  Preferences wp; wp.begin("readerwifi", true);
  wifiSsid = wp.getString("ssid", "CMCC-iM5V");
  wifiPassword = wp.getString("pass", "");
  wp.end();
  Serial.printf("[WIFI CFG] startup credentials ssid=%s password=%s\\n",
                wifiSsid.c_str(), wifiPassword.length() ? "present" : "MISSING");
  // Migrate the previously mistyped default SSID without touching the saved password.
  if (wifiSsid == "BMCC-iM5V") {
    wifiSsid = "CMCC-iM5V";
    Preferences migrateWifi; migrateWifi.begin("readerwifi", false);
    migrateWifi.putString("ssid", wifiSsid); migrateWifi.end();
    Serial.println("[WIFI CFG] migrated default SSID typo B->C; password retained");
  }
  Preferences clockPrefs; clockPrefs.begin("readerclock", true);
  wifiIanaTimezone = clockPrefs.getString("iana", "UTC");
  wifiPosixTimezone = clockPrefs.getString("posix", "UTC0");
  clockPrefs.end();
  Serial.printf("[TZ] saved timezone fallback=%s\\n", wifiIanaTimezone.c_str());
  WiFi.onEvent(onReaderWiFiEvent);
  Serial.println("[WIFI] event diagnostics registered");
  startWifiConnection();
  scanFilesInDirectory(currentPath);
  usbDiagSetupStage = 6;
  REQUEST_FULL_REFRESH();

  // Complete the first full-screen draw before entering loop().
  // This prevents the home screen from waiting for the first key event
  // to trigger the initial e-paper refresh.
  updateDisplay();
  lastActivityTime = millis();
}

void loop() {
  reportKeyMonitor();
  serviceBookmarkFlush();
  serviceWifiAndClock();
  if (isSleeping) return;

  // A screen-replacement confirmation is a safety instruction; do not dismiss it
  // automatically while the user is preparing to power down and swap panels.
  if (displayChangeNotice) {
    handleKeys();
    delay(10);
    return;
  }

  // Drain accepted key events before checking idle deadlines. A key pressed
  // during a blocking e-paper refresh must cancel the pending sleep transition.
  handleKeys();
  if (displayChangeNotice) {
    delay(10);
    return;
  }
  // A queued or debouncing press is still user activity; never sleep through it.
  if (keyActivityPending()) lastActivityTime = millis();

  const uint32_t idleMs = (uint32_t)(millis() - lastActivityTime);
  if (idleMs >= TIMEOUT_RETURN_MENU && !isMainHomeScreen()) {
    Serial.println("[POWER] idle 5 min outside main home: save position, return home, then light sleep");
    if (currentMode == READER) {
      if (asyncScanRunning) {
        Serial.printf("[SCAN IDLE] checkpoint begin bytes=%ld/%ld chapters=%d batches=%u layout=%08lX\n",
                      (long)asyncScanFilePos, (long)asyncScanFileSize,
                      asyncScanChapterCount, (unsigned)asyncScanCheckpointBatches,
                      (unsigned long)readerLayoutSignature());
        stopAsyncScan();
        Serial.printf("[SCAN IDLE] checkpoint closed resumePos=%ld chapters=%d complete=%d cacheOpen=%d sourceOpen=%d\n",
                      (long)asyncScanFilePos, asyncScanChapterCount,
                      asyncScanComplete ? 1 : 0,
                      asyncScanCacheFile ? 1 : 0, asyncScanFile ? 1 : 0);
      }
      // If the continue-reading prompt was never answered, preserve its existing bookmark.
      if (!askContinueReading) saveBookmark();
    }
    if (asyncScanRunning) stopAsyncScan();
    if (txtFile) txtFile.close();

    showingChapters = false;
    readingMenuMode = false;
    readingMenuSelected = 0;
    readingMenuMessage = "";
    askContinueReading = false;
    displaySettingsMode = false;
    displaySettingsPopup = 0;
    displaySavePrompt = false;
    fontSettingsMode = false;
    wifiSettingsMode = false;
    wifiModeTapPending = false;
    keyTestMode = false;
    currentMode = FILE_LIST;
    currentPath = "/";
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    updateDisplay();  // Finish the home-screen refresh before starting the home-idle countdown.
    // Do not block in GPIO light sleep here: that call waits indefinitely for a wake key,
    // so the main-home deep-sleep deadline below can never be reached during normal idle.
    setCpuFrequencyMhz(40);
    isLowPower = true;
    lastActivityTime = millis();
    Serial.println("[POWER] returned home; staying at 40MHz for the home deep-sleep countdown");
    return;
  }

  if (isMainHomeScreen() && idleMs >= TIMEOUT_DEEP_SLEEP) {
    Serial.println("[POWER] main home idle 5 min: enter deep sleep; saved position remains in bookmark storage");
    enterDeepSleep();
    return;
  }

  if (askContinueReading) {
    if (askContinueReading && asyncScanRunning) scanBookBatch();
    return;
  }

  // Index a bounded chunk before a synchronous e-paper refresh. This keeps
  // chapter indexing progressing even when navigation repeatedly requests redraws.
  if (asyncScanRunning) scanBookBatch();
  // Only full-refresh-only panels need a periodic clock redraw: partial-refresh
  // panels are left untouched. Compare local wall-clock hours rather than uptime,
  // so refreshes follow actual hour changes after NTP synchronization.
  static int lastHomeClockHourKey = -1;
  if (currentMode == FILE_LIST && currentPath == "/" && !display.supportsPartial()) {
    const time_t clockNow = time(nullptr);
    if (clockNow >= 1700000000) {
      struct tm clockLocal;
      localtime_r(&clockNow, &clockLocal);
      const int hourKey = clockLocal.tm_year * 9000 + clockLocal.tm_yday * 24 + clockLocal.tm_hour;
      if (lastHomeClockHourKey >= 0 && hourKey != lastHomeClockHourKey)
        needRefresh = true;
      lastHomeClockHourKey = hourKey;
    }
  }
  updateDisplay();

  if (asyncScanRunning) yield();
  else delay(10);
}

// Build 411 follow-up: RTC power-domain precheck regex uses real whitespace escapes.

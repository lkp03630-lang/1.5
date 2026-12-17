#include <Arduino.h>
#include <SPI.h>
#include <SD.h>
#include <Preferences.h>
#include <GxEPD2_BW.h>
#include "DisplayConfig.h"
#include "DisplayAdapter.h"
#include "KeyEvent.h"
#include "WqyEpf2Font.h"
#include <U8g2_for_Adafruit_GFX.h>
#include <driver/gpio.h>
#include <esp_sleep.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>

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

// MODE 单独消抖；方向键略微提高消抖和最短按压时间，过滤刷新积压时的抖动边沿。
#define MODE_DEBOUNCE_MS 25
#define OTHER_KEY_DEBOUNCE_MS 25
#define MODE_MIN_PRESS_MS 35
#define OTHER_MIN_PRESS_MS 25

// ==================== 驱动与全局对象 ====================
DisplayAdapter display;
U8G2_FOR_ADAFRUIT_GFX u8g2Fonts;
Preferences prefs;
int partialRefreshCount = 0;

// Preserve the original DevKitM GPIO8 idle configuration.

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

// 节能阶梯配置
#define TIMEOUT_RETURN_MENU 300000
#define TIMEOUT_DEEP_SLEEP 600000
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
String fileList[MAX_FILES + 2];
int fileCount = 0;
int selectedFileIndex = 0;
bool displaySettingsMode = false;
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
bool sdCardAvailable = false;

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
static int measureMainText(const char* text) {
  if (!text) return 0;
  return wqyEpf2.ready() ? wqyEpf2.measureUtf8(u8g2Fonts, text)
                         : u8g2Fonts.getUTF8Width(text);
}
static int drawMainText(const char* text, int16_t x, int16_t baseline) {
  if (!text) return x;
  if (wqyEpf2.ready())
    return wqyEpf2.drawUtf8(display, u8g2Fonts, text, x, baseline);
  u8g2Fonts.setCursor(x, baseline);
  u8g2Fonts.print(text);
  return x + u8g2Fonts.getUTF8Width(text);
}

// Fit labels to the active U8g2 font width; never truncate by byte count.
static String fitUiText(const String& source, int maxWidth) {
  String out;
  int offset = 0;
  while (offset < (int)source.length()) {
    const uint8_t c = (uint8_t)source[offset];
    const int bytes = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
    if (offset + bytes > (int)source.length()) break;
    String next = out + source.substring(offset, offset + bytes);
    if (u8g2Fonts.getUTF8Width(next.c_str()) > maxWidth) {
      if (u8g2Fonts.getUTF8Width((out + "…").c_str()) <= maxWidth) out += "…";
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
  READER_ICON_CHAPTERS, READER_ICON_BOOKMARK, READER_ICON_BACK
};

// Small vector-style monochrome icons: no bitmap buffer, SD access, or extra RAM.
static void drawReaderIcon36(uint8_t icon, int16_t x, int16_t y) {
  const uint16_t c = GxEPD_BLACK;
  #define ICON_SCALE(v) (((v) * 3 + 1) / 2)
  // 36×36 图标采用更粗的轮廓和更大的内部留白，适合 2.9 英寸屏幕近距离阅读。
  switch (icon) {
    case READER_ICON_BOOK:
      display.drawRoundRect(x + ICON_SCALE(2), y + ICON_SCALE(2), ICON_SCALE(20), ICON_SCALE(20), ICON_SCALE(2), c);
      display.drawLine(x + ICON_SCALE(12), y + ICON_SCALE(3), x + ICON_SCALE(12), y + ICON_SCALE(20), c);
      display.drawLine(x + ICON_SCALE(4), y + ICON_SCALE(6), x + ICON_SCALE(10), y + ICON_SCALE(7), c);
      display.drawLine(x + ICON_SCALE(14), y + ICON_SCALE(7), x + ICON_SCALE(20), y + ICON_SCALE(6), c);
      display.drawLine(x + ICON_SCALE(4), y + ICON_SCALE(10), x + ICON_SCALE(10), y + ICON_SCALE(11), c);
      display.drawLine(x + ICON_SCALE(14), y + ICON_SCALE(11), x + ICON_SCALE(20), y + ICON_SCALE(10), c);
      break;
    case READER_ICON_FOLDER:
      display.drawLine(x + ICON_SCALE(2), y + ICON_SCALE(7), x + ICON_SCALE(9), y + ICON_SCALE(7), c);
      display.drawLine(x + ICON_SCALE(9), y + ICON_SCALE(7), x + ICON_SCALE(12), y + ICON_SCALE(10), c);
      display.drawLine(x + ICON_SCALE(12), y + ICON_SCALE(10), x + ICON_SCALE(22), y + ICON_SCALE(10), c);
      display.drawRoundRect(x + ICON_SCALE(2), y + ICON_SCALE(9), ICON_SCALE(20), ICON_SCALE(13), ICON_SCALE(2), c);
      break;
    case READER_ICON_BOOKSHELF:
      display.drawFastHLine(x + ICON_SCALE(1), y + ICON_SCALE(21), ICON_SCALE(22), c);
      display.drawRoundRect(x + ICON_SCALE(3), y + ICON_SCALE(7), ICON_SCALE(5), ICON_SCALE(14), ICON_SCALE(1), c);
      display.drawRoundRect(x + ICON_SCALE(9), y + ICON_SCALE(3), ICON_SCALE(6), ICON_SCALE(18), ICON_SCALE(1), c);
      display.drawRoundRect(x + ICON_SCALE(16), y + ICON_SCALE(8), ICON_SCALE(5), ICON_SCALE(13), ICON_SCALE(1), c);
      break;
    case READER_ICON_SETTINGS:
      display.drawCircle(x + ICON_SCALE(12), y + ICON_SCALE(12), ICON_SCALE(7), c);
      display.fillCircle(x + ICON_SCALE(12), y + ICON_SCALE(12), ICON_SCALE(2), c);
      display.drawFastVLine(x + ICON_SCALE(11), y + ICON_SCALE(1), ICON_SCALE(4), c);
      display.drawFastVLine(x + ICON_SCALE(11), y + ICON_SCALE(19), ICON_SCALE(4), c);
      display.drawFastHLine(x + ICON_SCALE(1), y + ICON_SCALE(11), ICON_SCALE(4), c);
      display.drawFastHLine(x + ICON_SCALE(19), y + ICON_SCALE(11), ICON_SCALE(4), c);
      display.drawLine(x + ICON_SCALE(4), y + ICON_SCALE(4), x + ICON_SCALE(7), y + ICON_SCALE(7), c);
      display.drawLine(x + ICON_SCALE(17), y + ICON_SCALE(17), x + ICON_SCALE(20), y + ICON_SCALE(20), c);
      display.drawLine(x + ICON_SCALE(17), y + ICON_SCALE(7), x + ICON_SCALE(20), y + ICON_SCALE(4), c);
      display.drawLine(x + ICON_SCALE(4), y + ICON_SCALE(20), x + ICON_SCALE(7), y + ICON_SCALE(17), c);
      break;
    case READER_ICON_DISPLAY:
      display.drawRoundRect(x + ICON_SCALE(1), y + ICON_SCALE(3), ICON_SCALE(22), ICON_SCALE(15), ICON_SCALE(2), c);
      display.drawFastVLine(x + ICON_SCALE(12), y + ICON_SCALE(18), ICON_SCALE(4), c);
      display.drawFastHLine(x + ICON_SCALE(7), y + ICON_SCALE(22), ICON_SCALE(11), c);
      display.drawFastHLine(x + ICON_SCALE(5), y + ICON_SCALE(8), ICON_SCALE(14), c);
      break;
    case READER_ICON_FONT:
      display.drawLine(x + ICON_SCALE(3), y + ICON_SCALE(21), x + ICON_SCALE(10), y + ICON_SCALE(3), c);
      display.drawLine(x + ICON_SCALE(10), y + ICON_SCALE(3), x + ICON_SCALE(17), y + ICON_SCALE(21), c);
      display.drawFastHLine(x + ICON_SCALE(6), y + ICON_SCALE(14), ICON_SCALE(9), c);
      display.drawLine(x + ICON_SCALE(16), y + ICON_SCALE(13), x + ICON_SCALE(21), y + ICON_SCALE(21), c);
      break;
    case READER_ICON_CHAPTERS:
      for (int8_t row = 0; row < 3; ++row) {
        display.fillRect(x + ICON_SCALE(2), y + ICON_SCALE(4) + row * ICON_SCALE(7), ICON_SCALE(4), ICON_SCALE(4), c);
        display.drawFastHLine(x + ICON_SCALE(10), y + ICON_SCALE(6) + row * ICON_SCALE(7), ICON_SCALE(12), c);
      }
      break;
    case READER_ICON_BOOKMARK:
      display.drawRoundRect(x + ICON_SCALE(4), y + ICON_SCALE(2), ICON_SCALE(16), ICON_SCALE(20), ICON_SCALE(2), c);
      display.drawLine(x + ICON_SCALE(4), y + ICON_SCALE(21), x + ICON_SCALE(12), y + ICON_SCALE(15), c);
      display.drawLine(x + ICON_SCALE(12), y + ICON_SCALE(15), x + ICON_SCALE(20), y + ICON_SCALE(21), c);
      break;
    case READER_ICON_BACK:
      display.drawFastHLine(x + ICON_SCALE(5), y + ICON_SCALE(7), ICON_SCALE(16), c);
      display.drawLine(x + ICON_SCALE(5), y + ICON_SCALE(7), x + ICON_SCALE(12), y + ICON_SCALE(2), c);
      display.drawLine(x + ICON_SCALE(5), y + ICON_SCALE(7), x + ICON_SCALE(12), y + ICON_SCALE(12), c);
      display.drawLine(x + ICON_SCALE(20), y + ICON_SCALE(7), x + ICON_SCALE(20), y + ICON_SCALE(19), c);
      display.drawLine(x + ICON_SCALE(20), y + ICON_SCALE(19), x + ICON_SCALE(9), y + ICON_SCALE(19), c);
      break;
  }
  #undef ICON_SCALE
}
static uint8_t classifyFileIcon(const String& displayName, const String& fullPath, bool isDir) {
  if (displayName == "..") return READER_ICON_BACK;
  if (fullPath == "@systemfolders") return READER_ICON_BOOKSHELF;
  if (fullPath == "@displaycfg") return READER_ICON_SETTINGS;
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
bool popupDrawn = false;
bool popupNeedsFullRefresh = true;
unsigned long popupStartTime = 0;

// 章节缓存
#define CHAPTER_WINDOW 32
#define ASYNC_SCAN_BYTES_PER_LOOP 768
#define SPARSE_STEP 256
#define SPARSE_MAX 512

int winPages[CHAPTER_WINDOW];
int winPositions[CHAPTER_WINDOW];
int winScreenLines[CHAPTER_WINDOW];
int winStart = 0, winCount = 0;
int chapterCount = 0, chapterTotal = 0;
int selectedChapterIndex = 0;
bool showingChapters = false;
// 当前阅读页是否没有绘制出任何正文行；空白页长按 MODE 应允许直接退回书架。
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

// ==================== 按键中断事件队列 ====================
// 刷新期间中断只记录事件；刷新完成后在主循环处理。
// 每条事件记录发生时是否处于屏幕刷新窗口，用于合并刷新期间同方向的重复短按。
#define KEY_EVENT_QUEUE_SIZE 256
volatile KeyEvent keyEventQueue[KEY_EVENT_QUEUE_SIZE];
volatile uint8_t keyEventHead = 0;
volatile uint8_t keyEventTail = 0;
volatile bool keyEventOverflow = false;
portMUX_TYPE keyEventMux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t keyEdgeCount = 0;
volatile uint32_t keyEdgeCountByKey[3] = { 0, 0, 0 };
uint32_t lastPrintedKeyEdgeCount = 0;
// 由显示函数在同步刷新开始/结束时维护。
volatile bool displayRefreshInProgress = false;

struct KeyTrack {
  bool down;
  uint32_t downAt;
  uint32_t lastEdgeAt;
  uint16_t repeatCount;
};
KeyTrack modeKeyTrack = { false, 0, 0, 0 };
KeyTrack upKeyTrack = { false, 0, 0, 0 };
KeyTrack downKeyTrack = { false, 0, 0, 0 };

// ==================== 按键稳定边沿缓存 ====================
// 每个按键保留一个尚未确认的边沿，达到稳定时间后再交给原按键逻辑。
struct PendingKeyEdge {
  bool valid;
  KeyEvent event;
};

PendingKeyEdge pendingKeyEdges[3] = {};
bool displayModeClickPending = false;
uint32_t displayModeClickAt = 0;
static const uint32_t DISPLAY_MODE_DOUBLE_CLICK_MS = 450;

static unsigned long lastPopupKeyTime = 0;
// 继续阅读弹窗确认后，屏蔽刷新期间残留的 MODE 操作
bool suppressPopupModePress = false;
void IRAM_ATTR recordKeyEdge(uint8_t key, uint8_t pin) {
  uint8_t level = gpio_get_level((gpio_num_t)pin);
  uint32_t eventTime = (uint32_t)(esp_timer_get_time() / 1000ULL);

  portENTER_CRITICAL_ISR(&keyEventMux);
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
  }
  portEXIT_CRITICAL_ISR(&keyEventMux);
}

// 设置页刷新边界：刷新期间发生的按键不参与短按、双击或长按判定。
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

  static uint32_t lastModeCount = 0;
  static uint32_t lastUpCount = 0;
  static uint32_t lastDownCount = 0;

  uint32_t now = millis();

  if (now - lastReportTime < 5000) return;
  lastReportTime = now;

  // 读取三个GPIO当前实际电平
  int modeLevel = digitalRead(KEY_MODE);
  int upLevel = digitalRead(KEY_UP);
  int downLevel = digitalRead(KEY_DOWN);

  // 安全读取中断累计计数
  uint32_t modeCount;
  uint32_t upCount;
  uint32_t downCount;

  portENTER_CRITICAL(&keyEventMux);
  modeCount = keyEdgeCountByKey[0];
  upCount = keyEdgeCountByKey[1];
  downCount = keyEdgeCountByKey[2];
  portEXIT_CRITICAL(&keyEventMux);

  Serial.printf(
    "[KEY MONITOR] GPIO MODE=%d UP=%d DOWN=%d | "
    "EDGE MODE=%lu(+%lu) UP=%lu(+%lu) DOWN=%lu(+%lu)\n",
    modeLevel, upLevel, downLevel,
    (unsigned long)modeCount,
    (unsigned long)(modeCount - lastModeCount),
    (unsigned long)upCount,
    (unsigned long)(upCount - lastUpCount),
    (unsigned long)downCount,
    (unsigned long)(downCount - lastDownCount)
  );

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
void IRAM_ATTR onDownKeyChange() {
  recordKeyEdge(2, KEY_DOWN);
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
int32_t asyncScanLineStartPos = 0;
uint8_t asyncScanCheckpointBatches = 0;

// ==================== 前置声明 ====================
void displayFileList();
void displayReaderContent();
void displayChapterList();
void displayAskContinue();
void shortModePress();
void handleUpKey();
void handleDownKey();
void handleKey(char k);
void enterSleep();
void stopAsyncScan();
void startAsyncScan();
void scanBookBatch();

// ==================== 基础工具函数 ====================
int readerCharsPerLine() {
  return READER_BODY_CHARS;
}
int readerLinesPerPage() {
  // 正文区域为进度百分比预留底栏，按当前屏幕高度计算可显示行数。
  // 绘制基线为 y + 16，行距 18；底栏上方至少留 14px。
  const int firstBaseline = 16;
  const int lastBaseline = max(firstBaseline, display.height() - 22);
  const int fitLines = (lastBaseline - firstBaseline) / 18 + 1;
  return max(1, min(READER_LINES_PER_PAGE, fitLines));
}
int readerIntroCharsPerLine() {
  return READER_INTRO_CHARS;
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
  String t = line;
  t.trim();
  if (t.length() == 0) return false;
  if (t.startsWith("第")) {
    int pos = -1;
    if (t.indexOf("章") > 0) pos = t.indexOf("章");
    else if (t.indexOf("节") > 0) pos = t.indexOf("节");
    else if (t.indexOf("回") > 0) pos = t.indexOf("回");
    if (pos > 1 && pos <= 8) return true;
  }
  if (t.startsWith("Chapter") || t.startsWith("CHAPTER")) return true;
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

String readLegacyBookmark() {
  prefs.begin("reading", true);
  String value = prefs.getString("bm", "");
  prefs.end();
  return value;
}

bool isValidBookmark(const String &value) {
  int sep = value.lastIndexOf('#');
  if (sep <= 0 || sep >= (int)value.length() - 1) return false;
  if (value.substring(sep + 1).toInt() <= 0) return false;
  return true;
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
  if (currentPage <= 0) {
    clearBookmark();
    return;
  }
  String value = currentFileName + "#" + String(currentPage);
  if (sdCardAvailable && writeSdBookmark(value)) {
    // SD 写入并回读验证成功后，同步更新 NVS 回退副本。
    prefs.begin("reading", false);
    prefs.putString("bm", value);
    prefs.end();
    Serial.println("[BOOKMARK] saved to SD and NVS backup");
    return;
  }
  prefs.begin("reading", false);
  prefs.putString("bm", value);
  prefs.end();
  Serial.println("[BOOKMARK] SD unavailable/write failed; saved to NVS fallback");
}

// ==================== 休眠控制 ====================
void enterSleep() {
  if (isSleeping) return;
  isSleeping = true;

  display.powerOff();
  delay(50);

  if (sdCardAvailable) {
    SD.end();
    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);
    pinMode(EPD_MISO, OUTPUT);
    digitalWrite(EPD_MISO, HIGH);
  }

  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(EPD_DC, OUTPUT);
  digitalWrite(EPD_DC, HIGH);
  pinMode(EPD_RST, OUTPUT);
  digitalWrite(EPD_RST, HIGH);
  pinMode(EPD_SCK, OUTPUT);
  digitalWrite(EPD_SCK, HIGH);
  pinMode(EPD_MOSI, OUTPUT);
  digitalWrite(EPD_MOSI, HIGH);

  pinMode(KEY_DOWN, INPUT_PULLUP);
  pinMode(KEY_MODE, INPUT_PULLUP);
  pinMode(KEY_UP, INPUT_PULLUP);

  // Match the original DevKitM GPIO8 state before deep sleep.
  pinMode(8, OUTPUT);
  digitalWrite(8, HIGH);
  pinMode(9, OUTPUT);
  digitalWrite(9, HIGH);

  esp_deep_sleep_enable_gpio_wakeup((1ULL << KEY_DOWN) | (1ULL << KEY_MODE), ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_deep_sleep_start();

  while (1) { delay(1000); }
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
            Serial.printf("[CACHE RESET] removed %s\\n", fullPath.c_str());
          else {
            cleanupComplete = false;
            Serial.printf("[CACHE RESET] failed %s\\n", fullPath.c_str());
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
              Serial.printf("[CACHE RESET] removed %s\\n", fullPath.c_str());
            else {
              cleanupComplete = false;
              Serial.printf("[CACHE RESET] failed %s\\n", fullPath.c_str());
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
  char header[180];
  int n = snprintf(header, sizeof(header),
                   "# v6 size=%010ld sig=%08lX count=%010ld pos=%010ld logic=%010ld lines=%010ld intro=%010ld found=%d state=%d\n",
                   (long)asyncScanFileSize, (unsigned long)asyncScanFileSignature,
                   (long)asyncScanChapterCount,
                   (long)asyncScanFilePos, (long)asyncScanLogicLine,
                   (long)asyncScanScreenLines, (long)asyncScanIntroLine,
                   asyncScanFoundIntro ? 1 : 0, complete ? 0 : 1);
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

int wrappedScreenLines(const String &line, int maxChars) {
  if (line.length() == 0) return 1;
  int chars = countUtf8Chars(line);
  if (maxChars < 1) maxChars = READER_BODY_CHARS;
  return (chars + maxChars - 1) / maxChars;
}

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

// Fingerprint three bounded regions of the source TXT. This detects same-size
// replacements/edits without reading the whole book during the open operation.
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
  // Use legacy cache files in place. Copying a large cache synchronously here
  // blocks key handling and delays the first reader screen.
  String cachePath = resolveChapterCachePath(filePath);
  if (!SD.exists(cachePath)) return false;
  File f = SD.open(cachePath, FILE_READ);
  if (!f) return false;
  String header = f.readStringUntil('\n');
  long cachedSize = 0, cachedCount = 0, savedPos = 0, savedLogic = 0, savedLines = 0, savedIntro = -1;
  unsigned long cachedSignature = 0;
  int found = 0, state = 1;
  bool valid = header.startsWith("# v6 ") &&
      sscanf(header.c_str(), "# v6 size=%ld sig=%lx count=%ld pos=%ld logic=%ld lines=%ld intro=%ld found=%d state=%d",
             &cachedSize, &cachedSignature, &cachedCount, &savedPos, &savedLogic,
             &savedLines, &savedIntro, &found, &state) == 9;
  File src = SD.open(filePath, FILE_READ);
  long actualSize = src ? src.size() : -1;
  uint32_t actualSignature = 0;
  bool signatureOk = src && calculateChapterSourceSignature(src, actualSignature);
  if (src) src.close();
  long headerLen = f.position();
  long required = headerLen + cachedCount * 16;
  if (!valid || !signatureOk || cachedSize != actualSize ||
      (uint32_t)cachedSignature != actualSignature ||
      cachedCount < 0 || cachedCount > 131072 || savedPos < 0 ||
      savedPos > actualSize || headerLen <= 0 || f.size() < required) {
    f.close();
    return false;
  }
  f.close();

  g_cacheHeaderLen = headerLen;
  asyncScanFileSize = actualSize;
  asyncScanFileSignature = actualSignature;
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
  // Resolve legacy cache files in place; do not copy them synchronously
  // while the user is waiting for the reader to open.
  String cachePath = resolveChapterCachePath(currentFileName);

  if (!SD.exists(cachePath) || asyncScanFileSize <= 0) {
    File src0 = SD.open(currentFileName, FILE_READ);
    if (!src0) {
      Serial.printf("[SCAN START] initial source open failed path=%s; fall back to first page\\n",
                    currentFileName.c_str());
      currentPage = 0;
      readerWaitingForScan = false;
      needRefresh = true;
      return;
    }
    asyncScanFileSize = src0.size();
    if (!calculateChapterSourceSignature(src0, asyncScanFileSignature)) {
      Serial.printf("[SCAN START] source signature failed path=%s; fall back to first page\n",
                    currentFileName.c_str());
      src0.close();
      asyncScanFileSize = 0;
      currentPage = 0;
      readerWaitingForScan = false;
      needRefresh = true;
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
    if (!create) {
      Serial.printf("[SCAN START] cache create failed path=%s; fall back to first page\\n",
                    cachePath.c_str());
      currentPage = 0;
      readerWaitingForScan = false;
      needRefresh = true;
      return;
    }
    writeScanHeader(create, false);
    create.close();
  }

  asyncScanCacheFile = SD.open(cachePath, "r+");
  if (!asyncScanCacheFile) {
    Serial.printf("[SCAN START] cache open failed path=%s; fall back to first page\n",
                  cachePath.c_str());
    currentPage = 0;
    readerWaitingForScan = false;
    needRefresh = true;
    return;
  }
  const uint32_t cacheAppendPos =
      (uint32_t)(g_cacheHeaderLen + (long)asyncScanChapterCount * 16);
  if (!asyncScanCacheFile.seek(cacheAppendPos)) {
    Serial.printf("[SCAN START] cache seek failed path=%s offset=%lu; fall back to first page\n",
                  cachePath.c_str(), (unsigned long)cacheAppendPos);
    asyncScanCacheFile.close();
    currentPage = 0;
    readerWaitingForScan = false;
    needRefresh = true;
    return;
  }

  asyncScanFile = SD.open(currentFileName, FILE_READ);
  if (!asyncScanFile) {
    Serial.printf("[SCAN START] source open failed path=%s; fall back to first page\n",
                  currentFileName.c_str());
    asyncScanCacheFile.close();
    currentPage = 0;
    readerWaitingForScan = false;
    needRefresh = true;
    return;
  }
  bool sourceSeekOk = true;
  if (asyncScanFilePos <= 0) {
    skipBOM(asyncScanFile);
  } else {
    sourceSeekOk = asyncScanFile.seek(asyncScanFilePos);
  }
  if (!sourceSeekOk) {
    Serial.printf("[SCAN START] source seek failed path=%s offset=%lu; fall back to first page\n",
                  currentFileName.c_str(), (unsigned long)asyncScanFilePos);
    asyncScanFile.close();
    asyncScanCacheFile.close();
    currentPage = 0;
    readerWaitingForScan = false;
    needRefresh = true;
    return;
  }
  asyncScanLineBuffer = "";
  asyncScanLineBuffer.reserve(256);
  asyncScanCheckpointBatches = 0;

  asyncScanLineStartPos = asyncScanFile.position();
  asyncScanRunning = true;
  asyncScanComplete = false;
  g_cachePartial = true;
}

void processScannedLine(String line, int32_t lineStartPos) {
  line.replace("\r", "");
  String trimmed = line;
  trimmed.trim();

  if (!asyncScanFoundIntro && isChapterTitleLine(trimmed)) {
    asyncScanFoundIntro = true;
    asyncScanIntroLine = asyncScanLogicLine;
    g_introEndLine = asyncScanIntroLine;
    g_hasIntro = true;
  }

  if (isChapterTitleLine(trimmed) && asyncScanChapterCount < 131072) {
    int32_t rec[4];
    rec[0] = asyncScanScreenLines / readerLinesPerPage();
    rec[1] = lineStartPos;
    rec[2] = asyncScanScreenLines;
    rec[3] = asyncScanLogicLine;
    asyncScanCacheFile.write((const uint8_t *)rec, sizeof(rec));
    asyncScanChapterCount++;
    chapterTotal = chapterCount = asyncScanChapterCount;
  }

  int maxChars = asyncScanFoundIntro ? READER_BODY_CHARS : READER_INTRO_CHARS;
  asyncScanScreenLines += wrappedScreenLines(line, maxChars);
  asyncScanLogicLine++;
}

void scanBookBatch() {
  if (!asyncScanRunning) return;
  if (!asyncScanFile || !asyncScanCacheFile) {
    Serial.printf("[SCAN] active handle lost file=%s page=%d; fall back to first page\\n",
                  currentFileName.c_str(), currentPage + 1);
    stopAsyncScan();
    currentPage = 0;
    readerWaitingForScan = false;
    needRefresh = true;
    return;
  }

  uint8_t scanBuffer[ASYNC_SCAN_BYTES_PER_LOOP];
  int availableBytes = asyncScanFile.available();
  size_t want = (availableBytes > 0) ? (size_t)min((int)ASYNC_SCAN_BYTES_PER_LOOP, availableBytes) : 0;
  int got = (want > 0) ? asyncScanFile.read(scanBuffer, want) : 0;
  if (got < 0) got = 0;

  int32_t batchStartPos = asyncScanFile.position() - got;
  int oldChapterCount = asyncScanChapterCount;
  int oldIntroLine = g_introEndLine;

  for (int i = 0; i < got; i++) {
    uint8_t c = scanBuffer[i];
    if (c == '\n') {
      processScannedLine(asyncScanLineBuffer, asyncScanLineStartPos);
      asyncScanLineBuffer = "";
      asyncScanLineStartPos = batchStartPos + i + 1;
      asyncScanFilePos = asyncScanLineStartPos;
    } else {
      asyncScanLineBuffer += (char)c;
    }
  }

  bool scanFinished = (!asyncScanFile.available());
  if (scanFinished && asyncScanLineBuffer.length() > 0) {
    processScannedLine(asyncScanLineBuffer, asyncScanLineStartPos);
    asyncScanLineBuffer = "";
    asyncScanFilePos = asyncScanFile.size();
  }
  if (scanFinished) asyncScanFilePos = asyncScanFile.size();

  bool chapterCountChanged = (asyncScanChapterCount != oldChapterCount);
  asyncScanTotalLines = asyncScanScreenLines;
  totalPages = max(1, (asyncScanScreenLines + readerLinesPerPage() - 1) / readerLinesPerPage());

  if (readerWaitingForScan && currentMode == READER && !showingChapters && (long)(currentPage + 1) * readerLinesPerPage() <= asyncScanScreenLines) {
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
  if (oldIntroLine != g_introEndLine && currentMode == READER && !showingChapters) needRefresh = true;

  asyncScanCheckpointBatches++;
  if (asyncScanCheckpointBatches >= 8 || scanFinished) {
    writeScanHeader(asyncScanCacheFile, scanFinished);
    asyncScanCacheFile.seek(g_cacheHeaderLen + (long)asyncScanChapterCount * 16);
    asyncScanCheckpointBatches = 0;
  }

  if (scanFinished) {
    asyncScanFile.close();
    asyncScanCacheFile.close();
    asyncScanRunning = false;
    asyncScanComplete = true;
    g_cachePartial = false;
    chapterTotal = chapterCount = asyncScanChapterCount;
    totalPages = max(1, (asyncScanScreenLines + readerLinesPerPage() - 1) / readerLinesPerPage());
    winCount = 0;
    winStart = 0;
    loadSparseIndex();

    // A saved bookmark can point past the end if the text file was replaced,
    // shortened, or its line wrapping changed. Never leave the reader on a
    // page that cannot contain text.
    if (currentMode == READER && !showingChapters && currentPage >= totalPages) {
      Serial.printf("[READER CLAMP] requestedPage=%d totalPages=%d file=%s\n",
                    currentPage + 1, totalPages, currentFileName.c_str());
      currentPage = totalPages - 1;
      readerWaitingForScan = false;
      needRefresh = true;
    }
    if (showingChapters) needRefresh = true;
  }
}

// ==================== 界面显示 ====================
void displayFileList() {
  const int w = display.width(), h = display.height();
  // 无卡片边框的图标式书架：两列、三行，图标在左、名称在右。
  const int cols = 2;
  const int rows = 3;
  const int marginX = 8;
  const int startY = 29;
  const int gapX = 8;
  const int rowH = (h - startY - 3) / rows;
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
    if (currentPath == "/") titleStr = "知识的海洋";
    else if (currentPath == "@systemfolders") titleStr = "系统文件夹";
    else {
      bool hasBook = false;
      for (int i = 0; i < fileCount; ++i) {
        int sep = fileList[i].indexOf('|');
        String name = (sep >= 0) ? fileList[i].substring(0, sep) : fileList[i];
        if (name != ".." && !name.endsWith("/")) { hasBook = true; break; }
      }
      if (hasBook) titleStr = "我的书架";
      else {
        int lastSlash = currentPath.lastIndexOf('/');
        titleStr = currentPath.substring(lastSlash + 1);
      }
    }
    titleStr = safeTruncate(titleStr, 150);
    drawMainText(titleStr.c_str(), 6, 15);

    u8g2Fonts.setFont(FONT_TINY);
    const String tip = "长按MODE返回";
    u8g2Fonts.setCursor(w - u8g2Fonts.getUTF8Width(tip.c_str()) - 6, 18);
    u8g2Fonts.print(tip);
    display.drawFastHLine(0, 22, w, GxEPD_BLACK);

    if (fileCount == 0) {
      u8g2Fonts.setFont(FONT_MAIN);
      drawMainText("空空如也...", 12, 62);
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
        if (i == selectedFileIndex) display.fillRect(x, y + 3, 3, 24, GxEPD_BLACK);

        const uint8_t icon = classifyFileIcon(displayStr, fullPath, isDir);
        drawReaderIcon36(icon, x + 1, y + 0);

        const int textX = x + 50;
        const int maxW = cellW - 54;
        String lines[2] = { "", "" };
        int lineCount = 0, lineWidth = 0, offset = 0;
        while (offset < (int)displayStr.length() && lineCount < 2) {
          const unsigned char ch0 = (unsigned char)displayStr[offset];
          const int bytes = (ch0 < 0x80) ? 1 : ((ch0 & 0xE0) == 0xC0 ? 2 : ((ch0 & 0xF0) == 0xE0 ? 3 : 4));
          String ch = displayStr.substring(offset, min((int)displayStr.length(), offset + bytes));
          const int cw = u8g2Fonts.getUTF8Width(ch.c_str());
          if (lineWidth + cw > maxW) {
            if (lineCount == 1) lines[1] += "…";
            else { ++lineCount; lineWidth = 0; continue; }
            break;
          }
          lines[lineCount] += ch;
          lineWidth += cw;
          offset += bytes;
        }

        u8g2Fonts.setFont(FONT_TINY);
        const int firstBaseline = y + 12;
        for (int k = 0; k <= lineCount; ++k) {
          if (lines[k].length()) {
            u8g2Fonts.setCursor(textX, firstBaseline + k * 12);
            u8g2Fonts.print(lines[k]);
          }
        }
        // 每个项目之间只用淡化的短分隔线，避免形成方框视觉。
        if (row < rows - 1 && row * cols + col < endIndex - startIndex - cols)
          display.drawFastHLine(x + 5, y + rowH - 1, cellW - 10, GxEPD_BLACK);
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
  } else if (displaySettingsCategory == 3) {
    displaySavePrompt = true;
    displaySavePromptChoice = 0;
  }
  needRefresh = true;
}

static void moveDisplaySettingsSelection(int direction) {
  if (displaySavePrompt) {
    displaySavePromptChoice = (displaySavePromptChoice + 1) % 2;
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
    displaySettingsCategory = (uint8_t)((displaySettingsCategory + 4 +
        (direction < 0 ? 3 : 1)) % 4);
  }
  needRefresh = true;
}

void displayDisplaySettings() {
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
    drawMainText(title, 6, 17);
    u8g2Fonts.setFont(FONT_TINY);
    const char* hintTop = "MODE进入/确认";
    u8g2Fonts.setCursor(w - u8g2Fonts.getUTF8Width(hintTop) - 5, 17);
    u8g2Fonts.print(hintTop);
    display.drawFastHLine(0, 25, w, GxEPD_BLACK);
    display.drawFastVLine(dividerX, 29, h - 31, GxEPD_BLACK);

    const char* categories[4] = {"屏幕型号", "刷新方式", "屏幕信息", "更换屏幕"};
    // Avoid reverse-video Chinese glyphs: the EPF2 renderer is monochrome
    // black-on-white. Mark the active row with a larger solid bar instead.
    u8g2Fonts.setFont(FONT_MAIN);
    for (uint8_t i = 0; i < 4; ++i) {
      const int y = 43 + i * 21;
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
      u8g2Fonts.setCursor(rightX, 42);
      u8g2Fonts.print("屏幕型号");
      u8g2Fonts.setCursor(driverX, 42);
      u8g2Fonts.print("驱动");
      String panel = relation ? String(relation->panelDisplayName) : String("未识别");
      panel.replace("英寸", " 英寸");
      panel = fitUiText(panel, colW);
      String driver = relation ? String(relation->driverDisplayName) : String("未知");
      driver = fitUiText(driver, w - driverX - 5);
      u8g2Fonts.setFont(FONT_SMALL);
      u8g2Fonts.setCursor(rightX, 66);
      u8g2Fonts.print(panel);
      u8g2Fonts.setCursor(driverX, 66);
      u8g2Fonts.print(driver);
      u8g2Fonts.setFont(FONT_TINY);
      u8g2Fonts.setCursor(rightX, 105);
      u8g2Fonts.print("MODE：更改型号与驱动");
    } else if (displaySettingsCategory == 1) {
      u8g2Fonts.setCursor(rightX, 42);
      u8g2Fonts.print("当前刷新策略");
      String refresh = displayRefreshLabel(pendingDisplayRefresh, partialAllowed);
      refresh = fitUiText(refresh, w - rightX - 5);
      u8g2Fonts.setFont(FONT_SMALL);
      u8g2Fonts.setCursor(rightX, 64);
      u8g2Fonts.print(refresh);
      u8g2Fonts.setFont(FONT_TINY);
      u8g2Fonts.setCursor(rightX, 88);
      u8g2Fonts.print(partialAllowed ? "该组合允许局部刷新" : "该组合仅允许全屏刷新");
      u8g2Fonts.setCursor(rightX, 107);
      u8g2Fonts.print("MODE：选择刷新策略");
    } else if (displaySettingsCategory == 2) {
      u8g2Fonts.setCursor(rightX, 42);
      u8g2Fonts.print("当前配置");
      String panel = relation ? String(relation->panelDisplayName) : String("未知屏幕");
      panel.replace("英寸", " 英寸");
      panel = fitUiText(panel, w - rightX - 5);
      u8g2Fonts.setFont(FONT_SMALL);
      u8g2Fonts.setCursor(rightX, 61);
      u8g2Fonts.print(panel);
      u8g2Fonts.setFont(FONT_TINY);
      String driver = relation ? String("驱动：") + relation->driverDisplayName : String("驱动：未知");
      driver = fitUiText(driver, w - rightX - 5);
      u8g2Fonts.setCursor(rightX, 81);
      u8g2Fonts.print(driver);
      u8g2Fonts.setCursor(rightX, 99);
      u8g2Fonts.print(partialAllowed ? "刷新能力：支持局刷" : "刷新能力：全刷");
    } else {
      u8g2Fonts.setCursor(rightX, 42);
      u8g2Fonts.print("更换电子纸");
      u8g2Fonts.setFont(FONT_SMALL);
      u8g2Fonts.setCursor(rightX, 64);
      u8g2Fonts.print("保存后关闭电源");
      u8g2Fonts.setFont(FONT_TINY);
      u8g2Fonts.setCursor(rightX, 84);
      u8g2Fonts.print("断开 USB 和外部供电");
      u8g2Fonts.setCursor(rightX, 103);
      u8g2Fonts.print("MODE：确认更换流程");
    }

    if (displaySettingsPopup == 1 || displaySettingsPopup == 2) {
      const int boxX = 6, boxY = 5, boxW = w - 12, boxH = h - 10;
      display.fillRect(boxX, boxY, boxW, boxH, GxEPD_WHITE);
      display.drawRect(boxX, boxY, boxW, boxH, GxEPD_BLACK);
      u8g2Fonts.setFont(FONT_SMALL);
      const char* popupTitle = displaySettingsPopup == 1 ? "选择屏幕型号与驱动" : "选择刷新方式";
      u8g2Fonts.setCursor((w - u8g2Fonts.getUTF8Width(popupTitle)) / 2, 20);
      u8g2Fonts.print(popupTitle);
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
        u8g2Fonts.setFont(FONT_TINY);
        u8g2Fonts.setCursor(innerX, 36);
        u8g2Fonts.print("屏幕型号");
        u8g2Fonts.setCursor(driverX, 36);
        u8g2Fonts.print("驱动");
        u8g2Fonts.setFont(FONT_SMALL);
        for (uint8_t row = 0; row < 3 && displayPopupScroll + row < count; ++row) {
          const uint8_t idx = displayPopupScroll + row;
          const int y = 56 + row * 21;
          if (idx == displayPopupSelected)
            display.drawRect(boxX + 4, y - 14, boxW - 8, 19, GxEPD_BLACK);
          String panel = items[idx]->panelDisplayName;
          panel.replace("英寸", " 英寸");
          panel = fitUiText(panel, panelW);
          String driver = String(items[idx]->driverDisplayName);
          driver = fitUiText(driver, innerW - panelW - gap);
          u8g2Fonts.setCursor(innerX, y);
          u8g2Fonts.print(panel);
          u8g2Fonts.setCursor(driverX, y);
          u8g2Fonts.print(driver);
        }
        u8g2Fonts.setFont(FONT_TINY);
        u8g2Fonts.setCursor(boxX + 10, h - 12);
        u8g2Fonts.print("UP/DOWN滚动  MODE确认");
      } else {
        const char* refreshLabels[3] = {"自动（按屏幕能力）", "优先局刷", "强制全刷"};
        const uint8_t count = partialAllowed ? 3 : 2;
        for (uint8_t row = 0; row < count; ++row) {
          const uint8_t mode = partialAllowed ? row : (row == 0 ? 0 : 2);
          const int y = 48 + row * 24;
          if (row == displayPopupSelected) display.drawRect(boxX + 4, y - 14, boxW - 8, 21, GxEPD_BLACK);
          String label = refreshLabels[mode];
          label = fitUiText(label, w - 28);
          u8g2Fonts.setCursor(boxX + 12, y);
          u8g2Fonts.print(label);
        }
        u8g2Fonts.setCursor(boxX + 10, h - 12);
        u8g2Fonts.print(partialAllowed ? "UP/DOWN选择  MODE确认" : "此屏幕组合不支持局刷");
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
      u8g2Fonts.setFont(FONT_SMALL);
      const char* promptTitle = "保存设置并更换屏幕？";
      u8g2Fonts.setCursor(centerX - (int)u8g2Fonts.getUTF8Width(promptTitle) / 2, dialogY + 23);
      u8g2Fonts.print(promptTitle);
      const char* cancelText = displaySavePromptChoice == 0 ? "> 取消" : "  取消";
      u8g2Fonts.setCursor(centerX - (int)u8g2Fonts.getUTF8Width(cancelText) / 2, dialogY + 49);
      u8g2Fonts.print(cancelText);
      const char* saveText = displaySavePromptChoice == 1 ? "> 保存并断电更换" : "  保存并断电更换";
      u8g2Fonts.setCursor(centerX - (int)u8g2Fonts.getUTF8Width(saveText) / 2, dialogY + 72);
      u8g2Fonts.print(saveText);
      u8g2Fonts.setFont(FONT_TINY);
      const char* hintLine = "UP/DOWN选择 MODE确认";
      u8g2Fonts.setCursor(centerX - (int)u8g2Fonts.getUTF8Width(hintLine) / 2, dialogY + 94);
      u8g2Fonts.print(hintLine);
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
    u8g2Fonts.setFont(FONT_TINY);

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
      const int textWidth = (int)u8g2Fonts.getUTF8Width(noticeLines[i]);
      const int x = (w - textWidth) / 2;
      const int y = firstBaseline + (int)i * lineSpacing;
      u8g2Fonts.setCursor(x, y);
      u8g2Fonts.print(noticeLines[i]);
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
  cfg.begin(DISPLAY_CONFIG_NAMESPACE,false);
  cfg.putUChar("cfgver",DISPLAY_CONFIG_VERSION);
  size_t pw=cfg.putUShort("panel",panelId);
  size_t dw=cfg.putUShort("driver",driverId);
  cfg.putUChar("model",pairToLegacyDisplayModel(panelId,driverId)); // legacy fallback
  size_t rw=cfg.putUChar("refresh",pendingDisplayRefresh);
  uint16_t sp=cfg.getUShort("panel",0xFFFF), sd=cfg.getUShort("driver",0xFFFF);
  uint8_t sr=cfg.getUChar("refresh",0xFF);
  cfg.end();
  Serial.printf("[DISPLAY CFG] panel=%04X(%uB) driver=%04X(%uB) refresh=%u(%uB) readback=%04X/%04X/%u\n",
                panelId,(unsigned)pw,driverId,(unsigned)dw,pendingDisplayRefresh,(unsigned)rw,sp,sd,sr);
  if(sp!=panelId||sd!=driverId||sr!=pendingDisplayRefresh) {
    Serial.println("[DISPLAY CFG] SAVE VERIFY FAILED; replacement cancelled");
    displaySavePrompt=false; needRefresh=true; return;
  }
  Serial.println("[DISPLAY CFG] stable pair saved; showing panel replacement notice");
  showDisplayChangeNotice();
}
void displayReaderContent() {
  readerContentEmpty = false;
  if (!txtFile || !sdCardAvailable) {
    Serial.printf("[READER BLOCKED] valid=%d sd=%d mode=%d path=%s\n",
                  (bool)txtFile ? 1 : 0, sdCardAvailable ? 1 : 0,
                  (int)currentMode, currentFileName.c_str());
    return;
  }
  Serial.printf("[READER BEGIN] path=%s size=%lu pos=%lu available=%d page=%d cache=%d scan=%d\n",
                currentFileName.c_str(), (unsigned long)txtFile.size(),
                (unsigned long)txtFile.position(), txtFile.available(),
                currentPage + 1, asyncScanComplete ? 1 : 0,
                asyncScanRunning ? 1 : 0);

  // Also guard completed-cache opens, where no background scan will run to
  // correct an out-of-range bookmark.
  if (asyncScanComplete && totalPages > 0 && currentPage >= totalPages) {
    Serial.printf("[READER CLAMP] cachedPage=%d totalPages=%d file=%s\n",
                  currentPage + 1, totalPages, currentFileName.c_str());
    currentPage = totalPages - 1;
  }

  int w = display.width();
  int h = display.height();
  int lineHeight = 18;
  int topMargin = 0;
  int bodyChars = readerCharsPerLine();
  int bodyLeft = 8;
  int introChars = readerIntroCharsPerLine();
  int introLeft = 8;
  int linesPerPage = readerLinesPerPage();

  if (currentPage > 0 && asyncScanRunning && (long)(currentPage + 1) * linesPerPage > asyncScanScreenLines) {
    readerWaitingForScan = true;
    beginDisplayRefresh();
    display.firstPage();
    do {
      display.fillScreen(GxEPD_WHITE);
      u8g2Fonts.begin(display);
      u8g2Fonts.setFont(FONT_MAIN);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      drawMainText("正在扫描目标页...", 18, 45);
      u8g2Fonts.setFont(FONT_SMALL);
      u8g2Fonts.setCursor(18, 75);
      u8g2Fonts.print("目标：第 ");
      u8g2Fonts.print(currentPage + 1);
      u8g2Fonts.print(" 页");
      u8g2Fonts.setCursor(18, 98);
      u8g2Fonts.print("已扫描：第 ");
      u8g2Fonts.print(asyncScanScreenLines / linesPerPage + 1);
      u8g2Fonts.print(" 页");
    } while (display.nextPage());
    endDisplayRefresh();
    txtFile.seek(0);
    waitRefresh();
    return;
  }
  readerWaitingForScan = false;

  int skipScreenLines = 0;
  int drawnLines = 0;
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
      int lo = 0;
      int hi = chapterTotal - 1;
      int bestIdx = 0;
      while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (getChapterScreenLine(mid) <= currentPage * linesPerPage && getChapterPos(mid) > 0) {
          bestIdx = mid;
          lo = mid + 1;
        } else {
          hi = mid - 1;
        }
      }
      int cpos = getChapterPos(bestIdx);
      int cScreenLine = getChapterScreenLine(bestIdx);
      if (cpos > 0) {
        jumpPos = cpos;
        skipScreenLines = max(0, currentPage * linesPerPage - cScreenLine);
        isBodyFromChapterIndex = true;
      }
    }
  }

  // Chapter-cache offsets are only trustworthy when they still point to
  // a chapter heading in the current text file. Files can be replaced while
  // keeping the same byte size, so size-only cache validation is insufficient.
  if (jumpPos >= 0) {
    const uint32_t savedPosition = txtFile.position();
    bool validJump = txtFile.seek((uint32_t)jumpPos);
    String probeLine;
    if (validJump) {
      probeLine = txtFile.readStringUntil('\n');
      probeLine.replace("\r", "");
      validJump = isChapterTitleLine(probeLine);
    }
    txtFile.seek(savedPosition);
    if (!validJump) {
      Serial.printf("[READER INDEX] stale chapter offset=%d page=%d; fallback to linear read\n",
                    jumpPos, currentPage + 1);
      jumpPos = -1;
      skipScreenLines = currentPage * linesPerPage;
      isBodyFromJump = false;
      isBodyFromChapterIndex = false;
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

  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.begin(display);
    u8g2Fonts.setFont(FONT_READER);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    int y = topMargin;
    int globalScreenLine = 0;
    drawnLines = 0;
    if (jumpPos >= 0) txtFile.seek(jumpPos);
    else skipBOM(txtFile);

    int logicLineNum = 0;
    bool isBodyMode = (isBodyFromJump || isBodyFromChapterIndex);
    int loopCounter = 0;

    // A cached offset may pass its heading check but still fail on the actual
    // read pass (for example after an SD I/O error). Fall back to a linear
    // read from the beginning instead of rendering an empty page.
    bool pageSeekOk = true;
    if (jumpPos >= 0) {
      pageSeekOk = txtFile.seek((uint32_t)jumpPos);
      if (!pageSeekOk) {
        Serial.printf("[READER SEEK] chapter offset failed=%d page=%d; fallback to linear read\\n",
                      jumpPos, currentPage + 1);
        jumpPos = -1;
        skipScreenLines = currentPage * linesPerPage;
        isBodyFromJump = false;
        isBodyFromChapterIndex = false;
        isBodyMode = false;
        logicLineNum = 0;
        skipBOM(txtFile);
      }
    } else {
      skipBOM(txtFile);
    }
    Serial.printf("[READER READ] before pos=%lu available=%d skip=%d linesPerPage=%d\n",
                  (unsigned long)txtFile.position(), txtFile.available(),
                  skipScreenLines, linesPerPage);
    while (txtFile.available() && drawnLines < linesPerPage) {
      loopCounter++;
      if (loopCounter % 100 == 0) {
        yield();
        delay(1);
      }

      String rawLine = txtFile.readStringUntil('\n');
      rawLine.replace("\r", "");
      if (isBodyFromJump || isBodyFromChapterIndex) isBodyMode = true;
      else if (g_hasIntro && logicLineNum >= g_introEndLine) isBodyMode = true;

      int maxChars = isBodyMode ? bodyChars : introChars;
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

      int charCount = 0, lineStart = 0, i = 0, len = rawLine.length();
      while (i < len) {
        unsigned char c = rawLine[i];
        int charBytes = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
        if (i + charBytes > len) break;
        if (charCount + 1 > maxChars) {
          String sub = rawLine.substring(lineStart, i);
          globalScreenLine++;
          if (globalScreenLine > skipScreenLines && drawnLines < linesPerPage) {
            if (wqyEpf2.ready()) wqyEpf2.drawUtf8(display, u8g2Fonts, sub.c_str(), leftMargin, y + 16);
            else {
              u8g2Fonts.setCursor(leftMargin, y + 16);
              u8g2Fonts.print(sub);
            }
            y += lineHeight;
            drawnLines++;
          }
          charCount = 0;
          lineStart = i;
        } else {
          charCount++;
          i += charBytes;
        }
      }

      if (lineStart < len) {
        String sub = rawLine.substring(lineStart);
        globalScreenLine++;
        if (globalScreenLine > skipScreenLines && drawnLines < linesPerPage) {
          if (wqyEpf2.ready()) wqyEpf2.drawUtf8(display, u8g2Fonts, sub.c_str(), leftMargin, y + 16);
          else {
            u8g2Fonts.setCursor(leftMargin, y + 16);
            u8g2Fonts.print(sub);
          }
          y += lineHeight;
          drawnLines++;
        }
      }
      logicLineNum++;
    }

    if (drawnLines == 0) {
      readerContentEmpty = true;
      Serial.printf("[READER EMPTY] file=%s size=%lu page=%d pos=%lu available=%d scan=%d lines=%ld\\n",
                    currentFileName.c_str(), (unsigned long)txtFile.size(),
                    currentPage + 1, (unsigned long)txtFile.position(),
                    txtFile.available(), asyncScanRunning ? 1 : 0,
                    (long)asyncScanScreenLines);
      drawMainText("到底了，请按UP键返回", 10, 30);
    }

    int percent;
    if (totalPages > 0) percent = (currentPage + 1) * 100 / totalPages;
    else percent = 0;
    if (percent > 100) percent = 100;
    if (percent < 0) percent = 0;

    String percentStr = asyncScanRunning ? "~" + String(percent) + "%" : String(percent) + "%";
    u8g2Fonts.setFont(FONT_TINY);
    int pw = u8g2Fonts.getUTF8Width(percentStr.c_str());
    u8g2Fonts.setCursor(w - pw - 1, h - 3);
    u8g2Fonts.print(percentStr);
  } while (display.nextPage());

  endDisplayRefresh();
  Serial.printf("[READER END] path=%s drawn=%d finalPos=%lu available=%d\n",
                currentFileName.c_str(), drawnLines,
                (unsigned long)txtFile.position(), txtFile.available());
  txtFile.seek(0);
  waitRefresh();
}

void displayChapterList() {
  int w = display.width();
  if (selectedChapterIndex < 0) selectedChapterIndex = 0;
  if (chapterTotal > 0 && selectedChapterIndex >= chapterTotal) selectedChapterIndex = chapterTotal - 1;

  const int headerH = 20;
  const int firstItemY = 38;
  const int lineH = 18;
  const int maxDisplay = max(1, min(5, (display.height() - 8 - firstItemY) / lineH + 1));
  int startIndex = (g_chapterListStartIndex >= 0) ? g_chapterListStartIndex : selectedChapterIndex - (maxDisplay / 2);
  if (startIndex < 0) startIndex = 0;
  if (startIndex + maxDisplay > chapterTotal) startIndex = max(0, chapterTotal - maxDisplay);
  if (selectedChapterIndex < startIndex) startIndex = selectedChapterIndex;
  else if (selectedChapterIndex >= startIndex + maxDisplay) startIndex = selectedChapterIndex - maxDisplay + 1;
  g_chapterListStartIndex = startIndex;
  int endIndex = min(startIndex + maxDisplay, chapterTotal);

  u8g2Fonts.begin(display);
  u8g2Fonts.setFont(FONT_MAIN);
  String titleBuf[5];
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
    String chapterHeader = asyncScanRunning ? ("目录  扫描中 " + String(chapterTotal) + "章") : "目录";
    drawMainText(chapterHeader.c_str(), 10, headerH);

    if (chapterTotal == 0) {
      drawMainText(asyncScanRunning ? "正在扫描章节..." : "未检测到章节", 10, firstItemY);
    } else {
      for (int i = startIndex; i < endIndex; i++) {
        int y = firstItemY + (i - startIndex) * lineH;
        String chapterLabel = String(i == selectedChapterIndex ? "> " : "  ") +
                              titleBuf[i - startIndex];
        drawMainText(chapterLabel.c_str(), 10, y);
      }
    }
  } while (display.nextPage());
  endDisplayRefresh();
  waitRefresh();
}

void displayAskContinue() {
  int w = display.width(), h = display.height();
  int cardX = 20, cardY = 10, cardW = w - 40, cardH = h - 20;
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

    int titleW = measureMainText(titleStr);
    drawMainText(titleStr, (w - titleW) / 2, cardY + 22);

    int infoW = measureMainText(infoStr);
    drawMainText(infoStr, (w - infoW) / 2, cardY + 46);

    int optY = cardY + 68;
    const char* continueLabel = continueChoice == 0 ? "> 继续" : "  继续";
    const char* homeLabel = continueChoice == 1 ? "> 首页" : "  首页";
    int textW0 = measureMainText(continueLabel);
    int textW1 = measureMainText(homeLabel);
    int x0 = w / 2 - 55 - textW0 / 2;
    int x1 = w / 2 + 55 - textW1 / 2;
    drawMainText(continueLabel, x0, optY);
    drawMainText(homeLabel, x1, optY);

    char tipStr[] = "长按取消";
    int tipW = u8g2Fonts.getUTF8Width(tipStr);
    u8g2Fonts.setCursor((w - tipW) / 2, cardY + cardH - 8);
    u8g2Fonts.print(tipStr);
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
  if (header != "EPAPER_COMPAT_V1") {
    Serial.println("[EPAPER SD] rejected: unsupported header/schema");
    f.close(); return;
  }
  uint8_t accepted = 0;
  while (f.available() && accepted < 8) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length() || line[0] == '#') continue;
    String fields[5];
    uint8_t field = 0;
    int start = 0;
    uint8_t separatorCount = 0;
    for (int i = 0; i < line.length(); ++i)
      if (line[i] == ';') ++separatorCount;
    if (separatorCount != 4) continue;
    while (field < 5) {
      int sep = line.indexOf(';', start);
      if (sep < 0) { fields[field++] = line.substring(start); break; }
      fields[field++] = line.substring(start, sep);
      start = sep + 1;
    }
    if (field != 5) continue;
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
    if (registerExternalEpaperRelation(panelId, driverId, fields[2].c_str(), color)) {
      ++accepted;
      Serial.printf("[EPAPER SD] registered panel=%04X driver=%04X color=%s (FULL ONLY)\n",
                    panelId, driverId, fields[3].c_str());
    }
  }
  f.close();
  Serial.printf("[EPAPER SD] accepted %u external relation(s)\n", accepted);
}

void initSDCard() {
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  delay(50);
  if (SD.begin(SD_CS)) {
    sdCardAvailable = true;
    loadSdEpaperCompatibility();
    wqyEpf2.begin("/fonts/U8G2_WQY_GB2312_16px.epf");
    if (!wqyEpf2.ready()) wqyEpf2.begin("/U8G2_WQY_GB2312_16px.epf");
  }
}

// 这些目录由固件内部使用，不作为书架入口显示；目录内容仍由固件正常读写。
static bool isInternalRootDirectory(const String &name) {
  String normalized = name;
  normalized.toLowerCase();
  return normalized == "fonts" || normalized == "index" ||
         normalized == "system" || normalized == "epaper";
}

void scanFilesInDirectory(String path) {
  fileCount = 0;

  // 系统目录集中放在一个入口中，避免占据书架首页，同时仍可从设备上直接查找。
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
      {"屏幕配置/", "/epaper"}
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
          (path == "/" && entry.isDirectory() && isInternalRootDirectory(name))) {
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
  if (path == "/" && fileCount < MAX_FILES + 2) {
    fileList[fileCount++] = "系统文件夹/|@systemfolders";
  }
  if (path == "/" && fileCount < MAX_FILES + 2) {
    fileList[fileCount++] = "屏幕设置|@displaycfg";
  }
  selectedFileIndex = 0;
}

void openSelectedFile() {
  if (fileCount == 0) return;
  String entry = fileList[selectedFileIndex];
  int sep = entry.indexOf('|');
  String displayName = (sep != -1) ? entry.substring(0, sep) : entry;
  String fullPath = (sep != -1) ? entry.substring(sep + 1) : "";
  Serial.printf("[OPEN] selected=%d count=%d path=%s name=%s target=%s\\n",
                selectedFileIndex, fileCount, currentPath.c_str(),
                displayName.c_str(), fullPath.c_str());

  if (fullPath == "@systemfolders") {
    currentPath = "@systemfolders";
    scanFilesInDirectory(currentPath);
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
    displayModeClickPending = false;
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
    stopAsyncScan();
    if (currentPath == "/") return;
    int lastSlash = currentPath.lastIndexOf('/');
    currentPath = (lastSlash <= 0) ? "/" : currentPath.substring(0, lastSlash);
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    return;
  }
  stopAsyncScan();
  // 系统文件夹可能尚未由固件创建（例如首次放入字体前），进入时按需创建。
  if (currentPath == "@systemfolders" && !SD.exists(fullPath)) {
    if (!SD.mkdir(fullPath)) return;
  }
  File file = SD.open(fullPath);
  if (!file) {
    Serial.printf("[OPEN FAIL] path=%s sd=%d count=%d selected=%d\n",
                  fullPath.c_str(), sdCardAvailable ? 1 : 0,
                  fileCount, selectedFileIndex);
    return;
  }
  Serial.printf("[OPEN HANDLE] path=%s dir=%d size=%lu pos=%lu available=%d\n",
                fullPath.c_str(), file.isDirectory() ? 1 : 0,
                (unsigned long)file.size(), (unsigned long)file.position(),
                file.available());
  if (file.isDirectory()) {
    file.close();
    currentPath = fullPath;
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    return;
  }

  if (txtFile) txtFile.close();
  txtFile = file;
  currentFileName = fullPath;
  Serial.printf("[OPEN READY] path=%s valid=%d size=%lu pos=%lu available=%d\n",
                currentFileName.c_str(), (bool)txtFile ? 1 : 0,
                (unsigned long)txtFile.size(), (unsigned long)txtFile.position(),
                txtFile.available());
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

  currentPage = 0;
  readerJumpOffset = -1;
  chapterRefresh = false;
  askContinueReading = false;
  continueChoice = 0;
  savedBookmarkPage = 0;
  popupDrawn = false;
  popupNeedsFullRefresh = true;
  String bookmark = loadBookmark();
  int markSep = bookmark.lastIndexOf('#');
  if (markSep > 0 && bookmark.substring(0, markSep) == currentFileName) {
    int markPage = bookmark.substring(markSep + 1).toInt();
    if (markPage > 0) {
      savedBookmarkPage = markPage;
      askContinueReading = true;
      popupStartTime = millis();
    }
  }

  currentMode = READER;
  setCpuFrequencyMhz(80);
  txtFile.seek(0);
  loadChapterCache(currentFileName);
  if (!asyncScanComplete) startAsyncScan();

  if (!askContinueReading) REQUEST_FULL_REFRESH();
}

void handleModeLongPress() {
  if (showingChapters) {
    showingChapters = false;
    REQUEST_FULL_REFRESH();
    startAsyncScan();
  } else if (currentMode == READER) {
    // 空白阅读页没有可供定位的章节；长按 MODE 在此状态直接返回书架，
    // 避免用户被带入章节目录后仍无法退出空白页。
    if (readerContentEmpty || !txtFile) {
      stopAsyncScan();
      showingChapters = false;
      readerWaitingForScan = false;
      askContinueReading = false;
      currentMode = FILE_LIST;
      setCpuFrequencyMhz(160);
      currentPath = "/";
      selectedFileIndex = 0;
      scanFilesInDirectory(currentPath);
      REQUEST_FULL_REFRESH();
      Serial.println("[NAV] long-press from empty reader; returned to root shelf");
      return;
    }
    int currentChapter = 0;
    for (int i = 0; i < chapterTotal; i++) {
      if (getChapterScreenLine(i) <= currentPage * readerLinesPerPage()) currentChapter = i;
      else break;
    }
    selectedChapterIndex = currentChapter;
    g_chapterListStartIndex = -1;
    showingChapters = true;
    REQUEST_FULL_REFRESH();
  } else if (currentMode == FILE_LIST) {
    // 书架页的提示始终是“长按MODE返回”。无论当前在根目录、
    // 子目录还是空列表，都重新回到根目录并重新扫描，避免空列表
    // 状态下长按没有任何反馈、只能重启恢复。
    stopAsyncScan();
    currentPath = "/";
    selectedFileIndex = 0;
    scanFilesInDirectory(currentPath);
    REQUEST_FULL_REFRESH();
    Serial.printf("[NAV] long-press return to root; entries=%d\\n", fileCount);
  }
}

void confirmContinuePopup(bool longPress) {
  suppressPopupModePress = true;
  askContinueReading = false;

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
  if (key == 1) {
    selectedChapterIndex -= repeatCount;
    if (selectedChapterIndex < 0) selectedChapterIndex = 0;
  } else {
    selectedChapterIndex += repeatCount;
    if (selectedChapterIndex >= chapterTotal) selectedChapterIndex = chapterTotal - 1;
  }
  g_chapterListStartIndex = -1;
  REQUEST_FULL_REFRESH();
}


void processKeyEvent(const KeyEvent &event) {
  if (displayChangeNotice) return; // 保存成功后的提示画面保持不变，等待用户断电更换屏幕后重新上电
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

  const uint32_t debounceMs =
    (event.key == 0) ? MODE_DEBOUNCE_MS : OTHER_KEY_DEBOUNCE_MS;

  if (track->lastEdgeAt != 0 && (uint32_t)(event.timeMs - track->lastEdgeAt) < debounceMs) return;

  track->lastEdgeAt = event.timeMs;

  Serial.printf(
    "[KEY ACCEPT] key=%u level=%s time=%lu refresh=%u\n",
    event.key,
    event.level == LOW ? "DOWN" : "UP",
    (unsigned long)event.timeMs,
    event.duringRefresh);

  if (event.level == LOW) {
    track->down = true;
    track->downAt = event.timeMs;
    track->repeatCount = 0;
    lastActivityTime = event.timeMs;

    if (isLowPower) {
      isLowPower = false;
      setCpuFrequencyMhz(160);
    }

    if (askContinueReading) popupStartTime = event.timeMs;
    return;
  }

  if (!track->down) return;

  track->down = false;
  uint32_t heldMs = (uint32_t)(event.timeMs - track->downAt);

  const uint32_t minPressMs =
    (event.key == 0) ? MODE_MIN_PRESS_MS : OTHER_MIN_PRESS_MS;

  if (heldMs < minPressMs) return;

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
      confirmContinuePopup(heldMs >= 800);
    }
    return;
  }

  // 屏幕设置：左侧分类导航；MODE打开右侧细项弹窗/确认，长按保存更换。
  if (displaySettingsMode) {
    if (event.key == 0) {
      if (heldMs >= 800) {
        displayModeClickPending = false;
        displaySettingsPopup = 0;
        if (!displaySavePrompt) {
          displaySavePrompt = true;
          displaySavePromptChoice = 0;
          needRefresh = true;
        }
      } else if (displaySavePrompt) {
        if (displaySavePromptChoice == 1) saveDisplaySettingsAndPrepareReplacement();
        else { displaySavePrompt = false; needRefresh = true; }
      } else if (displayModeClickPending &&
                 (uint32_t)(event.timeMs - displayModeClickAt) <= DISPLAY_MODE_DOUBLE_CLICK_MS) {
        displayModeClickPending = false;
        displaySavePrompt = false;
        displaySettingsPopup = 0;
        displaySettingsMode = false;
        needRefresh = true;
        Serial.println("[DISPLAY CFG] MODE double-click: exit settings without saving");
      } else {
        displayModeClickPending = true;
        displayModeClickAt = event.timeMs;
      }
    } else if (event.key == 1 || event.key == 2) {
      moveDisplaySettingsSelection(event.key == 1 ? -1 : 1);
    }
    return;
  }

  if (event.key == 0) {
    if (heldMs >= 800) {
      handleModeLongPress();
    } else {
      handleKey('M');
    }
    return;
  }

  // 目录长按处理
  if (showingChapters && heldMs > 500) {
    uint32_t targetRepeats = 1 + (heldMs - 500) / 100;
    if (targetRepeats > 100) targetRepeats = 100;

    if (targetRepeats > track->repeatCount) {
      uint16_t extra = (uint16_t)(targetRepeats - track->repeatCount);
      applyChapterHoldRepeat(event.key, extra);
      track->repeatCount = (uint16_t)targetRepeats;
    }
    return;
  }

  // 方向键正常处理
  int oldPage = currentPage;
  int oldChapter = selectedChapterIndex;

  handleKey(event.key == 1 ? 'U' : 'D');

  if (currentPage != oldPage || selectedChapterIndex != oldChapter) {
    Serial.printf(
      "[PAGE ACTION] key=%u held=%lu oldPage=%d newPage=%d oldChapter=%d newChapter=%d eventTime=%lu refresh=%u\n",
      event.key,
      (unsigned long)heldMs,
      oldPage + 1,
      currentPage + 1,
      oldChapter,
      selectedChapterIndex,
      (unsigned long)event.timeMs,
      event.duringRefresh);
  }
}

// 将新边沿放入稳定边沿缓存。
// 若新边沿与候选边沿相反，且两者间隔达到消抖时间，则确认前一个边沿。
void stageKeyEvent(const KeyEvent &event) {
  if (event.key > 2) return;

  PendingKeyEdge &pending = pendingKeyEdges[event.key];
  const uint32_t debounceMs =
    (event.key == 0) ? MODE_DEBOUNCE_MS : OTHER_KEY_DEBOUNCE_MS;

  if (!pending.valid) {
    pending.event = event;
    pending.valid = true;
    return;
  }

  // 相同电平不是新的状态变化，忽略重复记录。
  if (pending.event.level == event.level) return;

  const uint32_t gap = (uint32_t)(event.timeMs - pending.event.timeMs);

  // 前一个电平持续时间足够，先确认前一个边沿。
  // 时间不足则将其视为机械触点抖动，不提交前一个边沿。
  if (gap >= debounceMs) {
    processKeyEvent(pending.event);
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

    const uint32_t debounceMs =
      (i == 0) ? MODE_DEBOUNCE_MS : OTHER_KEY_DEBOUNCE_MS;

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
  if (displaySettingsMode && !displaySavePrompt && displayModeClickPending &&
      (uint32_t)(now - displayModeClickAt) >= DISPLAY_MODE_DOUBLE_CLICK_MS) {
    displayModeClickPending = false;
    displaySettingsSingleClick();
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

  if (showingChapters && upKeyTrack.down) {
    uint32_t heldMs = (uint32_t)(now - upKeyTrack.downAt);
    if (heldMs > 500) {
      uint32_t target = 1 + (heldMs - 500) / 100;
      if (target > 100) target = 100;
      if (target > upKeyTrack.repeatCount) {
        applyChapterHoldRepeat(1, (uint16_t)(target - upKeyTrack.repeatCount));
        upKeyTrack.repeatCount = (uint16_t)target;
      }
    }
  }
  if (showingChapters && downKeyTrack.down) {
    uint32_t heldMs = (uint32_t)(now - downKeyTrack.downAt);
    if (heldMs > 500) {
      uint32_t target = 1 + (heldMs - 500) / 100;
      if (target > 100) target = 100;
      if (target > downKeyTrack.repeatCount) {
        applyChapterHoldRepeat(2, (uint16_t)(target - downKeyTrack.repeatCount));
        downKeyTrack.repeatCount = (uint16_t)target;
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
      modeKeyTrack.repeatCount = 0;
    }

    if (digitalRead(KEY_UP) == HIGH) {
      upKeyTrack.down = false;
      upKeyTrack.repeatCount = 0;
    }

    if (digitalRead(KEY_DOWN) == HIGH) {
      downKeyTrack.down = false;
      downKeyTrack.repeatCount = 0;
    }
  }
}

void shortModePress() {
  switch (currentMode) {
    case FILE_LIST: openSelectedFile(); break;
    case READER:
      if (showingChapters) {
        showingChapters = false;
        REQUEST_FULL_REFRESH();
        startAsyncScan();
      } else {
        stopAsyncScan();
        saveBookmark();
        setCpuFrequencyMhz(160);
        currentMode = FILE_LIST;
        REQUEST_FULL_REFRESH();
      }
      break;
    default: break;
  }
}

void handleKey(char k) {
  if (displaySettingsMode) {
    // 设置页按键统一由 processKeyEvent() 处理，避免普通导航逻辑介入。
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
    switch (currentMode) {
      case FILE_LIST:
        if (displaySettingsMode) displayDisplaySettings();
        else displayFileList();
        break;
      case READER:
        if (showingChapters) displayChapterList();
        else displayReaderContent();
        break;
    }
    needRefresh = false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[DIAG BOOT] duliyedu diagnostic firmware started; serial=115200");

  // Match the original DevKitM GPIO8 idle configuration.
  pinMode(8, OUTPUT);
  digitalWrite(8, HIGH);

  pinMode(KEY_MODE, INPUT_PULLUP);
  pinMode(KEY_UP, INPUT_PULLUP);
  pinMode(KEY_DOWN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(KEY_MODE), onModeKeyChange, CHANGE);
  attachInterrupt(digitalPinToInterrupt(KEY_UP), onUpKeyChange, CHANGE);
  attachInterrupt(digitalPinToInterrupt(KEY_DOWN), onDownKeyChange, CHANGE);

  // SD must be mounted before resolving a persisted external panel ID.
  SPI.begin(EPD_SCK, EPD_MISO, EPD_MOSI, EPD_CS);
  initSDCard();

  uint8_t displayModel = DISPLAY_DEFAULT_MODEL;
  uint8_t displayRefresh = DISPLAY_DEFAULT_REFRESH;
  uint16_t displayPanelId = 0xFFFF, displayDriverId = 0xFFFF;
  Preferences displayPrefs;
  displayPrefs.begin(DISPLAY_CONFIG_NAMESPACE, false);
  displayRefresh = displayPrefs.getUChar("refresh", DISPLAY_DEFAULT_REFRESH);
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
    Serial.printf("[DISPLAY] unsupported pair %04X/%04X; fallback to T5D\\n",
                  displayPanelId, displayDriverId);
    displayPanelId = (uint16_t)EpaperPanelId::Weifeng290BlackWhite;
    displayDriverId = (uint16_t)EpaperDriverId::GxEPD2_290_T5D;
    display.configureRelation((EpaperPanelId)displayPanelId,
                              (EpaperDriverId)displayDriverId,
                              DISPLAY_REFRESH_AUTO);
  }
  Serial.printf("[DISPLAY] pair=%04X/%04X model=%u selected=%s refreshMode=%u\\n",
                displayPanelId, displayDriverId, displayModel,
                display.profileName(), display.refreshMode());
  display.init(115200, true, 10, false);
  display.setRotation(1);

  prefs.begin("reading", false);
  int nvsVer = prefs.getInt("nvs_ver", 0);
  if (nvsVer < 2) {
    prefs.clear();
    prefs.putInt("nvs_ver", 2);
  }
  prefs.end();

  // 清理旧缓存/书签后从 TXT 原文重新扫描，不再迁移旧阅读进度。
  clearOldReadingDataOnce();

  scanFilesInDirectory(currentPath);
  REQUEST_FULL_REFRESH();
  lastActivityTime = millis();
}

void loop() {
  // Periodic heartbeat makes the diagnostic channel observable even when an\n  // event-specific branch is never reached or the monitor is opened late.\n  static uint32_t lastDiagHeartbeat = 0;\n  if ((uint32_t)(millis() - lastDiagHeartbeat) >= 2000) {\n    lastDiagHeartbeat = millis();\n    Serial.printf("[DIAG HEARTBEAT] ms=%lu mode=%d sd=%d files=%d selected=%d readerValid=%d file=%s size=%lu pos=%lu page=%d\\n",\n                  (unsigned long)lastDiagHeartbeat, (int)currentMode,\n                  sdCardAvailable ? 1 : 0, fileCount, selectedFileIndex,\n                  (bool)txtFile ? 1 : 0, currentFileName.c_str(),\n                  (unsigned long)txtFile.size(),\n                  (unsigned long)txtFile.position(), currentPage + 1);\n  }\n  reportKeyMonitor();
  if (askContinueReading) {
    handleKeys();
    if (askContinueReading && asyncScanRunning) scanBookBatch();
    return;
  }

  if (isSleeping) return;

  const uint32_t idleMs = (uint32_t)(millis() - lastActivityTime);
  if (!isLowPower && idleMs >= TIMEOUT_RETURN_MENU) {
    if (currentMode == READER || askContinueReading || showingChapters) {
      if (currentMode == READER) {
        stopAsyncScan();
        saveBookmark();
      }
      showingChapters = false;
      askContinueReading = false;
      currentMode = FILE_LIST;
      REQUEST_FULL_REFRESH();
    }
    setCpuFrequencyMhz(40);
    isLowPower = true;
  }

  if (idleMs >= TIMEOUT_DEEP_SLEEP) {
    if (currentMode == READER) {
      stopAsyncScan();
      saveBookmark();
    }
    if (currentPath != "/") {
      currentPath = "/";
      scanFilesInDirectory(currentPath);
    }
    showingChapters = false;
    askContinueReading = false;
    currentMode = FILE_LIST;
    enterSleep();
    return;
  }

  handleKeys();
  updateDisplay();

  if (asyncScanRunning && !needRefresh && !needFullRefresh) {
    scanBookBatch();
  }

  if (asyncScanRunning) yield();
  else delay(10);
}

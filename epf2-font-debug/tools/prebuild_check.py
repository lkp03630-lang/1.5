# Build follow-up: validate both GPIO2 deep-sleep states used in regression testing.
#!/usr/bin/env python3
"""Fail-fast source/API and EPF2M integrity gate before Arduino compilation."""
import argparse, hashlib, json, pathlib, re, struct, sys

def die(s): raise ValueError(s)

def clean_cpp(s):
    out=[]; i=0; state="code"; quote=""
    while i<len(s):
        c=s[i]; n=s[i+1] if i+1<len(s) else ""
        if state=="code":
            if c=="/" and n=="/": out.extend("  "); i+=2; state="line"; continue
            if c=="/" and n=="*": out.extend("  "); i+=2; state="block"; continue
            if c in ("'", '"'): quote=c; out.append(" "); i+=1; state="str"; continue
            out.append(c); i+=1
        elif state=="line":
            out.append("\n" if c=="\n" else " "); i+=1
            if c=="\n": state="code"
        elif state=="block":
            if c=="*" and n=="/": out.extend("  "); i+=2; state="code"
            else: out.append("\n" if c=="\n" else " "); i+=1
        else:
            if c=="\\": out.extend("  "); i+=2
            elif c==quote: out.append(" "); i+=1; state="code"
            else: out.append("\n" if c=="\n" else " "); i+=1
    if state in ("block","str"): die("unterminated C++ comment/string")
    return "".join(out)

def check_sources(root):
    fs=sorted(list(root.glob("*.ino"))+list(root.glob("*.h"))+list(root.glob("*.cpp")))
    if not fs: die("Arduino source directory is empty")
    names={p.name for p in fs}
    for p in fs:
        raw=p.read_text(encoding="utf-8"); code=clean_cpp(raw); stack=[]
        pairs={")":"(","]":"[","}":"{"}
        for pos,c in enumerate(code):
            if c in "([{": stack.append((c,pos))
            elif c in ")]}":
                if not stack or stack[-1][0]!=pairs[c]:
                    die(f"{p.name}:{code.count(chr(10),0,pos)+1}: unmatched {c}")
                stack.pop()
        if stack:
            c,pos=stack[-1]; die(f"{p.name}:{code.count(chr(10),0,pos)+1}: unclosed {c}")
        for inc in re.findall(r'^\s*#\s*include\s*"([^"]+)"',raw,re.M):
            if pathlib.Path(inc).name not in names and not (root/inc).is_file():
                die(f"{p.name}: local include not found: {inc}")
    required={
      "WqyEpf2Font.h":["bool begin(","void end();","bool setSize(","int drawUtf8(","int measureUtf8("],
      "WqyEpf2Font.cpp":["WqyEpf2Font::begin(","WqyEpf2Font::end(","WqyEpf2Font::setSize(","WqyEpf2Font::drawUtf8(","WqyEpf2Font::measureUtf8("]}
    for fn,terms in required.items():
        p=root/fn
        if not p.is_file(): die(f"required file missing: {fn}")
        s=p.read_text(encoding="utf-8")
        for t in terms:
            if t not in s: die(f"{fn}: required API/definition missing: {t}")
    h=(root/"WqyEpf2Font.h").read_text(encoding="utf-8")
    c=(root/"WqyEpf2Font.cpp").read_text(encoding="utf-8")
    for t in ["MAX_GLYPH_COUNT = 6858","BITMAP_CACHE_SIZE = 512","fontSize", "bool _legacyFixedSize = false;",
              "_blockBySize[SIZE_CACHE_COUNT][BLOCK_SIZE]", "_cachedBlockBySize[SIZE_CACHE_COUNT]",
              "_timingGlyphLookupUs", "TimingStats timingStats() const;"]:
        if t not in h: die(f"header/runtime contract missing: {t}")
    for t in ["available=", "legacy %ux%u font retained", "_ready && _legacyFixedSize"]:
        if t not in c: die(f"legacy EPF2 graceful fallback contract missing: {t}")
    for t in ['memcmp(magic, "E2MF", 4)',"le16(mh + 6) != 16",
              "const uint16_t flags = le16(d + 2);",
              "const uint16_t fh = fw;",
              "flags != 0 || fw < 12 || fw > 16",
              "_fileBaseOffset + le32(entry + 4)","entry.fontSize == _selectedSize"]:
        if t not in c: die(f"runtime EPF2/cache guard missing: {t}")
    adapter_h=(root/"DisplayAdapter.h").read_text(encoding="utf-8")
    adapter_cpp=(root/"DisplayAdapter.cpp").read_text(encoding="utf-8")
    if "Read-only BUSY/MISO sampling" not in adapter_h:
        die("DisplayAdapter BUSY/MISO read-only contract comment missing")
    for t in ["setBusyCallback", "d->epd2.setBusyCallback(sampleBusyTrace)", "digitalRead(10)", "digitalRead(13)",
              "resetBusyTrace()", 'printBusyTrace("nextPage"', 'printBusyTrace("powerOff"',
              "[BUSY TRACE] op=%s"]:
        if t not in adapter_cpp: die(f"passive BUSY/MISO trace contract missing: {t}")
    if "pinMode(10" in adapter_cpp or "digitalWrite(10" in adapter_cpp or "pinMode(13" in adapter_cpp or "digitalWrite(13" in adapter_cpp:
        die("BUSY/MISO trace must never change GPIO10/GPIO13 electrical configuration")
    print(f"[PRECHECK] source structure, local includes and API checks passed ({len(fs)} files)")

def check_reader_runtime_contracts(root):
    ino=(root/"duliyedu.ino").read_text(encoding="utf-8")
    required=[
      "static void workLedPulseTask(void *parameter)",
      "vTaskDelay(pdMS_TO_TICKS(55))",
      "[LED] activity pulse completed",
      "static void pulseWorkLed()",
      "const BaseType_t ledTaskCreated = xTaskCreate(",
      "pulseWorkLed();",
      "selectedFileIndex >= fileCount",
      "SD.open(fullPath, FILE_READ)",
      "const bool initialSeekOk = txtFile.seek(0);",
      "[BOOK READY FAIL] initial seek failed",
      "stopAsyncScan();",
      "startAsyncScan();"
    ]
    for token in required:
        if token not in ino: die(f"reader runtime contract missing: {token}")
    update_start=ino.index("void updateDisplay() {")
    update_end=ino.index("\n}",update_start)+2
    update=ino[update_start:update_end]
    if "rgbLedWrite(8, 20, 0, 0)" in update:
        die("work indicator must not stay lit for the complete display refresh")
    if "pulseWorkLed();" not in update:
        die("display refresh must retain the work-light request call site")
    if "#define GPIO8_WORK_LED_ISOLATION_TEST 1" not in ino:
        die("GPIO8 lamp-isolation diagnostic build flag is missing")
    pulse_start = ino.index("static void pulseWorkLed() {")
    pulse_end = ino.index("\n}", pulse_start) + 2
    pulse_fn = ino[pulse_start:pulse_end]
    if "#if GPIO8_WORK_LED_ISOLATION_TEST" not in pulse_fn or "return;" not in pulse_fn:
        die("GPIO8 isolation mode must suppress normal activity pulse notifications")
    setup_start = ino.index("void setup() {")
    setup_end = ino.index("\n}", setup_start) + 2
    setup_fn = ino[setup_start:setup_end]
    if "GPIO8 activity pulses DISABLED for lamp isolation" not in setup_fn:
        die("setup must identify the GPIO8 lamp-isolation diagnostic firmware")
    if "#if GPIO8_WORK_LED_ISOLATION_TEST" not in setup_fn:
        die("GPIO8 pulse task creation must be disabled in isolation mode")
    header_start = ino.index("void writeScanHeader(File &f, bool complete) {")
    header_end = ino.index("\n}", header_start) + 2
    header_fn = ino[header_start:header_end]
    if r"source=%08lX\n" not in header_fn or r"source=%08lX\\n" in header_fn:
        die("chapter cache header must end with a real newline escape (cache v8)")
    if "readStringUntil('\\n')" not in ino:
        die("chapter cache reader newline delimiter missing")
    if 'sscanf(header.c_str(), "# v8 ' not in ino:
        die("chapter cache v8 writer/parser version mismatch")
    chapter_start = ino.index("bool isChapterTitleLine(const String &line) {")
    chapter_end = ino.index("\n}", chapter_start) + 2
    chapter_fn = ino[chapter_start:chapter_end]
    for token in ['line.indexOf("章", first)', 'line.indexOf("节", first)',
                  'line.indexOf("回", first)', 'line.indexOf("卷", first)',
                  'pos - first <= 32', 'static const char chapter[] = "chapter"']:
        if token not in chapter_fn: die(f"chapter title compatibility missing: {token}")
    def chapter_sample(line):
        t = line.strip()
        if not t: return False
        if t.startswith("第"):
            positions = [t.find(mark) for mark in ("章", "节", "回", "卷")]
            positions = [p for p in positions if p > 0]
            return bool(positions and min(positions) <= 32)
        return len(t) >= 7 and t[:7].lower() == "chapter"
    samples = ["第1章 瞎子少年，李观棋", "第一章 瞎子少年，李观棋",
               "第 1 章 瞎子少年，李观棋", "第一千零一章 标题",
               "第10000章 标题", "第2节 标题", "第3回 标题",
               "第一卷 标题", "Chapter 1 The Beginning"]
    for sample in samples:
        if not chapter_sample(sample): die(f"chapter title sample rejected: {sample}")
    if not chapter_sample("第1章 瞎子少年，李观棋"):
        die("user-provided chapter heading is not recognized")
    if "目录正在生成..." not in ino or "暂无可识别章节" not in ino:
        die("chapter list must distinguish active scan from completed empty index")
    if "#define ASYNC_SCAN_BYTES_PER_LOOP 4096" not in ino or "#define ASYNC_SCAN_BUDGET_US 4000" not in ino:
        die("chapter scan must use the bounded 4 KiB / 4 ms cooperative budget")
    for token in ["asyncScanBufferOffset", "asyncScanBufferStartPos", "asyncScanBufferLength"]:
        if token not in ino: die(f"chapter scan persistent-buffer state missing: {token}")
    if "return READER_LINES_PER_PAGE;" not in ino or "READER_BODY_CHARS : 0UL, 4UL" not in ino:
        die("seven-row landscape layout/cache-signature contract missing")
    if 'header == "EPAPER_COMPAT_V2"' not in ino or "pairCaps.blackWhiteDifferential" not in ino:
        die("pair-specific color-panel monochrome partial-refresh schema missing")
    if "EPAPER_COMPAT_V1" not in ino or "schemaV2 ? 10 : 5" not in ino:
        die("legacy full-only compatibility schema migration missing")
    if "const EpaperPairCapabilities& capabilities" not in (root/"DisplayAdapter.cpp").read_text(encoding="utf-8"):
        die("external panel registry must accept explicit pair capabilities")
    if "drawReaderIcon36Core" not in ino or "drawReaderIcon36Core(icon, x + 1, y + 1)" not in ino:
        die("balanced slightly thickened outline icon contract missing")
    if "rowH - 24" not in ino or "cellW - (portrait ? 38 : 42)" not in ino:
        die("bookshelf icon sizing/row spacing contract missing")
    if "M双击切换字段" not in ino or "WIFI_MODE_DOUBLE_TAP_MS = 800" not in ino or "wifiModeTapPending" not in ino or "M+UP 始终保留为屏幕方向切换组合键" not in ino or "U+D切模式" not in ino or "wifiCharComboLatched" not in ino or "WIFI_EDIT_LOWER" not in ino or "WIFI_EDIT_UPPER" not in ino or "WIFI_EDIT_SYMBOLS" not in ino or "连接状态" not in ino or "display.drawFastVLine(w / 2" not in ino:
        die("Wi-Fi split layout, U+D character-set switching, and field-switch controls missing")
    if "display.drawFastHLine(rightX, h - 40" not in ino or "h - 29, 10" not in ino or "h - 17, 10" not in ino or "h - 5, 10" not in ino or "h - 49, 10" not in ino or "h - 36, 10" not in ino or "h - 23, 10" not in ino:
        die("Wi-Fi right-column and portrait shortcut rows must use separate compact vertical bands")
    for token in ["wifiDeleteComboLatched", "field.remove(wifiEditPos - 1, 1)", "M+DOWN删除", "wifiEditPos > 0"]:
        if token not in ino: die(f"Wi-Fi M+DOWN backspace contract missing: {token}")
    if "String fileList[MAX_FILES + 3]" not in ino or 'fileList[fileCount++] = "字体设置|@fontcfg"' not in ino:
        die("font settings bookshelf entry/capacity missing")
    for token in ["#include <WiFi.h>", '"@wificfg"', 'Wi-Fi设置|@wificfg',
                  "displayWifiSettings()", "saveWifiCredentials()", "startWifiConnection()",
                  "serviceWifiAndClock()", "detectNetworkTimezone()", "posixTimezoneForIana", "https://ipapi.co/timezone/", "configTzTime(wifiPosixTimezone.c_str()", 'wp.getString("ssid"',
                  'wp.getString("pass"', 'wifiPassword = wp.getString("pass", "")',
                  'wifiSsid = wp.getString("ssid", "CMCC-iM5V")']:
        if token not in ino: die(f"Wi-Fi setup/NTP contract missing: {token}")
    if "(value hidden)" not in ino or "passwordView = wifiPassword" not in ino or "masked +=" in ino:
        die("Wi-Fi password must be visible in the settings UI but hidden in serial diagnostics")

    if "wifiSsid.length() && wifiPassword.length()" not in ino:
        die("Wi-Fi reconnect must require both SSID and password")
    for token in ["WIFI_MANUAL_START_HOLD_MS 3000", 
                  "isMainHomeScreen() && heldMs >= WIFI_MANUAL_START_HOLD_MS",
                  "wifiUltraHoldContext && modeHoldMs >= WIFI_MANUAL_START_HOLD_MS",
                  "[WIFI] MODE ultra-hold detected; starting manual connection"]:
        if token not in ino: die(f"MODE ultra-hold Wi-Fi shortcut contract missing: {token}")
    for token in ['p.putString("ssid", wifiSsid)', 'p.putString("pass", wifiPassword)',
                  'const bool verified = verifySsid == wifiSsid && verifyPass == wifiPassword',
                  'WiFi.persistent(false)', 'WiFi.reconnect()',
                  '[WIFI CFG] startup credentials ssid=%s password=%s']:
        if token not in ino: die(f"Wi-Fi credential persistence/reconnect contract missing: {token}")
    start_fn = ino[ino.index("static void startWifiConnection() {"):ino.index("static String posixTimezoneForIana")]
    if "WiFi.disconnect(" in start_fn:
        die("Wi-Fi startup must not forcibly disconnect before connecting")
    for token in ["WiFi.onEvent(onReaderWiFiEvent)", "ARDUINO_EVENT_WIFI_STA_DISCONNECTED", "info.wifi_sta_disconnected.reason", "ARDUINO_EVENT_WIFI_STA_GOT_IP", "WiFi.gatewayIP()", "wifiTimeSyncReported", "[NTP] current network time %s: %s", "[WIFI] actual IP connection time %s: %s", "wifiIanaTimezone", "wifiTimezoneLookupAttempted", "wifiGotIpMillis", "waiting for valid network time"]:
        if token not in ino: die(f"Wi-Fi disconnect/IP/NTP diagnostics missing: {token}")

    for token in ["READER_ICON_WIFI", "return READER_ICON_WIFI",
                  "rowY = 62 + i * 40", "rowY = 48 + row * 29",
                  "const int cellW = (w - 14) / 2", '"返回首页"',
                  "readerPageFirstSentence", "readerPageFirstSentenceComplete",
                  'currentFileName + "#" + String(currentPage) + "|" + title',
                  "bookmarkPageNumber(value) >= 0", "savedBookmarkTitle", "bookmarkTitleLine.c_str()",
                  "esp_light_sleep_start()", "GPIO_INTR_LOW_LEVEL", "gpio_wakeup_enable",
                  "wqyEpf2.end()", "initSDCard();", "esp_deep_sleep_enable_gpio_wakeup",
                  "esp_deep_sleep_start()", "ESP_GPIO_WAKEUP_GPIO_LOW",
                  "TIMEOUT_RETURN_MENU 300000", "TIMEOUT_DEEP_SLEEP 300000",
                  "isMainHomeScreen()", "enterDeepSleep()"]:
        if token not in ino: die(f"Wi-Fi icon/menu/bookmark/two-stage sleep contract missing: {token}")
    deep_sleep_fn = ino[ino.index("void enterDeepSleep() {"):ino.index("// ==================== 统一章节索引", ino.index("void enterDeepSleep() {"))]
    light_sleep_fn = ino[ino.index("void enterSleep() {"):ino.index("static void displayDeepSleepNotice()", ino.index("void enterSleep() {"))]
    if "pinMode(9, INPUT_PULLUP)" not in light_sleep_fn or "pinMode(9, OUTPUT)" in light_sleep_fn:
        die("GPIO9 BOOT strap must remain INPUT_PULLUP during light sleep; do not drive it HIGH")
    if "static void displayDeepSleepNotice()" not in ino or "displayDeepSleepNotice();" not in deep_sleep_fn:
        die("deep sleep must show the current date/time and wake instructions before power-off")
    if deep_sleep_fn.index("workLedShutdownRequested = true") > deep_sleep_fn.index("displayDeepSleepNotice();"):
        die("RGB pulse worker must be stopped before drawing the deep-sleep notice")
    for token in ["即将进入深度睡眠", "按 MODE 或 DOWN 键唤醒", "时间尚未同步", "strftime(clockText, sizeof(clockText), \"%H:%M:%S\", &localInfo)"]:
        if token not in ino: die(f"deep-sleep screen notice missing: {token}")
    if "(1ULL << KEY_MODE) | (1ULL << KEY_DOWN)" not in deep_sleep_fn:
        die("deep sleep wake sources must be MODE GPIO1 and DOWN GPIO0")
    led_shutdown_tokens = [
        "workLedShutdownRequested = true",
        "xTaskNotifyGive(workLedPulseTaskHandle)",
        "workLedShutdownComplete",
        "vTaskSuspend(workLedPulseTaskHandle)",
        "rgbLedWrite(8, 0, 0, 0)",
        "pinMode(9, INPUT_PULLUP)",
        "pinMode(SD_CS, OUTPUT)",
        "digitalWrite(SD_CS, HIGH)",
        "gpio_set_pull_mode(GPIO_NUM_13, GPIO_FLOATING)",
        "pinMode(13, INPUT)",
        "pinMode(EPD_CS, OUTPUT)",
        "digitalWrite(EPD_CS, HIGH)",
        "pinMode(EPD_DC, OUTPUT)",
        "digitalWrite(EPD_DC, HIGH)",
        "pinMode(EPD_SCK, OUTPUT)",
        "digitalWrite(EPD_SCK, HIGH)",
        "pinMode(EPD_MOSI, OUTPUT)",
        "digitalWrite(EPD_MOSI, HIGH)",
    ]
    if any(token not in deep_sleep_fn for token in led_shutdown_tokens):
        die("deep sleep must stop the RGB pulse task and leave GPIO13 as a floating input")
    # GPIO2 is EPD reset. The current isolation test releases it as a
    # floating input only after the panel powerOff() call has returned.
    if "display.powerOff();" not in deep_sleep_fn:
        die("display must be powered off before changing GPIO2 sleep state")
    gpio2_input = ("gpio_hold_dis(GPIO_NUM_2)" in deep_sleep_fn and
                   "gpio_set_pull_mode(GPIO_NUM_2, GPIO_FLOATING)" in deep_sleep_fn and
                   "pinMode(EPD_RST, INPUT)" in deep_sleep_fn and
                   "[SLEEP GPIO2 INPUT]" in deep_sleep_fn and
                   "digitalRead(EPD_RST)" in deep_sleep_fn)
    if not gpio2_input:
        die("GPIO2 sleep isolation must release hold/pulls and use floating INPUT")
    gpio2_change = deep_sleep_fn.index("gpio_hold_dis(GPIO_NUM_2)")
    if deep_sleep_fn.index("display.powerOff();") > gpio2_change:
        die("GPIO2 sleep INPUT may only be applied after panel powerOff()")
    if "gpio_hold_en(GPIO_NUM_2)" in deep_sleep_fn:
        die("GPIO2 EPD reset must not be held during deep sleep")
    # Deselect both SPI devices before ending the bus and releasing shared MISO.
    # Otherwise an SD/e-paper slave may still drive GPIO13 during the sleep transition.
    for token in ["SD.end();", "pinMode(SD_CS, OUTPUT)", "digitalWrite(SD_CS, HIGH)",
                  "pinMode(EPD_CS, OUTPUT)", "digitalWrite(EPD_CS, HIGH)",
                  "pinMode(EPD_DC, OUTPUT)", "digitalWrite(EPD_DC, HIGH)",
                  "SPI.end();", "gpio_hold_dis(GPIO_NUM_13)",
                  "gpio_set_pull_mode(GPIO_NUM_13, GPIO_FLOATING)",
                  "pinMode(13, INPUT)", "[SLEEP GPIO13 INPUT]"]:
        if token not in deep_sleep_fn: die(f"SPI slave deselect / GPIO13 sleep-input contract missing: {token}")
    if "gpio_hold_en(GPIO_NUM_13)" in deep_sleep_fn:
        die("GPIO13 must not be held during deep sleep")
    # GPIO10 remains driver-controlled through refresh/powerOff and SPI shutdown.
    # After shutdown, drive LOW only when its existing readback is already LOW;
    # otherwise retain INPUT_PULLDOWN. Release the sleep hold during setup().
    gpio10_panel_off = deep_sleep_fn.find("display.powerOff();")
    gpio10_spi_end = deep_sleep_fn.find("SPI.end();")
    gpio10_read = deep_sleep_fn.find("const int gpio10BeforeSleepDrive = digitalRead(EPD_BUSY);")
    gpio10_guard = deep_sleep_fn.find("if (gpio10BeforeSleepDrive == LOW)")
    gpio10_latch = deep_sleep_fn.find("digitalWrite(EPD_BUSY, LOW);")
    gpio10_output = deep_sleep_fn.find("pinMode(EPD_BUSY, OUTPUT);")
    gpio10_hold = deep_sleep_fn.find("gpio_hold_en(GPIO_NUM_10)")
    gpio10_log = deep_sleep_fn.find("[SLEEP GPIO10 LOW HOLD]")
    gpio10_sleep = deep_sleep_fn.find("esp_deep_sleep_start();")
    if min(gpio10_panel_off, gpio10_spi_end, gpio10_read, gpio10_guard, gpio10_latch, gpio10_output, gpio10_hold, gpio10_log, gpio10_sleep) < 0:
        die("GPIO10 conditional LOW-hold diagnostic markers missing")
    if not (gpio10_panel_off < gpio10_spi_end < gpio10_read < gpio10_guard < gpio10_latch < gpio10_output < gpio10_hold < gpio10_log < gpio10_sleep):
        die("GPIO10 may only be driven LOW after panel powerOff and SPI shutdown, with LOW preload")
    if "else {\n    pinMode(EPD_BUSY, INPUT_PULLDOWN);\n  }" not in deep_sleep_fn:
        die("GPIO10 HIGH readback fallback must remain INPUT_PULLDOWN")
    if "gpio_hold_dis(GPIO_NUM_10);" not in ino:
        die("GPIO10 sleep hold must be released during startup")
    ordered_spi_shutdown = ["SD.end();", "pinMode(SD_CS, OUTPUT)",
                            "digitalWrite(SD_CS, HIGH)", "pinMode(EPD_CS, OUTPUT)",
                            "digitalWrite(EPD_CS, HIGH)", "pinMode(EPD_DC, OUTPUT)",
                            "digitalWrite(EPD_DC, HIGH)", "SPI.end();",
                            "gpio_hold_dis(GPIO_NUM_13)", "pinMode(13, INPUT)"]
    if [deep_sleep_fn.index(t) for t in ordered_spi_shutdown] != sorted(deep_sleep_fn.index(t) for t in ordered_spi_shutdown):
        die("SD and EPD chip-selects must be inactive before SPI.end() and GPIO13 INPUT")
    if "gpio_set_direction(GPIO_NUM_13, GPIO_MODE_OUTPUT)" in deep_sleep_fn or "gpio_set_level(GPIO_NUM_13, 1)" in deep_sleep_fn:
        die("GPIO13 must not be driven HIGH during deep sleep")
    # GPIO12 remains pulled HIGH for the key/read-notice phase. After the
    # panel is powered off and SPI is stopped, test the confirmed active-HIGH
    # indicator by driving GPIO12 LOW and holding that state through deep sleep.
    gpio12_pullup = deep_sleep_fn.find("pinMode(KEY_UP, INPUT_PULLUP)")
    notice_draw = deep_sleep_fn.find("displayDeepSleepNotice();")
    panel_off = deep_sleep_fn.find("display.powerOff();")
    spi_end = deep_sleep_fn.find("SPI.end();")
    gpio12_float = deep_sleep_fn.find("gpio_set_pull_mode(GPIO_NUM_12, GPIO_FLOATING)")
    gpio12_output = deep_sleep_fn.find("pinMode(KEY_UP, OUTPUT)")
    gpio12_low = deep_sleep_fn.find("digitalWrite(KEY_UP, LOW)", gpio12_output)
    gpio12_hold = deep_sleep_fn.find("gpio_hold_en(GPIO_NUM_12)")
    deep_sleep_start = deep_sleep_fn.find("esp_deep_sleep_start();")
    if min(gpio12_pullup, notice_draw, panel_off, spi_end, gpio12_float,
           gpio12_output, gpio12_low, gpio12_hold, deep_sleep_start) < 0:
        die("GPIO12 active-HIGH lamp shutdown markers missing")
    if not (gpio12_pullup < notice_draw < panel_off < spi_end < gpio12_float <
            gpio12_output < gpio12_low < gpio12_hold < deep_sleep_start):
        die("GPIO12 must be driven LOW and held only after panel/SPI shutdown")
    if "GPIO12=OUTPUT_LOW held" not in deep_sleep_fn or "[SLEEP GPIO12 LOW]" not in deep_sleep_fn:
        die("deep-sleep diagnostic must report GPIO12 OUTPUT LOW held")
    if "[SLEEP POWER DOMAIN] ESP32-C3 default AUTO" not in deep_sleep_fn:
        die("ESP32-C3 default AUTO power-domain diagnostic log missing")
    if "ESP_PD_DOMAIN_RTC_FAST_MEM" in deep_sleep_fn or "ESP_PD_DOMAIN_RTC_PERIPH" in deep_sleep_fn:
        die("unsupported RTC power-domain enums must not be forced on ESP32-C3")
    if deep_sleep_fn.index("[SLEEP POWER DOMAIN] ESP32-C3 default AUTO") > deep_sleep_fn.index("esp_deep_sleep_start();"):
        die("ESP32-C3 power-domain diagnostic must be emitted before deep sleep")
        die("RTC FAST memory power-down must be configured before deep sleep")
    for token in ["gpio_hold_en(GPIO_NUM_8)", "gpio_deep_sleep_hold_en()"]:
        if token not in deep_sleep_fn: die(f"GPIO8 black-frame state must be held during deep sleep: {token}")
    if "pinMode(9, INPUT_PULLUP)" not in deep_sleep_fn or "GPIO9=INPUT_PULLUP" not in deep_sleep_fn:
        die("GPIO9 BOOT strap must remain an input with pull-up and must not be driven as an LED output")
    for token in ["gpio_deep_sleep_hold_dis();", "gpio_hold_dis(GPIO_NUM_8);",  "gpio_hold_dis(GPIO_NUM_12);"]:
        if token not in ino: die(f"GPIO holds must be released during startup: {token}")
    for token in ["gpio_hold_en(GPIO_NUM_18)", "gpio_hold_en(GPIO_NUM_7)", "gpio_hold_en(GPIO_NUM_3)",
                  "gpio_hold_en(GPIO_NUM_4)", "gpio_hold_en(GPIO_NUM_6)",
                  "gpio_hold_dis(GPIO_NUM_18);", "gpio_hold_dis(GPIO_NUM_7);", "gpio_hold_dis(GPIO_NUM_3);",
                  "gpio_hold_dis(GPIO_NUM_4);", "gpio_hold_dis(GPIO_NUM_6);", "gpio_hold_dis(GPIO_NUM_13);", "gpio_hold_dis(GPIO_NUM_10);",
                  "[SLEEP GPIO ISOLATION] wake inputs untouched: MODE=%d DOWN=%d"]:
        if token not in ino: die(f"deep-sleep non-wake GPIO isolation contract missing: {token}")
    if "gpio_hold_en(GPIO_NUM_1)" in deep_sleep_fn or "gpio_hold_en(GPIO_NUM_0)" in deep_sleep_fn:
        die("MODE/DOWN wake GPIOs must never be held or repurposed during deep sleep")
    if "wifiManualSessionActive" not in ino or "wifiManualSessionActive && wifiSsid.length()" not in ino:
        die("Wi-Fi reconnect must be gated by the active manual session")
    wifi_service = ino[ino.index("static void serviceWifiAndClock() {"):ino.index("void setup() {", ino.index("static void serviceWifiAndClock() {"))]
    for token in ["WiFi.setAutoReconnect(false)", "WiFi.disconnect(true, false)", "WiFi.mode(WIFI_OFF)",
                  "[WIFI] NTP sync complete; Wi-Fi radio turned off; credentials retained"]:
        if token not in wifi_service: die(f"Wi-Fi must power off after successful NTP sync: {token}")
    if wifi_service.index("wifiTimeSyncReported = true;") > wifi_service.index("WiFi.disconnect(true, false)"):
        die("Wi-Fi may only shut down after a valid network time has been confirmed")
    if "wifiManualSessionActive = true;" not in ino[ino.index("static void startWifiConnection() {"):ino.index("static String posixTimezoneForIana")]:
        die("manual Wi-Fi startup must open an explicitly tracked session")
    loop_start = ino.index("void loop() {")
    loop_end = ino.index("\n}", loop_start) + 2
    clock_loop = ino[loop_start:loop_end]
    for token in ["!display.supportsPartial()", "lastHomeClockHourKey", "localtime_r(&clockNow, &clockLocal)", "clockLocal.tm_hour"]:
        if token not in clock_loop: die(f"full-only hourly home clock refresh contract missing: {token}")
    if "millis() - lastClockRefresh) >= 60000" in clock_loop:
        die("legacy once-per-minute home refresh must be removed")
    if deep_sleep_fn.index("gpio_deep_sleep_hold_en();") > deep_sleep_fn.index("esp_deep_sleep_start();"):
        die("GPIO deep-sleep holds must be enabled before entering deep sleep")
    if deep_sleep_fn.index("pinMode(KEY_UP, INPUT_PULLUP)") > deep_sleep_fn.index("displayDeepSleepNotice();"):
        die("GPIO12 must be INPUT_PULLUP during the deep-sleep notice refresh")
    if "static TaskHandle_t usbDiagHeartbeatTaskHandle = nullptr;" not in ino or "&usbDiagHeartbeatTaskHandle" not in ino:
        die("USB diagnostic heartbeat task must retain a handle for sleep shutdown")
    for token in ["vTaskSuspend(usbDiagHeartbeatTaskHandle)", "Serial.flush();", "Serial.end();"]:
        if token not in deep_sleep_fn: die(f"USB serial diagnostics must stop before deep sleep: {token}")
    if deep_sleep_fn.index("vTaskSuspend(usbDiagHeartbeatTaskHandle)") > deep_sleep_fn.index("Serial.end();"):
        die("USB heartbeat must stop before USB serial is closed")
    if "vTaskSuspend(keyPollTaskHandle)" not in deep_sleep_fn:
        die("unified three-key polling task must stop before sleep-only GPIO mode changes")
    if "(1ULL << KEY_UP)" in deep_sleep_fn:
        die("GPIO12 UP must not be configured as an ESP32-C3 deep-sleep wake source")
    if "if (idleMs >= TIMEOUT_RETURN_MENU && !isMainHomeScreen())" not in ino or "if (isMainHomeScreen() && idleMs >= TIMEOUT_DEEP_SLEEP)" not in ino:
        die("idle flow must return non-home screens to home after 5 min, then deep-sleep after 5 min at home")
    if "readerPageFirstSentenceComplete = false;" not in ino or "readerPageFirstSentenceComplete = true;" not in ino:
        die("bookmark title capture must stop at the first sentence")
    for token in ["currentDateTimeLabel()", 'titleStr = currentDateTimeLabel()', 'titleStr = currentPath.substring(lastSlash + 1)', "scanInstalledFonts()", "fontSettingsMode", "readerFontSize", "READER_FONT_SIZES[5]"]:
        if token not in ino: die(f"reader date/title/font selection contract missing: {token}")
    if "(uint32_t)readerFontSize, (uint32_t)READER_LINE_HEIGHT" not in ino:
        die("reader font size must invalidate chapter layout cache")
    if "pageNextPageElapsedMs" not in ino or "[READER TIMING]" not in ino:
        die("reader render/epaper refresh timing diagnostics missing")
    for token in ["pageBookReadUs", "pageWrapUs", "pageTextDrawUs", "[READER DETAIL]",
                  "fontTiming.glyphLookupUs", "fontTiming.pixelDrawUs", "wqyEpf2.resetTimingStats()"]:
        if token not in ino: die(f"reader render segment timing missing: {token}")
    if "char piece[5] = {0, 0, 0, 0, 0};" not in ino:
        die("reader UTF-8 wrap path must avoid per-character String allocations")
    loop_start = ino.index("void loop() {")
    loop_end = ino.index("\n}", loop_start) + 2
    loop_body = ino[loop_start:loop_end]
    if loop_body.rfind("if (asyncScanRunning) scanBookBatch();") > loop_body.rfind("updateDisplay();"):
        die("chapter scan must run before synchronous display refresh")
    print("[PRECHECK] chapter heading samples and background scan scheduling passed")
    print("[PRECHECK] chapter cache v8 header/read delimiter contract passed")
    print("[PRECHECK] work-light pulse and book-open safety contracts passed")

def check_font(path, meta_path):
    b=path.read_bytes(); m=json.loads(meta_path.read_text(encoding="utf-8"))
    digest=hashlib.sha256(b).hexdigest()
    if m.get("sha256")!=digest: die("font SHA256 differs from metadata")
    if (m.get("format"),m.get("sizes_px"),m.get("chinese_glyphs_per_size"),
        m.get("ascii_glyphs_per_size"),m.get("glyphs_per_size"),m.get("total_glyphs")) != (
        "EPF2M v1",[12,13,14,15,16],6763,95,6858,34290):
        die("font metadata coverage/format mismatch")
    if len(b)<16 or b[:4]!=b"E2MF": die("invalid EPF2M magic")
    ver,hs,n,ds,do=struct.unpack_from("<HHHHI",b,4)
    if (ver,hs,n,ds,do)!=(1,16,5,16,16): die("invalid EPF2M v1 directory")
    dend=do+n*ds
    if dend>len(b): die("EPF2M directory out of bounds")
    sizes=[]
    for i in range(n):
        px,flags,off,length,count=struct.unpack_from("<HHIII",b,do+i*16); sizes.append(px)
        end=off+length
        if flags or count!=6858 or off<dend or end>len(b) or length<32+count*24:
            die(f"{px}px section directory invalid")
        hdr=struct.unpack_from("<4sHHIIIIHHHH",b,off)
        magic,v,hh,res,gc,io,dat,es,fw,fh,res2=hdr
        if (magic,v,hh,res,gc,io,es,fw,fh,res2)!=(b"EPF2",1,32,0,count,32,24,px,px,0):
            die(f"{px}px embedded EPF2 header invalid")
        idx=off+io; data=off+dat
        if dat!=32+count*24 or data>end: die(f"{px}px index/data offset invalid")
        prev=-1; ascii_count=0
        for j in range(count):
            cp,rel,ln,w,h,adv,bx,by,r=struct.unpack_from("<IIIHHhhhH",b,idx+j*24)
            if cp<=prev: die(f"{px}px glyph index unsorted at {j}")
            prev=cp
            if 0x20<=cp<=0x7e: ascii_count+=1
            if not (0<w<=16 and 0<h<=16 and ln==((w+7)//8)*h and r==0):
                die(f"{px}px invalid metrics U+{cp:04X}")
            start=off+rel
            if start<data or start+ln>end: die(f"{px}px bitmap out of section U+{cp:04X}")
        if ascii_count!=95: die(f"{px}px ASCII coverage {ascii_count}/95")
    if sizes!=[12,13,14,15,16] or m.get("bytes")!=len(b):
        die("font section order or byte-size metadata mismatch")
    print(f"[PRECHECK] EPF2M passed: {len(b):,} bytes; five sizes; 34,290 glyphs; ASCII 95/95 each")

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--sketch",required=True,type=pathlib.Path)
    p.add_argument("--font",required=True,type=pathlib.Path)
    p.add_argument("--metadata",required=True,type=pathlib.Path)
    a=p.parse_args()
    check_sources(a.sketch); check_reader_runtime_contracts(a.sketch); check_font(a.font,a.metadata)
    print("[PRECHECK] ALL CHECKS PASSED — Arduino compilation may start")

if __name__=="__main__":
    try: main()
    except Exception as e:
        print(f"[PRECHECK][FAIL] {e}",file=sys.stderr); sys.exit(1)

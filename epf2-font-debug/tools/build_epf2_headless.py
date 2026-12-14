#!/usr/bin/env python3
"""Headless end-to-end EPF2 build using the real OTF and packaged converter."""
import http.server, os, pathlib, subprocess, sys, tempfile, threading, time
from playwright.sync_api import sync_playwright

ROOT = pathlib.Path(__file__).resolve().parents[2]
HTML = ROOT / "EPF2_Converter_v15_3_ready.html"
FONT = ROOT / "epf2-font-debug" / "NotoSerifCJKtc-Regular.otf"
OUT = ROOT / "NotoSerifCJKtc_16_NORMAL_threshold100.epf"
if not HTML.is_file() or not FONT.is_file():
    raise SystemExit("Missing ready HTML or source OTF")
class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args): pass
os.chdir(ROOT)
server = http.server.ThreadingHTTPServer(("127.0.0.1", 8765), QuietHandler)
thread = threading.Thread(target=server.serve_forever, daemon=True); thread.start()
try:
    with sync_playwright() as p:
        browser = p.chromium.launch(headless=True)
        page = browser.new_page(accept_downloads=True)
        page.goto("http://127.0.0.1:8765/EPF2_Converter_v15_3_ready.html", wait_until="load")
        page.locator("#font").set_input_files(str(FONT))
        page.locator("#size").fill("16")
        page.locator("#threshold").fill("100")
        page.locator("#outputMode").select_option("normal")
        page.locator("#binarize").select_option("threshold")
        with page.expect_download(timeout=1200000) as pending:
            page.locator("#go").click()
            page.wait_for_function("document.querySelector('#log').textContent.includes('转换完成') || document.querySelector('#log').textContent.includes('转换未完成')", timeout=1200000)
        download = pending.value
        download.save_as(str(OUT))
        log = page.locator("#log").inner_text()
        print(log)
        browser.close()
    if "转换完成" not in log: raise SystemExit("EPF2 conversion failed")
    data = OUT.read_bytes()
    if data[:4] != b"EPF2": raise SystemExit("Invalid EPF2 magic")
    count = int.from_bytes(data[12:16], "little")
    header = int.from_bytes(data[6:8], "little")
    entry_size = int.from_bytes(data[24:26], "little")
    if header != 32 or entry_size != 24 or count <= 0: raise SystemExit("Invalid EPF2 header/index")
    index_off = int.from_bytes(data[16:20], "little")
    data_off = int.from_bytes(data[20:24], "little")
    if index_off != 32 or data_off != 32 + count*24 or data_off > len(data): raise SystemExit("Invalid EPF2 offsets")
    last_cp = -1
    for i in range(count):
        pos = index_off + i*24
        cp = int.from_bytes(data[pos:pos+4], "little")
        off = int.from_bytes(data[pos+4:pos+8], "little")
        length = int.from_bytes(data[pos+8:pos+12], "little")
        w = int.from_bytes(data[pos+12:pos+14], "little")
        h = int.from_bytes(data[pos+14:pos+16], "little")
        if cp <= last_cp or off < data_off or off+length > len(data) or length != ((w+7)//8)*h:
            raise SystemExit(f"Invalid glyph record {i}: U+{cp:04X}")
        last_cp = cp
    print(f"EPF2_VALIDATION=PASS glyphs={count} bytes={len(data)} first=U+{int.from_bytes(data[index_off:index_off+4],'little'):04X} last=U+{last_cp:04X}")
finally:
    server.shutdown()

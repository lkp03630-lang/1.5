#!/usr/bin/env python3
"""Build EPF2 and export the exact in-browser WASM FreeType glyph reference."""
import http.server, json, os, pathlib, threading
from playwright.sync_api import sync_playwright
ROOT=pathlib.Path(__file__).resolve().parents[2]
HTML=ROOT/"EPF2_Converter_v15_3_ready.html"
FONT=ROOT/"epf2-font-debug"/"NotoSerifCJKtc-Regular.otf"
OUT=ROOT/"NotoSerifCJKtc_16_NORMAL_threshold100.epf"
AUDIT=ROOT/"EPF2_GB2312_AUDIT"
if not HTML.is_file() or not FONT.is_file(): raise SystemExit("Missing ready HTML or source OTF")
class QuietHandler(http.server.SimpleHTTPRequestHandler):
 def log_message(self,*args): pass
os.chdir(ROOT); server=http.server.ThreadingHTTPServer(("127.0.0.1",8765),QuietHandler)
thread=threading.Thread(target=server.serve_forever,daemon=True);thread.start()
try:
 with sync_playwright() as p:
  browser=p.chromium.launch(headless=True);page=browser.new_page(accept_downloads=True)
  page.goto("http://127.0.0.1:8765/EPF2_Converter_v15_3_ready.html",wait_until="load")
  page.locator("#font").set_input_files(str(FONT));page.locator("#size").fill("16")
  page.locator("#threshold").fill("100");page.locator("#outputMode").select_option("normal")
  page.locator("#binarize").select_option("threshold")
  with page.expect_download(timeout=1200000) as pending:
   page.locator("#go").click()
   page.wait_for_function("document.querySelector('#log').textContent.includes('转换完成') || document.querySelector('#log').textContent.includes('转换未完成')",timeout=1200000)
  pending.value.save_as(str(OUT));log=page.locator("#log").inner_text();print(log)
  if "转换完成" not in log: raise SystemExit("EPF2 conversion failed")
  # Generate GB2312 codepoints in Python, then rasterize them inside the same
  # browser/WASM FreeType instance and with the exact makeGlyph() used above.
  import unicodedata
  chars=[]
  for lead in range(0xB0,0xF8):
   for trail in range(0xA1,0xFF):
    try: ch=bytes((lead,trail)).decode("gb2312")
    except UnicodeDecodeError: continue
    if len(ch)==1 and unicodedata.category(ch)=="Lo": chars.append(ord(ch))
  if len(chars)!=6763: raise SystemExit(f"GB2312 set mismatch: {len(chars)}")
  audit_chars=sorted(set(chars+[0x7879]))  # include the user-annotated 硹, outside GB2312
  refs=page.evaluate("async cps => await window.__epf2BuildAuditReference(cps)",audit_chars)
  AUDIT.mkdir(parents=True,exist_ok=True)
  (AUDIT/"wasm_freetype_reference.json").write_text(json.dumps(refs,separators=(",",":")),encoding="utf-8")
  import subprocess
  subprocess.run(["python3",str(ROOT/"epf2-font-debug"/"tools"/"map_vlw_annotations.py"),"--vlw",str(ROOT/"epf2-font-debug"/"NotoSerifCJK_16.vlw"),"--annotations",str(ROOT/"epf2-font-debug"/"EPF2_glyph_annotations.json"),"--reference",str(AUDIT/"wasm_freetype_reference.json"),"--out",str(AUDIT/"annotation_coordinate_candidates.csv")],check=True)
  print(f"WASM_REFERENCE=PASS glyphs={len(refs)} present={sum(not x.get('missing',False) for x in refs)}")
  # Browser smoke test the actual batch annotator, including the 6763-character
  # generation path and a real annotation JSON download.
  audit_page=browser.new_page(accept_downloads=True)
  audit_page.goto("http://127.0.0.1:8765/epf2-font-debug/EPF2_GB2312_Batch_Annotator.html",wait_until="load")
  audit_page.wait_for_function("document.querySelector('#engine').contentWindow && document.querySelector('#engine').contentWindow.document.readyState==='complete'",timeout=120000)
  audit_page.locator("#font").set_input_files(str(FONT))
  audit_page.wait_for_function("document.querySelector('#generate').disabled===false",timeout=30000)
  audit_page.locator("#generate").click()
  audit_page.wait_for_function("document.querySelector('#status').textContent.includes('生成完成') || document.querySelector('#error').style.display==='block'",timeout=600000)
  status=audit_page.locator("#status").inner_text()
  if "生成完成：6763 个" not in status:
   raise SystemExit("Batch annotator generation failed: "+status+" "+audit_page.locator("#error").inner_text())
  audit_page.locator("#epf").set_input_files(str(OUT))
  audit_page.locator("#loadEpf").click()
  audit_page.wait_for_function("document.querySelector('#status').textContent.includes('已载入实际 EPF2 文件')")
  actual_label=audit_page.locator("#list .glyph:first-child .panels .panel:nth-child(3) .cap").inner_text()
  if "EPF2 文件实际输出点阵" not in actual_label:
   raise SystemExit("Annotator did not display serialized EPF2 glyph: "+actual_label)
  first_cell=audit_page.locator("#list .glyph:first-child .panels .panel:nth-child(3) .cell").first
  first_cell.click()
  with audit_page.expect_download(timeout=30000) as annotation_download:
   audit_page.locator("#export").click()
  annotation_path=ROOT/"EPF2_GB2312_annotations_smoke.json"
  annotation_download.value.save_as(str(annotation_path))
  exported=json.loads(annotation_path.read_text(encoding="utf-8"))
  annotation_path.unlink()
  if len(exported.get("annotations",[]))!=1:
   raise SystemExit("Annotation JSON smoke test failed")
  print("BATCH_ANNOTATOR_SMOKE=PASS "+status+" actual_epf2=loaded export_annotations=1")
  browser.close()
 data=OUT.read_bytes()
 if data[:4]!=b"EPF2": raise SystemExit("Invalid EPF2 magic")
 count=int.from_bytes(data[12:16],"little");header=int.from_bytes(data[6:8],"little")
 entry_size=int.from_bytes(data[24:26],"little");index_off=int.from_bytes(data[16:20],"little");data_off=int.from_bytes(data[20:24],"little")
 if header!=32 or entry_size!=24 or count<=0 or index_off!=32 or data_off!=32+count*24 or data_off>len(data): raise SystemExit("Invalid EPF2 header/index")
 last=-1
 for i in range(count):
  pos=index_off+i*24;cp=int.from_bytes(data[pos:pos+4],"little");off=int.from_bytes(data[pos+4:pos+8],"little");ln=int.from_bytes(data[pos+8:pos+12],"little");w=int.from_bytes(data[pos+12:pos+14],"little");h=int.from_bytes(data[pos+14:pos+16],"little")
  if cp<=last or off<data_off or off+ln>len(data) or ln!=((w+7)//8)*h: raise SystemExit(f"Invalid glyph record {i}: U+{cp:04X}")
  last=cp
 print(f"EPF2_VALIDATION=PASS glyphs={count} bytes={len(data)} last=U+{last:04X}")
finally: server.shutdown()

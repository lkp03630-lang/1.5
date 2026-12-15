#!/usr/bin/env python3
"""Build EPF2 and export the exact in-browser WASM FreeType glyph reference."""
import hashlib, http.server, json, os, pathlib, tempfile, threading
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
  # Guard against accidental coordinate transfer from legacy VLW annotations.
  import csv
  with (AUDIT/"annotation_coordinate_candidates.csv").open(encoding="utf-8-sig",newline="") as handle:
   candidate_rows=list(csv.DictReader(handle))
  if not candidate_rows: raise SystemExit("Legacy annotation review report is empty")
  for row in candidate_rows:
   if row["coordinate_transfer"]!="FORBIDDEN_NOT_PERFORMED" or row["annotation_status"]!="LEGACY_REFERENCE_ONLY_REQUIRES_VISUAL_REVIEW" or row["auto_applied"]!="0":
    raise SystemExit("Unsafe legacy annotation transfer detected: "+str(row))
   if row["new_reference_present"]=="True" and (not row["new_width"] or not row["new_height"]):
    raise SystemExit("Missing new glyph geometry in legacy annotation review: "+str(row))
  print(f"LEGACY_ANNOTATION_GUARD=PASS rows={len(candidate_rows)} auto_applied=0 coordinate_transfer=forbidden")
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
  # Include all nine historical targets: eight GB2312 characters plus 硹 (U+7879).
  audit_page.locator("#legacyReview").click()
  review_count=audit_page.locator("#list .glyph").count()
  review_chars=audit_page.locator("#list .glyph").evaluate_all("(nodes)=>nodes.map(n=>n.querySelector('.char')?.childNodes[0]?.textContent||'')")
  expected_review_chars=list("体人国横测读贝间硹")
  if review_count!=9 or set(review_chars)!=set(expected_review_chars) or len(review_chars)!=9:
   raise SystemExit(f"Legacy review filter mismatch: count={review_count} chars={review_chars}")
  audit_page.locator("#legacyReview").click()
  if audit_page.locator("#list .glyph").count()==9:
   raise SystemExit("Legacy review filter did not return to full glyph list")
  print("LEGACY_REVIEW_FILTER=PASS glyphs=9 includes_extension=U+7879")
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
  # Verify that exported annotations can be imported by the converter and
  # change only the requested bits, preserving glyph geometry and coordinates.
  candidate=None
  for ref in refs:
   if ref.get("missing"): continue
   w,h=ref["w"],ref["h"]; stride=(w+7)//8
   zeros=[];ones=[]
   for y in range(h):
    for x in range(w):
     bit=bool(ref["bits"][y*stride+(x>>3)] & (0x80>>(x&7)))
     (ones if bit else zeros).append((x,y))
   if zeros and len(ones)>=2:
    candidate=(ref,zeros[0],ones[0],ones[-1]);break
  if candidate is None: raise SystemExit("No glyph suitable for annotation patch smoke test")
  ref,add_xy,del_xy,extra_xy=candidate;cp=ref["cp"]
  patch_doc={"format":"EPF2-glyph-annotation-v2","source":FONT.name,"sourceSha256":hashlib.sha256(FONT.read_bytes()).hexdigest(),"threshold":100,
   "coordinateSystem":"FreeType makeGlyph cropped bitmap top-left, x/y zero-based; no glyph repositioning",
   "annotations":[
    {"codepoint":f"U+{cp:04X}","char":chr(cp),"x":add_xy[0],"y":add_xy[1],"action":"add"},
    {"codepoint":f"U+{cp:04X}","char":chr(cp),"x":del_xy[0],"y":del_xy[1],"action":"del"},
    {"codepoint":f"U+{cp:04X}","char":chr(cp),"x":extra_xy[0],"y":extra_xy[1],"action":"extra"}]}
  patch_json=ROOT/"EPF2_annotation_patch_smoke.json"
  patch_json.write_text(json.dumps(patch_doc,ensure_ascii=False,indent=2),encoding="utf-8")
  patch_page=browser.new_page(accept_downloads=True)
  patch_page.goto("http://127.0.0.1:8765/EPF2_Converter_v15_3_ready.html",wait_until="load")
  patch_page.locator("#font").set_input_files(str(FONT))
  for selector in ("#common","#cjk","#extA","#compat","#extB"):
   patch_page.locator(selector).uncheck()
  patch_page.locator("#ranges").fill(f"{cp:X}-{cp:X}")
  patch_page.locator("#annotationsFile").set_input_files(str(patch_json))
  patch_page.wait_for_function("document.querySelector('#annotationStatus').textContent.includes('已载入')")
  patch_page.on("pageerror",lambda e: print("PATCH_PAGEERROR",str(e)))
  patch_page.on("console",lambda m: print("PATCH_CONSOLE",m.type,m.text) if m.type=="error" else None)
  try:
   with patch_page.expect_download(timeout=20000) as patched_download:
    patch_page.locator("#go").click()
    patch_page.wait_for_function("document.querySelector('#log').textContent.includes('转换完成') || document.querySelector('#log').textContent.includes('转换未完成') || document.querySelector('#log').textContent.includes('失败')",timeout=120000)
   patched_download.value.save_as(str(ROOT/"EPF2_annotation_patch_smoke.epf"))
  except Exception as e:
   print("ANNOTATION_PATCH_DIAGNOSTIC_LOG",patch_page.locator("#log").inner_text())
   print("ANNOTATION_PATCH_DIAGNOSTIC_STATUS",patch_page.locator("#annotationStatus").inner_text())
   raise
  patch_log=patch_page.locator("#log").inner_text()
  if "人工标注：3 条，实际改变 3 个像素" not in patch_log:
   raise SystemExit("Annotation application log mismatch: "+patch_log)
  def read_glyph(path, codepoint):
   data=path.read_bytes();count=int.from_bytes(data[12:16],"little")
   for i in range(count):
    p=32+i*24;cur=int.from_bytes(data[p:p+4],"little")
    if cur==codepoint:
     off=int.from_bytes(data[p+4:p+8],"little");ln=int.from_bytes(data[p+8:p+12],"little")
     w=int.from_bytes(data[p+12:p+14],"little");h=int.from_bytes(data[p+14:p+16],"little")
     adv=int.from_bytes(data[p+16:p+18],"little",signed=True);bx=int.from_bytes(data[p+18:p+20],"little",signed=True);by=int.from_bytes(data[p+20:p+22],"little",signed=True)
     return {"w":w,"h":h,"adv":adv,"bx":bx,"by":by,"bits":data[off:off+ln]}
   raise SystemExit(f"Missing expected glyph U+{codepoint:04X}")
  base_g=read_glyph(OUT,cp);patched_g=read_glyph(ROOT/"EPF2_annotation_patch_smoke.epf",cp)
  if any(base_g[k]!=patched_g[k] for k in ("w","h","adv","bx","by")):
   raise SystemExit("Annotation patch changed glyph geometry or advance")
  def bit_at(g,x,y):
   return bool(g["bits"][y*((g["w"]+7)//8)+(x>>3)] & (0x80>>(x&7)))
  if not bit_at(patched_g,*add_xy) or bit_at(patched_g,*del_xy) or bit_at(patched_g,*extra_xy):
   raise SystemExit("Serialized EPF2 bits do not match the three requested annotations")
  if sum(a!=b for a,b in zip(base_g["bits"],patched_g["bits"]))!=3:
   raise SystemExit("Annotation patch modified pixels outside the requested coordinates")
  print(f"ANNOTATION_APPLY_SMOKE=PASS cp=U+{cp:04X} add=1 del=1 extra=1 geometry=unchanged changed_bits=3")
  patch_page.close()
  # Out-of-bounds annotations must fail closed instead of expanding or moving glyphs.
  bad_doc=dict(patch_doc);bad_doc["annotations"]=[dict(patch_doc["annotations"][0],x=ref["w"])]
  bad_json=ROOT/"EPF2_annotation_bounds_smoke.json"
  bad_json.write_text(json.dumps(bad_doc,ensure_ascii=False),encoding="utf-8")
  bad_page=browser.new_page()
  bad_page.goto("http://127.0.0.1:8765/EPF2_Converter_v15_3_ready.html",wait_until="load")
  bad_page.locator("#font").set_input_files(str(FONT))
  for selector in ("#common","#cjk","#extA","#compat","#extB"): bad_page.locator(selector).uncheck()
  bad_page.locator("#ranges").fill(f"{cp:X}-{cp:X}")
  bad_page.locator("#annotationsFile").set_input_files(str(bad_json))
  bad_page.wait_for_function("document.querySelector('#annotationStatus').textContent.includes('已载入')")
  bad_page.locator("#go").click()
  bad_page.wait_for_function("document.querySelector('#log').textContent.includes('转换未完成')",timeout=120000)
  if "标注坐标越界" not in bad_page.locator("#log").inner_text():
   raise SystemExit("Out-of-bounds annotation was not rejected")
  print("ANNOTATION_BOUNDS_SMOKE=PASS out_of_bounds=rejected glyph_geometry=not_expanded")
  # A different font with the same filename must not accept the annotation file.
  mismatch_dir=pathlib.Path(tempfile.mkdtemp(prefix="epf2-font-mismatch-"))
  mismatch_font=mismatch_dir/FONT.name
  mismatch_font.write_bytes(FONT.read_bytes()+b"\0")
  mismatch_page=browser.new_page()
  mismatch_page.goto("http://127.0.0.1:8765/EPF2_Converter_v15_3_ready.html",wait_until="load")
  mismatch_page.locator("#font").set_input_files(str(mismatch_font))
  mismatch_page.locator("#annotationsFile").set_input_files(str(patch_json))
  mismatch_page.wait_for_function("document.querySelector('#annotationStatus').textContent.includes('导入失败')",timeout=30000)
  if "SHA-256 不匹配" not in mismatch_page.locator("#annotationStatus").inner_text():
   raise SystemExit("Same-name font with different bytes was not rejected")
  print("ANNOTATION_FONT_HASH_SMOKE=PASS same_name_different_bytes=rejected")
  mismatch_page.close()
  mismatch_font.unlink(missing_ok=True);mismatch_dir.rmdir()
  patch_json.unlink(missing_ok=True);bad_json.unlink(missing_ok=True)
  (ROOT/"EPF2_annotation_patch_smoke.epf").unlink(missing_ok=True)
  bad_page.close()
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

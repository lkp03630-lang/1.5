#!/usr/bin/env python3
"""Inventory native WQY font symbols and size families from bundled source."""
import json, pathlib, re, zipfile
archive=pathlib.Path("epf2-font-debug/u8g2_wqy-master.zip")
if not archive.is_file(): raise SystemExit(f"missing archive: {archive}")
with zipfile.ZipFile(archive) as z:
    names=z.namelist()
    cfiles=[n for n in names if n.lower().endswith(".c")]
    hfiles=[n for n in names if n.lower().endswith(".h")]
    symbols=[]
    for name in cfiles+hfiles:
        raw=z.read(name)
        src=raw.decode("utf-8","replace")
        # U8g2 font objects expose native sizes in their symbol names.
        for sym in sorted(set(re.findall(r"(?i)u8g2_font_[a-z0-9_]*(?:wqy|gb2312)[a-z0-9_]*",src))):
            m=re.search(r"(?i)u8g2_font_([a-z0-9_]*?)(\d{2})(?:_t_|_)([a-z0-9_]+)",sym)
            symbols.append({"file":name,"symbol":sym,"size_hint_px":int(m.group(2)) if m else None,"family":m.group(3) if m else None})
    sizes=sorted({x["size_hint_px"] for x in symbols if x["size_hint_px"]})
    report={"archive":"epf2-font-debug/u8g2_wqy-master.zip","archive_entries":len(names),"c_files":cfiles,"h_files":hfiles,"native_font_symbol_count":len(symbols),"size_hints_px":sizes,"symbols":symbols}
pathlib.Path("wqy-native-font-inventory.json").write_text(json.dumps(report,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
print(json.dumps({"archive_entries":len(names),"c_files":cfiles,"native_font_symbol_count":len(symbols),"size_hints_px":sizes,"symbols":symbols[:80]},ensure_ascii=False))

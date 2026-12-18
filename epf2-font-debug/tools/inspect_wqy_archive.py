#!/usr/bin/env python3
"""Inspect bundled u8g2 WQY archive for available native bitmap font sizes."""
import json, pathlib, re, zipfile

archive=pathlib.Path("epf2-font-debug/u8g2_wqy-master.zip")
if not archive.is_file():
    raise SystemExit(f"missing archive: {archive}")
rows=[]
with zipfile.ZipFile(archive) as z:
    for info in z.infolist():
        name=info.filename
        low=name.lower()
        if low.endswith((".c",".h",".json",".txt",".md")) and any(k in low for k in ("wqy","font","gb2312","chinese")):
            row={"path":name,"bytes":info.file_size}
            if low.endswith((".c",".h")) and info.file_size < 2_000_000:
                raw=z.read(name)
                text=raw.decode("utf-8","replace")
                macros=re.findall(r"(?im)^\s*#\s*define\s+([A-Z0-9_]*(?:WIDTH|HEIGHT|SIZE|BITMAP)[A-Z0-9_]*)\s+([^\r\n]+)",text)
                row["dimension_macros"]=macros[:40]
                row["font_names"]=re.findall(r"(?i)(?:wqy|gb2312)[a-z0-9_ -]{0,50}",text)[:20]
                row["header_excerpt"]="\n".join(text.splitlines()[:12])
            rows.append(row)
report={"archive":str(archive),"entries":len(rows),"files":rows}
pathlib.Path("wqy-native-font-inventory.json").write_text(json.dumps(report,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
print(json.dumps({"archive_entries":len(zipfile.ZipFile(archive).infolist()),"matched_files":len(rows),"files":[{"path":x["path"],"bytes":x["bytes"],"dimension_macros":x.get("dimension_macros",[])} for x in rows]},ensure_ascii=False))

#!/usr/bin/env python3
"""Inventory WQY/U8g2 archive resources without modifying source data."""
import json, pathlib, zipfile, hashlib
archive = pathlib.Path("epf2-font-debug/u8g2_wqy-master.zip")
out = pathlib.Path("wqy_archive_inventory.json")
items = []
with zipfile.ZipFile(archive) as z:
    for i in z.infolist():
        if i.is_dir():
            continue
        name = i.filename
        suffix = pathlib.PurePosixPath(name).suffix.lower()
        if suffix in {".bdf", ".pcf", ".ttf", ".otf", ".ttc", ".fon", ".fnt", ".c", ".h", ".bin", ".txt", ".json"}:
            info = {"path": name, "size": i.file_size, "suffix": suffix}
            if suffix in {".bdf", ".txt", ".c", ".h"} and i.file_size <= 2_000_000:
                data = z.read(i)
                sample = data[:200_000].decode("utf-8", "replace")
                import re
                sizes = sorted(set(re.findall(r"(?:FONTBOUNDINGBOX|SIZE|PIXEL_SIZE|FONT_SIZE)[^\n]{0,80}", sample, re.I)))
                info["size_markers"] = sizes[:30]
                info["sha256"] = hashlib.sha256(data).hexdigest()
            items.append(info)
extract_dir = pathlib.Path("wqy_bdf_sources")
extract_dir.mkdir(exist_ok=True)
with zipfile.ZipFile(archive) as z:
    for i in z.infolist():
        if not i.is_dir() and i.filename.lower().endswith(".bdf"):
            target = extract_dir / pathlib.PurePosixPath(i.filename).name
            target.write_bytes(z.read(i))
out.write_text(json.dumps({"archive": str(archive), "files": len(items), "resources": items,
    "extracted_bdf": sorted(p.name for p in extract_dir.glob("*.bdf"))},
    ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
print(json.dumps({"files": len(items), "candidates": items[:80]}, ensure_ascii=False))

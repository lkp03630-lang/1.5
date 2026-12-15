#!/usr/bin/env python3
"""Extract GB2312 glyphs from WenQuanYi's 12pt BDF source (the 16px source)."""
import json
import pathlib
import re
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / "u8g2_wqy-master.zip"
OUT = ROOT / "u8g2_wqy_gb2312_16px.json"
BDF = "u8g2_wqy-master/bdf/wenquanyi_12pt.bdf"

def gb2312_codepoints():
    result = set()
    for lead in range(0xB0, 0xF8):
        for trail in range(0xA1, 0xFF):
            try:
                ch = bytes((lead, trail)).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1:
                result.add(ord(ch))
    return result

wanted = gb2312_codepoints()
glyphs = {}
with zipfile.ZipFile(ARCHIVE) as archive:
    source = archive.read(BDF).decode("ascii", "strict")

font_box = re.search(r"^FONTBOUNDINGBOX\s+(\d+)\s+(\d+)\s+(-?\d+)\s+(-?\d+)", source, re.M)
font_ascent = re.search(r"^FONT_ASCENT\s+(-?\d+)", source, re.M)
font_descent = re.search(r"^FONT_DESCENT\s+(-?\d+)", source, re.M)
for _, body in re.findall(r"STARTCHAR\s+([^\n]+)\n(.*?)\nENDCHAR", source, re.S):
    enc = re.search(r"^ENCODING\s+(-?\d+)", body, re.M)
    if not enc:
        continue
    cp = int(enc.group(1))
    if cp not in wanted:
        continue
    bb = re.search(r"^BBX\s+(\d+)\s+(\d+)\s+(-?\d+)\s+(-?\d+)", body, re.M)
    bm = re.search(r"^BITMAP\s*\n(.*)$", body, re.M | re.S)
    if not (bb and bm):
        raise SystemExit(f"Malformed BDF glyph U+{cp:04X}: missing BBX or BITMAP")
    w, h, bx, by = map(int, bb.groups())
    raw_rows = bm.group(1).strip().splitlines()
    if len(raw_rows) != h:
        raise SystemExit(f"Malformed BDF glyph U+{cp:04X}: expected {h} bitmap rows, got {len(raw_rows)}")
    row_bits = ((w + 7) // 8) * 8
    rows = []
    for raw in raw_rows:
        raw = raw.strip()
        if not re.fullmatch(r"[0-9A-Fa-f]+", raw):
            raise SystemExit(f"Malformed bitmap row U+{cp:04X}: {raw!r}")
        value = int(raw, 16)
        if value >= (1 << row_bits):
            raise SystemExit(f"Bitmap row overflow U+{cp:04X}: {raw}")
        rows.append(format(value, f"0{row_bits}b")[:w])
    if cp in glyphs:
        raise SystemExit(f"Duplicate BDF encoding U+{cp:04X}")
    glyphs[cp] = {
        "cp": cp, "w": w, "h": h, "bx": bx, "by": by, "rows": rows
    }

missing = sorted(wanted - set(glyphs))
if len(glyphs) != len(wanted) or missing:
    raise SystemExit(f"Incomplete 16px BDF reference: {len(glyphs)}/{len(wanted)}, missing {len(missing)}")
if not font_box:
    raise SystemExit("BDF FONTBOUNDINGBOX missing")
payload = {
    "format": "WQY-BDF-reference-16px-v1",
    "font": "WenQuanYi Bitmap Song 12pt BDF source (16px reference; not decoded from U8g2 byte array)",
    "source": BDF,
    "font_bounding_box": list(map(int, font_box.groups())),
    "font_ascent": int(font_ascent.group(1)) if font_ascent else None,
    "font_descent": int(font_descent.group(1)) if font_descent else None,
    "glyph_count": len(glyphs),
    "requested_count": len(wanted),
    "missing_count": 0,
    "glyphs": [glyphs[cp] for cp in sorted(glyphs)]
}
OUT.write_text(json.dumps(payload, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
print("WQY 12pt BDF GB2312 requested:", len(wanted), "parsed:", len(glyphs), "missing:", len(missing))
print("FONTBOUNDINGBOX", payload["font_bounding_box"], "FONT_ASCENT", payload["font_ascent"], "FONT_DESCENT", payload["font_descent"])
print("JSON_BYTES", OUT.stat().st_size)
for ch in "测中国文贝人读横":
    g = glyphs.get(ord(ch))
    print("SAMPLE", ch, "MISSING" if not g else f'{g["w"]}x{g["h"]} offset=({g["bx"]},{g["by"]})')
    if g:
        for row in g["rows"]:
            print(row.replace("1", "#").replace("0", "."))

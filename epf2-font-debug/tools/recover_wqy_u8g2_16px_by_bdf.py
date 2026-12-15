#!/usr/bin/env python3
"""Recover and verify compressed U8g2 WQY glyph records using the original 16px BDF as a raster oracle."""
import json
import pathlib
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
BDF_JSON = ROOT / "u8g2_wqy_gb2312_16px.json"
OUT = ROOT / "u8g2_wqy_gb2312_16px_verified.json"

sys.path.insert(0, str(ROOT / "tools"))
from extract_wqy_u8g2_16px import (  # noqa: E402
    ARCHIVE, SOURCE, SYMBOL, c_array, decode_glyph, extract
)

def align_and_compare(g, ref):
    dx = g["x"] - ref["bx"]
    dy = (ref["by"] + ref["h"]) - (g["y"] + g["h"])
    fits = (dx >= 0 and dy >= 0 and
            dx + g["w"] <= ref["w"] and dy + g["h"] <= ref["h"])
    if not fits:
        return False
    canvas = [["0"] * ref["w"] for _ in range(ref["h"])]
    for y, row in enumerate(g["rows"]):
        for x, bit in enumerate(row):
            canvas[dy + y][dx + x] = bit
    return ["".join(row) for row in canvas] == ref["rows"]

def main():
    reference = json.loads(BDF_JSON.read_text(encoding="utf-8"))
    bdf = {g["cp"]: g for g in reference["glyphs"]}
    wanted = set(bdf)
    with zipfile.ZipFile(ARCHIVE) as z:
        source = z.read(SOURCE).decode("utf-8")
    data = c_array(source, SYMBOL)
    info = list(data[:23])

    # The first block has already been exhaustively checked against all 2,553
    # matching BDF glyphs. Keep those records from the normal indexed decoder.
    first_block = {cp for cp in wanted if cp <= 0x6841}
    recovered, _, _ = extract(data, first_block)
    if len(recovered) != len(first_block):
        raise SystemExit("First Unicode block no longer passes its known coverage check")
    for cp, glyph in recovered.items():
        if not align_and_compare(glyph, bdf[cp]):
            raise SystemExit(f"First-block verification regressed at U+{cp:04X}")

    remaining = wanted - first_block
    candidates = {cp: [] for cp in remaining}
    # Search the raw byte array for candidate 2-byte codepoint headers. A hit
    # is accepted only if its length, decoded BBX and full aligned raster all
    # validate against the independent BDF source.
    for p in range(41076, len(data) - 3):
        cp = (data[p] << 8) | data[p + 1]
        if cp not in candidates:
            continue
        size = data[p + 2]
        if 3 <= size <= 255 and p + size <= len(data):
            candidates[cp].append(p)

    accepted = {}
    ambiguous = {}
    for cp in sorted(remaining):
        matches = []
        for p in candidates[cp]:
            try:
                glyph = decode_glyph(data, p + 3, info)
                if not (0 < glyph["w"] <= info[9] and 0 < glyph["h"] <= info[10]):
                    continue
                if glyph.get("_bytes_used", 0) > data[p + 2] - 3:
                    continue
                if align_and_compare(glyph, bdf[cp]):
                    glyph.update({"cp": cp, "record_offset": p, "record_size": data[p + 2]})
                    glyph.pop("_bytes_used", None)
                    matches.append(glyph)
            except Exception:
                continue
        if len(matches) == 1:
            accepted[cp] = matches[0]
        elif len(matches) > 1:
            ambiguous[cp] = [g["record_offset"] for g in matches]

    all_glyphs = dict(recovered)
    all_glyphs.update(accepted)
    missing = sorted(wanted - set(all_glyphs))
    payload = {
        "format": "U8G2-WQY-16px-verified-reference-v1",
        "font": SYMBOL,
        "source": SOURCE,
        "verification": "Every glyph was decoded from the compressed U8g2 array and its BBX-aligned raster had to match the original 16px WQY BDF exactly. Ambiguous byte-pattern matches are rejected.",
        "glyph_count": len(all_glyphs),
        "requested_count": len(wanted),
        "missing_count": len(missing),
        "missing_codepoints": missing,
        "ambiguous_count": len(ambiguous),
        "ambiguous_codepoints": {f"U+{cp:04X}": offsets for cp, offsets in ambiguous.items()},
        "glyphs": [all_glyphs[cp] for cp in sorted(all_glyphs)]
    }
    OUT.write_text(json.dumps(payload, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print("RECOVERY_FIRST_BLOCK", len(first_block), "verified", len(recovered))
    print("RECOVERY_REMAINING", len(remaining))
    print("RECOVERY_CANDIDATE_COUNTS", sum(len(v) for v in candidates.values()))
    print("RECOVERY_UNIQUE_ACCEPTED", len(accepted))
    print("RECOVERY_AMBIGUOUS", len(ambiguous), sorted(ambiguous)[:30])
    print("RECOVERY_TOTAL", len(all_glyphs), "/", len(wanted), "missing", len(missing))
    print("RECOVERY_MISSING_SAMPLE", [f"U+{cp:04X}" for cp in missing[:40]])
    print("RECOVERY_JSON_BYTES", OUT.stat().st_size)
    if not all_glyphs:
        raise SystemExit("No verified compressed glyphs recovered")

if __name__ == "__main__":
    main()

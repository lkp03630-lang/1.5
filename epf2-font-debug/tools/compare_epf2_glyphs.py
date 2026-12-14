#!/usr/bin/env python3
"""Audit every GB2312 level-1/2 ideograph against the generated EPF2 bitmap.

The audit is diagnostic only: it never changes the font or auto-corrects pixels.
"""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import argparse
import csv
import json
import unicodedata

ROOT = Path(__file__).resolve().parents[2]
EPF = ROOT / "NotoSerifCJKtc_16_NORMAL_threshold100.epf"
OTF = ROOT / "epf2-font-debug" / "NotoSerifCJKtc-Regular.otf"
OUT_DIR = ROOT / "EPF2_GB2312_AUDIT"
THRESHOLD = 100
# Match the converter exactly: makeGlyph() keeps coverage strictly > threshold.
THRESHOLD_RULE = "coverage > threshold (strict; matches EPF2 converter makeGlyph)"
CANVAS = 64
TILE_W, TILE_H = 164, 82
SHEET_COLS, SHEET_ROWS = 5, 20
SHEET_SIZE = SHEET_COLS * SHEET_ROWS


def gb2312_ideographs():
    """Return all 6,763 GB2312 level-1 and level-2 Han ideographs."""
    chars = []
    for lead in range(0xB0, 0xF8):
        for trail in range(0xA1, 0xFF):
            try:
                ch = bytes((lead, trail)).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1 and unicodedata.category(ch) == "Lo":
                chars.append(ch)
    return chars


def parse_epf(data):
    if data[:4] != b"EPF2":
        raise SystemExit("Invalid EPF2 magic")
    count = int.from_bytes(data[12:16], "little")
    index_off = int.from_bytes(data[16:20], "little")
    if index_off != 32 or int.from_bytes(data[24:26], "little") != 24:
        raise SystemExit("Unsupported EPF2 header/index layout")
    entries = {}
    for i in range(count):
        p = index_off + i * 24
        rec = data[p:p + 24]
        if len(rec) != 24:
            raise SystemExit(f"Truncated EPF2 index entry {i}")
        cp = int.from_bytes(rec[0:4], "little")
        off = int.from_bytes(rec[4:8], "little")
        length = int.from_bytes(rec[8:12], "little")
        w = int.from_bytes(rec[12:14], "little")
        h = int.from_bytes(rec[14:16], "little")
        adv = int.from_bytes(rec[16:18], "little", signed=True)
        bx = int.from_bytes(rec[18:20], "little", signed=True)
        by = int.from_bytes(rec[20:22], "little", signed=True)
        stride = (w + 7) // 8
        if length != stride * h or off + length > len(data):
            raise SystemExit(f"Invalid bitmap record U+{cp:04X}")
        raw = data[off:off + length]
        bitmap = Image.new("L", (w, h), 0)
        px = bitmap.load()
        for y in range(h):
            for x in range(w):
                if raw[y * stride + x // 8] & (0x80 >> (x & 7)):
                    px[x, y] = 255
        entries[cp] = (bitmap, w, h, adv, bx, by)
    return entries


def paste_clipped(dst, src, xy):
    # Pillow clips negative/off-canvas placements; this keeps the baseline
    # comparison deterministic for unusual bearings.
    dst.paste(src, xy)


def render_source(font, ch):
    mask, offset = font.getmask2(ch, mode="L", anchor="ls")
    glyph = Image.frombytes("L", mask.size, bytes(mask))
    canvas = Image.new("L", (CANVAS, CANVAS), 0)
    paste_clipped(canvas, glyph, (CANVAS // 2 + offset[0],
                                  CANVAS // 2 + offset[1]))
    return canvas


def render_epf(entry):
    bitmap, w, h, adv, bx, by = entry
    canvas = Image.new("L", (CANVAS, CANVAS), 0)
    paste_clipped(canvas, bitmap, (CANVAS // 2 + bx,
                                   CANVAS // 2 - by))
    return canvas


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sheet-size", type=int, default=SHEET_SIZE,
                        help="glyphs per contact sheet (default: 100)")
    parser.add_argument("--limit", type=int, default=0,
                        help="optional small diagnostic limit; 0 means all GB2312")
    args = parser.parse_args()
    if args.sheet_size < 1:
        parser.error("--sheet-size must be positive")

    if not EPF.is_file() or not OTF.is_file():
        raise SystemExit("Missing generated EPF2 or source OTF")
    entries = parse_epf(EPF.read_bytes())
    chars = gb2312_ideographs()
    if len(chars) != 6763:
        raise SystemExit(f"GB2312 ideograph table mismatch: expected 6763, got {len(chars)}")
    if args.limit:
        chars = chars[:args.limit]

    font = ImageFont.truetype(str(OTF), 16)
    label_font = ImageFont.truetype(str(OTF), 12)
    latin_font = ImageFont.truetype(str(OTF), 10)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    # Remove stale sheets from an earlier run (for example a --limit test).
    for stale in OUT_DIR.glob("gb2312_sheet_*.png"):
        stale.unlink()
    csv_path = OUT_DIR / "gb2312_glyph_audit.csv"
    rows = []
    sheet_images = []
    total_missing = total_extra = missing_glyphs = compared = 0

    for n, ch in enumerate(chars):
        cp = ord(ch)
        entry = entries.get(cp)
        src_gray = render_source(font, ch)
        src_mono = src_gray.point(lambda v: 255 if v > THRESHOLD else 0)
        if entry is None:
            epf_mono = Image.new("L", (CANVAS, CANVAS), 0)
            w = h = adv = bx = by = ""
            missing = sum(1 for v in src_mono.getdata() if v)
            extra = 0
            status = "MISSING_IN_EPF2"
            missing_glyphs += 1
        else:
            epf_mono = render_epf(entry)
            _, w, h, adv, bx, by = entry
            a, b = src_mono.load(), epf_mono.load()
            missing = extra = 0
            for y in range(CANVAS):
                for x in range(CANVAS):
                    av, bv = a[x, y] > 0, b[x, y] > 0
                    if av and not bv:
                        missing += 1
                    elif bv and not av:
                        extra += 1
            status = "MATCH" if missing == 0 and extra == 0 else "DIFF"
            compared += 1

        total_missing += missing
        total_extra += extra
        rows.append({
            "codepoint": f"U+{cp:04X}", "decimal": cp, "character": ch,
            "status": status, "source_black_pixels": sum(1 for v in src_mono.getdata() if v),
            "epf2_width": w, "epf2_height": h, "advance": adv,
            "bitmap_left": bx, "bitmap_top": by,
            "missing_pixels": missing, "extra_pixels": extra,
            "alignment": "Pillow anchor=ls; EPF2=(bitmap_left,-bitmap_top)",
            "threshold": THRESHOLD, "threshold_rule": THRESHOLD_RULE,
        })

        # Each tile shows source gray, source thresholded mono, EPF2 mono,
        # and a blue-missing/red-extra difference panel.
        diff = Image.new("RGB", (CANVAS, CANVAS), "white")
        dp, ap, bp = diff.load(), src_mono.load(), epf_mono.load()
        for y in range(CANVAS):
            for x in range(CANVAS):
                av, bv = ap[x, y] > 0, bp[x, y] > 0
                if av and not bv:
                    dp[x, y] = (35, 105, 220)
                elif bv and not av:
                    dp[x, y] = (220, 55, 45)
                elif av:
                    dp[x, y] = (20, 20, 20)

        tile = Image.new("RGB", (TILE_W, TILE_H), "white")
        td = ImageDraw.Draw(tile)
        td.text((3, 1), f"{ch} U+{cp:04X}", font=label_font, fill="black")
        panels = [src_gray, src_mono, epf_mono, diff]
        for col, panel in enumerate(panels):
            thumb = panel.crop((16, 16, 48, 48)).resize((32, 32), Image.Resampling.NEAREST)
            tile.paste(thumb.convert("RGB"), (3 + col * 40, 18))
        td.text((3, 54), f"缺{missing} 多{extra} {status}", font=latin_font, fill="black")
        sheet_images.append(tile)

        if (n + 1) % 500 == 0:
            print(f"AUDIT_PROGRESS={n + 1}/{len(chars)}")

    with csv_path.open("w", newline="", encoding="utf-8-sig") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        writer.writeheader()
        writer.writerows(rows)

    for start in range(0, len(sheet_images), args.sheet_size):
        batch = sheet_images[start:start + args.sheet_size]
        cols = SHEET_COLS
        row_count = (len(batch) + cols - 1) // cols
        sheet = Image.new("RGB", (cols * TILE_W, row_count * TILE_H), "white")
        for i, tile in enumerate(batch):
            sheet.paste(tile, ((i % cols) * TILE_W, (i // cols) * TILE_H))
        first = start + 1
        last = start + len(batch)
        sheet_path = OUT_DIR / f"gb2312_sheet_{first:04d}_{last:04d}.png"
        sheet.save(sheet_path, optimize=True)

    summary = {
        "charset": "GB2312 level-1 and level-2 ideographs",
        "glyphs_requested": len(chars),
        "epf2_glyphs_compared": compared,
        "missing_glyphs_in_epf2": missing_glyphs,
        "missing_pixels_total": total_missing,
        "extra_pixels_total": total_extra,
        "threshold": THRESHOLD,
        "threshold_rule": THRESHOLD_RULE,
        "alignment": "Pillow anchor=ls; EPF2=(bitmap_left,-bitmap_top)",
        "note": "Diagnostic only; no automatic pixel repair. Rasterizer differences may contribute to pixel diffs.",
        "csv": csv_path.name,
        "contact_sheets": len([p for p in OUT_DIR.glob("gb2312_sheet_*.png")]),
    }
    (OUT_DIR / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print("GB2312_AUDIT=PASS " + json.dumps(summary, ensure_ascii=False))


if __name__ == "__main__":
    main()

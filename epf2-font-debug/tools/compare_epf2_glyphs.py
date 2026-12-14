#!/usr/bin/env python3
"""Render OTF-vs-EPF2 pixel comparisons for representative Chinese glyphs."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import sys

ROOT = Path(__file__).resolve().parents[2]
EPF = ROOT / "NotoSerifCJKtc_16_NORMAL_threshold100.epf"
OTF = ROOT / "epf2-font-debug" / "NotoSerifCJKtc-Regular.otf"
OUT = ROOT / "EPF2_glyph_comparison.png"
CHARS = "测贝人日读器字体结构缺失多余补点国书汉字电子墨水屏"

data = EPF.read_bytes()
if len(CHARS) != len(set(CHARS)):
    raise SystemExit("duplicate codepoint in comparison character set")
if data[:4] != b"EPF2":
    raise SystemExit("bad EPF2 magic")
count = int.from_bytes(data[12:16], "little")
idx = int.from_bytes(data[16:20], "little")
font = ImageFont.truetype(str(OTF), 16)
label_font = ImageFont.truetype(str(OTF), 15)
small_font = ImageFont.truetype(str(OTF), 11)

def entry_for(cp):
    lo, hi = 0, count
    while lo < hi:
        mid = (lo + hi) // 2
        got = int.from_bytes(data[idx + mid*24:idx + mid*24 + 4], "little")
        if got < cp: lo = mid + 1
        else: hi = mid
    if lo >= count:
        raise ValueError(f"missing U+{cp:04X}")
    p = idx + lo*24
    rec = data[p:p+24]
    if int.from_bytes(rec[:4], "little") != cp:
        raise ValueError(f"missing U+{cp:04X}")
    off = int.from_bytes(rec[4:8], "little")
    length = int.from_bytes(rec[8:12], "little")
    w = int.from_bytes(rec[12:14], "little")
    h = int.from_bytes(rec[14:16], "little")
    adv = int.from_bytes(rec[16:18], "little", signed=True)
    bx = int.from_bytes(rec[18:20], "little", signed=True)
    by = int.from_bytes(rec[20:22], "little", signed=True)
    raw = data[off:off+length]
    if length != ((w+7)//8)*h:
        raise ValueError(f"bad bitmap length U+{cp:04X}")
    bits = Image.new("1", (w, h), 0)
    px = bits.load()
    stride = (w+7)//8
    for y in range(h):
        for x in range(w):
            px[x,y] = 1 if raw[y*stride+x//8] & (0x80 >> (x & 7)) else 0
    return bits, (w,h,adv,bx,by)

# 3 columns: source glyph grayscale, source thresholded mono, actual EPF2 mono.
scale, cell_w, cell_h, gap = 16, 260, 210, 14
margin, header_h = 18, 38
img = Image.new("RGB", (margin*2 + 3*cell_w + 2*gap, margin*2 + len(CHARS)*(cell_h+header_h+gap)), "white")
draw = ImageDraw.Draw(img)
titles = ["原字体 OTF（灰度）", "原字体阈值点阵（100）", "EPF2 实际输出点阵"]
for row, title in enumerate(titles):
    x = margin + row*(cell_w+gap)
    draw.text((x+8, 8), title, font=label_font, fill="black")

for n, ch in enumerate(CHARS):
    bits, (w,h,adv,bx,by) = entry_for(ord(ch))
    y0 = margin + header_h + n*(cell_h+header_h+gap)
    draw.text((margin, y0-24), f"{ch}  U+{ord(ch):04X}   EPF: {w}×{h}  advance={adv} bearing=({bx},{by})",
              font=label_font, fill="black")
    # Render source glyph at the baseline anchor. Pillow then reports the same
    # left/top placement convention as FreeType bitmap_left/bitmap_top in EPF2.
    mask, offset = font.getmask2(ch, mode="L", anchor="ls")
    src = Image.new("L", (64,64), 0)
    src.paste(mask, (32+offset[0], 32+offset[1]))
    src_crop = src.crop((16,16,48,48))
    src_mono = src_crop.point(lambda v: 255 if v >= 100 else 0)
    epf_canvas = Image.new("L", (64,64), 0)
    epf_canvas.paste(bits.convert("L").point(lambda v: 255 if v else 0), (32+bx, 32-by))
    epf_crop = epf_canvas.crop((16,16,48,48))
    diff = Image.new("RGB", (32,32), "white")
    a, b = src_mono.load(), epf_crop.load()
    d = diff.load()
    missing = extra = 0
    for yy in range(32):
        for xx in range(32):
            aa, bb = a[xx,yy] > 0, b[xx,yy] > 0
            if aa and not bb:
                d[xx,yy] = (35,105,220); missing += 1
            elif bb and not aa:
                d[xx,yy] = (220,55,45); extra += 1
            elif aa:
                d[xx,yy] = (20,20,20)
    panels = [src_crop, src_mono, epf_crop]
    for col, panel in enumerate(panels):
        x0 = margin + col*(cell_w+gap)
        px = panel.resize((128,128), Image.Resampling.NEAREST)
        img.paste(px.convert("RGB"), (x0+60, y0+12))
        draw.rectangle((x0+59,y0+11,x0+188,y0+140), outline=(160,160,160), width=1)
    # Overlay difference on the third panel's right side as a compact check.
    x0 = margin + 2*(cell_w+gap)
    img.paste(diff.resize((64,64), Image.Resampling.NEAREST), (x0+190,y0+44))
    draw.text((x0+190,y0+112), f"蓝缺 {missing} / 红多 {extra}", font=small_font, fill="black")
    draw.text((margin+cell_w+gap+8,y0+150), "阈值≥100 保留为黑点", font=small_font, fill="black")
    draw.text((x0+8,y0+176), "EPF2 解码位图；右侧为差异图", font=small_font, fill="black")

img.save(OUT)
print(f"GLYPH_COMPARE=PASS chars={CHARS} output={OUT.name} size={img.width}x{img.height}")

#!/usr/bin/env python3
"""Build WQY EPF2M: native 12-16px Chinese plus printable ASCII."""
import argparse, hashlib, json, pathlib, struct

EH, EE, CH, CE = 32, 24, 16, 16
CHINESE_COUNT = 6763
ASCII_CPS = set(range(0x20, 0x7f))
GLYPH_COUNT = CHINESE_COUNT + len(ASCII_CPS)
SOURCES = {12: "wenquanyi_9pt.bdf", 13: "wenquanyi_10pt.bdf",
           14: "wenquanyi_13px.bdf", 15: "wenquanyi_11pt.bdf"}

def pack(rows, w, h):
    stride = (w + 7) // 8
    out = bytearray(stride * h)
    if len(rows) != h or any(len(row) != w for row in rows):
        raise ValueError("invalid bitmap geometry")
    for y, row in enumerate(rows):
        for x, bit in enumerate(row):
            if bit:
                out[y * stride + (x >> 3)] |= 0x80 >> (x & 7)
    return bytes(out)

def parse_bdf(path, required):
    lines = path.read_text(encoding="latin1").splitlines()
    size = ascent = descent = None
    glyphs = {}
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("SIZE "):
            size = int(line.split()[1])
        elif line.startswith("FONT_ASCENT "):
            ascent = int(line.split()[1])
        elif line.startswith("FONT_DESCENT "):
            descent = int(line.split()[1])
        elif line.startswith("STARTCHAR "):
            cp = dwidth = None
            bbx = None
            rows = []
            i += 1
            while i < len(lines) and lines[i].strip() != "ENDCHAR":
                t = lines[i].strip()
                if t.startswith("ENCODING "):
                    cp = int(t.split()[1])
                elif t.startswith("DWIDTH "):
                    dwidth = int(t.split()[1])
                elif t.startswith("BBX "):
                    bbx = tuple(map(int, t.split()[1:5]))
                elif t == "BITMAP":
                    i += 1
                    while i < len(lines) and lines[i].strip() != "ENDCHAR":
                        rows.append(lines[i].strip())
                        i += 1
                    break
                i += 1
            if cp in required and dwidth is not None and bbx:
                w, h, xoff, yoff = bbx
                if not (0 < w <= 16 and 0 < h <= 16):
                    raise ValueError(f"{path.name}: BBX out of bounds U+{cp:04X} {bbx}")
                stride = (w + 7) // 8
                if len(rows) != h:
                    raise ValueError(f"{path.name}: bad row count U+{cp:04X}")
                pixels = []
                for hx in rows:
                    raw = bytes.fromhex(hx)
                    if len(raw) != stride:
                        raise ValueError(f"{path.name}: bad row bytes U+{cp:04X}")
                    pixels.append([(raw[x >> 3] >> (7 - (x & 7))) & 1 for x in range(w)])
                glyphs[cp] = (pack(pixels, w, h), w, h, dwidth, xoff, -yoff)
        i += 1
    missing = required - set(glyphs)
    if missing:
        raise ValueError(f"{path.name}: missing {len(missing)} glyphs; first={sorted(missing)[:8]}")
    return size, ascent, descent, glyphs

def parse_json16(path):
    doc = json.loads(path.read_text(encoding="utf-8"))
    if (doc.get("format") != "U8G2-WQY-16px-verified-reference-v1" or
        (doc.get("glyph_count"), doc.get("missing_count"), doc.get("ambiguous_count")) != (6763, 0, 0)):
        raise ValueError("unverified 16px WQY reference")
    out = {}
    for g in doc["glyphs"]:
        w, h = int(g["w"]), int(g["h"])
        out[int(g["cp"])] = (pack([[c == "1" for c in row] for row in g["rows"]], w, h),
                             w, h, int(g["adv"]), int(g["x"]), -int(g["y"]))
    return out

def epf_block(px, glyphs):
    cps = sorted(glyphs)
    if len(cps) != GLYPH_COUNT or not ASCII_CPS.issubset(glyphs):
        raise ValueError(f"{px}px expected {GLYPH_COUNT} glyphs incl. complete ASCII, got {len(cps)}")
    data_offset = EH + len(cps) * EE
    out = bytearray(data_offset + sum(len(glyphs[cp][0]) for cp in cps))
    struct.pack_into("<4sHHIIIIHHHH", out, 0, b"EPF2", 1, EH, 0,
                     len(cps), EH, data_offset, EE, px, px, 0)
    offset = data_offset
    for i, cp in enumerate(cps):
        bits, w, h, advance, bx, by = glyphs[cp]
        if w > 16 or h > 16 or len(bits) > 32:
            raise ValueError(f"glyph U+{cp:04X} exceeds 16px reader limits")
        struct.pack_into("<IIIHHhhhH", out, EH + i * EE, cp, offset, len(bits),
                         w, h, advance, bx, by, 0)
        out[offset:offset + len(bits)] = bits
        offset += len(bits)
    assert offset == len(out)
    cursor = data_offset
    for i, cp in enumerate(cps):
        got, pos, n, w, h, adv, bx, by, reserved = struct.unpack_from(
            "<IIIHHhhhH", out, EH + i * EE)
        src = glyphs[cp]
        assert got == cp and pos == cursor and n == len(src[0])
        assert (w, h, adv, bx, by) == src[1:] and reserved == 0
        assert out[pos:pos+n] == src[0]
        cursor += n
    return bytes(out)

def build(bdf_dir, json16, output):
    doc = json.loads(json16.read_text(encoding="utf-8"))
    chinese = {int(g["cp"]) for g in doc["glyphs"]}
    if len(chinese) != CHINESE_COUNT or chinese & ASCII_CPS:
        raise ValueError("unexpected Chinese reference coverage")
    required = chinese | ASCII_CPS
    blocks, report = {}, {}
    for px, filename in SOURCES.items():
        size, ascent, descent, glyphs = parse_bdf(bdf_dir / filename, required)
        if size != px:
            raise ValueError(f"{filename}: declared SIZE {size}, expected {px}")
        blocks[px] = epf_block(px, glyphs)
        report[str(px)] = {"source": filename, "ascent": ascent, "descent": descent,
            "chinese_glyphs": len(chinese), "ascii_glyphs": len(ASCII_CPS),
            "glyphs": len(glyphs), "sha256": hashlib.sha256(blocks[px]).hexdigest()}
    size16, asc16, desc16, ascii16 = parse_bdf(bdf_dir / "wenquanyi_12pt.bdf", ASCII_CPS)
    if size16 != 16:
        raise ValueError(f"12pt BDF declared SIZE {size16}, expected 16")
    glyph16 = parse_json16(json16)
    for cp in ASCII_CPS:
        glyph16[cp] = ascii16[cp]
    blocks[16] = epf_block(16, glyph16)
    report["16"] = {"source": "verified U8g2 WQY Chinese + WenQuanYi 12pt BDF ASCII",
        "ascent": asc16, "descent": desc16, "chinese_glyphs": CHINESE_COUNT,
        "ascii_glyphs": len(ASCII_CPS), "glyphs": len(glyph16),
        "sha256": hashlib.sha256(blocks[16]).hexdigest()}
    sizes = sorted(blocks)
    directory_offset = CH
    start = directory_offset + len(sizes) * CE
    out = bytearray(start + sum(len(blocks[px]) for px in sizes))
    struct.pack_into("<4sHHHHI", out, 0, b"E2MF", 1, CH, len(sizes), CE, directory_offset)
    cursor = start
    for i, px in enumerate(sizes):
        block = blocks[px]
        struct.pack_into("<HHIII", out, directory_offset + i * CE,
                         px, 0, cursor, len(block), GLYPH_COUNT)
        out[cursor:cursor + len(block)] = block
        cursor += len(block)
    assert cursor == len(out)
    for i, px in enumerate(sizes):
        px2, flags, off, length, count = struct.unpack_from("<HHIII", out, directory_offset + i * CE)
        assert px2 == px and flags == 0 and count == GLYPH_COUNT and off + length <= len(out)
        assert out[off:off+4] == b"EPF2"
        eh = struct.unpack_from("<4sHHIIIIHHHH", out, off)
        assert eh[4] == GLYPH_COUNT and eh[8] == px and eh[9] == px
    output.write_bytes(out)
    result = {"format": "EPF2M v1", "sizes_px": sizes,
        "chinese_glyphs_per_size": CHINESE_COUNT, "ascii_glyphs_per_size": len(ASCII_CPS),
        "glyphs_per_size": GLYPH_COUNT, "total_glyphs": GLYPH_COUNT * len(sizes),
        "ascii_range": "U+0020-U+007E", "bytes": len(out),
        "sha256": hashlib.sha256(out).hexdigest(), "blocks": report}
    output.with_suffix(output.suffix + ".json").write_text(
        json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(result, ensure_ascii=False, indent=2))

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bdf-dir", type=pathlib.Path, required=True)
    parser.add_argument("--json16", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, default=pathlib.Path("WQY_GB2312_MultiSize.epf"))
    args = parser.parse_args()
    build(args.bdf_dir, args.json16, args.output)

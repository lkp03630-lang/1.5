#!/usr/bin/env python3
"""Extract real 16px glyphs from u8g2_wqy's compressed font using U8g2's bit/RLE format."""
import ast
import json
import pathlib
import re
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / "u8g2_wqy-master.zip"
OUT = ROOT / "u8g2_wqy_gb2312_16px.json"
SOURCE = "u8g2_wqy-master/src/u8g2_font_wqy.c"
SYMBOL = "u8g2_font_wqy16_t_gb2312"
HEADER_SIZE = 23

def gb2312_codepoints():
    out = set()
    for lead in range(0xB0, 0xF8):
        for trail in range(0xA1, 0xFF):
            try:
                ch = bytes((lead, trail)).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch) == 1:
                out.add(ord(ch))
    return out

def decode_c_string(token):
    """Decode one C string literal, including C's greedy hexadecimal escapes."""
    out = bytearray()
    body = token[1:-1]
    i = 0
    simple = {"a": 7, "b": 8, "f": 12, "n": 10, "r": 13, "t": 9, "v": 11,
              "\\": 92, '"': 34, "'": 39, "?": 63}
    while i < len(body):
        ch = body[i]
        if ch != "\\":
            out.extend(ch.encode("latin1"))
            i += 1
            continue
        i += 1
        if i >= len(body):
            raise ValueError("trailing backslash in C string")
        esc = body[i]
        if esc in simple:
            out.append(simple[esc])
            i += 1
        elif esc == "x":
            i += 1
            start = i
            while i < len(body) and body[i] in "0123456789abcdefABCDEF":
                i += 1
            if i == start:
                raise ValueError("empty C hexadecimal escape")
            out.append(int(body[start:i], 16) & 0xff)
        elif esc in "01234567":
            start = i
            while i < len(body) and i - start < 3 and body[i] in "01234567":
                i += 1
            out.append(int(body[start:i], 8) & 0xff)
        elif esc == "\n":
            i += 1
        else:
            # C permits implementation-defined escapes; retain escaped byte.
            out.extend(esc.encode("latin1"))
            i += 1
    return bytes(out)

def c_array(source, symbol):
    m = re.search(
        r"const\s+uint8_t\s+" + re.escape(symbol) +
        r"\s*\[\s*(\d+)\s*\][^=]*=",
        source, re.S
    )
    if not m:
        raise ValueError("C array not found: " + symbol)
    declared = int(m.group(1))
    i = m.end()
    start = i
    in_string = False
    escaped = False
    while i < len(source):
        ch = source[i]
        if in_string:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                in_string = False
        else:
            if ch == '"':
                in_string = True
            elif ch == ';':
                break
        i += 1
    if i >= len(source):
        raise ValueError("unterminated C array initializer: " + symbol)
    literals = re.findall(r'"(?:\\.|[^"\\])*"', source[start:i])
    if not literals:
        raise ValueError("No C string literals found for " + symbol)
    data = b"".join(decode_c_string(x) for x in literals)
    # Adjacent C string literals form one string and receive one final NUL.
    if len(data) == declared - 1:
        data += bytes((0,))
    if len(data) != declared:
        raise ValueError(f"{symbol}: declared {declared} bytes, C-decoded {len(data)}")
    return data

class Bits:
    def __init__(self, data, pos=0):
        self.data = data
        self.byte = pos
        self.bit = 0

    def get(self, count):
        if count == 0:
            return 0
        value = 0
        for i in range(count):
            if self.byte >= len(self.data):
                raise ValueError("compressed glyph bitstream overrun")
            value |= ((self.data[self.byte] >> self.bit) & 1) << i
            self.bit += 1
            if self.bit == 8:
                self.bit = 0
                self.byte += 1
        return value

    def signed(self, count):
        return self.get(count) - (1 << (count - 1))

def decode_glyph(data, start, info):
    b = Bits(data, start)
    width = b.get(info[4])
    height = b.get(info[5])
    xoff = b.signed(info[6])
    yoff = b.signed(info[7])
    advance = b.signed(info[8])
    if width > 64 or height > 64:
        raise ValueError(f"implausible glyph dimensions {width}x{height}")
    rows = [[0] * width for _ in range(height)]
    x = y = 0

    def run(length, foreground):
        nonlocal x, y
        remaining = length
        while True:
            if y >= height:
                # U8g2 may consume a trailing run after the final row; the
                # glyph bitmap is bounded by its declared BBX, so clip it.
                return
            rem = width - x
            if rem <= 0:
                raise ValueError("invalid RLE cursor")
            current = min(remaining, rem)
            if foreground:
                for xx in range(x, x + current):
                    rows[y][xx] = 1
            if remaining < rem:
                x += remaining
                return
            remaining -= rem
            x = 0
            y += 1
            if remaining == 0:
                return

    loops = 0
    while True:
        a = b.get(info[2])
        c = b.get(info[3])
        while True:
            run(a, False)
            run(c, True)
            loops += 1
            if loops > width * height * 4 + 64:
                raise ValueError("RLE loop guard triggered")
            if b.get(1) == 0:
                break
        if y >= height:
            break
    return {
        "w": width, "h": height, "x": xoff, "y": yoff,
        "adv": advance,
        "rows": ["".join("1" if v else "0" for v in row) for row in rows],
    }

def extract(data, wanted):
    info = list(data[:HEADER_SIZE])
    if len(info) != HEADER_SIZE:
        raise ValueError("short U8g2 font header")
    index_start = HEADER_SIZE + ((data[21] << 8) | data[22]) + 1
    if index_start < HEADER_SIZE or index_start + 4 > len(data):
        raise ValueError("invalid Unicode lookup-table offset")
    found = {}
    # Match u8g2_font_get_glyph_data(): each jump offset is added
    # to the current glyph-block pointer, not to the index-table base.
    for cp in sorted(wanted):
        table = index_start
        block = index_start
        last = -1
        for _ in range(65536):
            if table + 4 > len(data):
                break
            rel = (data[table] << 8) | data[table + 1]
            last = (data[table + 2] << 8) | data[table + 3]
            block += rel
            table += 4
            if last >= cp:
                break
        if last < cp or block + 3 > len(data):
            continue
        p = block
        for _ in range(65536):
            if p + 3 > len(data):
                break
            code = (data[p] << 8) | data[p + 1]
            if code == 0:
                break
            size = data[p + 2]
            if size < 3 or p + size > len(data):
                raise ValueError(f"bad glyph record size at {p}: code=0x{code:04x} size={size} bytes={data[p:p+16].hex()}")
            if code == cp:
                try:
                    g = decode_glyph(data, p + 3, info)
                except Exception as exc:
                    print("DECODE_ERROR", hex(cp), "record", p, "size", size, "raw", data[p:p+24].hex(), "error", repr(exc))
                    raise
                g.update({"cp": cp})
                found[cp] = g
                break
            p += size
    return found, info, index_start

def main():
    with zipfile.ZipFile(ARCHIVE) as z:
        source = z.read(SOURCE).decode("utf-8")
    data = c_array(source, SYMBOL)
    wanted = gb2312_codepoints()
    index_start = HEADER_SIZE + ((data[21] << 8) | data[22]) + 1
    print("INDEX_START", index_start)
    b1 = index_start + ((data[index_start] << 8) | data[index_start+1])
    b2 = b1 + ((data[index_start+4] << 8) | data[index_start+5])
    print("BLOCK1", b1, data[b1:b1+32].hex())
    print("BLOCK2", b2, data[b2:b2+32].hex())
    alt2 = index_start + ((data[index_start+4] << 8) | data[index_start+5])
    print("BLOCK2_ALT_ABSOLUTE", alt2, data[alt2:alt2+32].hex())
    p = b2
    for n in range(8):
        code = (data[p] << 8) | data[p+1]
        size = data[p+2]
        payload = data[p+3:p+3+8]
        print("REC2", n, hex(code), size, payload.hex())
        p += size
    for shift in range(4):
        t = index_start + shift
        rel = (data[t] << 8) | data[t+1]
        last = (data[t+2] << 8) | data[t+3]
        pos = t + rel
        print("SHIFT", shift, "head", data[t:t+12].hex(), "rel", rel, "last", hex(last), "blockpos", pos, "block", data[pos:pos+16].hex())
    glyphs, info, index_start = extract(data, wanted)
    missing = sorted(wanted - set(glyphs))
    payload = {
        "format": "U8G2-WQY-16px-reference-v1",
        "font": SYMBOL,
        "source": SOURCE,
        "decoder": "U8g2 compressed font bit/RLE format; 23-byte font header and Unicode block index",
        "header": {
            "glyph_count": info[0], "bbx_mode": info[1],
            "bits_per_0": info[2], "bits_per_1": info[3],
            "bits_per_width": info[4], "bits_per_height": info[5],
            "bits_per_x": info[6], "bits_per_y": info[7],
            "bits_per_advance": info[8], "max_width": info[9],
            "max_height": info[10], "font_x_offset": info[11],
            "font_y_offset": info[12], "unicode_index_offset": (data[21] << 8) | data[22],
            "index_absolute_offset": index_start
        },
        "glyph_count": len(glyphs), "requested_count": len(wanted),
        "missing_count": len(missing), "missing_codepoints": missing,
        "glyphs": [dict(cp=cp, **{k:v for k,v in glyphs[cp].items() if k != "cp"}) for cp in sorted(glyphs)]
    }
    OUT.write_text(json.dumps(payload, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
    print("U8G2 16px symbol bytes:", len(data), "header:", info[:23])
    print("GB2312 requested:", len(wanted), "decoded:", len(glyphs), "missing:", len(missing), "JSON bytes:", OUT.stat().st_size)
    for ch in "测中国文贝人读横":
        g = glyphs.get(ord(ch))
        print("SAMPLE", ch, "MISSING" if not g else f'{g["w"]}x{g["h"]} offset=({g["x"]},{g["y"]}) adv={g["adv"]}')
        if g:
            for row in g["rows"]:
                print(row.replace("1", "#").replace("0", "."))
    if len(glyphs) < 6500:
        raise SystemExit("U8g2 16px extraction incomplete")
    if missing:
        raise SystemExit("GB2312 codepoints missing from U8g2 font")
    # Sanity: every decoded row must match its declared width.
    for g in glyphs.values():
        if len(g["rows"]) != g["h"] or any(len(row) != g["w"] for row in g["rows"]):
            raise SystemExit("decoded glyph geometry validation failed")

if __name__ == "__main__":
    main()

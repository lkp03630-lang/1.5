#!/usr/bin/env python3
"""Build a native WQY 16px GB2312 EPF2 v1 file from the verified U8g2 JSON."""
import argparse, hashlib, json, pathlib, struct

HEADER_SIZE=32
ENTRY_SIZE=24
FONT_PX=16

def pack_rows(rows, width, height):
    if len(rows) != height or any(len(row) != width for row in rows):
        raise ValueError(f"invalid bitmap geometry: {width}x{height}")
    stride=(width+7)//8
    out=bytearray(stride*height)
    for y,row in enumerate(rows):
        for x,bit in enumerate(row):
            if bit not in "01":
                raise ValueError("bitmap rows must contain only 0 and 1")
            if bit == "1":
                out[y*stride+(x>>3)] |= 0x80>>(x&7)
    return bytes(out)

def build(doc):
    if doc.get("format") != "U8G2-WQY-16px-verified-reference-v1":
        raise ValueError("input is not the verified WQY 16px reference")
    glyphs=doc.get("glyphs",[])
    if (len(glyphs),doc.get("glyph_count"),doc.get("requested_count"),
        doc.get("missing_count"),doc.get("ambiguous_count")) != (6763,6763,6763,0,0):
        raise ValueError("expected 6763 glyphs, missing=0, ambiguous=0")
    entries=[]
    previous=-1
    for g in sorted(glyphs,key=lambda item:item["cp"]):
        cp=int(g["cp"]); w=int(g["w"]); h=int(g["h"])
        advance=int(g["adv"]); bx=int(g["x"])
        # U8g2 y_offset is baseline-relative; EPF2 stores bitmap_top.
        by=-int(g["y"])
        if cp<=previous or not (0<=cp<=0x10ffff and 0<w<=255 and 0<h<=255):
            raise ValueError(f"invalid or duplicate glyph U+{cp:04X}")
        if any(not -32768<=v<=32767 for v in (advance,bx,by)):
            raise ValueError(f"metric overflow at U+{cp:04X}")
        entries.append((cp,pack_rows(g["rows"],w,h),w,h,advance,bx,by))
        previous=cp
    index_offset=HEADER_SIZE
    data_offset=HEADER_SIZE+len(entries)*ENTRY_SIZE
    output=bytearray(data_offset+sum(len(e[1]) for e in entries))
    struct.pack_into("<4sHHIIIIHHHH",output,0,b"EPF2",1,HEADER_SIZE,0,
                     len(entries),index_offset,data_offset,ENTRY_SIZE,FONT_PX,FONT_PX,0)
    offset=data_offset
    for i,(cp,bits,w,h,advance,bx,by) in enumerate(entries):
        pos=index_offset+i*ENTRY_SIZE
        struct.pack_into("<IIIHHhhhH",output,pos,cp,offset,len(bits),w,h,
                         advance,bx,by,0)
        output[offset:offset+len(bits)]=bits
        offset+=len(bits)
    return bytes(output),entries

def validate(data,entries):
    fields=struct.unpack_from("<4sHHIIIIHHHH",data,0)
    assert fields==(b"EPF2",1,32,0,6763,32,32+6763*24,24,16,16,0)
    cursor=32+6763*24
    previous=-1
    for i,source in enumerate(entries):
        pos=32+i*24
        cp,offset,length,w,h,advance,bx,by,reserved=struct.unpack_from("<IIIHHhhhH",data,pos)
        assert cp>previous and cp==source[0]
        assert (w,h,advance,bx,by)==source[2:]
        assert offset==cursor and length==((w+7)//8)*h and reserved==0
        assert data[offset:offset+length]==source[1]
        if w%8:
            pad=(1<<(8-w%8))-1
            for y in range(h):
                assert data[offset+y*((w+7)//8)+(w+7)//8-1]&pad==0
        cursor+=length
        previous=cp
    assert cursor==len(data)
    return {"format":"EPF2 v1","glyphs":len(entries),"bytes":len(data),
            "font_px":[16,16],"first_codepoint":f"U+{entries[0][0]:04X}",
            "last_codepoint":f"U+{entries[-1][0]:04X}",
            "sha256":hashlib.sha256(data).hexdigest()}

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("input",type=pathlib.Path,help="verified WQY JSON")
    parser.add_argument("output",type=pathlib.Path,help="output .epf")
    args=parser.parse_args()
    doc=json.loads(args.input.read_text(encoding="utf-8"))
    data,entries=build(doc)
    report=validate(data,entries)
    args.output.write_bytes(data)
    args.output.with_suffix(args.output.suffix+".json").write_text(
        json.dumps(report,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(report,ensure_ascii=False))

if __name__=="__main__":
    main()

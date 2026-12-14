#!/usr/bin/env python3
"""Preserve legacy annotation coordinates as references only; never translate or apply them."""
import argparse,csv,json,pathlib,struct

def parse(path):
    data=path.read_bytes()
    if len(data)<24: raise ValueError("short VLW")
    head=struct.unpack(">6i",data[:24]); count=head[0]
    if count<=0 or count>100000: raise ValueError("invalid glyph count")
    records=[]; pos=24
    # Processing VLW stores all glyph records first, followed by all alpha bitmaps.
    for i in range(count):
        if pos+28>len(data): raise ValueError(f"truncated glyph record {i}")
        cp,h,w,adv,top,left,_=struct.unpack(">7i",data[pos:pos+28]); pos+=28
        if w<=0 or h<=0 or w*h>1000000: raise ValueError(f"invalid glyph dimensions {i}: {w}x{h}")
        records.append((cp,h,w,adv,top,left))
    glyphs={}
    for i,(cp,h,w,adv,top,left) in enumerate(records):
        size=w*h
        if pos+size>len(data): raise ValueError(f"truncated glyph bitmap {i}")
        glyphs[cp]={"w":w,"h":h,"adv":adv,"top":top,"left":left,"alpha":list(data[pos:pos+size])}
        pos+=size
    if pos!=len(data): raise ValueError(f"trailing bytes {len(data)-pos}")
    return glyphs

def main():
    ap=argparse.ArgumentParser()
    for name in ("vlw","annotations","reference","out"):
        ap.add_argument("--"+name,required=True,type=pathlib.Path)
    args=ap.parse_args()
    old=parse(args.vlw)
    annotations=json.loads(args.annotations.read_text(encoding="utf-8"))
    refs=json.loads(args.reference.read_text(encoding="utf-8"))
    new={int(item["cp"]):item for item in refs if not item.get("missing",False)}
    rows=[]
    for item in annotations["annotations"]:
        cp=int(item["codepoint"][2:],16)
        if cp not in old: raise ValueError(f"annotated glyph absent from VLW: U+{cp:04X}")
        glyph=old[cp]; x=int(item["x"]); y=int(item["y"])
        if not (0<=x<glyph["w"] and 0<=y<glyph["h"]):
            raise ValueError(f"legacy annotation out of bounds: {item}")
        target=new.get(cp)
        rows.append({
            "codepoint":item["codepoint"],"char":item["char"],"action":item["action"],
            "legacy_x":x,"legacy_y":y,"legacy_width":glyph["w"],"legacy_height":glyph["h"],
            "legacy_alpha":glyph["alpha"][y*glyph["w"]+x],
            "new_reference_present":bool(target),
            "new_width":target["w"] if target else "",
            "new_height":target["h"] if target else "",
            "new_bitmap_left":target["bx"] if target else "",
            "new_bitmap_top":target["by"] if target else "",
            "coordinate_transfer":"FORBIDDEN_NOT_PERFORMED",
            "annotation_status":"LEGACY_REFERENCE_ONLY_REQUIRES_VISUAL_REVIEW",
            "auto_applied":0
        })
    args.out.parent.mkdir(parents=True,exist_ok=True)
    with args.out.open("w",newline="",encoding="utf-8-sig") as handle:
        writer=csv.DictWriter(handle,fieldnames=list(rows[0]))
        writer.writeheader(); writer.writerows(rows)
    print(f"VLW_PARSE=PASS glyphs={len(old)} annotations={len(rows)}")
    print("COORDINATE_TRANSLATION=DISABLED; PIXEL_MOVEMENT=NONE; AUTO_APPLIED=0")
    print("ANNOTATIONS=LEGACY_REFERENCE_ONLY; NEW_GLYPH_COORDINATES=NOT_ASSIGNED")

if __name__=="__main__":
    main()

#!/usr/bin/env python3
"""Build a single WQY EPF2M container: native 12/13/14/15px BDF plus verified 16px U8g2."""
import argparse, hashlib, json, pathlib, struct

EH, EE, CH, CE = 32, 24, 16, 16
SOURCES = {12:"wenquanyi_9pt.bdf", 13:"wenquanyi_10pt.bdf",
           14:"wenquanyi_13px.bdf", 15:"wenquanyi_11pt.bdf"}

def pack(rows, w, h):
    stride=(w+7)//8; out=bytearray(stride*h)
    if len(rows)!=h or any(len(r)!=w for r in rows): raise ValueError("invalid bitmap geometry")
    for y,row in enumerate(rows):
        for x,v in enumerate(row):
            if v: out[y*stride+(x>>3)] |= 0x80>>(x&7)
    return bytes(out)

def parse_bdf(path, required):
    lines=path.read_text(encoding="latin1").splitlines()
    size=asc=desc=None; glyphs={}; i=0
    while i<len(lines):
        s=lines[i]
        if s.startswith("SIZE "): size=int(s.split()[1])
        elif s.startswith("FONT_ASCENT "): asc=int(s.split()[1])
        elif s.startswith("FONT_DESCENT "): desc=int(s.split()[1])
        elif s.startswith("STARTCHAR "):
            cp=dw=None; bbx=None; rows=[]; i+=1
            while i<len(lines) and lines[i].strip()!="ENDCHAR":
                t=lines[i].strip()
                if t.startswith("ENCODING "): cp=int(t.split()[1])
                elif t.startswith("DWIDTH "): dw=int(t.split()[1])
                elif t.startswith("BBX "): bbx=tuple(map(int,t.split()[1:5]))
                elif t=="BITMAP":
                    i+=1
                    while i<len(lines) and lines[i].strip()!="ENDCHAR":
                        rows.append(lines[i].strip()); i+=1
                    break
                i+=1
            if cp in required and dw is not None and bbx:
                w,h,xoff,yoff=bbx
                if not (0<w<=16 and 0<h<=16): raise ValueError(f"{path.name}: BBX out of bounds U+{cp:04X} {bbx}")
                stride=(w+7)//8
                if len(rows)!=h: raise ValueError(f"{path.name}: bad row count U+{cp:04X}")
                pixels=[]
                for hx in rows:
                    b=bytes.fromhex(hx)
                    if len(b)!=stride: raise ValueError(f"{path.name}: bad row bytes U+{cp:04X}")
                    pixels.append([(b[x>>3]>>(7-(x&7)))&1 for x in range(w)])
                glyphs[cp]=(pack(pixels,w,h),w,h,dw,xoff,-yoff)
        i+=1
    miss=required-set(glyphs)
    if miss: raise ValueError(f"{path.name}: missing {len(miss)} glyphs, first={sorted(miss)[:8]}")
    return size,asc,desc,glyphs

def parse_json16(path):
    d=json.loads(path.read_text(encoding="utf-8"))
    if d.get("format")!="U8G2-WQY-16px-verified-reference-v1" or (d.get("glyph_count"),d.get("missing_count"),d.get("ambiguous_count"))!=(6763,0,0):
        raise ValueError("unverified 16px WQY JSON")
    out={}
    for g in d["glyphs"]:
        w,h=int(g["w"]),int(g["h"])
        out[int(g["cp"])]=(pack([[c=="1" for c in row] for row in g["rows"]],w,h),w,h,int(g["adv"]),int(g["x"]),-int(g["y"]))
    return out

def epf_block(px,glyphs):
    cps=sorted(glyphs)
    if len(cps)!=6763: raise ValueError(f"{px}px glyph count {len(cps)}")
    dataoff=EH+len(cps)*EE
    out=bytearray(dataoff+sum(len(glyphs[c][0]) for c in cps))
    struct.pack_into("<4sHHIIIIHHHH",out,0,b"EPF2",1,EH,0,len(cps),EH,dataoff,EE,px,px,0)
    off=dataoff
    for i,cp in enumerate(cps):
        bits,w,h,adv,bx,by=glyphs[cp]
        if w>16 or h>16 or len(bits)>32: raise ValueError(f"glyph U+{cp:04X} exceeds 16px reader limits")
        struct.pack_into("<IIIHHhhhH",out,EH+i*EE,cp,off,len(bits),w,h,adv,bx,by,0)
        out[off:off+len(bits)]=bits; off+=len(bits)
    assert off==len(out)
    # Verify ordered index, offsets, geometry, and every copied bitmap.
    cursor=dataoff
    for i,cp in enumerate(cps):
        got,pos,n,w,h,adv,bx,by,res=struct.unpack_from("<IIIHHhhhH",out,EH+i*EE)
        src=glyphs[cp]
        assert got==cp and pos==cursor and n==len(src[0]) and (w,h,adv,bx,by)==src[1:] and res==0
        assert out[pos:pos+n]==src[0]; cursor+=n
    return bytes(out)

def build(bdfdir,json16,outpath):
    d=json.loads(json16.read_text(encoding="utf-8"))
    required={int(g["cp"]) for g in d["glyphs"]}
    blocks={}; report={}
    for px,name in SOURCES.items():
        size,asc,desc,g=parse_bdf(bdfdir/name,required)
        if size!=px: raise ValueError(f"{name}: declared SIZE {size}, expected {px}")
        blocks[px]=epf_block(px,g)
        report[str(px)]={"source":name,"ascent":asc,"descent":desc,"glyphs":len(g),"sha256":hashlib.sha256(blocks[px]).hexdigest()}
    blocks[16]=epf_block(16,parse_json16(json16))
    report["16"]={"source":"verified U8g2 WQY reference JSON","glyphs":6763,"sha256":hashlib.sha256(blocks[16]).hexdigest()}
    sizes=sorted(blocks); doff=CH; start=doff+len(sizes)*CE
    out=bytearray(start+sum(len(blocks[p]) for p in sizes))
    struct.pack_into("<4sHHHHI",out,0,b"E2MF",1,CH,len(sizes),CE,doff)
    cursor=start
    for i,px in enumerate(sizes):
        b=blocks[px]; struct.pack_into("<HHIII",out,doff+i*CE,px,0,cursor,len(b),6763)
        out[cursor:cursor+len(b)]=b; cursor+=len(b)
    assert cursor==len(out)
    for i,px in enumerate(sizes):
        p,flags,off,n,count=struct.unpack_from("<HHIII",out,doff+i*CE)
        assert p==px and flags==0 and count==6763 and off+n<=len(out) and out[off:off+4]==b"EPF2"
    outpath.write_bytes(out)
    result={"format":"EPF2M v1","sizes_px":sizes,"glyphs_per_size":6763,"total_glyphs":6763*len(sizes),"bytes":len(out),"sha256":hashlib.sha256(out).hexdigest(),"blocks":report}
    outpath.with_suffix(outpath.suffix+".json").write_text(json.dumps(result,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    print(json.dumps(result,ensure_ascii=False,indent=2))

if __name__=="__main__":
    p=argparse.ArgumentParser(); p.add_argument("--bdf-dir",type=pathlib.Path,required=True); p.add_argument("--json16",type=pathlib.Path,required=True); p.add_argument("--output",type=pathlib.Path,default=pathlib.Path("WQY_GB2312_MultiSize.epf")); a=p.parse_args()
    build(a.bdf_dir,a.json16,a.output)

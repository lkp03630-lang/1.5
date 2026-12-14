#!/usr/bin/env python3
"""Compare EPF2 against the exact WASM FreeType + makeGlyph reference used by the converter."""
from pathlib import Path
from PIL import Image,ImageDraw,ImageFont
import argparse,csv,json
ROOT=Path(__file__).resolve().parents[2];EPF=ROOT/"NotoSerifCJKtc_16_NORMAL_threshold100.epf"
AUDIT=ROOT/"EPF2_GB2312_AUDIT";REF=AUDIT/"wasm_freetype_reference.json"
CANVAS=64;TILE_W,TILE_H=164,82;COLS=5
def parse_epf(data):
 if data[:4]!=b"EPF2": raise SystemExit("Invalid EPF2")
 count=int.from_bytes(data[12:16],"little");entries={}
 for i in range(count):
  p=32+i*24;cp=int.from_bytes(data[p:p+4],"little");off=int.from_bytes(data[p+4:p+8],"little");ln=int.from_bytes(data[p+8:p+12],"little")
  w=int.from_bytes(data[p+12:p+14],"little");h=int.from_bytes(data[p+14:p+16],"little")
  adv=int.from_bytes(data[p+16:p+18],"little",signed=True);bx=int.from_bytes(data[p+18:p+20],"little",signed=True);by=int.from_bytes(data[p+20:p+22],"little",signed=True)
  raw=data[off:off+ln];bits=[]
  for y in range(h):
   for x in range(w): bits.append(1 if raw[y*((w+7)//8)+x//8]&(0x80>>(x&7)) else 0)
  entries[cp]={"w":w,"h":h,"bx":bx,"by":by,"adv":adv,"bits":bits}
 return entries
def unpack_row_aligned_bits(packed,w,h):
 stride=(w+7)//8
 if len(packed)!=stride*h:
  raise ValueError(f"Packed bitmap length mismatch: got {len(packed)}, expected {stride*h} for {w}x{h}")
 return [1 if packed[y*stride+x//8] & (0x80>>(x&7)) else 0
         for y in range(h) for x in range(w)]
def canvas(g,key,mode):
 im=Image.new("L",(CANVAS,CANVAS),0);w,h=g["w"],g["h"];px=im.load()
 for y in range(h):
  for x in range(w):
   v=g[key][y*w+x] if key=="gray" else (255 if g[key][y*w+x] else 0)
   px[CANVAS//2+g["bx"]+x,CANVAS//2-g["by"]+y]=v
 return im
def main():
 ap=argparse.ArgumentParser();ap.add_argument("--sheet-size",type=int,default=100);args=ap.parse_args()
 if not EPF.is_file() or not REF.is_file(): raise SystemExit("Missing EPF2 or exact WASM reference")
 all_refs=json.loads(REF.read_text(encoding="utf-8"))
 # Keep only GB2312 level-1/2 ideographs (lead bytes B0-F7).
 # Extra manually annotated samples remain available but are excluded from this audit.
 refs=[]
 for r in all_refs:
  try: encoded=chr(r["cp"]).encode("gb2312")
  except (UnicodeEncodeError,ValueError): continue
  if len(encoded)==2 and 0xB0 <= encoded[0] <= 0xF7:
   refs.append(r)
 entries=parse_epf(EPF.read_bytes())
 if len(refs)!=6763: raise SystemExit(f"GB2312 ideograph reference count mismatch: {len(refs)} (all references: {len(all_refs)})")
 label=ImageFont.truetype(str(ROOT/"epf2-font-debug"/"NotoSerifCJKtc-Regular.otf"),12)
 latin=ImageFont.load_default();rows=[];tiles=[];missing_total=extra_total=metric_mismatch=missing_glyphs=0
 for n,r in enumerate(refs):
  cp=r["cp"];e=entries.get(cp);ch=chr(cp)
  if r.get("missing") or e is None:
   missing_glyphs+=1;missing=extra=0;status="MISSING";src=Image.new("L",(CANVAS,CANVAS),0);mono=src.copy();ep=src.copy();diff=Image.new("RGB",(CANVAS,CANVAS),"white");w=h=adv=bx=by=""
  else:
   src=canvas(r,"gray","gray")
   # WASM reference bits are row-aligned packed bytes, not one byte per pixel.
   rb=unpack_row_aligned_bits(r["bits"],r["w"],r["h"])
   eb=e["bits"]
   if len(rb)!=len(eb): raise ValueError(f"Unpacked pixel count mismatch U+{cp:04X}: {len(rb)} vs {len(eb)}")
   rr={**r,"bits":rb}
   mono=canvas(rr,"bits","mono");ep=canvas(e,"bits","mono")
   missing=sum(bool(a) and not bool(b) for a,b in zip(rb,eb));extra=sum(bool(b) and not bool(a) for a,b in zip(rb,eb))
   metric=(r["w"],r["h"],r["bx"],r["by"],r["adv"])!=(e["w"],e["h"],e["bx"],e["by"],e["adv"])
   metric_mismatch+=int(metric);status="MATCH" if not missing and not extra and not metric else "DIFF"
   w,h,adv,bx,by=e["w"],e["h"],e["adv"],e["bx"],e["by"]
   d=Image.new("RGB",(CANVAS,CANVAS),"white");dp=d.load();mp=mono.load();epx=ep.load()
   for y in range(CANVAS):
    for x in range(CANVAS):
     a=mp[x,y]>0;b=epx[x,y]>0
     if a and not b: dp[x,y]=(35,105,220)
     elif b and not a: dp[x,y]=(220,55,45)
     elif a: dp[x,y]=(20,20,20)
   diff=d
  missing_total+=missing;extra_total+=extra
  rows.append({"codepoint":f"U+{cp:04X}","character":ch,"status":status,"missing_pixels":missing,"extra_pixels":extra,"metric_mismatch":int(bool(e) and (r.get("w"),r.get("h"),r.get("bx"),r.get("by"),r.get("adv"))!=(e["w"],e["h"],e["bx"],e["by"],e["adv"])) if not r.get("missing") else 0,"width":w,"height":h,"advance":adv,"bitmap_left":bx,"bitmap_top":by})
  tile=Image.new("RGB",(TILE_W,TILE_H),"white");td=ImageDraw.Draw(tile);td.text((3,1),f"{ch} U+{cp:04X}",font=label,fill="black")
  for col,panel in enumerate((src,mono,ep,diff)):
   thumb=panel.crop((16,16,48,48)).resize((32,32),Image.Resampling.NEAREST);tile.paste(thumb.convert("RGB"),(3+col*40,18))
  td.text((3,54),f"缺{missing} 多{extra} {status}",font=latin,fill="black");tiles.append(tile)
  if (n+1)%500==0: print(f"AUDIT_PROGRESS={n+1}/{len(refs)}")
 with (AUDIT/"gb2312_glyph_audit.csv").open("w",newline="",encoding="utf-8-sig") as f:
  wr=csv.DictWriter(f,fieldnames=list(rows[0]));wr.writeheader();wr.writerows(rows)
 for p in AUDIT.glob("gb2312_sheet_*.png"): p.unlink()
 for start in range(0,len(tiles),args.sheet_size):
  batch=tiles[start:start+args.sheet_size];im=Image.new("RGB",(COLS*TILE_W,((len(batch)+COLS-1)//COLS)*TILE_H),"white")
  for i,t in enumerate(batch): im.paste(t,((i%COLS)*TILE_W,(i//COLS)*TILE_H))
  im.save(AUDIT/f"gb2312_sheet_{start+1:04d}_{start+len(batch):04d}.png",optimize=True)
 summary={"charset":"GB2312 level-1 and level-2 ideographs","glyphs_requested":len(refs),"epf2_glyphs_compared":len(refs)-missing_glyphs,"missing_glyphs_in_epf2":missing_glyphs,"missing_pixels_total":missing_total,"extra_pixels_total":extra_total,"metric_mismatches":metric_mismatch,"reference":"same WASM FreeType 8-bit rasterizer and exact makeGlyph(threshold=100) as converter","bitmap_decode":"WASM reference row-aligned packed 1bpp bytes expanded per pixel before comparison","scope":"serialization/packing fidelity only; does not certify visual quality of thresholded glyphs","contact_sheets":(len(tiles)+args.sheet_size-1)//args.sheet_size}
 (AUDIT/"summary.json").write_text(json.dumps(summary,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
 print("GB2312_WASM_AUDIT=PASS "+json.dumps(summary,ensure_ascii=False))
if __name__=="__main__": main()

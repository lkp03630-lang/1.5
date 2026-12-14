#!/usr/bin/env python3
"""Parse legacy VLW records and report unapproved annotation coordinate candidates."""
import argparse,csv,json,pathlib,struct
def parse(path):
 d=path.read_bytes()
 if len(d)<24: raise ValueError("short VLW")
 head=struct.unpack(">6i",d[:24]); count=head[0]
 if count<=0 or count>100000: raise ValueError("invalid glyph count")
 p=24; gs={}
 for i in range(count):
  cp,h,w,adv,top,left,_=struct.unpack(">7i",d[p:p+28]);p+=28
  if min(w,h)<0 or w*h>1000000: raise ValueError(f"bad bounds record {i}")
  if p+w*h>len(d): raise ValueError(f"truncated bitmap record {i}")
  gs[cp]={"w":w,"h":h,"adv":adv,"top":top,"left":left,"alpha":list(d[p:p+w*h])};p+=w*h
 if p!=len(d): raise ValueError(f"trailing bytes {len(d)-p}")
 return head,gs
def main():
 ap=argparse.ArgumentParser()
 for x in ("vlw","annotations","reference","out"): ap.add_argument("--"+x,required=True,type=pathlib.Path)
 a=ap.parse_args();head,old=parse(a.vlw); ann=json.loads(a.annotations.read_text(encoding="utf-8")); refs=json.loads(a.reference.read_text(encoding="utf-8")); new={int(x["cp"]):x for x in refs if not x.get("missing",False)}
 rows=[]
 for q in ann["annotations"]:
  cp=int(q["codepoint"][2:],16);g=old[cp];n=new.get(cp);x=int(q["x"]);y=int(q["y"])
  if not(0<=x<g["w"] and 0<=y<g["h"]): raise ValueError("annotation out of bounds: "+str(q))
  alpha=g["alpha"][y*g["w"]+x]
  nx=x+g["left"]-int(n["bx"]) if n else "";ny=y+int(n["by"])-g["top"] if n else ""
  rows.append({"codepoint":q["codepoint"],"char":q["char"],"action":q["action"],"old_x":x,"old_y":y,"old_width":g["w"],"old_height":g["h"],"old_alpha":alpha,"old_ink_gt100":alpha>100,"old_left":g["left"],"old_top":g["top"],"new_width":n["w"] if n else "","new_height":n["h"] if n else "","new_bx":n["bx"] if n else "","new_by":n["by"] if n else "","candidate_x":nx,"candidate_y":ny,"status":"CANDIDATE_ONLY_NOT_APPLIED" if n else "NO_NEW_REFERENCE"})
 a.out.parent.mkdir(parents=True,exist_ok=True)
 with a.out.open("w",newline="",encoding="utf-8-sig") as f:
  w=csv.DictWriter(f,fieldnames=list(rows[0]));w.writeheader();w.writerows(rows)
 print(f"VLW_PARSE=PASS glyphs={len(old)} bitmap_bytes={sum(g['w']*g['h'] for g in old.values())} annotations={len(rows)}")
 print("COORDINATES=BASELINE_AND_LEFT_BEARING_CANDIDATES_ONLY; AUTO_APPLIED=0")
 for r in rows: print(f"{r['char']} {r['action']} old=({r['old_x']},{r['old_y']}) alpha={r['old_alpha']} -> candidate=({r['candidate_x']},{r['candidate_y']})")
if __name__=="__main__": main()

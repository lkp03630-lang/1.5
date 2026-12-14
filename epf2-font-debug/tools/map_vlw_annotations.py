#!/usr/bin/env python3
"""Align legacy VLW glyph masks to same-rasterizer OTF references; never applies edits."""
import argparse,csv,json,pathlib,struct
def parse(path):
 d=path.read_bytes()
 if len(d)<24: raise ValueError("short VLW")
 head=struct.unpack(">6i",d[:24]);count=head[0]
 if count<=0 or count>100000: raise ValueError("invalid glyph count")
 # Processing VLW stores ALL 28-byte glyph records first, then all alpha bitmaps.
 records=[];p=24
 for i in range(count):
  if p+28>len(d): raise ValueError(f"truncated glyph record {i}")
  cp,h,w,adv,top,left,_=struct.unpack(">7i",d[p:p+28]);p+=28
  if w<=0 or h<=0 or w*h>1000000: raise ValueError(f"invalid glyph dimensions {i}: {w}x{h}")
  records.append((cp,h,w,adv,top,left))
 gs={}
 for i,(cp,h,w,adv,top,left) in enumerate(records):
  size=w*h
  if p+size>len(d): raise ValueError(f"truncated glyph bitmap {i}")
  gs[cp]={"w":w,"h":h,"adv":adv,"top":top,"left":left,"alpha":list(d[p:p+size])}
  p+=size
 if p!=len(d): raise ValueError(f"trailing bytes {len(d)-p}")
 return head,gs
def align(old,new,limit=5):
 ow,oh=old["w"],old["h"];nw,nh=new["w"],new["h"]
 ob=old["alpha"]; nb=new["gray"]
 scores=[]
 for dy in range(-limit,limit+1):
  for dx in range(-limit,limit+1):
   inter=union=0; absdiff=0;n=0
   for oy in range(oh):
    yy=oy+dy
    for ox in range(ow):
     xx=ox+dx
     a=ob[oy*ow+ox]>100
     b=0<=xx<nw and 0<=yy<nh and nb[yy*nw+xx]>100
     inter+=a and b;union+=a or b
     if 0<=xx<nw and 0<=yy<nh:
      absdiff+=abs(ob[oy*ow+ox]-nb[yy*nw+xx]);n+=1
   iou=inter/union if union else 1.0
   mae=absdiff/(255*n) if n else 1.0
   scores.append((iou,-mae,dx,dy))
 scores.sort(reverse=True)
 best=scores[0];second=scores[1] if len(scores)>1 else best
 return {"dx":best[2],"dy":best[3],"iou":best[0],"mae":-best[1],"runner_iou":second[0],"margin":best[0]-second[0]}
def main():
 ap=argparse.ArgumentParser()
 for x in ("vlw","annotations","reference","out"):ap.add_argument("--"+x,required=True,type=pathlib.Path)
 a=ap.parse_args();_,old=parse(a.vlw);ann=json.loads(a.annotations.read_text(encoding="utf-8"));refs=json.loads(a.reference.read_text(encoding="utf-8"));new={int(x["cp"]):x for x in refs if not x.get("missing",False)}
 rows=[];alignments={}
 for q in ann["annotations"]:
  cp=int(q["codepoint"][2:],16);g=old[cp];n=new.get(cp);x=int(q["x"]);y=int(q["y"])
  if not(0<=x<g["w"] and 0<=y<g["h"]):raise ValueError("annotation out of bounds "+str(q))
  alpha=g["alpha"][y*g["w"]+x]
  al=align(g,n) if n else None
  if al:
   nx=x+al["dx"];ny=y+al["dy"]
   inbounds=0<=nx<n["w"] and 0<=ny<n["h"]
   target_alpha=n["gray"][ny*n["w"]+nx] if inbounds else ""
   # Conservative label: even a strong mask alignment is not semantic approval.
   confidence="HIGH_GEOMETRIC" if al["iou"]>=0.82 and al["margin"]>=0.015 else ("MEDIUM_GEOMETRIC" if al["iou"]>=0.65 else "LOW_GEOMETRIC")
   status="REVIEW_REQUIRED_"+confidence if inbounds else "OUT_OF_BOUNDS_REVIEW"
  else:nx=ny=target_alpha="";inbounds=False;confidence="NONE";status="NO_NEW_REFERENCE";al={}
  rows.append({"codepoint":q["codepoint"],"char":q["char"],"action":q["action"],"old_x":x,"old_y":y,"old_width":g["w"],"old_height":g["h"],"old_alpha":alpha,"old_ink_gt100":alpha>100,"new_width":n["w"] if n else "","new_height":n["h"] if n else "","alignment_dx":al.get("dx",""),"alignment_dy":al.get("dy",""),"mask_iou":round(al.get("iou",0),4) if al else "","runner_up_iou":round(al.get("runner_iou",0),4) if al else "","score_margin":round(al.get("margin",0),4) if al else "","candidate_x":nx,"candidate_y":ny,"new_alpha_at_candidate":target_alpha,"confidence":confidence,"status":status})
  alignments[q["codepoint"]]=al
 a.out.parent.mkdir(parents=True,exist_ok=True)
 with a.out.open("w",newline="",encoding="utf-8-sig") as f:
  w=csv.DictWriter(f,fieldnames=list(rows[0]));w.writeheader();w.writerows(rows)
 print(f"VLW_PARSE=PASS glyphs={len(old)} annotations={len(rows)}")
 for cp,al in alignments.items():
  if al:print(f"ALIGN {cp}: dx={al['dx']} dy={al['dy']} IoU={al['iou']:.4f} margin={al['margin']:.4f}")
 print("ANNOTATIONS=REVIEW_ONLY; AUTO_APPLIED=0")
if __name__=="__main__":main()

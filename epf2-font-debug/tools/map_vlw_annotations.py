#!/usr/bin/env python3
"""Map legacy VLW annotations using font bearings; geometric mask fit is an independent cross-check."""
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
 ob=old["alpha"]; nb=new["gray"]; scores=[]
 for dy in range(-limit,limit+1):
  for dx in range(-limit,limit+1):
   inter=union=0; absdiff=0;n=0
   for oy in range(oh):
    yy=oy+dy
    for ox in range(ow):
     xx=ox+dx
     aa=ob[oy*ow+ox]>100
     bb=0<=xx<nw and 0<=yy<nh and nb[yy*nw+xx]>100
     inter+=aa and bb;union+=aa or bb
     if 0<=xx<nw and 0<=yy<nh:
      absdiff+=abs(ob[oy*ow+ox]-nb[yy*nw+xx]);n+=1
   iou=inter/union if union else 1.0
   mae=absdiff/(255*n) if n else 1.0
   scores.append((iou,-mae,dx,dy))
 scores.sort(reverse=True);best=scores[0];second=scores[1] if len(scores)>1 else best
 return {"dx":best[2],"dy":best[3],"iou":best[0],"mae":-best[1],"runner_iou":second[0],"margin":best[0]-second[0]}

def main():
 ap=argparse.ArgumentParser()
 for x in ("vlw","annotations","reference","out"):ap.add_argument("--"+x,required=True,type=pathlib.Path)
 a=ap.parse_args();_,old=parse(a.vlw)
 ann=json.loads(a.annotations.read_text(encoding="utf-8"))
 refs=json.loads(a.reference.read_text(encoding="utf-8"))
 new={int(x["cp"]):x for x in refs if not x.get("missing",False)}
 rows=[];alignments={}
 for q in ann["annotations"]:
  cp=int(q["codepoint"][2:],16);g=old[cp];n=new.get(cp);x=int(q["x"]);y=int(q["y"])
  if not(0<=x<g["w"] and 0<=y<g["h"]):raise ValueError("annotation out of bounds "+str(q))
  alpha=g["alpha"][y*g["w"]+x]
  if n:
   # Coordinates are anchored by the glyph's baseline and left side bearing,
   # not guessed from a whole-mask similarity search.
   metric_dx=g["left"]-n["bx"]
   metric_dy=n["by"]-g["top"]
   nx=x+metric_dx;ny=y+metric_dy
   inbounds=0<=nx<n["w"] and 0<=ny<n["h"]
   target_alpha=n["gray"][ny*n["w"]+nx] if inbounds else ""
   geom=align(g,n)
   agree=(metric_dx==geom["dx"] and metric_dy==geom["dy"])
   confidence="HIGH_GEOMETRIC" if geom["iou"]>=0.82 and geom["margin"]>=0.015 else ("MEDIUM_GEOMETRIC" if geom["iou"]>=0.65 else "LOW_GEOMETRIC")
   if not inbounds: status="OUT_OF_BOUNDS_REVIEW"
   elif not agree: status="METRIC_GEOMETRY_DISAGREE_REVIEW"
   else: status="REVIEW_REQUIRED_"+confidence
  else:
   metric_dx=metric_dy=nx=ny=target_alpha="";inbounds=False;geom={};agree=False;confidence="NONE";status="NO_NEW_REFERENCE"
  rows.append({
   "codepoint":q["codepoint"],"char":q["char"],"action":q["action"],
   "old_x":x,"old_y":y,"old_width":g["w"],"old_height":g["h"],
   "old_alpha":alpha,"old_ink_gt100":alpha>100,
   "old_left_bearing":g["left"],"old_top_extent":g["top"],
   "new_width":n["w"] if n else "","new_height":n["h"] if n else "",
   "new_bitmap_left":n["bx"] if n else "","new_bitmap_top":n["by"] if n else "",
   "metric_dx":metric_dx,"metric_dy":metric_dy,
   "geometric_dx":geom.get("dx",""),"geometric_dy":geom.get("dy",""),
   "metric_geometry_agree":agree,
   "mask_iou":round(geom.get("iou",0),4) if geom else "",
   "runner_up_iou":round(geom.get("runner_iou",0),4) if geom else "",
   "score_margin":round(geom.get("margin",0),4) if geom else "",
   "candidate_x":nx,"candidate_y":ny,"new_alpha_at_candidate":target_alpha,
   "confidence":confidence,"status":status
  })
  alignments[q["codepoint"]]=(metric_dx,metric_dy,geom,agree)
 a.out.parent.mkdir(parents=True,exist_ok=True)
 with a.out.open("w",newline="",encoding="utf-8-sig") as f:
  w=csv.DictWriter(f,fieldnames=list(rows[0]));w.writeheader();w.writerows(rows)
 print(f"VLW_PARSE=PASS glyphs={len(old)} annotations={len(rows)}")
 for cp,(dx,dy,geom,agree) in alignments.items():
  if geom: print(f"ALIGN {cp}: metric=({dx},{dy}) geometry=({geom['dx']},{geom['dy']}) agree={int(agree)} IoU={geom['iou']:.4f} margin={geom['margin']:.4f}")
 print("COORDINATES=FONT_METRICS; GEOMETRY=INDEPENDENT_CROSS_CHECK; ANNOTATIONS=REVIEW_ONLY; AUTO_APPLIED=0")
if __name__=="__main__":main()

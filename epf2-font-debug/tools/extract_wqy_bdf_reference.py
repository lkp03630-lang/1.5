#!/usr/bin/env python3
"""Extract the GB2312 subset from the bundled WenQuanYi 13px BDF."""
import json, pathlib, re, zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARCHIVE = ROOT / "u8g2_wqy-master.zip"
OUT = ROOT / "u8g2_wqy_gb2312_13px.json"
BDF = "u8g2_wqy-master/bdf/wenquanyi_13px.bdf"

def gb2312_codepoints():
    result=[]
    for lead in range(0xB0,0xF8):
        for trail in range(0xA1,0xFF):
            try:
                ch=bytes((lead,trail)).decode("gb2312")
            except UnicodeDecodeError:
                continue
            if len(ch)==1:
                result.append(ord(ch))
    return set(result)

wanted=gb2312_codepoints()
glyphs={}
with zipfile.ZipFile(ARCHIVE) as z:
    text=z.read(BDF).decode("ascii","replace")
for _, body in re.findall(r"STARTCHAR\\s+([^\\n]+)\\n(.*?)ENDCHAR", text, re.S):
    enc=re.search(r"^ENCODING\\s+(-?\\d+)",body,re.M)
    bb=re.search(r"^BBX\\s+(\\d+)\\s+(\\d+)\\s+(-?\\d+)\\s+(-?\\d+)",body,re.M)
    bm=re.search(r"^BITMAP\\s*\\n(.*)",body,re.M|re.S)
    if not (enc and bb and bm):
        continue
    cp=int(enc.group(1))
    if cp not in wanted:
        continue
    w,h,bx,by=map(int,bb.groups())
    raw=re.split(r"\\s+",bm.group(1).strip())
    rows=[]
    for item in raw[:h]:
        value=int(item,16)
        rows.append(format(value,"0%db"%(((w+7)//8)*8))[:w])
    if len(rows)==h:
        glyphs[cp]={"cp":cp,"w":w,"h":h,"bx":bx,"by":by,"rows":rows}
missing=sorted(wanted-set(glyphs))
payload={"format":"WQY-BDF-reference-v1","font":"WenQuanYi Bitmap Song 13px BDF (reference only; not the U8g2 16px compressed font)","source":BDF,"glyph_count":len(glyphs),"missing_count":len(missing),"missing_codepoints":missing,"glyphs":[glyphs[k] for k in sorted(glyphs)]}
OUT.write_text(json.dumps(payload,ensure_ascii=False,separators=(",",":")),encoding="utf-8")
print("GB2312 requested:",len(wanted),"parsed:",len(glyphs),"missing:",len(missing),"bytes:",OUT.stat().st_size)
if len(glyphs)<6500:
    raise SystemExit("Reference extraction incomplete; expected at least 6500 GB2312 glyphs")

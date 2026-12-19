#!/usr/bin/env python3
"""Fail-fast source/API and EPF2M integrity gate before Arduino compilation."""
import argparse, hashlib, json, pathlib, re, struct, sys

def die(s): raise ValueError(s)

def clean_cpp(s):
    out=[]; i=0; state="code"; quote=""
    while i<len(s):
        c=s[i]; n=s[i+1] if i+1<len(s) else ""
        if state=="code":
            if c=="/" and n=="/": out.extend("  "); i+=2; state="line"; continue
            if c=="/" and n=="*": out.extend("  "); i+=2; state="block"; continue
            if c in ("'", '"'): quote=c; out.append(" "); i+=1; state="str"; continue
            out.append(c); i+=1
        elif state=="line":
            out.append("\n" if c=="\n" else " "); i+=1
            if c=="\n": state="code"
        elif state=="block":
            if c=="*" and n=="/": out.extend("  "); i+=2; state="code"
            else: out.append("\n" if c=="\n" else " "); i+=1
        else:
            if c=="\\": out.extend("  "); i+=2
            elif c==quote: out.append(" "); i+=1; state="code"
            else: out.append("\n" if c=="\n" else " "); i+=1
    if state in ("block","str"): die("unterminated C++ comment/string")
    return "".join(out)

def check_sources(root):
    fs=sorted(list(root.glob("*.ino"))+list(root.glob("*.h"))+list(root.glob("*.cpp")))
    if not fs: die("Arduino source directory is empty")
    names={p.name for p in fs}
    for p in fs:
        raw=p.read_text(encoding="utf-8"); code=clean_cpp(raw); stack=[]
        pairs={")":"(","]":"[","}":"{"}
        for pos,c in enumerate(code):
            if c in "([{": stack.append((c,pos))
            elif c in ")]}":
                if not stack or stack[-1][0]!=pairs[c]:
                    die(f"{p.name}:{code.count(chr(10),0,pos)+1}: unmatched {c}")
                stack.pop()
        if stack:
            c,pos=stack[-1]; die(f"{p.name}:{code.count(chr(10),0,pos)+1}: unclosed {c}")
        for inc in re.findall(r'^\s*#\s*include\s*"([^"]+)"',raw,re.M):
            if pathlib.Path(inc).name not in names and not (root/inc).is_file():
                die(f"{p.name}: local include not found: {inc}")
    required={
      "WqyEpf2Font.h":["bool begin(","bool setSize(","int drawUtf8(","int measureUtf8("],
      "WqyEpf2Font.cpp":["WqyEpf2Font::begin(","WqyEpf2Font::setSize(","WqyEpf2Font::drawUtf8(","WqyEpf2Font::measureUtf8("]}
    for fn,terms in required.items():
        p=root/fn
        if not p.is_file(): die(f"required file missing: {fn}")
        s=p.read_text(encoding="utf-8")
        for t in terms:
            if t not in s: die(f"{fn}: required API/definition missing: {t}")
    h=(root/"WqyEpf2Font.h").read_text(encoding="utf-8")
    c=(root/"WqyEpf2Font.cpp").read_text(encoding="utf-8")
    for t in ["MAX_GLYPH_COUNT = 6858","BITMAP_CACHE_SIZE = 512","fontSize"]:
        if t not in h: die(f"header contract missing: {t}")
    for t in ['memcmp(magic, "E2MF", 4)',"le16(mh + 6) != 16",
              "_fileBaseOffset + le32(entry + 4)","entry.fontSize == _selectedSize"]:
        if t not in c: die(f"runtime EPF2/cache guard missing: {t}")
    print(f"[PRECHECK] source structure, local includes and API checks passed ({len(fs)} files)")

def check_reader_runtime_contracts(root):
    ino=(root/"duliyedu.ino").read_text(encoding="utf-8")
    required=[
      "static void workLedPulseTask(void *parameter)",
      "vTaskDelay(pdMS_TO_TICKS(55))",
      "static void pulseWorkLed()",
      "const BaseType_t ledTaskCreated = xTaskCreate(",
      "pulseWorkLed();",
      "selectedFileIndex >= fileCount",
      "SD.open(fullPath, FILE_READ)",
      "const bool initialSeekOk = txtFile.seek(0);",
      "[BOOK READY FAIL] initial seek failed",
      "stopAsyncScan();",
      "startAsyncScan();"
    ]
    for token in required:
        if token not in ino: die(f"reader runtime contract missing: {token}")
    update_start=ino.index("void updateDisplay() {")
    update_end=ino.index("\n}",update_start)+2
    update=ino[update_start:update_end]
    if "rgbLedWrite(8, 20, 0, 0)" in update:
        die("work indicator must not stay lit for the complete display refresh")
    if "pulseWorkLed();" not in update:
        die("display refresh must request a short non-blocking work-light pulse")
    header_start = ino.index("void writeScanHeader(File &f, bool complete) {")
    header_end = ino.index("\n}", header_start) + 2
    header_fn = ino[header_start:header_end]
    if r"source=%08lX\n" not in header_fn or r"source=%08lX\\n" in header_fn:
        die("chapter cache header must end with a real newline escape (cache v8)")
    if "readStringUntil('\\n')" not in ino:
        die("chapter cache reader newline delimiter missing")
    if 'sscanf(header.c_str(), "# v8 ' not in ino:
        die("chapter cache v8 writer/parser version mismatch")
    print("[PRECHECK] chapter cache v8 header/read delimiter contract passed")
    print("[PRECHECK] work-light pulse and book-open safety contracts passed")

def check_font(path, meta_path):
    b=path.read_bytes(); m=json.loads(meta_path.read_text(encoding="utf-8"))
    digest=hashlib.sha256(b).hexdigest()
    if m.get("sha256")!=digest: die("font SHA256 differs from metadata")
    if (m.get("format"),m.get("sizes_px"),m.get("chinese_glyphs_per_size"),
        m.get("ascii_glyphs_per_size"),m.get("glyphs_per_size"),m.get("total_glyphs")) != (
        "EPF2M v1",[12,13,14,15,16],6763,95,6858,34290):
        die("font metadata coverage/format mismatch")
    if len(b)<16 or b[:4]!=b"E2MF": die("invalid EPF2M magic")
    ver,hs,n,ds,do=struct.unpack_from("<HHHHI",b,4)
    if (ver,hs,n,ds,do)!=(1,16,5,16,16): die("invalid EPF2M v1 directory")
    dend=do+n*ds
    if dend>len(b): die("EPF2M directory out of bounds")
    sizes=[]
    for i in range(n):
        px,flags,off,length,count=struct.unpack_from("<HHIII",b,do+i*16); sizes.append(px)
        end=off+length
        if flags or count!=6858 or off<dend or end>len(b) or length<32+count*24:
            die(f"{px}px section directory invalid")
        hdr=struct.unpack_from("<4sHHIIIIHHHH",b,off)
        magic,v,hh,res,gc,io,dat,es,fw,fh,res2=hdr
        if (magic,v,hh,res,gc,io,es,fw,fh,res2)!=(b"EPF2",1,32,0,count,32,24,px,px,0):
            die(f"{px}px embedded EPF2 header invalid")
        idx=off+io; data=off+dat
        if dat!=32+count*24 or data>end: die(f"{px}px index/data offset invalid")
        prev=-1; ascii_count=0
        for j in range(count):
            cp,rel,ln,w,h,adv,bx,by,r=struct.unpack_from("<IIIHHhhhH",b,idx+j*24)
            if cp<=prev: die(f"{px}px glyph index unsorted at {j}")
            prev=cp
            if 0x20<=cp<=0x7e: ascii_count+=1
            if not (0<w<=16 and 0<h<=16 and ln==((w+7)//8)*h and r==0):
                die(f"{px}px invalid metrics U+{cp:04X}")
            start=off+rel
            if start<data or start+ln>end: die(f"{px}px bitmap out of section U+{cp:04X}")
        if ascii_count!=95: die(f"{px}px ASCII coverage {ascii_count}/95")
    if sizes!=[12,13,14,15,16] or m.get("bytes")!=len(b):
        die("font section order or byte-size metadata mismatch")
    print(f"[PRECHECK] EPF2M passed: {len(b):,} bytes; five sizes; 34,290 glyphs; ASCII 95/95 each")

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--sketch",required=True,type=pathlib.Path)
    p.add_argument("--font",required=True,type=pathlib.Path)
    p.add_argument("--metadata",required=True,type=pathlib.Path)
    a=p.parse_args()
    check_sources(a.sketch); check_reader_runtime_contracts(a.sketch); check_font(a.font,a.metadata)
    print("[PRECHECK] ALL CHECKS PASSED — Arduino compilation may start")

if __name__=="__main__":
    try: main()
    except Exception as e:
        print(f"[PRECHECK][FAIL] {e}",file=sys.stderr); sys.exit(1)

"""Build the offline phrase lexicon, connection costs and 2-bit Noto Sans JP glyphs."""
import argparse
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import struct
import subprocess
from PIL import ImageFont
from ui_font import FONT, TEXT_SIZE, glyph_tile

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "build/phrase-sources"
PACK_LIMIT = 0x4a0000  # Next flash region contains the mobile prediction index.
REV = "1527a4cd1217cec4611cd4bc8d46f8c66ea79e6a"
URL = f"https://raw.githubusercontent.com/google/mozc/{REV}/src/data/dictionary_oss/"
def source(name):
    path = DATA/name
    if not path.exists():
        tmp = path.with_suffix(".part")
        subprocess.run(["curl","-fsSL","--retry","2",URL+name,"-o",str(tmp)],check=True)
        tmp.replace(path)
    return path

def kana_key(s):
    return bytes(96 if c=="ー" else ord(c)-0x3040 for c in s)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font", type=Path, default=FONT)
    font_file=parser.parse_args().font
    DATA.mkdir(exist_ok=True)
    with ThreadPoolExecutor(4) as pool:
        files=list(pool.map(source,[f"dictionary{i:02}.txt" for i in range(10)]))
    pos=[row.split(maxsplit=1)[1].strip().split(",") for row in source("id.def").read_text().splitlines()]
    # Reserve space for inflected forms and grammatical words before rare proper names.
    entries=[]
    for path in files:
        for line in path.read_text().splitlines():
            read,l,r,cost,word=line.split("\t",4)
            if not 0<len(read)<=24 or not all("ぁ"<=c<="ゖ" or c=="ー" for c in read):
                continue
            l,r,cost=int(l),int(r),int(cost)
            if not word or len(word.encode())>96: continue
            rank=cost + (1800 if pos[l][1]=="固有名詞" else 0)
            if pos[l][0] in ("助詞","助動詞","動詞","形容詞"): rank-=800
            if rank<7000: entries.append((rank,read,word,l,r,cost))
    entries.sort()
    groups=defaultdict(list)
    counts=Counter()
    used=0
    for _,read,word,l,r,cost in entries:
        row=groups[read]
        if len(row)>=12 or any(entry[:3]==(word,l,r) for entry in row): continue
        row.append((word,l,r,cost))
        counts.update((l,r))
        used+=1
        if used==145000: break
    # Keep frequent fine-grained parts of speech. Share the closest grammatical
    # class for rare IDs, preserving inflection type/form where available.
    reps=[0]+[i for i,_ in counts.most_common() if i][:383]
    compact={i:j for j,i in enumerate(reps)}
    for i in counts:
        if i not in compact:
            def common(rep):
                return next((n for n,(a,b) in enumerate(zip(pos[i],pos[rep])) if a!=b),len(pos[i]))
            compact[i]=compact[max(reps[1:],key=common)]
    base=(ROOT/"build/device-dictionary.bin").read_bytes()
    at,num=struct.unpack_from("<II",base,16)
    # Keep the original vocabulary and connection matrix. Use the remaining
    # bytes for common loanword nouns so they can participate in segmentation.
    occupied=32 + 2*len(reps)**2 + num*200
    for read, options in groups.items():
        occupied+=6+len(read)
        occupied+=sum(7+(0 if word==read else len(word.encode())) for word,*_ in options)
    added=0
    for _,read,word,l,r,cost in entries:
        if (len(read)<3 or pos[l][:2] not in (["名詞","一般"],["名詞","サ変接続"])
                or l not in compact or r not in compact):
            continue
        if word!="".join(chr(ord(c)+96) if c!="ー" else c for c in read):
            continue
        options=groups.get(read,[])
        if len(options)>=12 or any(item[0]==word for item in options):
            continue
        needed=7+len(word.encode())+(0 if options else 6+len(read))
        if occupied+needed>PACK_LIMIT:
            continue
        groups[read].append((word,l,r,cost))
        occupied+=needed
        added+=1
    offsets=bytearray(); rows=bytearray()
    for key in sorted(groups,key=kana_key):
        offsets.extend(struct.pack("<I",len(rows)))
        options=groups[key]
        rows.extend(kana_key(key)+bytes([0,len(options)]))
        for word,l,r,cost in options:
            surface=b"" if word==key else word.encode()
            # The raw lexicon includes atypical all-katakana conjugations and
            # special entries intended for Mozc rewriters. Prefer ordinary spelling.
            if pos[l][0] in ("助動詞","助詞","動詞") and all("ァ"<=c<="ヺ" or c=="ー" for c in word):
                cost+=2600
            if word==key and pos[l][0]=="名詞" and any(w!=word and any("一"<=c<="龯" for c in w) for w,*_ in options):
                cost+=650
            rows.extend(struct.pack("<HHhB",compact[l],compact[r],cost,len(surface))+surface)
    costs=bytearray()
    with source("connection_single_column.txt").open() as f:
        n=int(next(f)); assert n==len(pos)
        # Keep the matrix in [previous right ID][next left ID] order.
        selected={}
        for r in range(n):
            if r in reps: selected[r]=[int(c) for c in (next(f) for _ in range(n))]
            else:
                for _ in range(n): next(f)
        for r in reps:
            for l in reps:
                costs.extend(struct.pack("<h",selected[r][l]))
    font=ImageFont.truetype(str(font_file), TEXT_SIZE)
    glyphs=bytearray()
    for i in range(num):
        cp=struct.unpack_from("<I",base,at+i*116)[0]
        im=glyph_tile(font, chr(cp))
        gray=im.tobytes()
        glyphs.extend(struct.pack("<I",cp))
        glyphs.extend((gray[j]//64<<6)|(gray[j+1]//64<<4)|(gray[j+2]//64<<2)|(gray[j+3]//64) for j in range(0,len(gray),4))
    body=offsets+rows+costs+glyphs
    pack=struct.pack("<4s7I",b"FKP1",32+len(body),len(groups),len(reps),32+len(offsets),32+len(offsets)+len(rows),32+len(offsets)+len(rows)+len(costs),num)+body
    if len(pack)>PACK_LIMIT: raise ValueError(f"Phrase pack too large: {len(pack)}")
    (ROOT/"build/phrase-pack.bin").write_bytes(pack)
    print(f"{used+added} entries ({added} additional loanwords), {len(groups)} readings, {num} glyphs, {len(pack)} bytes")
if __name__=="__main__": main()

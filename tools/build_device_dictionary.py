"""Build the ESP32 dictionary and a 28 px 1-bit display font from the companion resources."""
import argparse
from pathlib import Path
import sqlite3
import struct
import zlib
from PIL import ImageFont
from ui_font import FONT, TEXT_SIZE, glyph_tile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument("--font", type=Path, default=FONT)
parser.add_argument("--output", type=Path, default=ROOT / "build/device-dictionary.bin")
args = parser.parse_args()
font = ImageFont.truetype(str(args.font), TEXT_SIZE)
db = sqlite3.connect((ROOT / "host/macos/prediction-data/words.sqlite3").as_uri()+"?mode=ro", uri=True)
blocks, keys, offsets, raw = bytearray(), bytearray(), [], bytearray()
glyphs = set(chr(i) for i in range(32,127)) | set(chr(i) for i in range(0x3041,0x3100))
glyphs.update("本体互換確定未送信読込中・、。？！→｜　")
entries = 0
for reading, words in db.execute("select reading, words from terms order by reading"):
    chosen = [w for w in words.split("\t") if len(w.encode()) <= 96 and not any(c in w for c in "\r\n\0")][:4]
    if not chosen:
        continue
    row = ("\t".join([reading]+chosen)+"\n").encode()
    if not entries%96 or len(raw)+len(row)>16383:
        if raw:
            blocks.extend(zlib.compress(raw))
            raw.clear()
        offsets.append((len(keys),len(blocks)))
        keys.extend(reading.encode()+b"\0")
    entries += 1
    raw.extend(row)
    glyphs.update("".join(chosen))
blocks.extend(zlib.compress(raw))
glyphs = sorted(glyphs)
index = b"".join(struct.pack("<II",*record) for record in offsets)
ko=32+len(index)
bo=ko+len(keys)
go=bo+len(blocks)
header=struct.pack("<4s7I",b"FKD1",len(offsets),ko,bo,go,len(glyphs),28,entries)
args.output.parent.mkdir(parents=True,exist_ok=True)
with args.output.open("wb") as f:
    for part in (header,index,keys,blocks):
        f.write(part)
    for c in glyphs:
        im=glyph_tile(font, c)
        bits=im.point(lambda v:255 if v>=85 else 0).convert("1")
        f.write(struct.pack("<I",ord(c))+bits.tobytes())
print(f"{entries} readings, {len(glyphs)} glyphs, {args.output.stat().st_size} bytes")

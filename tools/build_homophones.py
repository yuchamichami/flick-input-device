"""Pack additional exact readings from the pinned Mozc index for the prototype."""
from pathlib import Path
import sqlite3
import struct
import zlib

root = Path(__file__).resolve().parents[1]
db = sqlite3.connect((root / "host/macos/prediction-data/words.sqlite3").as_uri() + "?mode=ro", uri=True)
font = (root / "build/device-dictionary.bin").read_bytes()
offset, count = struct.unpack_from("<II", font, 16)
supported = {chr(struct.unpack_from("<I", font, offset + i * 116)[0]) for i in range(count)}
rows, index = bytearray(), bytearray()
choices = 0
for reading, words in db.execute("select reading,words from terms order by reading"):
    extra = [w for w in words.split("\t")[4:] if set(w) <= supported and 0 < len(w.encode()) < 97]
    if extra:
        index += struct.pack("<I", len(rows))
        rows += reading.encode() + b"\0" + "\t".join(extra).encode() + b"\0"
        choices += len(extra)
raw = index + rows
blob = struct.pack("<II", len(raw), len(index)//4) + zlib.compress(raw, 9)
(root / "main/homophones.z").write_bytes(blob)
print(f"{len(index)//4} readings, {choices} additional exact choices, {len(blob)} bytes")

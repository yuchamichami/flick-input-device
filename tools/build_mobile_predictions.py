"""Build a bounded flash index from the public-domain edition of the Tanaka corpus."""
import gzip
import hashlib
import math
import struct
from collections import Counter, defaultdict
from pathlib import Path
import zlib

from fugashi import GenericTagger
import ipadic

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "build/phrase-sources/examples_pd.gz"
SOURCE_URL = "https://www.edrdg.org/pub/Nihongo/examples_pd.gz"
SOURCE_SHA256 = "b98033e3d740dae6a2c572795e6c0c768502ab0c2b0a268020e34ebdbb2b05e2"
BUDGET = 384 * 1024
# Everyday correspondence is under-represented in the example sentences.
# These are authored phrases with an explicit prior, not corpus observations.
CORRESPONDENCE = """よろしくお願いします
よろしくお願いいたします
お世話になっております
ありがとうございます
ありがとうございました
承知しました
了解しました
お疲れさまです
お疲れさまでした
おはようございます
お待ちしております
ご確認お願いします
確認しました
初めまして
後ほど連絡します
少々お待ちください
お久しぶりです""".splitlines()
TAG = GenericTagger(ipadic.MECAB_ARGS)


def tokens(sentence):
    out = []
    for node in TAG(sentence):
        reading = node.feature[7] if len(node.feature) > 7 else ""
        hira = "".join(chr(ord(c)-96) if "ァ" <= c <= "ヶ" else c for c in reading)
        if not hira or not all("ぁ" <= c <= "ゖ" or c == "ー" for c in hira):
            out.append(None)
        else:
            out.append((hira, node.surface, node.feature[0]))
    return out


def observations(sentence, counts, endings, weight=1):
    seq = tokens(sentence)
    for i, token in enumerate(seq):
        if not token:
            continue
        left = seq[i-1][1][-4:] if i and seq[i-1] else ""
        reading = surface = ""
        for end in range(i, min(i+7, len(seq))):
            if not seq[end]:
                break
            part, word, pos = seq[end]
            reading += part
            surface += word
            if len(reading) > 20 or len(surface.encode()) > 64:
                break
            if end > i and token[2] in ("助詞", "助動詞") and not left:
                continue
            # Evidence that a sequence is usable as a finished suggestion.
            ends_clause = end+1 == len(seq) or seq[end+1] is None
            counts["", reading, surface] += weight
            if ends_clause:
                endings["", reading, surface] += weight
            if left and (end == i or end-i <= 3 or weight > 1):
                counts[left, reading, surface] += weight
                if ends_clause:
                    endings[left, reading, surface] += weight


def kana_bytes(s):
    return bytes(96 if c == "ー" else ord(c)-0x3040 for c in s)


def pack(terms, endings):
    choices = defaultdict(dict)
    for (left, reading, word), freq in terms:
        letters = kana_bytes(reading)
        prefix = left.encode()+b"\xff"
        strength = min(64, round(6*math.log2(1+freq)))
        for typed in range(1, len(letters)+1):
            missing = len(letters)-typed
            if missing and typed == 1 and not left:
                continue
            # For an unfinished word, evidence should increase as the user types.
            score = (95 if not missing else 65) + strength
            if missing:
                score += min(typed, 6)*3 - min(18, missing*2)
                score += round(22*endings[left, reading, word]/freq)
            if left:
                score += 20
            dest = choices[prefix+letters[:typed]]
            dest[word] = max(dest.get(word, (0,0)), (score,-missing))
    offsets = bytearray()
    rows = bytearray()
    surfaces = bytearray()
    word_ids = {}
    for key, options in sorted(choices.items()):
        offsets.extend(struct.pack("<I", len(rows)))
        top = sorted(options.items(), key=lambda x: (-x[1][0], -x[1][1], x[0]))[:4]
        rows.extend(key+b"\0"+bytes([len(top)]))
        for word, (score, neg_missing) in top:
            if word not in word_ids:
                word_ids[word] = len(surfaces)
                surfaces.extend(word.encode()+b"\0")
            packed = word_ids[word] | ((-neg_missing)<<19)
            rows.extend(packed.to_bytes(3,"little")+bytes([score]))
    body = offsets+rows+surfaces
    return struct.pack("<4s5I", b"FKM1", 24+len(body), len(choices), 24+len(offsets),
                       24+len(offsets)+len(rows), zlib.crc32(body))+body


def main():
    if hashlib.sha256(SOURCE.read_bytes()).hexdigest() != SOURCE_SHA256:
        raise ValueError(f"Expected reviewed public-domain corpus from {SOURCE_URL}")
    counts = Counter()
    endings = Counter()
    seen = set()
    held = []
    for line in gzip.open(SOURCE, "rt", encoding="euc_jp", errors="replace"):
        if not line.startswith("A: "):
            continue
        sentence = line[3:].split("\t")[0].strip()
        if not sentence or sentence in seen:
            continue
        seen.add(sentence)
        if zlib.crc32(sentence.encode()) % 10 == 0:
            held.append(sentence)
        else:
            observations(sentence, counts, endings)
    samples = []
    for sentence in sorted(held, key=lambda s: (zlib.crc32(s.encode()), s)):
        eligible = [(tok[0], tok[1]) for tok in tokens(sentence)
                    if tok and tok[2] in ("名詞","動詞","形容詞")
                    and 2<=len(tok[0])<=10 and tok[0]!=tok[1]]
        if eligible:
            samples.append(eligible[zlib.crc32(sentence.encode()) % len(eligible)])
        if len(samples) == 1000:
            break
    for sentence in CORRESPONDENCE:
        observations(sentence, counts, endings, weight=110)
    ranked = sorted(((k,v) for k,v in counts.items() if v>=3 and len(k[1])>=1),
                    key=lambda item: (-item[1]*(0.45 if item[0][0] else 1), item[0]))
    lo, hi = 0, min(40000,len(ranked))
    while lo < hi:
        mid = (lo+hi+1)//2
        if len(pack(ranked[:mid], endings)) <= BUDGET:
            lo = mid
        else:
            hi = mid-1
    result = pack(ranked[:lo], endings)
    out = ROOT/"build/mobile-predictions.bin"
    out.with_suffix(".tmp").write_bytes(result)
    out.with_suffix(".tmp").replace(out)
    (ROOT/"build/host-test/mobile-heldout.tsv").write_text("".join(f"{r}\t{w}\n" for r,w in samples))
    print(f"{len(seen)} distinct sentences, {lo} selected terms/context pairs, {len(result)} bytes")


if __name__ == "__main__":
    main()

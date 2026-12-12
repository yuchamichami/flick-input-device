"""Build the Mac companion's local reading index from a pinned Mozc dictionary."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import sqlite3
import subprocess

OUT = Path(__file__).resolve().parents[1] / "host/macos/prediction-data"
REV = "1527a4cd1217cec4611cd4bc8d46f8c66ea79e6a"
BASE = f"https://raw.githubusercontent.com/google/mozc/{REV}/"
def fetch(path):
    return subprocess.check_output(["/usr/bin/curl","--fail","--silent","--show-error","--retry","2","--max-time","90",BASE + path]).decode("utf-8")
def words(i):
    src = fetch(f"src/data/dictionary_oss/dictionary{i:02}.txt")
    out = []
    for line in src.splitlines():
        reading, _, _, cost, word = line.split("\t", 4)
        if reading != word and len(reading) <= 45 and all("ぁ" <= c <= "ゖ" or c == "ー" for c in reading):
            out.append((reading, word, int(cost)))
    return out

if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    tmp = OUT / "words.new"
    tmp.unlink(missing_ok=True)
    with sqlite3.connect(tmp) as db, ThreadPoolExecutor(max_workers=4) as pool:
        db.execute("pragma temp_store=memory")
        db.execute("create table seed(reading text, word text, cost integer)")
        for entries in pool.map(words, range(10)):
            db.executemany("insert into seed values(?,?,?)", entries)
        db.execute("create table terms(reading text primary key, words text not null) without rowid")
        db.execute("""insert into terms select reading, group_concat(word, char(9)) from
          (select reading,word from (select reading,word,row_number() over(partition by reading order by min(cost),length(word),word) as n
            from seed group by reading,word) where n<=13 order by reading,n) group by reading""")
        db.execute("drop table seed")
        db.commit()
        db.execute("vacuum")
        print(db.execute("select count(*) from terms").fetchone(), db.execute("select words from terms where reading='きょう'").fetchone())
    (OUT / "NOTICE.txt").write_text(f"Mozc source revision {REV}\n\n"+fetch("LICENSE")+"\n"+fetch("src/data/dictionary_oss/README.txt"))
    tmp.replace(OUT / "words.sqlite3")

"""Opt-in foreground test. Set ELECTRON to a standalone Electron binary before running."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[1]
os.chdir(root)
output = root / "build/host-test"
output.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=output) as work:
    binary = Path(work) / "native-tap"
    subprocess.run(["clang", "-O1", "-fobjc-arc", "tests/candidate_native_ime.m",
                    "host/macos/flick_memo.m", "host/macos/typing_choices.m", "host/macos/editor_context.m", "host/macos/editor_raster.m",
                    "host/macos/candidate_hid.c", "-framework", "Cocoa", "-framework", "ApplicationServices",
                    "-framework", "Carbon", "-framework", "CoreText", "-framework", "IOKit", "-lsqlite3",
                    "-o", binary], check=True)
    for kind in ("rich-blocked-paste", "plain", "rich"):
        for reading, word in (("こんにちわ","こんにちわ"), ("きょう","今日"), ("はじめた","始めた"), ("とくに","特に"), ("とく","特"), ("これ","コレ")):
            if os.getenv("FLICK_TEST_READING") and reading!=os.environ["FLICK_TEST_READING"]:
                continue
            if kind.endswith("-blocked-paste") and word not in ("特に", "今日", "特"):
                continue
            folder = Path(work) / (kind + word)
            folder.mkdir()
            app = subprocess.Popen([os.environ["ELECTRON"], root / "tests/candidate_native_ime.js", folder, kind])
            try:
                deadline = time.monotonic() + 8
                while not (folder / "ready").exists():
                    if app.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("Test editor did not start")
                    time.sleep(.02)
                time.sleep(.18)
                subprocess.run([binary, str(app.pid), reading, word, folder], check=True, timeout=12)
                (folder / "verify").touch()
                assert app.wait(timeout=5) == 0
                state=json.loads((folder / "result").read_text())
                prefix, tail = ("前🙂", "後") if kind.startswith("rich") else ("", "")
                if reading=="これ":
                    prefix+="いいね、"
                picked=state["picked"]
                assert picked["text"]==prefix+word+tail and not picked["pending"], state
                assert picked["arrowKeys"]==0, state
                assert picked["starts"]>0 and picked["starts"]==picked["ends"], state
                continuation = "で、" if reading=="これ" else "、"
                assert state["after"]["text"]==prefix+word+continuation+tail and not state["after"]["strayReturn"], state
                print("PASS",kind,reading,prefix+word+continuation+tail, flush=True)
            finally:
                if app.poll() is None:
                    app.terminate()
                    app.wait(timeout=5)

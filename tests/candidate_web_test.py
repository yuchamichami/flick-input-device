"""Run from the firmware directory. ELECTRON must be a standalone Electron binary."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

root = Path(__file__).resolve().parents[1]
tests = root / "tests"
output = root / "build/host-test"
output.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=output) as work:
    binary = Path(work) / "candidate-tap"
    subprocess.run(["clang", "-DFLICK_CANDIDATE_HOST_TEST", "-Imain", "-fobjc-arc",
                    "tests/candidate_tap_editor.m", "host/macos/typing_choices.m",
                    "host/macos/editor_raster.m", "main/candidate_strip.c", "main/flick.c",
                    "main/touch_decode.c", "-framework", "Cocoa", "-framework", "Carbon",
                    "-framework", "CoreText", "-lsqlite3", "-o", binary], cwd=root, check=True)
    for kind in ("plain-literal-end", "rich-literal", "plain", "rich", "plain-collapse-end", "rich-collapse", "rich-collapse-left-end", "plain-began", "rich-began-end"):
        for route in ("0", "1"):
            folder = Path(work) / (kind + route)
            folder.mkdir()
            app = subprocess.Popen([os.environ["ELECTRON"], tests / "candidate_web_fixture.js", folder, kind])
            try:
                deadline = time.monotonic() + 8
                while not (folder / "ready").exists():
                    if app.poll() is not None or time.monotonic() > deadline:
                        raise RuntimeError("Test editor did not start")
                    time.sleep(.03)
                subprocess.run([binary, str(app.pid), folder, route, kind], cwd=root, check=True, timeout=10)
                (folder / "verify").touch()
                assert app.wait(timeout=5) == 0
                result = json.loads((folder / "result").read_text())
                prefix, tail = ("", "") if "end" in kind else ("まえ", "うしろ")
                literal = "literal" in kind
                word = "こんにちわ" if literal else "始めた" if "began" in kind else "今日"
                assert result["next"]["text"] == prefix + word + ("、" if literal else "。") + tail, result
                assert result["picked"]["text"] == prefix + word + tail, result
                assert result["picked"]["edits"].count("deleteByCut") == int("collapse" in kind), result
                assert result["picked"]["edits"].count("insertFromPaste") == int(not literal), result
                if literal:
                    assert not result["picked"]["composing"], result
                print("PASS", kind, ("USB", "BLE")[int(route)], "literal committed, then 、" if literal else "contents, one paste, next character", flush=True)
            finally:
                if app.poll() is None:
                    app.terminate()
                    app.wait(timeout=5)

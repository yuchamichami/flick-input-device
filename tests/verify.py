#!/usr/bin/env python3
from pathlib import Path
import importlib.util
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
os.environ["TMPDIR"] = str(root / "build/host-test")
Path(os.environ["TMPDIR"]).mkdir(parents=True, exist_ok=True)
# The supplier's original file is local to the board project. On a public
# checkout, verify the reviewed register table directly.
if (root / "vendor/UE040HD-RB40-A048.txt").is_file():
    subprocess.run([sys.executable, str(root / "tools/generate_panel_init.py"), "--check"], check=True)
    spec = importlib.util.spec_from_file_location("panel", root / "tools/generate_panel_init.py")
    panel = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(panel)
    raw = panel.SOURCE.read_bytes()
    for invalid in (raw+b"\nsystem('x');", raw.replace(b"Write_data", b"Unknown_write", 1),
                    raw.replace(b"#define HBPD 44", b"#define HBPD 45", 1)):
        try:
            panel.generate(invalid)
        except ValueError:
            pass
        else:
            raise AssertionError("Supplier parser accepted an unsupported statement/timing change")
    print("PASS: supplier parser rejects unknown commands and unreviewed timing changes")
else:
    import hashlib
    table = (root / "main/panel_init_generated.h").read_text(encoding="utf-8")
    assert hashlib.sha256(table.encode()).hexdigest() == "a641dad3af77a14f4538723dace3b424ae226b6c6e69aeae96a5124759ec7402"
    print("PASS: reviewed panel table hash (supplier source not included)")
pins = (root / "main/board_pins.h").read_text()
rgb = [int(n) for n in re.search(r"LCD_DATA_GPIO_LIST\s*\{([^}]+)", pins)[1].split(",")]
assert rgb == [42,43,44,47,48,14,15,16,38,40,41,9,10,11,12,13]
assert len(set(rgb)) == 16 and not set(rgb) & {0,19,20,35,36,37,46}
assert 720*720*2 == 1036800 and 2*10*720*2 == 28800
assert abs(30000000 / ((720+2+44+46)*(720+2+18+16)) - 48.87012276) < 1e-7
print("PASS: GPIO RGB565 mapping, reserved-pin exclusion, frame/bounce size and refresh calculation")
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    binary = str(Path(tmp) / "power_test")
    subprocess.run(["/usr/bin/cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I", str(root / "main"), str(root / "tests/power_policy_test.c"), "-o", binary], check=True)
    subprocess.run([binary], check=True)
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    binary = str(Path(tmp) / "touch_test")
    subprocess.run(["/usr/bin/cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(root / "main"),
                    str(root / "main/touch_decode.c"), str(root / "tests/touch_decode_test.c"),
                    "-o", binary], check=True)
    subprocess.run([binary], check=True)
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    binary = str(Path(tmp) / "flick_test")
    subprocess.run(["/usr/bin/cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(root / "main"),
                    "-DFLICK_CANDIDATE_HOST_TEST", str(root / "main/composer.c"), str(root / "main/device_dict.c"), str(root/"main/phrase.c"), str(root/"main/mobile_predictions.c"), str(root / "main/candidate_strip.c"), "-lz", str(root / "main/flick.c"), str(root / "main/touch_decode.c"), str(root / "tests/flick_test.c"),
                    "-o", binary], check=True)
    fixtures = [binary, str(root / "build/device-dictionary.bin"), str(root / "build/phrase-pack.bin")]
    subprocess.run(fixtures, check=True)
    subprocess.run([*fixtures, str(root / "build/mobile-predictions.bin")], check=True)
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    binary = str(Path(tmp) / "candidate_strip_test")
    subprocess.run(["/usr/bin/cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-DFLICK_CANDIDATE_HOST_TEST",
                    "-I", str(root / "main"), str(root / "main/candidate_strip.c"),
                    str(root / "tests/candidate_strip_test.c"), "-o", binary], check=True)
    subprocess.run([binary], check=True)
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    binary = Path(tmp) / "candidate_refresh"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "tests/candidate_refresh_test.c", "main/device_dict.c", "main/phrase.c", "main/mobile_predictions.c", "-lz",
                    "-o", binary], cwd=root, check=True)
    subprocess.run([binary, root / "build/device-dictionary.bin"], cwd=root, check=True)
with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
    binary = Path(tmp) / "mobile_rank"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "tests/mobile_rank_test.c", "main/composer.c", "main/device_dict.c",
                    "main/phrase.c", "main/mobile_predictions.c", "-lz", "-o", binary], check=True, cwd=root)
    subprocess.run([binary], check=True, cwd=root)
subprocess.run([sys.executable, str(root / "tests/device_receiver_test.py")], check=True)
if sys.platform == "darwin":
    with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
        # Keep all IOKit discovery outside this test, even on a connected machine.
        driver = (root / "host/macos/candidate_hid.c").read_text()
        select = driver.index("static bool select_device(void)")
        end = driver.index("static void clear_frame(void)", select)
        Path(tmp, "loopback_driver.inc").write_text(driver[:select] +
            "static bool select_device(void) { return current != NULL; }\n" + driver[end:])
        binary = str(Path(tmp) / "receiver_loopback")
        subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-std=gnu17", "-fobjc-arc", "-DFLICK_CANDIDATE_HOST_TEST", "-I", tmp, "-Ihost/macos",
                        "tests/receiver_loopback.m", "tests/receiver_loopback.c", "main/candidate_strip.c",
                        "host/macos/flick_memo.m", "host/macos/typing_choices.m", "host/macos/editor_context.m",
                        "host/macos/editor_raster.m", "-framework", "AppKit", "-framework", "CoreText",
                        "-framework", "IOKit", "-framework", "Carbon", "-framework", "ApplicationServices",
                        "-lsqlite3", "-o", binary], check=True, cwd=root)
        subprocess.run([binary], check=True, cwd=root)
        live = str(Path(tmp) / "live_input_test")
        subprocess.run(["clang", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-std=gnu17", "-fobjc-arc", "-DFLICK_CANDIDATE_HOST_TEST", "-I", tmp, "-Ihost/macos",
                        "tests/live_input_test.m", "tests/receiver_loopback.c", "main/candidate_strip.c",
                        "host/macos/flick_memo.m", "host/macos/editor_context.m", "host/macos/editor_raster.m",
                        "-framework", "AppKit", "-framework", "CoreText", "-framework", "IOKit",
                        "-framework", "Carbon", "-framework", "ApplicationServices", "-o", live], check=True, cwd=root)
        subprocess.run([live], check=True, cwd=root)
    with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
        binary = str(Path(tmp) / "memo_test")
        subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-fobjc-arc",
                        "tests/memo_test.m", "host/macos/flick_memo.m", "host/macos/editor_raster.m",
                        "-framework", "AppKit", "-framework", "CoreText", "-o", binary], check=True, cwd=root)
        subprocess.run([binary], check=True, cwd=root)
    with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
        binary = str(Path(tmp) / "inline_editor")
        subprocess.run(["clang", "-Wall", "-Wextra", "-Werror", "-fobjc-arc",
                        "-fsanitize=address,undefined", "tests/inline_editor_test.m",
                        "host/macos/editor_raster.m", "main/composer.c", "main/device_dict.c",
                        "main/phrase.c", "main/mobile_predictions.c", "-framework", "AppKit", "-framework", "CoreText",
                        "-framework", "CoreGraphics", "-framework", "Foundation", "-lz",
                        "-o", binary], check=True, cwd=root)
        subprocess.run([binary], check=True, cwd=root)
print("All host checks passed. No physical hardware has been exercised.")

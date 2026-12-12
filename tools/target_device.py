"""Match only the explicitly configured hardware unit during an update."""
import os
from pathlib import Path
import re


def configured_serial():
    value = os.environ.get("FLICK_DEVICE_SERIAL")
    if value is None:
        path = Path(__file__).with_name(".device-serial")
        value = path.read_text(encoding="ascii") if path.is_file() else ""
    serial = value.strip().lower().replace(":", "")
    if not re.fullmatch(r"[0-9a-f]{12}", serial):
        raise SystemExit("Set FLICK_DEVICE_SERIAL to the target board's 12 hexadecimal digits.")
    return serial

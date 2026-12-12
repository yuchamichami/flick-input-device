"""One ordered stream of confirmed UTF-8 text from the Flick USB/BLE device."""
import secrets
import struct
import time


def open_device():
    import hid
    for pid, name in ((0x4005, "Flick Kana USB"), (0x4004, "Flick Kana")):
        matches = []
        for item in hid.enumerate(0x303a, pid):
            if item.get("product_string") != name:
                continue
            # hidraw may report the keyboard usage for a composite interface.
            if item.get("usage_page") != 0xff00:
                from pathlib import Path
                import sys
                if sys.platform != "linux":
                    continue
                dev = Path(item["path"].decode()).name
                descriptor = Path("/sys/class/hidraw") / dev / "device/report_descriptor"
                if not descriptor.is_file() or bytes.fromhex("0600ff0901a1018503") not in descriptor.read_bytes():
                    continue
            matches.append(item)
        if len(matches) == 1:
            handle = hid.device()
            handle.open_path(matches[0]["path"])
            return handle
    return None


class Link:
    def __init__(self, opener=open_device):
        self.opener = opener
        self.handle = None
        self.next_open = 0
        self.last_reply = 0
        self.key = None
        self.cookie = 0
        self.attempt = None
        self.applied = False

    def write(self, op, seq=0, index=255, nonce=b"\0\0\0"):
        data = struct.pack("<BIHB3s4x", op, self.cookie, seq, index, nonce)
        if self.handle.write(b"\x03" + data) != 16:
            raise OSError("Incomplete HID write")

    def poll(self, seq=0, index=255):
        nonce = secrets.token_bytes(3)
        self.write(0xf7, seq, index, nonce)
        for _ in range(5):
            raw = bytes(self.handle.get_feature_report(4, 9))
            if len(raw) == 9 and raw[0] == 4:
                seqno, part, data, marker = struct.unpack("<HB4sB", raw[1:])
                if marker == 0xb3 and part == index:
                    if (index == 255 and data[1:] == nonce) or (index != 255 and seq == seqno):
                        return seqno, data
            time.sleep(.004)
        return None, b"\0" * 4

    def step(self, focus, insert):
        try:
            if self.handle is None:
                if time.monotonic() < self.next_open:
                    return
                self.next_open = time.monotonic() + 1
                self.handle = self.opener()
                if self.handle is None:
                    return
                self.key = None
                self.cookie = 0
                self.last_reply = time.monotonic()
            field = focus()
            if field != self.key:
                self.key = field
                self.cookie = secrets.randbelow(0xffffffff) + 1 if field is not None else 0
            seq, meta = self.poll()
            if seq is None:
                if time.monotonic() - self.last_reply > 2:
                    raise OSError("Transport changed or unavailable")
                return
            self.last_reply = time.monotonic()
            if not self.cookie or not seq or not 0 < meta[0] <= 240:
                return
            identity = (self.cookie, seq)
            if identity != self.attempt:
                text = bytearray()
                for at in range(0, meta[0], 4):
                    actual, payload = self.poll(seq, at // 4)
                    if actual != seq:
                        return
                    text.extend(payload)
                value = text[:meta[0]].decode("utf-8")
                if focus() != field:
                    return
                self.attempt, self.applied = identity, False
                self.applied = insert(field, value)
            if self.applied:
                self.write(0xf8, seq)
        except (OSError, ValueError):
            if self.handle is not None:
                self.handle.close()
            self.handle = None
            self.next_open = time.monotonic() + 1

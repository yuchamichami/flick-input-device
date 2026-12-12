"""Provision this prototype's application and dictionary while preserving existing data."""
import argparse
import hashlib
import struct
import tempfile
import zlib
import time
from pathlib import Path
import esptool
from esptool.targets.esp32s3 import ESP32S3ROM
import serial
from serial.tools import list_ports

from target_device import configured_serial

BUILD = Path(__file__).resolve().parents[1] / "build"
SERIAL = configured_serial()
ADDRESS = 0x200000

def find(pid):
    for port in list_ports.comports():
        if (port.vid,port.pid)==(0x303a,pid) and (port.serial_number or "").replace(":","").lower()==SERIAL:
            return port.device

def loader():
    for attempt in range(3):
        app=find(0x4005)
        if app:
            with serial.Serial(app,115200,timeout=.1) as port:
                time.sleep(.6)
                port.dtr=True
                port.baudrate=1200
                time.sleep(.65)
                port.dtr=False
        deadline=time.monotonic()+6
        while time.monotonic()<deadline:
            name=find(0x1001)
            if not name:
                time.sleep(.008)
                continue
            port=serial.Serial(port=None,baudrate=115200,timeout=.1)
            port.port=name
            port.dtr=port.rts=False
            try:
                with port:
                    time.sleep(.012)
                    port.dtr=True
                    time.sleep(.012)
                    port.rts=True
                    port.dtr=False
                    time.sleep(.012)
                    port.rts=False
            except OSError:
                # macOS can withdraw the transient USB port while RTS is being set.
                time.sleep(.01)
                continue
            time.sleep(.35)
            if find(0x1001):
                return name
        time.sleep(3)
    raise RuntimeError("Prototype did not enter USB update mode")

def valid_mobile(data):
    return (24 <= len(data) <= 0x60000 and data[:4] == b"FKM1"
            and struct.unpack_from("<I", data, 4)[0] == len(data)
            and struct.unpack_from("<I", data, 20)[0] == zlib.crc32(data[24:]))

def phrase_image(path):
    image=path.read_bytes()
    if (not 32<=len(image)<=0x4a0000 or image[:4]!=b"FKP1"
            or int.from_bytes(image[4:8],"little")!=len(image)):
        raise ValueError(f"Invalid phrase/font pack: {path}")
    return image

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--replace-phrase-from",type=Path,metavar="OLD_PACK",
                        help="update only the phrase partition after matching the installed backup")
    options=parser.parse_args()
    pack=BUILD/"phrase-pack.bin"
    phrase=phrase_image(pack)
    prior=phrase_image(options.replace_phrase_from) if options.replace_phrase_from else None
    dictionary=BUILD/"device-dictionary.bin"
    raw=dictionary.read_bytes()
    if raw[:4]!=b"FKD1" or len(raw)>0x900000:
        raise ValueError("Invalid dictionary image")
    app=BUILD/"flick_kana_usb.bin"
    if not app.exists():
        raise FileNotFoundError(app)
    mobile_path=BUILD/"mobile-predictions.bin"
    mobile=mobile_path.read_bytes()
    if not valid_mobile(mobile):
        raise ValueError("Invalid mobile prediction image")
    port=loader()
    chip=ESP32S3ROM(port,115200)
    chip.connect("no_reset",attempts=2)
    if bytes(chip.read_mac()).hex()!=SERIAL:
        raise RuntimeError("Wrong prototype")
    stub=chip.run_stub()
    try:
        if ((stub.flash_id()>>16)&255)!=24:
            raise RuntimeError("Expected 16 MiB flash")
        table=(BUILD/"partition_table/partition-table.bin").read_bytes()
        if stub.read_flash(0x8000,len(table))!=table:
            raise RuntimeError("Installed partition table differs")
        if prior is not None:
            address=0xb00000
            span=(max(len(prior),len(phrase))+4095)&~4095
            expected=hashlib.md5(phrase.ljust(span,b"\xff")).hexdigest()
            present=stub.flash_md5sum(address,span)
            if present==expected:
                print("Phrase pack already installed.")
                stub.watchdog_reset()
                return
            if present!=hashlib.md5(prior.ljust(span,b"\xff")).hexdigest():
                raise RuntimeError("Installed phrase region does not match the supplied backup")
            with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
                payload=Path(tmp)/"phrase-padded.bin"
                payload.write_bytes(phrase.ljust(span,b"\xff"))
                print("Matched prototype, partition table and previous phrase pack. Updating dictionary only.",flush=True)
                esptool.main(["--chip","esp32s3","--no-stub","--after","watchdog_reset",
                              "write_flash",hex(address),str(payload)],esp=stub)
            return
        args=["0x10000",str(app)]
        for address,path,image in ((ADDRESS,dictionary,raw),(0xb00000,pack,phrase)):
            aligned=(len(image)+4095)&~4095
            present=stub.flash_md5sum(address,aligned)
            if present==hashlib.md5(image+b"\xff"*(aligned-len(image))).hexdigest(): continue
            if present!=hashlib.md5(b"\xff"*aligned).hexdigest():
                raise RuntimeError(f"Data region at {address:#x} is occupied by different data")
            args += [hex(address),str(path)]
        # The old phrase/font image ends below this sector-aligned region.
        address=0xfa0000
        # Always program a fully padded region so a shorter replacement cannot
        # leave part of the previous index behind. Inspect all bytes before writing.
        padded=mobile.ljust(0x60000,b"\xff")
        digest=stub.flash_md5sum(address,len(padded))
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            if digest != hashlib.md5(padded).hexdigest():
                if digest != hashlib.md5(b"\xff"*len(padded)).hexdigest():
                    old=stub.read_flash(address,len(padded))
                    size=int.from_bytes(old[4:8],"little")
                    if not valid_mobile(old[:size]) or old[size:].strip(b"\xff"):
                        raise RuntimeError("Unexpected data in mobile prediction region")
                payload=Path(tmp)/"mobile-padded.bin"
                payload.write_bytes(padded)
                args.extend([hex(address),str(payload)])
            print("Matched prototype and partition table. Programming",flush=True)
            esptool.main(["--chip","esp32s3","--no-stub","--after","watchdog_reset","write_flash",*args],esp=stub)
    except BaseException:
        stub.watchdog_reset()
        raise
    finally:
        stub._port.close()

if __name__=="__main__":
    main()

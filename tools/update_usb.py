"""Flash the matched Flick prototype's application via its USB maintenance window."""
import argparse
import subprocess
import sys
import time
from pathlib import Path
import serial
from serial.tools import list_ports
from target_device import configured_serial


root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--bootstrap', action='store_true', help='wait for manually entered ROM loader')
parser.add_argument('--probe', action='store_true', help='test automatic ROM entry and exit using read_mac')
args = parser.parse_args()
target = configured_serial()

def port_for(pid):
    for port in list_ports.comports():
        ident = (port.serial_number or '').replace(':', '').lower()
        if port.vid == 0x303a and port.pid == pid and ident == target:
            return port.device
    return None

if not args.bootstrap:
    app=port_for(0x4005)
    if not app:
        sys.exit('Flick Kana USB application port not found')
    with serial.Serial(app,115200,timeout=.2) as ser:
        ser.dtr=False
        time.sleep(.25)
        ser.baudrate=1200
        time.sleep(.25)
        ser.dtr=True
        time.sleep(.35)
        ser.dtr=False
        time.sleep(.20)
deadline=time.monotonic()+(90 if args.bootstrap else 15)
stable_since = None
while time.monotonic()<deadline:
    rom=port_for(0x1001)
    if rom:
        if stable_since is None: stable_since = time.monotonic()
        if time.monotonic() - stable_since >= 0.6: break
    else:
        stable_since = None
    time.sleep(.01)
else: sys.exit('USB Serial/JTAG update port not found')
if not args.bootstrap:
    ser=serial.Serial(port=None,baudrate=115200,timeout=.2)
    ser.port=rom
    ser.dtr=False
    ser.rts=False
    with ser:
        time.sleep(.012)
        ser.dtr=True
        time.sleep(.012)
        ser.rts=True
        ser.dtr=False
        time.sleep(.012)
        ser.rts=False
    time.sleep(.35)
action=['read_mac'] if args.probe else ['write_flash','0x10000',str(root/'build/flick_kana_usb.bin')]
cmd=[sys.executable,'-m','esptool','--chip','esp32s3','--port',rom,'--baud','115200',
     '--before','no_reset','--after','watchdog_reset',*action]
subprocess.run(cmd,check=True)

"""Check the HID usages macOS actually registered for this Flick prototype."""
import argparse
import plistlib
import subprocess
import sys


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("route", choices=("usb", "ble"))
parser.add_argument("--candidate", action="store_true", help="require vendor output report ID 3")
parser.add_argument("--actions", action="store_true", help="also require candidate gesture feature report ID 4")
args = parser.parse_args()
product_id, name = (0x4005, "Flick Kana USB") if args.route == "usb" else (0x4004, "Flick Kana")
registry = subprocess.check_output(["/usr/sbin/ioreg", "-a", "-r", "-c", "IOHIDDevice"])
devices = [d for d in plistlib.loads(registry)
           if d.get("VendorID") == 0x303a and d.get("ProductID") == product_id
           and d.get("Product") == name]
if not devices:
    sys.exit(f"{args.route}: {name} is not registered")
usages = {p.get("DeviceUsage") for d in devices for p in d.get("DeviceUsagePairs", [])
          if p.get("DeviceUsagePage") == 1}
lengths = [len(d.get("ReportDescriptor", b"")) for d in devices]
candidate_collection = bytes.fromhex("0600ff0901a10185030902150026ff007508950f9102")
action_feature = bytes.fromhex("850409039508b102c0")
descriptors = [d.get("ReportDescriptor", b"") for d in devices]
candidate = any(candidate_collection in desc for desc in descriptors)
actions = any(candidate_collection + action_feature in desc for desc in descriptors)
print(f"{args.route}: {name}; keyboard={6 in usages}; mouse={2 in usages}; "
      f"candidate output={candidate}; actions={actions}; descriptor bytes={lengths}")
sys.exit(0 if {2, 6} <= usages and (candidate or not args.candidate) and (actions or not args.actions) else 1)

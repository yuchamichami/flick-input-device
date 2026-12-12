"""Exercise the portable receiver with lost ACKs and a focus change mid-transfer."""
from pathlib import Path
import struct
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1] / "host/receiver"))
from flick_link import Link

class Port:
    def __init__(self):
        self.pending = "学校、🙂".encode()
        self.seq = 41
        self.acks = 0
    def write(self, report):
        assert report[0] == 3 and len(report) == 16
        op, owner, seq, index, nonce = struct.unpack("<BIHB3s4x", report[1:])
        if op == 0xf8:
            self.acks += 1
            if self.acks >= 2:
                self.pending = b""
        else:
            if index == 255:
                data = bytes([len(self.pending)]) + nonce
            else:
                assert seq == self.seq
                data = self.pending[index*4:][:4].ljust(4,b"\0")
            self.reply = struct.pack("<BHB4sB",4,self.seq,index,data,0xb3)
        return 16
    def get_feature_report(self, num, length):
        assert (num,length) == (4,9)
        return self.reply
port=Port()
link=Link(lambda:port)
applied=[]
def insert(target,text):
    applied.append((target,text))
    return True
for _ in range(3):
    link.step(lambda:17,insert)
assert applied==[(17,"学校、🙂")] and port.acks==2
port.pending="今日".encode()
port.seq+=1
changing=iter((17,18))
link.step(lambda:next(changing),insert)
assert len(applied)==1 and port.acks==2
print("PASS: portable UTF-8 receiver, multi-packet text, lost acknowledgements, changed focus")

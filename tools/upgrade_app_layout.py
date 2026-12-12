"""Expand only the factory app into verified unused flash on the personal prototype."""
import hashlib
import struct
import esptool
from esptool.targets.esp32s3 import ESP32S3ROM
from install_local_input import BUILD, SERIAL, loader

def partitions(table):
    entries={}
    for pos in range(0,len(table),32):
        if table[pos:pos+2]!=b'\xaa\x50': break
        _,kind,sub,offset,size,label,flags=struct.unpack_from('<HBBII16sI',table,pos)
        entries[label.rstrip(b'\0')]=(kind,sub,offset,size,flags)
    return entries

def main():
    table=BUILD/'partition_table/partition-table.bin'
    app=BUILD/'flick_kana_usb.bin'
    target=partitions(table.read_bytes())
    assert target[b'factory']==(0,0,0x10000,0x1f0000,0)
    assert app.stat().st_size<=0x1f0000
    chip=ESP32S3ROM(loader(),115200)
    chip.connect('no_reset',attempts=2)
    if bytes(chip.read_mac()).hex()!=SERIAL: raise RuntimeError('Wrong unit')
    stub=chip.run_stub()
    try:
        old=stub.read_flash(0x8000,table.stat().st_size)
        entries=partitions(old);factory=entries.get(b'factory')
        if not factory or factory[:3]!=(0,0,0x10000) or factory[3] not in (1500*1024,0x1f0000):
            raise RuntimeError('Unknown application layout')
        if {**entries,b'factory':target[b'factory']}!=target:
            raise RuntimeError('Data layout does not match')
        start=factory[2]+factory[3]
        if start<0x200000:
            n=0x200000-start
            if stub.flash_md5sum(start,n)!=hashlib.md5(b'\xff'*n).hexdigest(): raise RuntimeError('Expansion region is occupied')
            # Only the application and partition table are backed up. NVS stays on-device.
            backup=BUILD/'layout-restore'
            backup.mkdir(exist_ok=True)
            (backup/'table.bin').write_bytes(old)
            (backup/'factory.bin').write_bytes(stub.read_flash(0x10000,factory[3]))
        args=['0x10000',str(app)]
        if old!=table.read_bytes(): args=['0x8000',str(table)]+args
        print('Unit, dictionary boundary and partition layout verified',flush=True)
        esptool.main(['--chip','esp32s3','--no-stub','--after','watchdog_reset','write_flash',*args],esp=stub)
    except BaseException:
        stub.watchdog_reset();raise
    finally: stub._port.close()

if __name__=='__main__': main()

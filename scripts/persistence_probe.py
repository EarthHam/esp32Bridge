#!/usr/bin/env python3
"""COM read-only preservation hashes and software reboot persistence (not power cycles)."""
import argparse
import hashlib
import json
import re
import time
from pathlib import Path
import serial
from manage_probe import Client
ROOT=Path(__file__).resolve().parents[1]
def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--reboots',type=int,default=20);args=parser.parse_args()
    settings=json.loads((ROOT/'local.json').read_text());c=Client(f'http://{settings["ipAddress"]}:18080');c.login();before=c.request('/api/config')[1]
    port=serial.Serial();port.port='/dev/cu.usbmodem5CF91101441';port.baudrate=115200;port.timeout=.1;port.dtr=False;port.rts=False;port.open()
    log=(ROOT/'artifacts/persistence-uart.log').open('w');report={'scope':'Software resets, not mechanical power interruptions','reboots':[],'hashes':{}};path=ROOT/'artifacts/persistence-report.json'
    def read_until(text,timeout):
        end=time.monotonic()+timeout
        while time.monotonic()<end:
            line=port.readline().decode(errors='replace').strip()
            if line:log.write(line+'\n');log.flush()
            if line.startswith('PRESERVED_HASH '):
                _,name,digest=line.split();report['hashes'][name]=digest
            if text in line:return True
        return False
    try:
        assert read_until('NETWORK_READY',30),'Saved Wi-Fi did not connect after opening COM'
        time.sleep(10);port.write(b'preserve-check\n');assert read_until('PRESERVED_HASH vfs',20)
        backup=(ROOT/'artifacts/pre-migration-full-16MB.bin').read_bytes()
        for name,start,length in [('nvs',0x9000,0x6000),('vfs',0x200000,0x600000)]:assert report['hashes'][name]==hashlib.sha256(backup[start:start+length]).hexdigest(),name+' changed'
        print('PASS: original NVS and VFS SHA-256 unchanged',flush=True)
        for i in range(args.reboots):
            port.rts=True;time.sleep(.1);port.rts=False
            assert read_until('NETWORK_READY',30),f'Boot {i+1} did not reconnect'
            time.sleep(1);c.login();current=c.request('/api/config')[1];assert current==before,'Persistent settings changed'
            report['reboots'].append({'cycle':i+1,'wifi_connected':True,'configuration_unchanged':True});path.write_text(json.dumps(report,indent=2)+'\n');print('PASS: software restart',i+1,flush=True)
        report['pass']=True;path.write_text(json.dumps(report,indent=2)+'\n')
    finally:port.close();log.close()
if __name__=='__main__':main()

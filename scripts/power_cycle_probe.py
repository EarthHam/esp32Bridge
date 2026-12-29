#!/usr/bin/env python3
"""Observe physical COM USB disappear/reappear cycles and persisted configuration."""
import argparse
import json
import time
from pathlib import Path
import serial
from serial.tools import list_ports
from manage_probe import Client
ROOT=Path(__file__).resolve().parents[1]
def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--cycles',type=int,default=20);args=parser.parse_args()
    settings=json.loads((ROOT/'local.json').read_text());client=Client(f'http://{settings["ipAddress"]}:18080');client.login();baseline=client.request('/api/config')[1]
    report={'scope':'Physical USB disconnect/reconnect and saved configuration; not a power-cut-during-write test','cycles':[],'pass':False};output=ROOT/'artifacts/power-cycle-report.json'
    def find():return next((p.device for p in list_ports.comports() if p.vid==0x1a86 and p.pid==0x55d3),None)
    def save():output.write_text(json.dumps(report,indent=2)+'\n')
    save();print('READY: unplug COM for at least 2 seconds; reconnect and wait 12 seconds before the next cycle',flush=True)
    for cycle in range(args.cycles):
        end=time.monotonic()+1800
        while find() and time.monotonic()<end:time.sleep(.25)
        assert time.monotonic()<end,'Timed out waiting for COM disconnection'
        while not find() and time.monotonic()<end:time.sleep(.25)
        assert find(),'COM did not reappear'
        port=serial.Serial();port.port=find();port.baudrate=115200;port.timeout=.1;port.dtr=False;port.rts=False
        time.sleep(.5);port.open();lines=[];deadline=time.monotonic()+25
        try:
            while time.monotonic()<deadline:
                line=port.readline().decode(errors='replace').strip()
                if line:lines.append(line)
                if 'NETWORK_READY' in line:break
            else:raise RuntimeError('Saved Wi-Fi did not reconnect')
            client.login();assert client.request('/api/config')[1]==baseline,'Persisted configuration changed'
            report['cycles'].append({'cycle':cycle+1,'usb_disconnected':True,'usb_reappeared':True,'wifi_connected':True,'configuration_unchanged':True})
            save();print('PASS: physical cycle',cycle+1,flush=True)
        finally:port.close()
    report['pass']=True;save();print('PASS: all physical cycles',flush=True)
if __name__=='__main__':main()

#!/usr/bin/env python3
"""AIOC direction selection and serial policy acceptance; peer remains disconnected."""
import asyncio
import copy
import json
import sys
import threading
import time
from pathlib import Path
from websockets.asyncio.client import connect
from manage_probe import Client
from probe import Probe
ROOT=Path(__file__).resolve().parents[1]
async def main():
    settings=json.loads((ROOT/'local.json').read_text());c=Client(f'http://{settings["ipAddress"]}:18080');c.login()
    uart=Probe('/dev/cu.usbmodem5CF91101441',ROOT/'artifacts/routes-usb.log');uart.read(12)
    # The board may reset when the UART adapter opens. Confirm persistent networking and sign in again.
    c.login();original=c.request('/api/config')[1];results={}
    stop=threading.Event()
    def reader():
        while not stop.is_set():uart.read(.2)
    thread=threading.Thread(target=reader,daemon=True);thread.start()
    def apply(config):
        current=c.request('/api/config')[1];config=copy.deepcopy(config);config['revision']=current['revision']
        c.save(config)
    auth={"version":2,"type":"authenticate","role":"controller","deviceId":settings['deviceId'],"sessionId":"","secret":settings['secret']}
    async def session(route):
        ws=await connect(f'ws://{settings["ipAddress"]}:18080'+route,proxy=None,compression=None,close_timeout=2,max_size=65536);await ws.send(json.dumps(auth));reply=json.loads(await asyncio.wait_for(ws.recv(),12));assert reply['type']=='authenticated',reply.get('code');return ws,reply
    try:
        for mode in ('input','output'):
            cfg=copy.deepcopy(original);p=cfg['device'];p['audio']['output' if mode=='input' else 'input']='none';apply(cfg)
            ws,reply=await session('/media');assert reply['agentInfo']['inputEnabled']==(mode=='input') and reply['agentInfo']['outputEnabled']==(mode=='output')
            async def send():
                for seq in range(50):await ws.send(b'AB\x01\x01'+seq.to_bytes(4,'big')+bytes(1920));await asyncio.sleep(.02)
            async def receive():
                for _ in range(50):packet=await asyncio.wait_for(ws.recv(),3);assert isinstance(packet,bytes) and len(packet)==1928
            if mode=='input':await asyncio.gather(send(),receive())
            else:await send()
            state=await asyncio.to_thread(lambda:c.request('/api/status')[1]);assert state['playbackBytesDropped']==0
            if mode=='input':assert state['playbackBytesConsumed']==0 and state['playbackDisabledBytes']==96000
            else:assert state['audioFramesSent']==0 and state['playbackBytesConsumed']>=80000
            await ws.close();await asyncio.sleep(.3);results[mode+'_only']=True;print('PASS:',mode+'_only',flush=True)
        apply(original);ws,_=await session('/serial/radio');await ws.send(b'validation\r\n');reply=json.loads(await asyncio.wait_for(ws.recv(),3));assert reply.get('code')=='SERIAL_READ_ONLY';await ws.close();results['read_only_blocks_writes']=True
        cfg=copy.deepcopy(original);p=cfg['device'];p['serial']['readOnly']=False;p['serial']['controls']='disabled';apply(cfg)
        ws,_=await session('/serial/radio');begin=len(uart.lines);await ws.send(b'validation\r\n');await asyncio.sleep(.5);assert any('SERIAL_TX_COMPLETE bytes=12' in line for _,line in uart.lines[begin:]);results['serial_usb_tx_completed']=True
        await ws.send(b'dtr1');reply=json.loads(await asyncio.wait_for(ws.recv(),3));assert reply.get('code')=='CONTROL_LINES_DISABLED';results['disabled_control_lines_rejected']=True;await ws.close()
    finally:
        apply(original);stop.set();thread.join(timeout=1);uart.close()
        results['physical_serial_peer_validated']=False;(ROOT/'artifacts/routes-report.json').write_text(json.dumps(results,indent=2)+'\n')
    print(json.dumps(results,indent=2))
if __name__=='__main__':asyncio.run(main())

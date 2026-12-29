#!/usr/bin/env python3
"""Real cloudSat bidirectional digital-silence soak; no radio commands or PTT."""
import argparse
import asyncio
import importlib.util
import json
import time
import urllib.request
from datetime import datetime, timezone
from pathlib import Path
from websockets.asyncio.client import connect
ROOT=Path(__file__).resolve().parents[1]
SPEC=importlib.util.spec_from_file_location('cloudsat_protocol',ROOT.parent/'audio_bridge_python/audio_bridge/protocol.py')
PROTOCOL=importlib.util.module_from_spec(SPEC);SPEC.loader.exec_module(PROTOCOL)
async def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--seconds',type=int,default=1800);args=parser.parse_args()
    settings=json.loads((ROOT/'local.json').read_text());address=settings['ipAddress'];base=f'ws://{address}:18080'
    auth={"version":2,"type":"authenticate","role":"controller","deviceId":settings['deviceId'],"sessionId":"","secret":settings['secret']}
    stamp=datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ');report_path=ROOT/'artifacts'/f'soak-{stamp}.json'
    report={'requested_seconds':args.seconds,'scope':'Digital PCM/USB transport and serial receive session; no analog or RS-485 peer test','samples':[],'complete':False}
    def save():report_path.write_text(json.dumps(report,indent=2)+'\n')
    opener=urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def health():
        with opener.open(f'http://{address}:18080/health',timeout=5) as response:return json.load(response)
    async def session(route):
        ws=await connect(base+route,proxy=None,compression=None,close_timeout=2,max_size=65536)
        await ws.send(json.dumps(auth));reply=json.loads(await asyncio.wait_for(ws.recv(),12));assert reply.get('type')=='authenticated',reply.get('code');return ws
    audio=radio=None;sender=monitor=None;started=time.monotonic();sent=received=pcm_bytes=sequence_errors=0;last=None;stop=asyncio.Event()
    try:
        audio=await session('/media');radio=await session('/serial/radio');started=time.monotonic()
        async def transmit():
            nonlocal sent
            next_time=time.monotonic()
            while not stop.is_set():
                await audio.send(PROTOCOL.encode_audio_frame(bytes(1920),sent));sent+=1;next_time+=.02
                await asyncio.sleep(max(0,next_time-time.monotonic()))
        async def sample():
            while not stop.is_set():
                state=await asyncio.to_thread(health);report['samples'].append({'seconds':round(time.monotonic()-started,2),**state});save()
                assert state['audioConnected'] and state['serialConnected'],'Forwarding session disconnected'
                assert state['captureFramesDropped']==state['playbackBytesDropped']==state['serialPacketsDropped']==0,'Dropped transport data'
                if 'usb' in state:assert state['usb']['errors']==state['usb']['skipped']==0,'USB transfer error or skipped packet'
                try:await asyncio.wait_for(stop.wait(),10)
                except asyncio.TimeoutError:pass
        sender=asyncio.create_task(transmit());monitor=asyncio.create_task(sample())
        while time.monotonic()-started<args.seconds:
            if sender.done():sender.result()
            if monitor.done():monitor.result()
            packet=await asyncio.wait_for(audio.recv(),5);assert isinstance(packet,bytes),'Unexpected protocol message'
            sequence,pcm=PROTOCOL.decode_audio_frame(packet);assert len(pcm)==1920
            if last is not None and sequence!=(last+1)&0xffffffff:sequence_errors+=1
            last=sequence;received+=1;pcm_bytes+=len(pcm)
        report['complete']=True
    except Exception as error:
        report['error_type']=type(error).__name__;report['error']=str(error)
    finally:
        stop.set()
        for task in (sender,monitor):
            if task:
                try:await task
                except Exception as error:report.setdefault('task_errors',[]).append(type(error).__name__+': '+str(error))
        elapsed=time.monotonic()-started
        report.update(seconds=round(elapsed,3),sent_frames=sent,received_frames=received,received_bytes_per_second=round(pcm_bytes/elapsed,2),sequence_errors=sequence_errors)
        if audio:await audio.close()
        if radio:await radio.close()
        report['pass']=report['complete'] and not report.get('task_errors') and sequence_errors==0 and 94000<=pcm_bytes/elapsed<=98000
        save();print(json.dumps({k:v for k,v in report.items() if k!='samples'},indent=2));print('Report:',report_path)
    return 0 if report['pass'] else 1
if __name__=='__main__':raise SystemExit(asyncio.run(main()))

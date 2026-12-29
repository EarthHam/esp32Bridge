#!/usr/bin/env python3
"""Observe an existing Star audio session and add a read-only serial receive session."""
import argparse,asyncio,json,time,urllib.request
from pathlib import Path
from websockets.asyncio.client import connect
ROOT=Path(__file__).resolve().parents[1]
async def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--seconds',type=int,default=1800);args=parser.parse_args()
    settings=json.loads((ROOT/'local.json').read_text());opener=urllib.request.build_opener(urllib.request.ProxyHandler({}));rows=[];output=ROOT/'artifacts/star-observation.json';report={'requested_seconds':args.seconds,'scope':'Existing Star duplex audio plus read-only USB serial receive session; no physical serial peer','pass':False,'samples':rows}
    def health():
        with opener.open(f'http://{settings["ipAddress"]}:18080/health',timeout=5) as response:return json.load(response)
    before=await asyncio.to_thread(health);assert before['audioConnected'] and not before['serialConnected']
    ws=await connect(f'ws://{settings["ipAddress"]}:18080/serial/radio',proxy=None,compression=None,close_timeout=2)
    await ws.send(json.dumps({'version':2,'type':'authenticate','role':'controller','deviceId':settings['deviceId'],'secret':settings['secret'],'sessionId':''}));reply=json.loads(await asyncio.wait_for(ws.recv(),12));assert reply['type']=='authenticated',reply.get('code')
    started=time.monotonic();report['before']=before
    try:
        while True:
            state=await asyncio.to_thread(health);state['seconds']=round(time.monotonic()-started,3);rows.append(state);output.write_text(json.dumps(report,indent=2)+'\n')
            assert state['audioConnected'] and state['serialConnected'],'Session disconnected'
            assert state['audioFramesSent']>=before['audioFramesSent'],'Audio session counters reset'
            assert state['captureFramesDropped']==before['captureFramesDropped'] and state['playbackBytesDropped']==before['playbackBytesDropped'],'New audio drops'
            assert state['usb']['errors']==before['usb']['errors'] and state['usb']['skipped']==before['usb']['skipped'],'New USB errors'
            if len(rows)%12==1:print('Observed seconds:',state['seconds'],'heap:',state['heap'],'new drops: 0',flush=True)
            if state['seconds']>=args.seconds:break
            await asyncio.sleep(5)
        elapsed=time.monotonic()-started;last=rows[-1];report.update(seconds=round(elapsed,3),capture_bytes_per_second=round((last['audioFramesSent']-before['audioFramesSent'])*1920/elapsed,2),received_bytes_per_second=round((last['audioBytesReceived']-before['audioBytesReceived'])/elapsed,2),playback_bytes_per_second=round((last['playbackBytesConsumed']-before['playbackBytesConsumed'])/elapsed,2),minimum_observed_heap=min(row['heap'] for row in rows))
        report['pass']=all(94000<=report[key]<=98000 for key in ('capture_bytes_per_second','received_bytes_per_second','playback_bytes_per_second'))
    except Exception as error:report['error']=type(error).__name__+': '+str(error);raise
    finally:await ws.close();output.write_text(json.dumps(report,indent=2)+'\n');print('Report:',output,flush=True)
if __name__=='__main__':asyncio.run(main())

#!/usr/bin/env python3
"""Continue a bounded observation without resetting its deadline after network losses."""
import argparse,asyncio,json,time,http.client
from datetime import datetime,timezone
from pathlib import Path
from websockets.asyncio.client import connect
ROOT=Path(__file__).resolve().parents[1]
async def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--start-utc',required=True);parser.add_argument('--seconds',type=int,default=1800);args=parser.parse_args()
    started=datetime.fromisoformat(args.start_utc.replace('Z','+00:00')).timestamp();deadline=started+args.seconds
    settings=json.loads((ROOT/'local.json').read_text());connection=http.client.HTTPConnection(settings['ipAddress'],18080,timeout=5);output=ROOT/'artifacts/star-observation.json';report=json.loads(output.read_text());rows=report['samples'];report['sampling_resumed']=True;report['resume_seconds']=round(time.time()-started,3);report['complete']=False
    def health():
        try:
            connection.request('GET','/health',headers={'Connection':'keep-alive'});response=connection.getresponse();return json.loads(response.read())
        except Exception:
            connection.close();raise
    state=await asyncio.to_thread(health);ws=None
    if state['audioConnected'] and not state['serialConnected']:
        ws=await connect(f'ws://{settings["ipAddress"]}:18080/serial/radio',proxy=None,compression=None,close_timeout=2,ping_interval=None)
        await ws.send(json.dumps({'version':2,'type':'authenticate','role':'controller','deviceId':settings['deviceId'],'secret':settings['secret'],'sessionId':''}));reply=json.loads(await asyncio.wait_for(ws.recv(),12));assert reply['type']=='authenticated'
    previous=rows[-1];last_print=0
    try:
        while True:
            try:
                state=await asyncio.to_thread(health);state['seconds']=round(time.time()-started,3);state['observed_at']=datetime.now(timezone.utc).isoformat();rows.append(state)
                if state['seconds']-last_print>=60:
                    print('Observed:',state['seconds'],'audio:',state['audioConnected'],'serial:',state['serialConnected'],'capture drops:',state['captureFramesDropped'],'playback drops:',state['playbackBytesDropped'],'buffer peak:',state['playbackBufferPeak'],flush=True);last_print=state['seconds']
                if state['audioFramesSent']<previous['audioFramesSent']:report['audio_counter_reset']=True
                previous=state
            except OSError as error:report.setdefault('read_errors',[]).append({'seconds':round(time.time()-started,3),'type':type(error).__name__})
            output.write_text(json.dumps(report,indent=2)+'\n')
            if time.time()>=deadline:break
            await asyncio.sleep(min(10,deadline-time.time()))
        first=report['before'];last=rows[-1];elapsed=last['seconds'];report['seconds']=elapsed;report['complete']=True
        report['capture_bytes_per_second']=round((last['audioFramesSent']-first['audioFramesSent'])*1920/elapsed,2)
        report['received_bytes_per_second']=round((last['audioBytesReceived']-first['audioBytesReceived'])/elapsed,2)
        report['playback_bytes_per_second']=round((last['playbackBytesConsumed']-first['playbackBytesConsumed'])/elapsed,2)
        report['new_capture_drops']=last['captureFramesDropped']-first['captureFramesDropped'];report['new_playback_dropped_bytes']=last['playbackBytesDropped']-first['playbackBytesDropped']
        report['new_usb_errors']=last['usb']['errors']-first['usb']['errors'];report['new_usb_skipped']=last['usb']['skipped']-first['usb']['skipped']
        report['pass']=not any(report.get(key) for key in ['audio_counter_reset','read_errors','new_capture_drops','new_playback_dropped_bytes','new_usb_errors','new_usb_skipped']) and all(row['audioConnected'] for row in rows) and all(94000<=report[key]<=98000 for key in ['capture_bytes_per_second','received_bytes_per_second','playback_bytes_per_second'])
    finally:
        if ws:await ws.close()
        connection.close()
        output.write_text(json.dumps(report,indent=2)+'\n');print('Report:',output,flush=True)
if __name__=='__main__':asyncio.run(main())

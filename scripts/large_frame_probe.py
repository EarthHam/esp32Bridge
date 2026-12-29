#!/usr/bin/env python3
"""64 KiB serial frame alongside duplex PCM; receiver/radio deliberately disconnected."""
import asyncio,copy,json,time
from pathlib import Path
from websockets.asyncio.client import connect
from manage_probe import Client
from soak import PROTOCOL
ROOT=Path(__file__).resolve().parents[1]
async def main():
    settings=json.loads((ROOT/'local.json').read_text());client=Client(f'http://{settings["ipAddress"]}:18080');client.login();original=client.request('/api/config')[1]
    def apply(cfg):
        cfg=copy.deepcopy(cfg);cfg['revision']=client.request('/api/config')[1]['revision'];client.save(cfg)

    cfg=copy.deepcopy(original);cfg['device']['serial']['readOnly']=False;apply(cfg)
    auth={"version":2,"type":"authenticate","role":"controller","deviceId":settings['deviceId'],"sessionId":"","secret":settings['secret']}
    async def session(route):
        ws=await connect(f'ws://{settings["ipAddress"]}:18080'+route,proxy=None,compression=None,close_timeout=2,max_size=65536);await ws.send(json.dumps(auth));reply=json.loads(await asyncio.wait_for(ws.recv(),12));assert reply['type']=='authenticated',reply.get('code');return ws
    audio=radio=sender=receiver=None;report={};stop=asyncio.Event();received=0;started=time.monotonic()
    try:
        audio=await session('/media');radio=await session('/serial/radio');baseline=client.request('/api/status')[1]['usb']['serialTxBytes'];started=time.monotonic()
        async def transmit():
            seq=0;due=time.monotonic()
            while not stop.is_set():await audio.send(PROTOCOL.encode_audio_frame(bytes(1920),seq));seq+=1;due+=.02;await asyncio.sleep(max(0,due-time.monotonic()))
        async def receive():
            nonlocal received
            while not stop.is_set():
                packet=await asyncio.wait_for(audio.recv(),5);assert isinstance(packet,bytes);_,pcm=PROTOCOL.decode_audio_frame(packet);received+=len(pcm)
        sender=asyncio.create_task(transmit());receiver=asyncio.create_task(receive());await radio.send(bytes(65536));login_tested=False;complete=False
        for _ in range(150):
            if sender.done():sender.result()
            if receiver.done():receiver.result()
            state=await asyncio.to_thread(lambda:client.request('/api/status')[1]);assert state['captureFramesDropped']==state['playbackBytesDropped']==0;assert state['usb']['errors']==state['usb']['skipped']==0
            if state['usb']['serialTxBytes']-baseline==65536:complete=True
            if not login_tested and time.monotonic()-started>3:await asyncio.to_thread(client.login);login_tested=True
            if complete and time.monotonic()-started>=30:break
            await asyncio.sleep(.5)
        assert complete,'64 KiB USB transmit did not complete'
        elapsed=time.monotonic()-started;report={'pass':True,'serial_usb_bytes':65536,'duplex_seconds':round(elapsed,2),'capture_bytes_per_second':round(received/elapsed,2),'login_during_audio':login_tested,'minimum_heap':state['minimumHeap'],'usb_errors':state['usb']['errors'],'usb_skipped':state['usb']['skipped'],'capture_dropped':state['captureFramesDropped'],'playback_dropped':state['playbackBytesDropped'],'physical_serial_peer_validated':False};assert 94000<=received/elapsed<=98000;print(json.dumps(report,indent=2))
    finally:
        stop.set()
        if sender:await sender
        if audio:await audio.close()
        if radio:await radio.close()
        if receiver:
            try:await receiver
            except Exception:pass
        apply(original);(ROOT/'artifacts/large-frame-report.json').write_text(json.dumps(report,indent=2)+'\n')
if __name__=='__main__':asyncio.run(main())

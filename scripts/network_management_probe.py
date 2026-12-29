#!/usr/bin/env python3
"""Wi-Fi scan and failed candidate rollback, plus OTA cancellation and foreign signature."""
import json,time
from pathlib import Path
from manage_probe import Client
ROOT=Path(__file__).resolve().parents[1]
def main():
    settings=json.loads((ROOT/'local.json').read_text());client=Client(f'http://{settings["ipAddress"]}:18080');client.login();before=client.request('/api/config')[1];slot=client.request('/api/status')[1]['partition'];report={}
    code,value=client.request('/api/ota/prepare',{'size':4096});assert code==202
    code,result=client.request('/api/jobs/'+value['jobId']+'/cancel',{});assert code==200,result
    assert client.job(value['jobId'],'failed')['error']=='CANCELLED';assert not client.request('/api/status')[1]['maintenance'];report['cancel_prepared_ota']=True
    code,value=client.request('/api/network/scan',{});assert code==202
    scan=client.job(value['jobId'])['result'];assert isinstance(scan,list);report['scan_count']=len(scan);print('PASS: Wi-Fi scan, networks:',len(scan),flush=True)
    code,value=client.request('/api/network/apply',{'ssid':before['network']['ssid'],'password':'deliberately-wrong-wifi-password-acceptance'});assert code==202,value
    id=value['jobId'];started=time.monotonic()
    for _ in range(80):
        try:
            code,state=client.request('/api/jobs/'+id,timeout=3)
            if code==200 and state['state']=='failed':assert state['error']=='WIFI_CONNECTION_FAILED',state;break
        except OSError:pass
        time.sleep(1)
    else:raise RuntimeError('Failed candidate did not restore connectivity')
    assert client.request('/api/config')[1]==before
    state=client.request('/api/status')[1];assert state['network']['connected'];report['wrong_password_keeps_configuration']=True;report['restored_in_seconds']=round(time.monotonic()-started,2);print('PASS: wrong Wi-Fi password restored previous network',flush=True)
    code,result=client.upload((ROOT/'artifacts/wrong-key-image.bin').read_bytes());assert code==400,result
    assert client.request('/api/status')[1]['partition']==slot;assert client.request('/api/config')[1]==before;report['foreign_rsa_signature_rejected']=True
    (ROOT/'artifacts/network-management-report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
if __name__=='__main__':main()

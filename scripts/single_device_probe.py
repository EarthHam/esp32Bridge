#!/usr/bin/env python3
"""Single-config acceptance: preserve admin, network and secret; send no RF data."""
import argparse,asyncio,copy,hashlib,http.client,json,os,subprocess,time
from pathlib import Path
from websockets.asyncio.client import connect
from manage_probe import Client
ROOT=Path(__file__).resolve().parents[1]
def ready(c,version=None):
 deadline=time.monotonic()+75
 while time.monotonic()<deadline:
  try:
   code,s=c.request('/api/status',timeout=4)
   if code==401:c.login(timeout=20);code,s=c.request('/api/status',timeout=4)
   if code==200 and not s['maintenance'] and (not version or s['version']==version):return s
  except (OSError,RuntimeError,http.client.HTTPException):pass
  time.sleep(1)
 raise TimeoutError('Device did not return to ready state')
def main():
 parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--url',required=True);parser.add_argument('--ota',type=Path);args=parser.parse_args()
 c=Client(args.url);before=ready(c);cfg=c.request('/api/config')[1];report={}
 def record(name):
  report[name]=True;(ROOT/'artifacts/single-device-report.json').write_text(json.dumps(report,indent=2)+'\n');print('PASS:',name,flush=True)
 if args.ota:
  image=args.ota.read_bytes();print('Installing signed single-device firmware',flush=True)
  code,result=c.upload(image,'completed');assert code==202,result.get('error');time.sleep(4)
  state=ready(c,'s3-16m-v1.0.5');assert state['partition']!=before['partition'] and state['otaState']=='valid'
  migrated=c.request('/api/config')[1];old=copy.deepcopy(cfg.get('appliedProfile',cfg.get('device')))
  old.pop('id',None);old.pop('name',None);old.setdefault('authEnabled',True);old['serial'].setdefault('type','auto')
  assert migrated['device']==old and migrated['network']==cfg['network'];assert 'profiles' not in migrated
  report['image_sha256']=hashlib.sha256(image).hexdigest();record('ota_preserves_running_settings_admin_and_network')
 original=c.request('/api/config')[1];devices=c.request('/api/devices')[1];found=[d for d in devices if d.get('uvk1')]
 assert len(found)==1,'Connect exactly one UV-K1';key=found[0]['key']
 for obj,field in ((original['device']['audio'],'input'),(original['device']['serial'],'device')):
  if obj[field]=='uvk1':obj[field]=key
 def save(device):
  current=c.request('/api/config')[1];current['device']=copy.deepcopy(device);return c.save(current)
 changed=False
 try:
  bad=copy.deepcopy(original);bad['device']['serial']['device']='missing-device'
  code,result=c.request('/api/config',bad,'PUT');assert code==400 and result['error']=='SERIAL_DEVICE_MISSING'
  assert c.request('/api/config')[1]['revision']==original['revision'];record('invalid_binding_returns_specific_error_without_saving')
  device=copy.deepcopy(original['device']);device['authEnabled']=False
  device['audio'].update(input=key,output='none');device['serial'].update(device=key,type='uvk1',readOnly=False,controls='disabled')
  changed=True;saved=save(device);assert saved['device']==device
  assert 'secret' not in saved['device'] and saved['device']['hasSecret']==original['device']['hasSecret'];record('save_applies_immediately_and_preserves_secret')
  assert Client(args.url).request('/api/config')[0]==401;record('admin_login_stays_required_when_forwarding_auth_is_off')
  async def exercise():
   url=args.url.replace('http://','ws://',1)
   async with connect(url+'/media',proxy=None,compression=None,close_timeout=2) as audio:
    await audio.send(json.dumps(dict(version=2,type='authenticate',role='controller',deviceId='',secret='')))
    info=json.loads(await asyncio.wait_for(audio.recv(),8));assert info['type']=='authenticated',info.get('code');assert info['agentInfo']['sampleRate']==48000
    stats={'frames':0,'bytes':0,'pongs':0}
    async def capture():
     while True:
      data=await asyncio.wait_for(audio.recv(),5)
      if isinstance(data,bytes):assert len(data)==1928 and data[:4]==b'AB\x01\x01';stats['frames']+=1;stats['bytes']+=len(data)-8
      elif json.loads(data).get('type')=='pong':stats['pongs']+=1
    reader=asyncio.create_task(capture())
    try:
     await audio.send(json.dumps(dict(version=2,type='ping',deviceId=info['deviceId'],sessionId=info['sessionId'],timestamp=1)))
     for attempt in range(3):
      async with connect(url+'/serial/radio',proxy=None,compression=None,close_timeout=2) as radio:
       ack=json.loads(await asyncio.wait_for(radio.recv(),8));assert ack['type']=='authenticated' and ack['serialCapabilities']['controlLines'] is False
       await radio.send(b'dtr0');warning=json.loads(await asyncio.wait_for(radio.recv(),3));assert warning['type']=='warning' and warning['code']=='CONTROL_LINES_DISABLED'
       for _ in range(5):
        await radio.send(b'RHI3;');data=await asyncio.wait_for(radio.recv(),3);assert isinstance(data,bytes) and b'RHI3,' in data,'No CAT reply'
        await asyncio.sleep(.35)
      await asyncio.sleep(.4)
     await asyncio.sleep(5)
    finally:reader.cancel();await asyncio.gather(reader,return_exceptions=True)
    assert stats['frames']>100 and stats['pongs']>=1;report['audio']=stats
   record('audio_and_cat_work_concurrently_without_secret_across_reconnects')
  asyncio.run(exercise());time.sleep(.5)
  env={**os.environ,'ESP32_TEST_URL':args.url}
  subprocess.run(['npx','vitest','run','--config','test/remote/vitest.config.mjs','test/remote/esp32Integration.spec.js'],cwd=ROOT.parent,env=env,check=True)
  record('desktop_transport_keeps_one_connection_for_30_cat_queries')
  device['serial']['readOnly']=True;save(device)
  async def readonly():
   async with connect(args.url.replace('http://','ws://',1)+'/serial/radio',proxy=None,compression=None,close_timeout=2) as radio:
    ack=json.loads(await asyncio.wait_for(radio.recv(),5));assert ack['serialCapabilities']['readOnly']
    await radio.send(b'RHI3;');result=json.loads(await asyncio.wait_for(radio.recv(),3));assert result['code']=='SERIAL_READ_ONLY'
  asyncio.run(readonly());record('read_only_returns_concrete_error')
 finally:
  if changed:
   restored=save(original['device']);assert restored['device']==original['device'];record('original_auth_and_device_settings_restored')
 if original['device']['authEnabled']:
  async def rejected():
   async with connect(args.url.replace('http://','ws://',1)+'/serial/radio',proxy=None,compression=None,close_timeout=2) as radio:
    await radio.send(json.dumps(dict(version=2,type='authenticate',role='controller',deviceId=original['device']['deviceId'],secret='wrong-key-'+'x'*4096)))
    result=json.loads(await asyncio.wait_for(radio.recv(),5));assert result['code']=='AUTH_FAILED'
  asyncio.run(rejected());record('enabled_auth_rejects_wrong_long_secret')
 print('Report:',ROOT/'artifacts/single-device-report.json',flush=True)
if __name__=='__main__':main()

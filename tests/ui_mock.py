"""Local-only management UI fixture: single configuration and deterministic save failures."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import copy,json
from urllib.parse import urlsplit,parse_qs
KEY='usb:36b7:ffff:serial:fixture'
CONFIG=dict(schemaVersion=2,revision=1,network=dict(ssid='Home Wi-Fi',hasPassword=True,ipMode='dhcp'),device=dict(deviceId='esp32',authEnabled=True,hasSecret=True,audio=dict(input=KEY,output='none',channel='average'),serial=dict(device=KEY,type='auto',baudRate=115200,dataBits=8,stopBits=1,parity='none',readOnly=False,controls='disabled')))
DEVICES=[dict(key=KEY,uiKey='1',name='PUYA CDC DEMO',path='1',vid=0x36b7,pid=0xffff,uvk1=True,input=True,cdcReceiveAudio=True,serialSupported=True,serialPresent=True),dict(key='usb:audio',uiKey='2',name='USB Audio',path='2',input=True,output=True)]
class Handler(BaseHTTPRequestHandler):
 def reply(self,value,code=200):
  data=json.dumps(value).encode();self.send_response(code);self.send_header('Content-Type','application/json');self.end_headers();self.wfile.write(data)
 def do_GET(self):
  path=urlsplit(self.path).path
  values={'/api/auth/status':dict(initialized=True,authenticated=True,csrf='fixture'),'/api/config':CONFIG,'/api/devices':DEVICES,'/api/status':dict(network=dict(connected=True,ip='192.168.10.113',ipMode='dhcp',apEnabled=False,ssid='Home Wi-Fi',apIp='192.168.4.1'),heap=160000,minimumHeap=150000,version='s3-16m-v1.0.5',partition='ota_1',layout='s3-16m-v1',resources=dict(allowed=True),audioConnected=False,serialConnected=False,uptime=50)}
  if path in values:return self.reply(values[path])
  if path.startswith('/api/jobs/'):return self.reply(dict(state='completed',result=CONFIG))
  if path!='/':return self.reply({'error':'NOT_FOUND'},404)
  page=(Path(__file__).resolve().parents[1]/'ui/dist/index.html').read_text()
  # Test-only navigation: no production routes or application state are modified.
  script='''<script>setTimeout(()=>{const nav=[...document.querySelectorAll('.nav-item')].find(e=>e.textContent.trim()==='设备配置');nav?.click();setTimeout(()=>{if(location.search.includes('save=1'))[...document.querySelectorAll('.sticky-actions [role=button]')][0]?.click()},400)},700)</script>'''
  data=page.replace('</body>',script+'</body>').encode();self.send_response(200);self.send_header('Content-Type','text/html; charset=utf-8');self.end_headers();self.wfile.write(data)
 def do_PUT(self):
  if self.path!='/api/config':return self.reply({'error':'NOT_FOUND'},404)
  self.rfile.read(int(self.headers.get('Content-Length','0')))
  return self.reply({'error':'SERIAL_DEVICE_MISSING'},400)
 def log_message(self,*args):pass
if __name__=='__main__':ThreadingHTTPServer(('127.0.0.1',18781),Handler).serve_forever()

#!/usr/bin/env python3
"""Authenticated device acceptance tests. Secrets remain in private/test-login.json."""
import argparse
import copy
import hashlib
import http.client
import http.cookiejar
import json
import secrets
import time
import urllib.error
import urllib.request
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
class Client:
    def __init__(self, base):
        self.base = base.rstrip('/')
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()))
        self.csrf = ''
    def request(self, path, data=None, method=None, headers=None, timeout=90):
        headers = {'Content-Type':'application/json', 'X-CSRF-Token':self.csrf, **(headers or {})}
        if data is not None and not isinstance(data, bytes): data = json.dumps(data).encode()
        req = urllib.request.Request(self.base + path, data=data, method=method, headers=headers)
        try:
            with self.opener.open(req, timeout=timeout) as response: return response.status, json.load(response)
        except urllib.error.HTTPError as error: return error.code, json.load(error)
    def login(self, timeout=90):
        password = json.loads((ROOT/'private/test-login.json').read_text())['password']
        if not password: raise RuntimeError('Fill private/test-login.json with your existing admin password')
        code, result = self.request('/api/auth/login', {'password':password}, timeout=timeout)
        if code != 200: raise RuntimeError(f'Login failed: {result.get("error")}')
        self.csrf = result['csrf']
    def job(self, id, expect='completed'):
        for _ in range(160):
            code, value = self.request('/api/jobs/'+id)
            if code == 200 and value['state'] in ('completed','failed'):
                assert value['state'] == expect, value.get('error')
                return value
            time.sleep(.5)
        raise TimeoutError('Job did not finish')
    def save(self, config):
        code, value = self.request('/api/config', config, 'PUT')
        assert code == 202, value.get('error')
        return self.job(value['jobId'])['result']
    def upload(self, data, expect='failed'):
        code, value = self.request('/api/ota/prepare',{'size':len(data)})
        assert code == 202, value
        id = value['jobId']
        try: result = self.request('/api/ota/upload?id='+id, data, headers={'Content-Type':'application/octet-stream'})
        except (OSError, http.client.HTTPException): result = (0,{})
        if expect == 'failed': self.job(id, 'failed')
        return result

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--url',default='http://192.168.10.106:18080')
    parser.add_argument('--ota',type=Path,help='Install this signed image and verify startup/config preservation')
    parser.add_argument('--reject-images',action='store_true',help='Reject wrong target, corrupted signed image and interrupted upload')
    args=parser.parse_args()
    client=Client(args.url); results={}; report=ROOT/'artifacts/management-api-report.json'
    def record(name, check):
        assert check, name
        results[name]=True; report.write_text(json.dumps(results,indent=2)+'\n'); print('PASS:',name,flush=True)
    record('unauthenticated_config_rejected',client.request('/api/config')[0]==401)
    client.login()
    record('csrf_required',client.request('/api/network/scan',{},headers={'X-CSRF-Token':'wrong'})[0]==401)
    record('cross_origin_rejected',client.request('/api/network/scan',{},headers={'Origin':'http://invalid.test'})[0]==401)
    code,config=client.request('/api/config');assert code==200
    record('configuration_redacted','password' not in config['network'] and 'secret' not in config['device'])
    record('single_device_configuration','profiles' not in config and 'appliedProfile' not in config)
    draft=copy.deepcopy(config);draft['revision']-=1
    record('revision_conflict',client.request('/api/config',draft,'PUT')[1].get('error')=='CONFIG_CONFLICT')
    draft=copy.deepcopy(config);draft['device']['serial']['baudRate']=38400.5
    record('invalid_serial_rejected',client.request('/api/config',draft,'PUT')[1].get('error')=='INVALID_SERIAL_PARAMETERS')
    draft=copy.deepcopy(config);draft['device']['serial']['device']='missing-test-device'
    record('invalid_binding_rejected',client.request('/api/config',draft,'PUT')[1].get('error')=='SERIAL_DEVICE_MISSING')
    draft=copy.deepcopy(config);draft['device']['authEnabled']=True;draft['device']['secret']=''
    record('empty_enabled_secret_rejected',client.request('/api/config',draft,'PUT')[1].get('error')=='SECRET_REQUIRED')
    draft=copy.deepcopy(config);draft['device']['secret']='capacity-test-'*2000
    record('oversized_configuration_has_specific_error',client.request('/api/config',draft,'PUT')[1].get('error')=='CONFIG_TOO_LARGE')
    record('invalid_settings_leave_running_configuration',client.request('/api/config')[1]==config)
    draft=copy.deepcopy(config);draft['device']['serial']['readOnly']=not config['device']['serial']['readOnly']
    saved=client.save(draft)
    record('save_applies_immediately',saved['device']['serial']['readOnly']==draft['device']['serial']['readOnly'])
    restore=copy.deepcopy(config);restore['revision']=saved['revision'];restored=client.save(restore)
    record('original_device_settings_restored',restored['device']==config['device'])
    record('oversize_ota_rejected',client.request('/api/ota/prepare',{'size':2097153})[0]==400)
    if args.reject_images:
        signed=(ROOT/'.pio/build/esp32s3/firmware.signed.bin').read_bytes()
        client.upload(bytes(4096));record('wrong_image_rejected',True)
        damaged=bytearray(signed);damaged[0x8000]^=1
        client.upload(bytes(damaged));record('corrupted_image_rejected',True)
        code,value=client.request('/api/ota/prepare',{'size':len(signed)});assert code==202
        from urllib.parse import urlsplit
        url=urlsplit(args.url);connection=http.client.HTTPConnection(url.hostname,url.port,timeout=10)
        # Obtain the session cookie from the authenticated opener without storing it on disk.
        req=urllib.request.Request(args.url)
        for handler in client.opener.handlers:
            if isinstance(handler,urllib.request.HTTPCookieProcessor):handler.cookiejar.add_cookie_header(req)
        connection.putrequest('POST','/api/ota/upload?id='+value['jobId']);connection.putheader('Content-Length',str(len(signed)));connection.putheader('Content-Type','application/octet-stream');connection.putheader('Cookie',req.get_header('Cookie'));connection.putheader('X-CSRF-Token',client.csrf);connection.endheaders();connection.send(signed[:4096]);connection.close()
        client.job(value['jobId'],'failed');record('interrupted_upload_rejected',True)
    if args.ota:
        before=client.request('/api/status')[1];image=args.ota.read_bytes()
        code,value=client.upload(image,'completed');assert code==202,value
        time.sleep(4)
        for _ in range(40):
            try:
                client.login();code,after=client.request('/api/status')
                if code==200 and after['partition']!=before['partition'] and after.get('otaState')=='valid':break
            except (OSError,RuntimeError,http.client.HTTPException):pass
            time.sleep(1)
        else:raise RuntimeError('OTA image did not become valid in another slot')
        record('signed_ota_booted_and_confirmed',True)
        current=client.request('/api/config')[1]
        record('ota_preserves_configuration',current==restored)
        results['ota_image_sha256']=hashlib.sha256(image).hexdigest();report.write_text(json.dumps(results,indent=2)+'\n')
    print('Report:',report)
if __name__=='__main__':main()

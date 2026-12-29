import fs from 'node:fs/promises';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
const root=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'..');
const settings=JSON.parse(await fs.readFile(path.join(root,'local.json'),'utf8'));
const seconds=Number(process.argv[2]||30),auth={version:2,type:'authenticate',role:'controller',deviceId:settings.deviceId,sessionId:'',secret:settings.secret};
function open(route){return new Promise((resolve,reject)=>{const ws=new WebSocket(`ws://${settings.ipAddress}:18080${route}`);ws.binaryType='arraybuffer';ws.onerror=()=>reject(Error('Connection failed'));ws.onopen=()=>ws.send(JSON.stringify(auth));ws.onmessage=e=>{const value=JSON.parse(e.data);if(value.type==='authenticated'){ws.onmessage=()=>{};resolve(ws);}else reject(Error(value.code));};});}
const samples=[];let frames=0,sent=0,bad=0,previous=null,error='';
const audio=await open('/media'),radio=await open('/serial/radio'),start=performance.now();
audio.onmessage=event=>{if(!(event.data instanceof ArrayBuffer)){error='Unexpected text';return;}const b=new DataView(event.data);if(b.byteLength!==1928||b.getUint16(0)!==0x4142){bad++;return;}const seq=b.getUint32(4);if(previous!==null&&seq!==((previous+1)>>>0))bad++;previous=seq;frames++;};
const sender=setInterval(()=>{const data=new ArrayBuffer(1928),b=new DataView(data);b.setUint32(0,0x41420101);b.setUint32(4,sent++);audio.send(data);},20);
const monitor=setInterval(async()=>{try{const state=await(await fetch(`http://${settings.ipAddress}:18080/health`)).json();samples.push({seconds:(performance.now()-start)/1000,...state});}catch(e){error=e.name;}},5000);
await new Promise(resolve=>setTimeout(resolve,seconds*1000));clearInterval(sender);clearInterval(monitor);audio.close();radio.close();
const elapsed=(performance.now()-start)/1000,report={requested_seconds:seconds,seconds:elapsed,received_frames:frames,sent_frames:sent,received_bytes_per_second:frames*1920/elapsed,sequence_errors:bad,error,samples,pass:!error&&!bad&&frames*1920/elapsed>94000&&samples.every(s=>!s.captureFramesDropped&&!s.playbackBytesDropped&&!s.usb?.errors&&!s.usb?.skipped)};
const output=path.join(root,'artifacts',`node-soak-${Date.now()}.json`);await fs.writeFile(output,JSON.stringify(report,null,2));console.log(JSON.stringify({...report,samples:undefined},null,2));console.log(output);process.exitCode=report.pass?0:1;

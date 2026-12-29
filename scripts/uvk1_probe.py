#!/usr/bin/env python3
"""Read-only UV-K1 audio / KISS network acceptance; never sends an RF payload."""
import argparse
import asyncio
import binascii
import json
import math
import struct
import time
import wave
from pathlib import Path

from websockets.asyncio.client import connect
from manage_probe import Client

ROOT = Path(__file__).resolve().parents[1]


async def session(settings, route):
    ws = await connect(f'ws://{settings["ipAddress"]}:18080{route}', proxy=None,
                       compression=None, close_timeout=2, max_size=65536)
    await ws.send(json.dumps({'version': 2, 'type': 'authenticate', 'role': 'controller',
                             'deviceId': settings['deviceId'], 'sessionId': '', 'secret': settings['secret']}))
    reply = json.loads(await asyncio.wait_for(ws.recv(), 12))
    if reply.get('type') != 'authenticated':
        await ws.close()
        raise RuntimeError(f'{route}: {reply.get("code")}')
    return ws, reply


def kiss_frames(data):
    result = []
    for part in data.split(b'\xc0')[1:-1]:
        if not part:
            continue
        decoded = bytearray()
        escaped = False
        for value in part:
            if escaped:
                if value not in (0xdc, 0xdd):
                    break
                decoded.append(0xc0 if value == 0xdc else 0xdb)
                escaped = False
            elif value == 0xdb:
                escaped = True
            else:
                decoded.append(value)
        else:
            if not escaped and decoded and decoded[0] == 0 and len(decoded) >= 17:
                result.append(bytes(decoded[1:]))
    return result


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=('audio', 'kiss', 'cat'), default='audio')
    parser.add_argument('--seconds', type=int, default=30)
    parser.add_argument('--configure', action='store_true', help='Save UV-K1 receive audio and writable KISS/CAT routing')
    parser.add_argument('--kiss-control', action='store_true', help='In KISS TNC only: send the default persistence parameter (no RF data)')
    args = parser.parse_args()
    if args.seconds < 1:
        parser.error('--seconds must be positive')
    if args.kiss_control and args.mode != 'kiss':
        parser.error('--kiss-control requires --mode kiss')
    settings = json.loads((ROOT / 'local.json').read_text())
    client = Client(f'http://{settings["ipAddress"]}:18080')
    client.login()
    if args.configure:
        config = client.request('/api/config')[1]
        p = config['device']
        devices = client.request('/api/devices')[1]
        found = [d for d in devices if d.get('uvk1')]
        assert len(found) == 1, 'A unique UV-K1 must be connected'
        p['audio'].update(input=found[0]['key'], output='none')
        p['serial'].update(device=found[0]['key'], type='uvk1', baudRate=115200, dataBits=8, stopBits=1,
                           parity='none', readOnly=False, controls='disabled')
        client.save(config)
    stamp = time.strftime('%Y%m%dT%H%M%SZ', time.gmtime())
    output = ROOT / 'artifacts' / f'uvk1-{args.mode}-{stamp}'
    report = {'mode': args.mode, 'endpoint': f'{settings["ipAddress"]}:18080',
              'rf_transmission_tested': False, 'pass': False}
    ws = None
    try:
        before = client.request('/api/status')[1]
        ws, reply = await session(settings, '/media' if args.mode == 'audio' else '/serial/radio')
        report['authentication'] = True
        print('CONNECTED', args.mode, flush=True)
        started = time.monotonic()
        data = bytearray()
        count = sequence_errors = 0
        windows = {}
        last_packet_at = started
        maximum_packet_gap = 0
        last_sequence = None
        if args.mode == 'cat':
            await ws.send(b'RHI3;')
        if args.mode == 'audio':
            assert reply['agentInfo']['sampleRate'] == 48000 and not reply['agentInfo']['outputEnabled']
        while time.monotonic() - started < args.seconds:
            remaining = args.seconds - (time.monotonic() - started)
            try:
                packet = await asyncio.wait_for(ws.recv(), max(.01, remaining))
            except asyncio.TimeoutError:
                break
            if not isinstance(packet, bytes):
                raise RuntimeError(f'Unexpected network message: {packet}')
            if args.mode == 'audio':
                now = time.monotonic()
                maximum_packet_gap = max(maximum_packet_gap, now - last_packet_at)
                last_packet_at = now
                window = int((now - started) // 5)
                windows[window] = windows.get(window, 0) + 1
                assert len(packet) == 1928 and packet[:4] == b'AB\x01\x01'
                seq = int.from_bytes(packet[4:8], 'big')
                if last_sequence is not None and seq != (last_sequence + 1) & 0xffffffff:
                    sequence_errors += 1
                last_sequence = seq
                data.extend(packet[8:])
            else:
                data.extend(packet)
            count += 1
            if args.mode == 'cat' and b';' in data:
                break
            if args.mode == 'kiss' and kiss_frames(data):
                if args.kiss_control:
                    # Wait for a real KISS frame before sending into the app.
                    # Command 2 restores P=63; no AX.25 transmit request is sent.
                    await ws.send(b'\xc0\x02\x3f\xc0')
                    await asyncio.sleep(.1)
                break
        elapsed = time.monotonic() - started
        # Drain audio while collecting HTTP counters; client backpressure must
        # not create artificial source drops during the status request.
        drained = [0]
        async def drain():
            try:
                async for packet in ws:
                    if isinstance(packet, bytes):
                        drained[0] += len(packet)
            except Exception:
                pass
        reader = asyncio.create_task(drain())
        status_started = time.monotonic()
        after = await asyncio.to_thread(lambda: client.request('/api/status')[1])
        status_seconds = time.monotonic() - status_started
        await ws.close()
        await reader
        report.update(seconds=round(elapsed, 3), packets=count, bytes=len(data),
                      before=before['usb'], after=after['usb'], serial_packets_dropped=after['serialPacketsDropped'],
                      before_uptime=before['uptime'], after_uptime=after['uptime'],
                      before_ap_enabled=before['network']['apEnabled'], after_ap_enabled=after['network']['apEnabled'])
        if args.mode == 'audio':
            values = struct.unpack('<' + 'h' * (len(data) // 2), data)
            rms = math.sqrt(sum(v * v for v in values) / len(values)) if values else 0
            report.update(bytes_per_second=round(len(data) / elapsed, 2), sequence_errors=sequence_errors,
                          peak=max((abs(v) for v in values), default=0), rms=round(rms, 2),
                          capture_frames_dropped=after['captureFramesDropped'], status_seconds=round(status_seconds, 3),
                          drained_wire_bytes=drained[0], packets_per_five_seconds=windows,
                          maximum_packet_gap_ms=round(maximum_packet_gap * 1000, 2))
            with wave.open(str(output.with_suffix('.wav')), 'wb') as wav:
                wav.setparams((1, 2, 48000, 0, 'NONE', 'not compressed'))
                wav.writeframes(data)
            report['pass'] = bool(94000 <= len(data) / elapsed <= 98000 and not sequence_errors
                                  and not after['captureFramesDropped'] and not after['usb']['cdcCrcErrors']
                                  and not after['usb']['cdcSequenceGaps'] and not after['usb']['cdcFirmwareDropped']
                                  and not after['usb']['cdcSamplingErrors'])
        elif args.mode == 'kiss':
            output.with_suffix('.bin').write_bytes(data)
            frames = kiss_frames(data)
            report.update(kiss_frames=len(frames), frames_hex=[binascii.hexlify(f).decode() for f in frames],
                          frames_text=[f[16:].decode('ascii', errors='replace') for f in frames])
            if args.kiss_control:
                report['kiss_control_usb_bytes'] = after['usb']['serialTxBytes'] - before['usb']['serialTxBytes']
            report['pass'] = bool(frames and not after['serialPacketsDropped']
                                  and after['usb']['serialRxBytes'] - before['usb']['serialRxBytes'] == len(data)
                                  and (not args.kiss_control or report['kiss_control_usb_bytes'] == 4))
        else:
            report['reply'] = data.decode('ascii', errors='replace')
            report['pass'] = data.startswith(b'RHI3,') and data.endswith(b';')
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        if ws:
            await ws.close()
        output.with_suffix('.json').write_text(json.dumps(report, indent=2) + '\n')
        print(json.dumps(report, indent=2), flush=True)
        print('REPORT', output.with_suffix('.json'), flush=True)
    return 0 if report['pass'] else 1


if __name__ == '__main__':
    raise SystemExit(asyncio.run(main()))

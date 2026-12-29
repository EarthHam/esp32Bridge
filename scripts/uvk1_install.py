#!/usr/bin/env python3
"""Install a matching UV-K1 image/assets pair through the authenticated CDC bridge."""
import argparse
import asyncio
import hashlib
import importlib.util
import json
import math
import struct
import sys
import time
from pathlib import Path

from manage_probe import Client
from uvk1_probe import ROOT, session


class PacketParser:
    def __init__(self, codec):
        self.codec = codec
        self.buffer = bytearray()

    def feed(self, data):
        self.buffer.extend(data)
        messages = []
        while len(self.buffer) >= 4:
            at = self.buffer.find(b'\xab\xcd')
            if at < 0:
                self.buffer[:] = self.buffer[-1:] if self.buffer.endswith(b'\xab') else b''
                break
            del self.buffer[:at]
            if len(self.buffer) < 4:
                break
            size = int.from_bytes(self.buffer[2:4], 'little')
            if size < 4 or size > 4096:
                del self.buffer[:2]
                continue
            if len(self.buffer) < size + 8:
                break
            if self.buffer[size + 6:size + 8] != b'\xdc\xba':
                del self.buffer[:2]
                continue
            # The stock protocol uses placeholder CRC bytes on replies. Its
            # existing codec decodes them; writes require matching stamp/page
            # acknowledgements, not merely a completed network/USB transfer.
            packet = bytearray(self.buffer[:size + 8])
            del self.buffer[:size + 8]
            msg = self.codec.fetch(packet)
            if msg and len(msg.buf) == msg.get_data_len() + 4:
                messages.append((msg.get_msg_type(), bytes(msg.buf[4:])))
        return messages


class Link:
    def __init__(self, ws, codec):
        self.ws, self.codec = ws, codec
        self.parser = PacketParser(codec)
        self.pending = []

    async def send(self, kind, data=b''):
        await self.ws.send(self.codec.make_packet(struct.pack('<HH', kind, len(data)) + data))

    async def recv(self, timeout=4):
        deadline = time.monotonic() + timeout
        while not self.pending:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise asyncio.TimeoutError('No complete radio response')
            data = await asyncio.wait_for(self.ws.recv(), remaining)
            if not isinstance(data, bytes):
                raise RuntimeError('Bridge rejected the radio transfer')
            self.pending.extend(self.parser.feed(data))
        return self.pending.pop(0)

    async def request(self, kind, data=b'', timeout=4):
        await self.send(kind, data)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            reply, body = await self.recv(max(.01, deadline - time.monotonic()))
            if reply == kind + 1:
                return body
        raise asyncio.TimeoutError(hex(kind))


def load_build(radio_root, directory):
    spec = importlib.util.spec_from_file_location('uvk1_prepare_release', radio_root / 'tools/prepare-cloud-release.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    build_id, image_size, asset_size = module.validate_bundle(directory)
    image = (directory / 'f4hwn.fusion.image.bin').read_bytes()
    pack = (directory / 'f4hwn.fusion.assets.bin').read_bytes()
    stack, reset = struct.unpack_from('<II', image)
    if stack != 0x20004000 or reset & 0xfff00000 != 0x08000000:
        raise ValueError('Unexpected UV-K1 MCU vectors')
    if b'CRV3V7' not in image or b'RHI3,' not in image:
        raise ValueError('Expected a CloudRemoteV3 UV-K1 build')
    return image, pack, {'build_id': build_id, 'image_bytes': image_size, 'assets_bytes': asset_size,
                         'package_sha256': hashlib.sha256((directory / 'f4hwn.fusion.bin').read_bytes()).hexdigest()}


async def boot_info(link):
    found = []
    deadline = time.monotonic() + 8
    while len(found) < 5:
        kind, body = await link.recv(max(.01, deadline - time.monotonic()))
        if kind == 0x0518 and len(body) >= 32:
            version = body[16:32].split(b'\0')[0].decode('ascii')
            found.append((version, body[:16]))
    if len(set(found)) != 1:
        raise RuntimeError('Inconsistent bootloader identity')
    return found[0][0]


async def flash_image(link, image, version):
    if version != '7.02.02':
        raise RuntimeError(f'Unverified UV-K1 bootloader: {version}')
    for _ in range(3):
        while (await link.recv())[0] != 0x0518:
            pass
        await link.send(0x0530, version[:4].encode())
    stamp = int(time.time() * 100) & 0xffffffff
    pages = math.ceil(len(image) / 256)
    for page in range(pages):
        payload = struct.pack('<IHHI', stamp, page, pages, 0) + image[page * 256:(page + 1) * 256].ljust(256, b'\xff')
        for retry in range(3):
            try:
                await link.send(0x0519, payload)
                deadline = time.monotonic() + 4
                acknowledged = False
                while time.monotonic() < deadline:
                    kind, body = await link.recv(max(.01, deadline - time.monotonic()))
                    if kind != 0x051a or len(body) != 8:
                        continue
                    response_stamp, response_page, error = struct.unpack('<IHH', body)
                    if (response_stamp, response_page) != (stamp, page):
                        continue
                    if error:
                        raise RuntimeError(f'Radio rejected page {page}: {error}')
                    acknowledged = True
                    break
                if not acknowledged:
                    raise asyncio.TimeoutError('No matching page acknowledgement')
                break
            except asyncio.TimeoutError:
                if retry == 2:
                    raise
        if page % 50 == 0 or page + 1 == pages:
            print(f'RADIO_FLASH {page + 1}/{pages}', flush=True)
    return pages


async def install_assets(link, pack):
    stamp = int(time.time() * 100) & 0xffffffff
    version = await link.request(0x0514, struct.pack('<I', stamp))
    # The legacy programming identity keeps the upstream version string. The
    # exact image/asset build ID below, and the final RHI3 capability reply,
    # identify the custom build independently of this display label.
    if not version.startswith(b'F4HWN '):
        raise RuntimeError(f'Unexpected runtime firmware: {version[:16]!r}')

    async def calibration_hash():
        data = bytearray()
        for address in range(0xb000, 0xb200, 128):
            reply = await link.request(0x051b, struct.pack('<HBBI', address, 128, 0, stamp))
            if len(reply) != 132 or struct.unpack_from('<HB', reply) != (address, 128):
                raise RuntimeError('Calibration read failed')
            data.extend(reply[4:])
        return hashlib.sha256(data).hexdigest()

    before = await calibration_hash()
    info = await link.request(0x0750, b'\xff')
    if len(info) < 52 or info[36:52] != pack[16:32]:
        raise RuntimeError('Running image does not match the supplied assets')
    print('RADIO_ASSETS_BUILD_MATCH', pack[16:32].hex(), flush=True)

    async def accepted(kind, payload):
        reply = await link.request(kind, payload)
        if len(reply) < 2 or reply[1]:
            raise RuntimeError(f'Asset command {kind:#x} rejected: {reply.hex()}')

    await accepted(0x0752, struct.pack('<BBI', 255, 0, stamp))
    # Erase/write only the firmware asset zone. Commit its validity header last.
    for offset in list(range(32, len(pack), 128)) + [0]:
        data = pack[offset:offset + 128] if offset else pack[:32]
        await accepted(0x0754, struct.pack('<BBIHI', 255, 0, offset, len(data), stamp) + data)
    await accepted(0x0756, b'\xff')
    info = await link.request(0x0750, b'\xff')
    if len(info) < 52 or info[1] or info[3] != 1 or info[4:36] != pack[:32]:
        raise RuntimeError('Radio asset CRC/header validation failed')
    after = await calibration_hash()
    if after != before:
        raise RuntimeError('Calibration changed during asset installation')
    print('RADIO_ASSETS_CRC_VALID; calibration unchanged', flush=True)
    return after


async def verify_assets(link, pack):
    info = await link.request(0x0750, b'\xff')
    if (len(info) < 52 or info[1] or info[3] != 1 or info[4:36] != pack[:32]
            or info[36:52] != pack[16:32]):
        raise RuntimeError('Installed image/assets do not match the supplied build')


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--radio-root', type=Path, default=ROOT.parent / 'uv-k1-k5v3-firmware-custom-v7')
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--verify-only', action='store_true')
    parser.add_argument('--inspect', action='store_true', help='Only receive bootloader identity; do not write firmware')
    parser.add_argument('--assets-only', action='store_true', help='Resume matching asset installation after the image has booted')
    parser.add_argument('--verify-installed', action='store_true', help='Only verify the running build, asset CRC and CDC audio capability')
    args = parser.parse_args()
    if sum((args.inspect, args.assets_only, args.verify_installed)) > 1:
        parser.error('--inspect, --assets-only and --verify-installed are mutually exclusive')
    radio_root, directory = args.radio_root.resolve(), args.build_dir.resolve()
    image, pack, report = load_build(radio_root, directory)
    report.update({'pass': False, 'image_installed': False, 'assets_installed': False})
    if args.verify_only:
        report.update({'pass': True, 'package_verification_only': True})
        print(json.dumps(report, indent=2))
        return 0
    sys.path.insert(0, str(radio_root / 'tools/serialtool'))
    import msg
    settings = json.loads((ROOT / 'local.json').read_text())
    client = Client(f'http://{settings["ipAddress"]}:18080')
    client.login()
    devices = client.request('/api/devices')[1]
    expected_pid = 0xffff if args.assets_only or args.verify_installed else 1
    if len(devices) != 1 or devices[0]['vid'] != 0x36b7 or devices[0]['pid'] != expected_pid:
        raise RuntimeError(f'Expected one UV-K1 with USB identity 36b7:{expected_pid:04x}')
    if expected_pid == 1 and devices[0]['name'] != 'K1 CPS':
        raise RuntimeError('Expected K1 CPS bootloader')
    ws = None
    output = ROOT / 'artifacts' / ('uvk1-radio-install-' + time.strftime('%Y%m%dT%H%M%SZ', time.gmtime()) + '.json')
    try:
        if expected_pid == 1:
            ws, _ = await session(settings, '/serial/radio')
            link = Link(ws, msg)
            version = await boot_info(link)
            report['bootloader_version'] = version
            print('RADIO_BOOTLOADER', version, flush=True)
            if args.inspect:
                report.update({'pass': True, 'inspection_only': True})
                return 0
            report['acknowledged_pages'] = await flash_image(link, image, version)
            report['image_installed'] = True
            await ws.close()
            ws = None
            print('RADIO_IMAGE_INSTALLED; waiting for runtime USB', flush=True)
            for _ in range(60):
                await asyncio.sleep(.5)
                devices = await asyncio.to_thread(lambda: client.request('/api/devices', timeout=4)[1])
                if len(devices) == 1 and devices[0]['vid'] == 0x36b7 and devices[0]['pid'] == 0xffff:
                    break
            else:
                raise RuntimeError('Radio did not enumerate its runtime USB interface')
        ws, _ = await session(settings, '/serial/radio')
        link = Link(ws, msg)
        if args.verify_installed:
            await verify_assets(link, pack)
            report['verified_existing'] = True
        else:
            report['calibration_sha256'] = await install_assets(link, pack)
        report.update(image_installed=True, assets_installed=True)
        await ws.close()
        ws = None
        # The resident serial-programming UI expires after six seconds. 0x05dd
        # is deliberately not sent: on this radio it re-enters the bootloader.
        await asyncio.sleep(7)
        ws, _ = await session(settings, '/serial/radio')
        await ws.send(b'RHI3;')
        text = bytearray()
        deadline = time.monotonic() + 4
        while b'RHI3,' not in text or b';' not in text[text.find(b'RHI3,'):]:
            packet = await asyncio.wait_for(ws.recv(), max(.01, deadline - time.monotonic()))
            if isinstance(packet, bytes):
                text.extend(packet)
        hello = text[text.find(b'RHI3,'):].split(b';', 1)[0].decode('ascii') + ';'
        if not hello.endswith(',CRV3V7;') or not int(hello.split(',')[7], 16) & 0x20:
            raise RuntimeError('Installed radio did not advertise CDC audio')
        report.update({'hello': hello, 'pass': True})
        print('RADIO_IMAGE_AND_ASSETS_VERIFIED', report['build_id'], flush=True)
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        if ws:
            await ws.close()
        output.write_text(json.dumps(report, indent=2) + '\n')
        print('REPORT', output, flush=True)
    return 0


if __name__ == '__main__':
    raise SystemExit(asyncio.run(main()))

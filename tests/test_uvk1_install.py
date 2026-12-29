import asyncio
import struct
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from uvk1_install import flash_image, install_assets, verify_assets


class Peer:
    def __init__(self, mode='stale'):
        self.mode = mode
        self.pending = [(0x0518, b'')] * 3
        self.writes = []
        self.attempts = 0

    async def send(self, kind, payload):
        self.writes.append((kind, payload))
        if kind != 0x0519:
            return
        self.attempts += 1
        stamp, page, _pages, _reserved = struct.unpack_from('<IHHI', payload)
        if self.mode == 'timeout' or self.mode == 'retry' and self.attempts == 1:
            self.pending.append((0x051a, struct.pack('<IHH', stamp ^ 1, page, 0)))
        elif self.mode == 'error':
            self.pending.append((0x051a, struct.pack('<IHH', stamp, page, 2)))
        else:
            self.pending.extend([(0x051a, struct.pack('<IHH', stamp ^ 1, page, 0)),
                                 (0x051a, struct.pack('<IHH', stamp, page, 0))])

    async def recv(self, _timeout=4):
        if not self.pending:
            raise asyncio.TimeoutError()
        return self.pending.pop(0)


class InstallTests(unittest.IsolatedAsyncioTestCase):
    async def test_stale_ack_does_not_advance_and_last_page_is_padded(self):
        peer = Peer()
        self.assertEqual(await flash_image(peer, b'X' * 257, '7.02.02'), 2)
        pages = [p for kind, p in peer.writes if kind == 0x0519]
        self.assertEqual([struct.unpack_from('<H', p, 4)[0] for p in pages], [0, 1])
        self.assertEqual(pages[1][12:], b'X' + b'\xff' * 255)

    async def test_timeout_retries_the_same_page(self):
        peer = Peer('retry')
        await flash_image(peer, b'A' * 256, '7.02.02')
        pages = [p for kind, p in peer.writes if kind == 0x0519]
        self.assertEqual(len(pages), 2)
        self.assertEqual(pages[0], pages[1])

    async def test_unacknowledged_page_stops_after_three_attempts(self):
        peer = Peer('timeout')
        with self.assertRaises(asyncio.TimeoutError):
            await flash_image(peer, b'B' * 512, '7.02.02')
        pages = [p for kind, p in peer.writes if kind == 0x0519]
        self.assertEqual(len(pages), 3)
        self.assertTrue(all(struct.unpack_from('<H', p, 4)[0] == 0 for p in pages))

    async def test_device_error_stops_without_writing_the_next_page(self):
        peer = Peer('error')
        with self.assertRaisesRegex(RuntimeError, 'rejected page 0'):
            await flash_image(peer, b'C' * 512, '7.02.02')
        self.assertEqual(peer.attempts, 1)

    async def test_unknown_bootloader_gets_no_handshake_or_writes(self):
        peer = Peer()
        with self.assertRaisesRegex(RuntimeError, 'Unverified'):
            await flash_image(peer, b'D' * 256, 'unknown')
        self.assertFalse(peer.writes)


class AssetsPeer:
    def __init__(self, pack, mismatch=False):
        self.pack, self.mismatch = pack, mismatch
        self.writes = []

    async def request(self, kind, payload):
        if kind == 0x0514:
            return b'F4HWN v7.0.0\0\0\0\0'
        if kind == 0x051b:
            address, count, _pad, _stamp = struct.unpack('<HBBI', payload)
            return struct.pack('<HBB', address, count, 0) + bytes(count)
        if kind == 0x0750:
            info = bytearray(52)
            info[3] = 1
            info[4:36] = self.pack[:32]
            info[36:52] = bytes(16) if self.mismatch else self.pack[16:32]
            return bytes(info)
        self.writes.append((kind, payload))
        return b'\x00\x00'


class AssetTests(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.pack = b'FWA1' + bytes(12) + b'0123456789abcdef' + b'x' * 150

    async def test_upstream_version_label_uses_exact_build_id_and_header_is_last(self):
        peer = AssetsPeer(self.pack)
        digest = await install_assets(peer, self.pack)
        self.assertEqual(len(digest), 64)
        self.assertEqual(peer.writes[0][0], 0x0752)
        self.assertEqual(peer.writes[-1][0], 0x0756)
        writes = [p for kind, p in peer.writes if kind == 0x0754]
        self.assertEqual([struct.unpack_from('<I', p, 2)[0] for p in writes], [32, 160, 0])
        self.assertEqual(writes[-1][12:], self.pack[:32])

    async def test_mismatched_build_never_erases_or_writes_assets(self):
        peer = AssetsPeer(self.pack, mismatch=True)
        with self.assertRaisesRegex(RuntimeError, 'does not match'):
            await install_assets(peer, self.pack)
        self.assertFalse(peer.writes)

    async def test_verify_installed_has_no_erase_or_write(self):
        peer = AssetsPeer(self.pack)
        await verify_assets(peer, self.pack)
        self.assertFalse(peer.writes)
        peer.mismatch = True
        with self.assertRaisesRegex(RuntimeError, 'do not match'):
            await verify_assets(peer, self.pack)


if __name__ == '__main__':
    unittest.main()

#!/usr/bin/env python3
"""Configure persisted Wi-Fi, then exercise the real cloudSat/USB transport."""

import argparse
import asyncio
import importlib.util
import json
import re
import secrets
import threading
import time
from datetime import datetime, timezone
from pathlib import Path
from urllib.request import ProxyHandler, build_opener

from websockets.asyncio.client import connect

from probe import Probe


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("existing_cloudsat_protocol", ROOT.parent / "audio_bridge_python/audio_bridge/protocol.py")
PROTOCOL = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PROTOCOL)


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--serial-write", action="store_true", help="Explicitly send a test string; enable writable serial in the selected profile first")
    parser.add_argument("--configure-only", action="store_true", help="Connect Wi-Fi without running transfer tests")
    parser.add_argument("--hold-seconds", type=int, default=0, help="Keep UART logs open after configuration")
    args = parser.parse_args()
    if args.seconds < 15:
        parser.error("--seconds must be at least 15")
    path = ROOT / "local.json"
    settings = json.loads(path.read_text())
    if not settings.get("ssid") or "password" not in settings:
        raise SystemExit("Fill ssid/password in local.json first")
    settings.setdefault("deviceId", "esp32-aioc-test")
    settings.setdefault("secret", secrets.token_hex(24))
    path.write_text(json.dumps(settings, ensure_ascii=False, indent=2) + "\n")
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    output = ROOT / "artifacts" / f"network-probe-{stamp}"
    probe = Probe(args.port, output.with_suffix(".log"))
    report = {"timestamp_utc": stamp, "tests": {}, "serial_rx_end_to_end_validated": False, "analog_audio_validated": False, "ptt_validated": False}
    reader_stop = threading.Event()
    reader = None
    opened = []
    try:
        probe.port.rts = True
        time.sleep(0.1)
        probe.port.rts = False
        if not probe.read(25, "ENUMERATION_PASS"):
            raise RuntimeError("AIOC did not enumerate")
        payload = {key: settings[key] for key in ("ssid", "password", "deviceId", "secret")}
        command = "network " + json.dumps(payload, separators=(",", ":")) + "\n"
        if len(command.encode()) >= 768:
            raise RuntimeError("Encoded configuration is too long for UART")
        probe.port.write(command.encode())
        if not probe.read(30, "NETWORK_READY"):
            raise RuntimeError("Wi-Fi did not obtain an IP address; inspect the local UART log")
        line = next(line for _, line in reversed(probe.lines) if "NETWORK_READY" in line)
        address = re.search(r"ip=([\d.]+)", line).group(1)
        report["endpoint"] = f"{address}:18080"
        settings["ipAddress"] = address
        path.write_text(json.dumps(settings, ensure_ascii=False, indent=2) + "\n")
        if args.configure_only:
            report["configuration_only"] = True
            report["network_connected"] = True
            probe.read(args.hold_seconds)
            return 0

        def read_uart():
            while not reader_stop.is_set():
                probe.read(0.2)

        reader = threading.Thread(target=read_uart, daemon=True)
        reader.start()
        base = f"ws://{address}:18080"
        auth = {"version": 2, "type": "authenticate", "role": "controller", "deviceId": settings["deviceId"], "sessionId": "", "secret": settings["secret"]}

        async def ws(route):
            return await connect(base + route, proxy=None, compression=None, open_timeout=5, close_timeout=2, max_size=65536)

        async def receive(connection, timeout):
            return await asyncio.wait_for(connection.recv(), timeout)

        async def open_session(route):
            connection = await ws(route)
            opened.append(connection)
            await connection.send(json.dumps(auth))
            response = json.loads(await receive(connection, 10))
            if response.get("type") != "authenticated" or not response.get("sessionId"):
                raise RuntimeError(f"Authentication failed: {response.get('code', 'invalid response')}")
            return connection, response

        async def expected_error(route, payload, code):
            connection = await ws(route)
            try:
                await connection.send(payload)
                response = json.loads(await receive(connection, 5))
                if response.get("type") != "error" or response.get("code") != code:
                    raise RuntimeError(f"Expected {code}, got {response.get('code')}")
            finally:
                await connection.close()
            return True

        for route in ("/media", "/serial/radio"):
            report["tests"]["reject_wrong_secret" + route] = await expected_error(route, json.dumps({**auth, "secret": "wrong-secret"}), "AUTH_FAILED")
        report["tests"]["reject_binary_before_auth"] = await expected_error("/media", b"binary-before-auth", "AUTH_FAILED")
        audio, session = await open_session("/media")
        report["tests"]["audio_authentication"] = session.get("agentInfo", {}).get("sampleRate") == 48000 and session.get("agentInfo", {}).get("channels") == 1
        report["tests"]["audio_exclusive"] = await expected_error("/media", json.dumps(auth), "DEVICE_BUSY")
        radio, _ = await open_session("/serial/radio")
        report["tests"]["serial_exclusive"] = await expected_error("/serial/radio", json.dumps(auth), "DEVICE_BUSY")
        serial_payload = b"cloudsat-probe\r\n"
        if args.serial_write:
            await radio.send(serial_payload)
        ping_stamp = int(time.time() * 1000)
        ping_start = time.monotonic()
        await audio.send(json.dumps({"version": 2, "type": "ping", "deviceId": settings["deviceId"], "sessionId": session["sessionId"], "timestamp": ping_stamp}))
        pong_ok = False
        while not pong_ok and time.monotonic() - ping_start < 3:
            packet = await receive(audio, max(0.01, 3 - (time.monotonic() - ping_start)))
            if isinstance(packet, str):
                pong = json.loads(packet)
                pong_ok = pong.get("type") == "pong" and pong.get("timestamp") == ping_stamp
        if not pong_ok:
            raise RuntimeError("No matching application pong received")
        report["ping_rtt_ms"] = round((time.monotonic() - ping_start) * 1000, 2)
        report["tests"]["ping_pong"] = True

        transmit_stop = asyncio.Event()
        transmitted = [0]
        transmit_errors = []

        async def transmit():
            next_time = time.monotonic()
            try:
                while not transmit_stop.is_set():
                    await audio.send(PROTOCOL.encode_audio_frame(bytes(1920), transmitted[0]))
                    transmitted[0] += 1
                    next_time += 0.02
                    await asyncio.sleep(max(0, next_time - time.monotonic()))
            except Exception as error:
                transmit_errors.append(type(error).__name__)

        sender = asyncio.create_task(transmit())
        count = total = sequence_errors = 0
        last_sequence = None
        started = time.monotonic()
        try:
            while time.monotonic() - started < args.seconds:
                packet = await receive(audio, 3)
                if not isinstance(packet, bytes):
                    raise RuntimeError("Unexpected text during PCM streaming")
                sequence, pcm = PROTOCOL.decode_audio_frame(packet)
                if len(pcm) != 1920:
                    raise RuntimeError("Expected 960 PCM16 samples per frame")
                if last_sequence is not None and sequence != ((last_sequence + 1) & 0xffffffff):
                    sequence_errors += 1
                last_sequence = sequence
                count += 1
                total += len(pcm)
        finally:
            transmit_stop.set()
            await asyncio.wait_for(sender, 3)
            elapsed = time.monotonic() - started
            report["audio"] = {
                "seconds": round(elapsed, 3), "received_frames": count, "received_pcm_bytes": total,
                "received_bytes_per_second": round(total / elapsed, 2), "transmitted_frames": transmitted[0],
                "sequence_errors": sequence_errors, "transmit_errors": transmit_errors,
            }
        elapsed = time.monotonic() - started
        opener = build_opener(ProxyHandler({}))

        def health():
            with opener.open(f"http://{address}:18080/health", timeout=3) as response:
                return json.load(response)

        # Keep TCP receiving while reading health; otherwise the test itself
        # fills the client's receive queue and blocks the board's sender.
        async def drain_audio():
            try:
                async for _ in audio:
                    pass
            except Exception:
                pass

        drain = asyncio.create_task(drain_audio())
        current = await asyncio.to_thread(health)
        report["during_stream"] = current
        probe.port.write(b"status\n")
        await asyncio.sleep(0.2)
        during_usb = next((line for _, line in reversed(probe.lines) if "STATS " in line), "")
        report["during_stream_usb_stats"] = {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", during_usb)}
        report["tests"]["full_duplex_pcm"] = bool(
            94000 <= total / elapsed <= 98000 and not sequence_errors and not transmit_errors
            and current["audioConnected"] and current["serialConnected"]
            and sender.done() and current["playbackBytesConsumed"] > 1920 * 50 * (args.seconds - 2)
            and current["audioBytesReceived"] >= transmitted[0] * 1920 - 1920
            and current["captureFramesDropped"] == 0 and current["playbackBytesDropped"] == 0
            and current["serialPacketsDropped"] == 0
        )
        if args.serial_write:
            report["tests"]["serial_write_usb_completed"] = any(
                f"SERIAL_TX_COMPLETE bytes={len(serial_payload)}" in line for _, line in probe.lines
            )
        await audio.close(); await radio.close()
        await drain
        await asyncio.sleep(0.5)
        after = await asyncio.to_thread(health)
        report["after_disconnect"] = after
        report["tests"]["disconnect_releases_sessions"] = not after["audioConnected"] and not after["serialConnected"]
        reopened, _ = await open_session("/media")
        first = await receive(reopened, 3)
        report["tests"]["audio_reconnect"] = isinstance(first, bytes) and len(PROTOCOL.decode_audio_frame(first)[1]) == 1920
        await reopened.send(b"bad-frame")
        error_deadline = time.monotonic() + 3
        report["tests"]["reject_invalid_audio_frame"] = False
        while time.monotonic() < error_deadline:
            response = await receive(reopened, 3)
            if isinstance(response, str):
                report["tests"]["reject_invalid_audio_frame"] = json.loads(response).get("code") == "PROTOCOL_MISMATCH"
                break
        await reopened.close()
        probe.port.write(b"status\n")
        await asyncio.sleep(0.3)
        stats = next((line for _, line in reversed(probe.lines) if "STATS " in line), "")
        report["last_usb_stats"] = {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", stats)}
        report["tests"]["usb_no_transfer_errors"] = bool(during_usb and report["during_stream_usb_stats"].get("errors") == 0 and report["during_stream_usb_stats"].get("skipped") == 0)
        report["network_transport_pass"] = all(report["tests"].values())
    except Exception as error:
        report["error_type"] = type(error).__name__
        report["error"] = str(error)
        report["network_transport_pass"] = False
        raise
    finally:
        for connection in opened:
            await connection.close()
        reader_stop.set()
        if reader:
            reader.join(timeout=1)
        probe.close()
        output.with_suffix(".json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
        print(f"Report: {output.with_suffix('.json')}")
    return 0 if report["network_transport_pass"] else 1


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))

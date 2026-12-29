#!/usr/bin/env python3
"""Run non-transmitting USB diagnostics and retain the raw UART evidence."""

import argparse
import json
import re
import time
from datetime import datetime, timezone
from pathlib import Path

import serial


class Probe:
    def __init__(self, port, output):
        self.port = serial.Serial()
        self.port.port = port
        self.port.baudrate = 115200
        self.port.timeout = 0.1
        self.port.dtr = False
        self.port.rts = False
        self.port.open()
        self.log = output.open("w", encoding="utf-8")
        self.lines = []

    def read(self, duration, until=None):
        deadline = time.monotonic() + duration
        while time.monotonic() < deadline:
            line = self.port.readline().decode("utf-8", errors="replace").strip()
            if not line:
                continue
            self.log.write(line + "\n")
            self.log.flush()
            self.lines.append((time.monotonic(), line))
            print(line, flush=True)
            if until and until in line:
                return True
        return False

    def command(self, command, until, timeout=8):
        self.port.write((command + "\n").encode())
        return self.read(timeout, until)

    def stage(self, name, seconds):
        begin = len(self.lines)
        started = self.command(name, "STREAM_STARTED")
        if started:
            self.read(seconds)
        self.command("status", "STATS")
        self.command("stop", "STREAM_STOPPED")
        stats = []
        for timestamp, line in self.lines[begin:]:
            if "STATS " in line:
                stats.append((timestamp, {key: int(value) for key, value in re.findall(r"(\w+)=(\d+)", line)}))
        result = {"started": started, "stats": stats[-1][1] if stats else {}}
        if len(stats) >= 2:
            elapsed = stats[-1][0] - stats[0][0]
            rate = (stats[-1][1]["mic_bytes"] - stats[0][1]["mic_bytes"]) / elapsed
            result["observed_microphone_bytes_per_second"] = round(rate, 2)
            result["microphone_rate_ok"] = 94000 <= rate <= 98000
        result["transport_pass"] = bool(
            started and result.get("microphone_rate_ok")
            and result["stats"].get("errors", 1) == 0
            and result["stats"].get("skipped", 1) == 0
            and (name != "duplex" or (
                result["stats"].get("speaker_bytes", 0) > 0
                and result["stats"].get("feedback_packets", 0) > 0
            ))
        )
        return result

    def close(self):
        self.port.close()
        self.log.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--wait-seconds", type=int, default=25, help="Time allowed for AIOC attachment/enumeration")
    parser.add_argument("--reset", action="store_true", help="Reset only the ESP32 using the UART adapter's RTS line")
    args = parser.parse_args()
    if args.seconds < 15:
        parser.error("--seconds must be at least 15 for meaningful rate statistics")
    root = Path(__file__).resolve().parents[1] / "artifacts"
    root.mkdir(exist_ok=True)
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    probe = Probe(args.port, root / f"usb-probe-{stamp}.log")
    report = {"timestamp_utc": stamp, "port": args.port, "tests": {}, "scope": "USB transport only; no PTT assertion, serial payload or audible playback"}
    try:
        if args.reset:
            probe.port.rts = True
            time.sleep(0.1)
            probe.port.rts = False
        enumerated = False
        if not args.reset:
            enumerated = probe.command("status", "STATUS connected=1", timeout=2)
        if not enumerated:
            enumerated = probe.read(args.wait_seconds, "ENUMERATION_PASS")
        if not enumerated:
            report["blocked"] = "No AIOC enumeration observed: inspect OTG host wiring, VBUS and cable; retain UART log"
            report["root_port_reset_failed"] = any("Root port reset failed" in line for _, line in probe.lines)
            probe.command("status", "STATS")
        else:
            report["tests"]["enumeration"] = True
            report["tests"]["serial_configuration"] = probe.command("serial-config", "SERIAL_CONFIG_PASS")
            report["tests"]["capture"] = probe.stage("capture", args.seconds)
            report["tests"]["duplex_silence"] = probe.stage("duplex", args.seconds)
        report["usb_transport_pass"] = bool(
            report["tests"].get("serial_configuration")
            and report["tests"].get("capture", {}).get("transport_pass")
            and report["tests"].get("duplex_silence", {}).get("transport_pass")
        )
        report["end_to_end_cloudsat_validated"] = False
    finally:
        probe.close()
        path = root / f"usb-probe-{stamp}.json"
        path.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"Report: {path}")
    return 0 if report.get("usb_transport_pass") else 1


if __name__ == "__main__":
    raise SystemExit(main())

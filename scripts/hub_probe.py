#!/usr/bin/env python3
"""Inspect every enumerated USB device without opening audio/serial data paths."""

import argparse
import json
import re
import time
from datetime import datetime, timezone
from pathlib import Path

from probe import Probe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--expected-devices", type=int, default=4, help="Include the Hub itself")
    parser.add_argument("--wait-seconds", type=int, default=25)
    parser.add_argument("--reset", action="store_true")
    parser.add_argument("--capture-seconds", type=int, default=0, help="Optionally read AIOC microphone PCM; never starts playback")
    parser.add_argument("--configure-network", action="store_true", help="Send existing private Wi-Fi settings over UART after inspection")
    args = parser.parse_args()
    if args.expected_devices < 1 or args.wait_seconds < 5:
        parser.error("Expect at least one device and wait at least five seconds")
    if args.capture_seconds and args.capture_seconds < 15:
        parser.error("Capture must last at least fifteen seconds")
    root = Path(__file__).resolve().parents[1]
    output = root / "artifacts" / ("hub-probe-" + datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ"))
    output.parent.mkdir(exist_ok=True)
    probe = Probe(args.port, output.with_suffix(".log"))
    report = {"timestamp_utc": datetime.now(timezone.utc).isoformat(), "devices": [], "serial_payload_transmitted": False, "audio_playback_started": False}
    try:
        if args.reset:
            probe.port.rts = True
            time.sleep(0.1)
            probe.port.rts = False
        probe.read(args.wait_seconds)
        probe.command("usb-list", "USB_LIST_PASS", 8)
        devices = {}
        for _, line in probe.lines:
            found = re.search(r"DEVICE addr=(\d+) vid=([0-9a-f]+) pid=([0-9a-f]+) bcd=([0-9a-f]+) class=([0-9a-f]+) config_bytes=(\d+)", line)
            if found:
                address, vid, pid, bcd, device_class, length = found.groups()
                devices[int(address)] = {"address": int(address), "vid": vid, "pid": pid, "bcd": bcd, "device_class": device_class, "configuration_bytes": int(length), "interfaces": [], "endpoints": [], "inspection_pass": False}
            found = re.search(r"USB_STRING addr=(\d+) (manufacturer|product|serial)=(.*)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])][found[2]] = found[3]
            found = re.search(r"USB_STRING_UTF16 addr=(\d+) (manufacturer|product|serial)=([0-9a-f]*)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])][found[2]] = bytes.fromhex(found[3]).decode("utf-16-le", errors="replace")
            found = re.search(r"USB_INFO addr=(\d+) speed=(\w+) parent_port=(\d+)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])].update(speed=found[2], parent_port=int(found[3]))
            found = re.search(r"USB_PARENT addr=(\d+) parent_addr=(\d+) parent_port=(\d+)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])]["parent_address"] = int(found[2])
            found = re.search(r"USB_INTERFACE addr=(\d+) itf=(\d+) alt=(\d+) eps=(\d+) class=([0-9a-f]+) subclass=([0-9a-f]+) protocol=([0-9a-f]+)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])]["interfaces"].append(dict(zip(("interface", "alternate", "endpoint_count", "class", "subclass", "protocol"), found.groups()[1:])))
            found = re.search(r"USB_ENDPOINT addr=(\d+) (.*)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])]["endpoints"].append(dict(re.findall(r"(\w+)=([\w]+)", found[2])))
            found = re.search(r"USB_INSPECTION_PASS addr=(\d+)", line)
            if found and int(found[1]) in devices:
                devices[int(found[1])]["inspection_pass"] = True
        report["devices"] = list(devices.values())
        hubs = [item for item in devices.values() if item["device_class"] == "09" or any(interface["class"] == "09" for interface in item["interfaces"])]
        report["hub_count"] = len(hubs)
        report["idle_host_channels_estimated"] = len(devices) + len(hubs)
        report["host_channels_total"] = 8
        report["enumeration_pass"] = len(devices) >= args.expected_devices and all(item["inspection_pass"] for item in devices.values())
        report["aioc_selected"] = any("ENUMERATION_PASS;" in line for _, line in probe.lines)
        if args.capture_seconds and report["aioc_selected"]:
            report["capture"] = probe.stage("capture", args.capture_seconds)
        if args.configure_network:
            settings_path = root / "local.json"
            settings = json.loads(settings_path.read_text())
            payload = {key: settings[key] for key in ("ssid", "password", "deviceId", "secret")}
            command = "network " + json.dumps(payload, separators=(",", ":")) + "\n"
            if len(command.encode()) >= 768:
                raise RuntimeError("Encoded configuration exceeds UART buffer")
            probe.port.write(command.encode())
            report["network_ready"] = probe.read(30, "NETWORK_READY")
            if report["network_ready"]:
                line = next(line for _, line in reversed(probe.lines) if "NETWORK_READY" in line)
                settings["ipAddress"] = re.search(r"ip=([\d.]+)", line)[1]
                settings_path.write_text(json.dumps(settings, ensure_ascii=False, indent=2) + "\n")
    finally:
        probe.close()
        output.with_suffix(".json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
        print("Report:", output.with_suffix(".json"))
    return 0 if (report.get("enumeration_pass")
                 and (not args.capture_seconds or report.get("capture", {}).get("transport_pass"))
                 and (not args.configure_network or report.get("network_ready"))) else 1


if __name__ == "__main__":
    raise SystemExit(main())

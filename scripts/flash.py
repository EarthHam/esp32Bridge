#!/usr/bin/env python3
"""Flash only backed-up addresses, without erasing the remainder of the board."""

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    parser.add_argument("--backup", action="store_true", help="Back up the covered area instead of flashing; never overwrite an existing backup")
    parser.add_argument("--backup-full", action="store_true", help="Save and verify the full 16 MiB before migration")
    parser.add_argument("--select-factory", action="store_true", help="Recovery over COM: clear OTA selection while preserving app_cfg")
    parser.add_argument("--migrate", action="store_true", help="Initialize the planned 16 MiB layout, preserving original NVS/VFS")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    backup = root / "artifacts/original-first-0x210000.bin"
    manifest_path = root / "artifacts/backup-manifest.json"
    full_backup = root / "artifacts/pre-migration-full-16MB.bin"
    full_manifest = root / "artifacts/pre-migration-full.manifest.json"
    if args.backup_full:
        if full_backup.exists() or full_manifest.exists():
            raise SystemExit("A full backup already exists; preserving it")
        temporary = full_backup.with_suffix(".partial")
        if temporary.exists():
            raise SystemExit("Incomplete full backup exists; inspect it before retrying")
        temporary.parent.mkdir(exist_ok=True)
        subprocess.run([
            sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", args.port,
            "--baud", "115200", "read-flash", "0", "0x1000000", str(temporary),
        ], check=True)
        full_data = temporary.read_bytes()
        if len(full_data) != 0x1000000:
            raise SystemExit("Incomplete full backup")
        temporary.replace(full_backup)
        full_backup.chmod(0o600)
        full_manifest.write_text(json.dumps({"address": 0, "length": len(full_data), "sha256": hashlib.sha256(full_data).hexdigest()}, indent=2) + "\n")
        print("Full 16 MiB backup verified; original partial backup remains intact")
        return
    if args.backup:
        if backup.exists() or manifest_path.exists():
            raise SystemExit("An original backup already exists; preserving it")
        backup.parent.mkdir(exist_ok=True)
        subprocess.run([
            sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", args.port,
            "--baud", "115200", "read-flash", "0", "0x210000", str(backup),
        ], check=True)
        data = backup.read_bytes()
        if len(data) != 0x210000:
            raise SystemExit("Incomplete backup; no manifest created")
        manifest_path.write_text(json.dumps({
            "address": 0, "length": len(data), "sha256": hashlib.sha256(data).hexdigest(),
        }, indent=2) + "\n")
        print(f"Verified backup recorded in {manifest_path}")
        return
    manifest = json.loads(manifest_path.read_text())
    data = backup.read_bytes()
    if manifest["address"] != 0 or len(data) != manifest["length"] or hashlib.sha256(data).hexdigest() != manifest["sha256"]:
        raise SystemExit("Backup length/checksum mismatch; refusing to flash")
    build = root / ".pio/build/esp32s3"
    images = [(0, build / "bootloader.bin"), (0x8000, build / "partitions.bin"), (0x10000, build / "firmware.signed.bin")]
    config = (root / "sdkconfig.esp32s3").read_text()
    if "CONFIG_SECURE_BOOT=y" in config or "CONFIG_SECURE_FLASH_ENC_ENABLED=y" in config:
        raise SystemExit("Hardware security/eFuse configuration is outside this migration")
    subprocess.run([sys.executable, "-m", "espsecure", "verify-signature", "--version", "2", "--keyfile", str(root / "private/ota-signing-key.pem"), str(build / "firmware.signed.bin")], check=True)
    raw_image = (build / "firmware.bin").read_bytes()
    if not (build / "firmware.signed.bin").read_bytes().startswith(raw_image):
        raise SystemExit("Signed image is stale; rebuild before flashing")
    uses_full_layout = "ota_0" in (root / "partitions.csv").read_text()
    if uses_full_layout:
        full_metadata = json.loads(full_manifest.read_text())
        full_data = full_backup.read_bytes()
        if (full_metadata.get("address") != 0 or len(full_data) != 0x1000000
                or full_metadata.get("length") != len(full_data)
                or hashlib.sha256(full_data).hexdigest() != full_metadata.get("sha256")):
            raise SystemExit("Full backup checksum/length mismatch; refusing migration")
        data = full_data
        if (build / "firmware.signed.bin").stat().st_size > 0x1f0000:
            raise SystemExit("Firmware exceeds recovery factory slot")
        if args.migrate:
            if (root / "artifacts/migration-complete.json").exists():
                raise SystemExit("Migration already completed; use normal flashing to preserve settings")
            for address, length, name in ((0x800000, 0x2000, "otadata-empty.bin"), (0x802000, 0x10000, "app-cfg-empty.bin")):
                empty = root / "artifacts" / name
                empty.write_bytes(b"\xff" * length)
                images.append((address, empty))
        elif not (root / "artifacts/migration-complete.json").exists():
            raise SystemExit("Use --migrate for the first 16 MiB installation")
        elif args.select_factory:
            empty = root / "artifacts/otadata-empty.bin"
            empty.write_bytes(b"\xff" * 0x2000)
            images.append((0x800000, empty))
        else:
            raise SystemExit("Use authenticated OTA, or --select-factory for COM recovery; OTA selection may point to another slot")
    elif args.migrate:
        raise SystemExit("No OTA layout has been configured")
    previous_end = 0
    arguments = []
    for address, path in images:
        size = path.stat().st_size
        erase_end = (address + size + 4095) & ~4095
        if not size or address < previous_end or erase_end > len(data):
            raise SystemExit(f"Image {path.name} overlaps another image or exceeds backup coverage")
        previous_end = erase_end
        if address < 0xf000 and erase_end > 0x9000:
            raise SystemExit("Write would touch preserved original NVS")
        if address < 0x800000 and erase_end > 0x200000:
            raise SystemExit("Write would touch preserved original VFS")
        arguments.extend([hex(address), str(path)])
        print(f"Write {path.name}: {address:#x}..{erase_end - 1:#x}, covered by verified backup", flush=True)
    subprocess.run([
        sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", args.port,
        "--baud", "115200", "write-flash", "--flash-mode", "dio", "--flash-freq", "40m",
        "--flash-size", "16MB" if uses_full_layout else "4MB", *arguments,
    ], check=True)
    if args.migrate:
        (root / "artifacts/migration-complete.json").write_text(json.dumps({"backup_sha256": full_metadata["sha256"], "layout": "s3-16m-v1"}, indent=2) + "\n")


if __name__ == "__main__":
    main()

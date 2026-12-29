#!/usr/bin/env python3
"""Package the existing signed build for browser flashing and authenticated OTA."""

import hashlib
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path


def run(*arguments):
    return subprocess.run([sys.executable, "-m", *arguments], check=True, capture_output=True, text=True).stdout


def main():
    root = Path(__file__).resolve().parents[1]
    build = root / ".pio/build/esp32s3"
    signed = build / "firmware.signed.bin"
    raw = (build / "firmware.bin").read_bytes()
    if not raw or not signed.read_bytes().startswith(raw):
        raise SystemExit("Signed image does not match the current build; rebuild before packaging")
    if signed.stat().st_size > 0x1f0000:
        raise SystemExit("Signed image exceeds the factory recovery partition")
    run("espsecure", "verify-signature", "--version", "2", "--keyfile", str(root / "private/ota-signing-key.pem"), str(signed))
    info = run("esptool", "image-info", str(signed))
    version = re.search(r"^App version: (s3-16m-v1\.\d+\.\d+)\s*$", info, re.MULTILINE)
    if not version or "Detected image type: ESP32-S3" not in info or "Flash size: 16MB" not in info:
        raise SystemExit("Expected an ESP32-S3 image with the s3-16m-v1 layout and 16 MB Flash")
    version = version.group(1)
    if f'set(PROJECT_VER "{version}")' not in (root / "CMakeLists.txt").read_text():
        raise SystemExit("Build version differs from PROJECT_VER; rebuild before packaging")
    partition_data = (build / "partitions.bin").read_bytes()
    layout = {}
    for offset in range(0, len(partition_data) - 31, 32):
        magic, kind, subtype, address, size, label, flags = struct.unpack_from("<HBBII16sI", partition_data, offset)
        if magic != 0x50aa:
            break
        label = label.split(b"\0", 1)[0].decode("ascii")
        if label in layout:
            raise SystemExit("Duplicate partition label")
        layout[label] = (kind, subtype, address, size, flags)
    if layout != {
        "nvs": (1, 2, 0x9000, 0x6000, 0), "phy_init": (1, 1, 0xf000, 0x1000, 0),
        "factory": (0, 0, 0x10000, 0x1f0000, 0), "vfs": (1, 0x81, 0x200000, 0x600000, 0),
        "otadata": (1, 0, 0x800000, 0x2000, 0), "app_cfg": (1, 2, 0x802000, 0x10000, 0),
        "ota_0": (0, 0x10, 0x820000, 0x200000, 0), "ota_1": (0, 0x11, 0xa20000, 0x200000, 0),
    }:
        raise SystemExit("Compiled partition table does not match the supported s3-16m-v1 layout")
    name = f"esp32Bridge-{version}-web-flash"
    releases = root / "artifacts/releases"
    releases.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=releases) as temporary:
        folder = Path(temporary) / name
        folder.mkdir()
        factory = folder / "factory-reset.bin"
        run("esptool", "--chip", "esp32s3", "merge-bin", "--output", str(factory),
            "--flash-mode", "dio", "--flash-freq", "40m", "--flash-size", "16MB", "--pad-to-size", "16MB",
            "0x0", str(build / "bootloader.bin"), "0x8000", str(build / "partitions.bin"), "0x10000", str(signed))
        data = factory.read_bytes()
        partitions = partition_data
        image = signed.read_bytes()
        if (len(data) != 0x1000000 or data[0x8000:0x8000 + len(partitions)] != partitions
                or data[0x10000:0x10000 + len(image)] != image
                or data[0x9000:0x10000] != b"\xff" * 0x7000
                or data[0x10000 + len(image):] != b"\xff" * (0x1000000 - 0x10000 - len(image))):
            raise SystemExit("Merged image verification failed")
        shutil.copyfile(signed, folder / "ota.signed.bin")
        (folder / "README.txt").write_text(f"""esp32Bridge / ESP32-S3 AIOC 网页烧录包
版本：{version}；目标：ESP32-S3，16 MB Flash，优先使用 N16R8 的八线 PSRAM 存放音频播放和蓝牙缓冲。

一、清空后安装或恢复出厂
使用 factory-reset.bin，烧录地址 0x0，Flash Mode DIO，Frequency 40 MHz，Size 16MB。
这是完整 16 MiB 镜像，会覆盖全部 Flash：现有固件、Wi-Fi、管理员密码、配置和原数据均会清除。
文件已包含引导程序、分区表、签名应用和空白数据区，无需另外添加文件。
请勿把它上传到设备管理页的 OTA 升级入口。

1. 电脑 Chrome / Edge 打开 https://espressif.github.io/esptool-js/ 。
2. 拔掉 AIOC/USB 扩展板；用开发板 COM 口连接电脑，关闭其他串口工具。
   本次开发板的 OTG 供电焊盘已焊通，原生 USB/OTG 口不要接电脑或充电器。
3. 点击 Connect 选择开发板串口；只添加 factory-reset.bin 一行，地址填 0x0。
4. 选择 DIO / 40MHz / 16MB，点击 Program，等待写入成功后按 RST 重启。
   若连不上：按住 BOOT，短按并松开 RST，再松开 BOOT 后重新连接。
5. 首次启动后连接 ESP32-AIOC-xxxxxx 热点，默认 Wi-Fi 密码为 12345678。
6. 在可信环境中立即打开 http://192.168.4.1:18080/ ，设置并确认专用管理员密码，再配置 Wi-Fi。
   联网后使用设备获得的局域网 IP，端口仍为 18080。

二、保留配置的网页 OTA 升级
在已运行本项目兼容固件的设备管理页“固件升级”中选择 ota.signed.bin。
该文件仅包含签名应用，不含引导程序或分区表；不要在清空后的板子上单独烧录。
正常 OTA 保留 Wi-Fi、管理员和配置；已有设备要求使用原有签名密钥签发的固件。

校验文件：SHA256SUMS；文件大小、用途及烧录地址：package.json。
本包不含本机 Wi-Fi、管理员密码、签名私钥或设备 Flash 备份。
已完成离线签名和合并布局校验；本次打包未执行硬件擦除或烧录。
1.0.2 的 30 分钟网络稳定性验收尚未通过，USB 转 485 和耳机仍待硬件验收。
""", encoding="utf-8")
        manifest = {"version": version, "chip": "ESP32-S3", "flashSizeBytes": 0x1000000,
                    "flashMode": "dio", "flashFrequencyMHz": 40, "files": []}
        for filename, purpose, address in (("factory-reset.bin", "full-flash-reset", 0), ("ota.signed.bin", "authenticated-ota", None)):
            content = (folder / filename).read_bytes()
            manifest["files"].append({"file": filename, "purpose": purpose, "offset": address,
                                      "size": len(content), "sha256": hashlib.sha256(content).hexdigest()})
        (folder / "package.json").write_text(json.dumps(manifest, indent=2) + "\n")
        files = sorted(folder.iterdir())
        (folder / "SHA256SUMS").write_text("".join(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n" for path in files))
        archive = Path(temporary) / f"{name}.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as bundle:
            for path in sorted(folder.iterdir()):
                bundle.write(path, f"{name}/{path.name}")
        with zipfile.ZipFile(archive) as bundle:
            if bundle.testzip() is not None:
                raise SystemExit("Archive CRC verification failed")
        destination = releases / f"{name}.zip"
        archive.replace(destination)
        print(f"Verified browser/OTA package: {destination}")
        for item in manifest["files"]:
            print(f'{item["file"]}: {item["size"]} bytes, SHA256 {item["sha256"]}')


if __name__ == "__main__":
    main()

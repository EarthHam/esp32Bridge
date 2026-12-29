# esp32Bridge

[简体中文](README.md) | [English](README.en.md)

Standalone ESP32-S3 / AIOC management firmware based on ESP-IDF 5.5.0, targeting the ESP32-S3 N16R8.

Source: [EarthHam/esp32Bridge](https://github.com/EarthHam/esp32Bridge). Firmware downloads: [Releases](https://github.com/EarthHam/esp32Bridge/releases).

The firmware provides an offline web interface, 2.4 GHz Wi-Fi provisioning, immediately applied device settings, signed OTA updates, and cloudSat v2 audio and serial forwarding. The interface supports Simplified Chinese and English.

The [feature plan](FEATURE_PLAN.md), [management validation record](MANAGEMENT_VALIDATION.md), and historical [USB validation record](VALIDATION.md) describe the implementation and the scope of testing. These detailed records are currently in Chinese.

The WROOM project and Star integration tests remain in the Star repository. This repository contains the ESP32-S3 project and its build and validation tools.

## Video

[![Watch the esp32Bridge video on YouTube](https://img.youtube.com/vi/S2mv4zNNeiw/hqdefault.jpg)](https://youtu.be/S2mv4zNNeiw)

[Open the video on YouTube](https://youtu.be/S2mv4zNNeiw).

## Getting started

1. Connect the board's COM port to the computer for power. Connect AIOC to the native USB/OTG port, which operates as a USB Host: GPIO19 = D−, GPIO20 = D+.
2. Join the `ESP32-AIOC-xxxxxx` access point. Its default Wi-Fi password is `12345678`. Open `http://192.168.4.1:18080/`. If the access-point subnet conflicts with the local network, the device switches to `192.168.8.1`; check `setup-info` for the address.
3. On first use, enter and confirm a dedicated administrator password of 8–96 bytes. The device saves it and signs you in. Existing devices retain their administrator password after an update. Set the password promptly on a trusted network: anyone connected to the initial access point could otherwise claim the administrator account first. Management uses HTTP and should only be accessed on trusted networks.
4. Scan for or enter a Wi-Fi network under Network settings. New settings are saved only after a successful connection; a failed attempt restores the previous network. The board reconnects after a restart and reopens its setup access point after repeated connection failures. Once initialized and connected, the access point normally closes after about 60 seconds. Active forwarding delays this shutdown to avoid interrupting traffic during a Wi-Fi mode change.
5. Under Device settings, select the actual USB audio, UV-K1 CDC, and serial devices. Serial types include automatic detection, generic serial / standard CDC, and UV-K1 CDC. Save and apply validates and applies settings immediately. On failure, the original settings remain intact and the page explains whether the cause is a disconnected or ambiguous device, unsupported driver, invalid serial parameters, or insufficient USB channels.
6. When cloudSat authentication is enabled, its secret must be nonempty. The previous 16–64-character restriction has been removed, although storage and message-size limits still apply. Disabling forwarding authentication lets clients connect without a secret; administrator authentication for the management page remains enabled. With forwarding authentication enabled, clients must use the same device ID and secret.
7. The service port is `18080`; audio uses `/media`, serial uses `/serial/radio`, and `/health` is supported. No devices are selected by default. Serial writes are allowed by default, while manual DTR/RTS control is disabled. UV-K1 DTR is managed automatically and cannot be toggled manually. Enable serial writes for CAT control or KISS transmission: read-only mode explicitly rejects writes with `SERIAL_READ_ONLY`.

The tested board's USB-OTG power solder pads have been bridged with the owner's confirmation, and VBUS measured 4.81 V. That port is for peripherals and must not be connected to a computer or charger. Other boards require their own wiring checks; do not copy that soldering modification without checking the hardware.

## BLE serial forwarding

1. Select and save a USB serial device. Turn off read-only mode if CAT commands or KISS transmission are needed, and close other serial sessions.
2. Enable Bluetooth forwarding in the management page. The device advertises while idle. Compatible nearby BLE clients can connect without pairing, a password, or bonding.
3. In Star's radio or APRS KISS connection settings, choose BLE, use service UUID `FFF0`, and select the advertised `Star-S3-xxxxxx` device.
4. Only one BLE client can connect at a time. Advertising stops during a connection. Disconnecting clears the serial session and resumes advertising. Star can use automatic reconnection; background APRS also requires background operation and the relevant system permissions. Remove any old pairing entry from the phone if it prevents a connection.
5. Wi-Fi is enabled by default. After BLE is enabled, Wi-Fi and BLE can coexist, with the serial device reserved by whichever connection acquires it first. Once BLE serial forwarding is established and no network audio is active, the optional Bluetooth-only mode temporarily pauses Wi-Fi. Disconnecting BLE, restarting, or issuing `setup-ap` over COM restores Wi-Fi. Disabling Bluetooth disconnects the current client and prevents the Bluetooth stack from loading on the next boot.
6. UV-K1 supports CAT V3 and K5Viewer on its normal frequency screen. For KISS, disconnect CAT and audio before opening the radio's KISS TNC application and connecting Star. Disconnect KISS and exit the TNC application before returning to CAT. BLE carries serial data; audio continues over Wi-Fi.

Service `FFF0` exposes characteristic `FFF1` with Write, Write Without Response, and Notify. Data is an ordered raw byte stream, fragmented according to the negotiated ATT MTU. A notification is not a message boundary. BLE data does not encode DTR/RTS operations. Buffer overflow or USB errors disconnect the session; reconnecting does not replay old commands. Counters accumulate since boot: transmit counts data handed to the Bluetooth stack, and receive counts data handed to the USB queue.

`POST /api/ble` requires an administrator session and CSRF token. Its JSON `action` can be `enable`, `disable`, or `offline`. The `ble` object in `GET /api/status` reports state and counters: `advertising` means advertising is active, `linkConnected` means a BLE link exists, and `connected` means USB serial forwarding has been established. The upgrade startup path clears obsolete `nimble_bond` pairing records from `app_cfg` while retaining other settings.

If the network is unavailable, a trusted physical COM connection at 115200 baud supports `ble-status`, `ble-enable`, and `ble-disable`. When rebuilding an older development directory with a 1.1.1-or-earlier `sdkconfig.esp32s3`, move that file into `artifacts/` first so PlatformIO regenerates it from `sdkconfig.defaults`. Keep the original signing key. See [BLE validation](BLE_VALIDATION.md).

## Management page with Bluetooth enabled

The home page sends gzip data in chunks of at most 1400 bytes. On N16R8, the 32 KiB playback ring buffer and 10 KiB BLE forwarding queue preferentially use octal PSRAM. USB DMA buffers remain in internal memory. Without PSRAM, these buffers fall back to internal memory, leaving less headroom when Wi-Fi and Bluetooth run together.

To verify page loading without signing in, run:

```sh
.venv/bin/python scripts/page_probe.py --url http://DEVICE_IP:18080 --count 10
```

The probe decompresses each response, compares it byte-for-byte with `ui/dist/index.html`, and checks the authentication-status endpoint needed on initial load.

## USB audio and serial devices

- **AIOC:** UAC2, 48 kHz, PCM16. Input and output can be enabled independently, and its CDC serial interface can be selected separately.
- **Xiaomi Type-C headset:** UAC1, 48 kHz, stereo PCM16. Input can use the average of both channels, left, or right; mono output is copied to both channels.
- **CH34x:** uses Espressif's official VCP component. The tested `1a86:7523` USB-to-RS485 adapter is recognized without sending automatic probe data. The VCP wrapper opens by VID/PID, so multiple CH34x devices with identical VID/PID are explicitly rejected rather than selecting one ambiguously.
- **Other USB devices:** descriptors and topology are cached. Recognition, driver support, and sufficient USB resources are separate conditions. Each device's EP0, hub notification endpoint, and every selected interface endpoint count against the budget; one channel is reserved for enumeration by default. The tested two-level hub plus four peripherals exhausts the eight host channels and cannot additionally activate AIOC. This is an expected resource rejection.

Host FIFO allocation is RX 80, nonperiodic TX 16, and periodic TX 96 32-bit words. Input packets are limited to 312 bytes, periodic output to 384 bytes, and nonperiodic output to 64 bytes. The headset follows its own UAC1 descriptors and packet sizes instead of reusing the AIOC clock protocol.

USB operations run in USB-owned tasks; the page reads cached state. A single background job coordinates network changes, applying settings, upgrades, and restarts. Password verification runs in a separate task so it does not block the HTTP/WebSocket thread carrying audio.

## UV-K1 / UV-K5 V3 native CDC

Native CDC support for `36b7:ffff` was added in 1.0.3. Select `uvk1`, or the corresponding USB device, as audio input; select `none` as audio output, and the same USB device or `none` for serial. Audio and serial share one CDC interface. DTR remains asserted automatically while connected, and the configured baud rate does not change native USB throughput.

The radio must provide CAT V3 and the `061B/061D/0620` CDC streaming protocol. Its original receive audio is 8 kHz, 12-bit ADC data. ESP32 removes DC and forwards negotiated mono PCM16LE. CRC, sample positions, frame sequence, and firmware error counters are checked. A discontinuity or two seconds without audio disconnects the network audio session instead of joining missing samples into a misleading continuous recording. This path only forwards receive audio; it neither sends audio to the radio nor triggers PTT.

KISS uses the cloudSat WebSocket serial protocol at `ws://DEVICE_IP:18080/serial/radio`, with the configured authentication policy. It is not a raw TCP server. Disable read-only mode when sending. While the radio runs its KISS TNC application, do not open `/media` or send CAT probes. Exit the application and return to the normal frequency screen before restarting CDC receive audio.

```sh
# Requires authorized local.json and private/test-login.json settings.
.venv/bin/python scripts/uvk1_probe.py --configure --mode cat --seconds 4
.venv/bin/python scripts/uvk1_probe.py --mode audio --seconds 30
# Enter KISS TNC first. After CONNECTED kiss, press radio key 2 for a local test frame without RF.
.venv/bin/python scripts/uvk1_probe.py --mode kiss --seconds 120
# Also verify the default P=63 KISS parameter command; this sends no AX.25 data.
.venv/bin/python scripts/uvk1_probe.py --mode kiss --kiss-control --seconds 120
```

Reports, captured KISS bytes, and WAV files go into the Git-ignored `artifacts/` directory. The 2026-12-08 test received a 39-byte local KISS test frame, completed the default P-parameter write, and recorded zero network serial queue drops. A 90-second receive-audio test on the normal frequency screen measured approximately 95.37 KB/s with zero CDC and network frame-drop counts. These historical results do not validate analog audio quality, precise sample timing, or RF transmission. See [UV-K1 validation](UVK1_VALIDATION.md).

The radio's `36b7:0001 / K1 CPS` upgrade mode supports serial forwarding only and is not listed as an audio input. When serial endpoints are reopened, host and radio USB DATA toggles are synchronized to prevent requests from being mistaken for duplicates.

### Audio negotiation and concurrent screen forwarding

Since 1.0.7, clients can advertise `receiveSampleRates`, for example `[8000,16000,24000,32000,44100,48000,96000]`. ESP32 prefers a mutually supported original input rate. `agentInfo.sampleRate` reports the receive format; `sourceSampleRate` is the original source rate, `outputSampleRate` is the client-to-server format, and `frameDurationMs` is frame duration.

UV-K1's original 8 kHz stream can be converted directly to PCM16 without interpolation. Each 20 ms network frame contains 160 samples and occupies 328 bytes, including the eight-byte header. Audio payload drops from 96,000 B/s to 16,000 B/s, with an effective bandwidth limit of about 4 kHz. Spectrum display, recording headers, and decoding follow the negotiated rate.

Web, desktop, and native-app clients advertise rates supported by their players. Android uses the actual negotiated sample rate for AudioTrack; recordings and decoders retain the original PCM rate. The mini-program player currently advertises 48 kHz only. USB sound cards remain subject to the driver's 48 kHz support. Older clients that do not advertise capabilities retain 48 kHz. A source rate unsupported by a client falls back to 48 kHz only if that rate is offered; otherwise the server returns `AUDIO_FORMAT_UNSUPPORTED`.

Since 1.0.6, K5Viewer bitmaps are forwarded using complete frame boundaries. `AB CD` inside a bitmap is not treated as a nested audio packet. Starting or stopping audio preserves in-flight screen data. An 8 KiB USB receive byte buffer accommodates screen bursts without exhausting the former 32 short-packet queue slots. Interpolation used by older versions does not turn an 8 kHz source into wideband audio.

### Installing radio firmware through ESP32

`scripts/uvk1_install.py` uses packaging and build-validation tools from the sibling UV-K1 firmware repository. It accepts only development bundles with matching image, assets, ELF build ID, and CRC. The currently verified radio bootloader is `7.02.02`.

Enter radio upgrade mode, select `uvk1` as the serial device, and disable read-only mode:

```sh
.venv/bin/python scripts/uvk1_install.py --build-dir /absolute/path/to/matching-build --verify-only
.venv/bin/python scripts/uvk1_install.py --build-dir /absolute/path/to/matching-build --inspect
.venv/bin/python scripts/uvk1_install.py --build-dir /absolute/path/to/matching-build
# Resume matching assets after the internal image was installed.
.venv/bin/python scripts/uvk1_install.py --build-dir /absolute/path/to/matching-build --assets-only
# Read-only validation of the installed identity, asset CRC, and CAT/audio capabilities.
.venv/bin/python scripts/uvk1_install.py --build-dir /absolute/path/to/matching-build --verify-installed
.venv/bin/python -m unittest discover -s tests -p test_uvk1_install.py -v
```

Each page requires matching session, page, and status acknowledgements. Assets are written only to their designated area, with the validity header committed last, followed by CRC checks. Calibration-area SHA-256 values are compared before and after installation. Completed USB writes alone do not count as a successful installation. A legacy programming version string may remain `F4HWN v7.0.0`; `RHI3 ... CRV3V7` capabilities and the exact build ID identify the custom firmware.

## Static IPv4

Since 1.0.4, Network settings can switch from DHCP to Static IP. Enter an IPv4 address, subnet mask, gateway, and preferred DNS; alternate DNS is optional. Empty fields are initially filled from current network values, but you must ensure the address is unused. The gateway must differ from the device address and belong to the same subnet. Masks must be contiguous, from /1 to /30.

Leaving the password blank for the same SSID retains its saved password. A blank password for a different SSID selects an open network. Connecting and saving pauses forwarding, applies the settings, and saves them to the application's NVS only on success. The page displays the new `http://ADDRESS:18080/` entry point. Changing addresses may require reopening the page manually. Older settings migrate to DHCP.

Invalid addresses are rejected before any changes. A Wi-Fi connection or NVS save failure restores the previous address mode, addresses, and DNS. A successful connection means Wi-Fi is connected and an IP address is assigned; it does not verify address conflicts, gateway/DNS reachability, or Internet access. If valid-looking settings make the device inaccessible, issue `setup-ap` and `setup-info` over COM, join the setup access point, and edit the settings without clearing configuration.

`POST /api/network/apply` requires an administrator session and CSRF token. Example:

```json
{
  "ssid": "your-network",
  "ipMode": "static",
  "ip": "192.168.10.113",
  "netmask": "255.255.255.0",
  "gateway": "192.168.10.1",
  "dns": "192.168.10.1",
  "dns2": ""
}
```

The example omits the password, preserving it only if the SSID matches the saved network. An explicit `"password":""` clears it. An omitted `ipMode`, or `dhcp`, selects DHCP and ignores static address fields. The COM `network` command accepts the same fields.

## Status LED and factory reset

Since 1.1.3, the supported board uses its GPIO48 RGB LED and GPIO0 BOOT button:

| State | RGB indication |
| --- | --- |
| Starting | One short white flash |
| Waiting for initial administrator setup | Two cyan flashes every two seconds |
| Administrator set; setup access point available | Slow yellow flashes |
| Connecting or reconnecting to Wi-Fi | Green flashes twice per second |
| Wi-Fi has an IP address; idle | Steady dim green |
| BLE advertising | A short blue flash every four seconds; inserted into green when Wi-Fi is also connected |
| Active audio or serial forwarding | Green breathing for Wi-Fi; blue breathing for BLE; two-second cycle |
| OTA update or new-firmware self-test | Slow purple flashes |
| Update or reset failed | Three red flashes |
| BOOT held for three seconds | Steady red; release to reset |

Priority is update/self-test, reset hold, error, forwarding, then network state. When the setup access point and a station connection with an IP address coexist, the LED shows the connected network state.

During normal operation, hold BOOT until the LED becomes steady red, then release. Releasing before three seconds cancels. Button presses are ignored during upgrades and self-tests; release and hold again after they finish. RST/EN remains the hardware-reset button.

BOOT factory reset and the COM `recover-config` command restart the board and clear administrator, Wi-Fi, Bluetooth, and device settings, generating a new cloudSat secret. They retain the current firmware and the original NVS/VFS data. The board reopens its default setup access point and flashes cyan, waiting for a new administrator password. Flashing the full `factory-reset.bin` image has different effects: it overwrites the entire Flash.

## Building and signing

```sh
git clone https://github.com/EarthHam/esp32Bridge.git
cd esp32Bridge
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
npm --prefix ui ci
mkdir -p private
# Generate a key only for a new installation. Preserve the original key for existing devices.
.venv/bin/python -m espsecure generate-signing-key --version 2 --scheme rsa3072 private/ota-signing-key.pem
chmod 600 private/ota-signing-key.pem
PLATFORMIO_CORE_DIR="$PWD/.platformio" .venv/bin/pio run
```

The build creates a self-contained Vue page, compresses it with gzip, and embeds it in the application. Runtime operation requires no CDN. Styles are in `ui/src/style.scss`; theme variables are stored locally in `ui/src/v.scss`, copied unchanged from Star.

The signed OTA file is `.pio/build/esp32s3/firmware.signed.bin`. The intermediate `firmware.bin` is unsigned and cannot be uploaded through the management page. PlatformIO's espressif32 platform is pinned to 6.12.0. N16R8 uses 40 MHz octal PSRAM only for explicitly allocated buffers.

The repository and release package are named `esp32Bridge`. The firmware's internal project identifier remains `cloudsat_aioc_validation` for compatibility with signed OTA validation on existing devices.

OTA uses the SDK's RSA-3072 software signature verification, with its trust anchor taken from the running image's signature. Hardware Secure Boot, Flash encryption, and eFuse programming are not enabled. Signing keys, credentials, Flash backups, and device logs are Git-ignored. Keep separate secure copies of the original key and complete backups. Losing the key requires COM recovery rather than a normal OTA update.

## Browser flashing and release packages

After a signed build, run:

```sh
.venv/bin/python scripts/package_firmware.py
```

This creates a versioned `esp32Bridge-…-web-flash.zip` under `artifacts/releases/`. Packaging verifies the SDK signature, application version, partition positions, blank data areas, and ZIP integrity without connecting to hardware. The ZIP includes Chinese installation instructions and SHA-256 checksums. It contains no local credentials, signing key, or device backup.

- **`factory-reset.bin`:** a complete 16 MiB image for the [Espressif browser flashing tool](https://espressif.github.io/esptool-js/) in desktop Chrome or Edge. Add only this file at address `0x0`, using DIO / 40 MHz / 16MB. It overwrites all Flash, including existing firmware, settings, and original data. Do not upload it to the management page's OTA form.
- **`ota.signed.bin`:** a signed application for the management page's firmware-update form. Normal OTA preserves settings. It does not contain the bootloader or partition table and cannot replace a complete first-installation image. Existing devices require firmware signed with the same original key.

The browser flashing package is verified offline. First installation of the full image still requires validation on the actual board. Use the COM recovery tool below for recovery that preserves the original data.

## Initial migration and COM recovery

The tested board has verified full 16 MiB and partial backups retained locally. The migration tool requires both backup manifests and checksums, checks 4 KiB erase boundaries, verifies image signatures and build freshness, and preserves original NVS at `0x9000–0xefff` and VFS at `0x200000–0x7fffff`. It does not erase the entire chip.

```sh
# Perform each backup only once. Existing backups are never overwritten.
.venv/bin/python scripts/flash.py --backup --port /dev/YOUR_SERIAL_PORT
.venv/bin/python scripts/flash.py --backup-full --port /dev/YOUR_SERIAL_PORT
.venv/bin/python scripts/flash.py --migrate --port /dev/YOUR_SERIAL_PORT
# After migration, select the factory recovery image while retaining settings and original data.
.venv/bin/python scripts/flash.py --select-factory --port /dev/YOUR_SERIAL_PORT
```

Prefer web OTA for subsequent updates. It streams to the inactive slot, verifies chip, layout, size, checksum, and signature, then switches slots. Both OTA slots are 2 MiB. The page and application are updated together; normal OTA does not update the partition table. A new image stays in maintenance mode until its self-test confirms it; an unconfirmed restart lets the SDK roll back to the previous valid image.

COM commands include `status`, `usb-list`, `capture`, `duplex`, `stop`, `serial-config`, `network-status`, `setup-info`, `setup-ap`, `preserve-check`, and `help`. `preserve-check` only reads and hashes the original NVS/VFS. Use `recover-config` manually when management access must be restored; it clears application settings and administrator information and restarts. BOOT wiring and factory-reset behavior are described above.

## Validation tools

```sh
sh scripts/check.sh
npm --prefix ui test
.venv/bin/python -m unittest discover -s tests -p test_uvk1_install.py -v
.venv/bin/python -m py_compile scripts/*.py tests/ui_mock.py
```

Device-dependent probes must be run deliberately with authorized local configuration:

```sh
# Static-IP test using the current lease; restores the original network afterward.
.venv/bin/python scripts/static_network_probe.py --url http://DEVICE_IP:18080
# USB enumeration, CDC parameters, and bidirectional digital silence.
.venv/bin/python scripts/probe.py --port /dev/YOUR_SERIAL_PORT --reset
# Management tests; initialize the administrator and configure private/test-login.json first.
.venv/bin/python scripts/manage_probe.py --reject-images
# OTA preserving configuration, concurrent unauthenticated audio/CAT, and desktop connection stability.
.venv/bin/python scripts/single_device_probe.py --url http://DEVICE_IP:18080 --ota .pio/build/esp32s3/firmware.signed.bin
# Negotiation and concurrent screen/audio/CAT queries, without triggering RF.
.venv/bin/python scripts/viewer_probe.py --url http://DEVICE_IP:18080
# Audio selection, read-only mode, and serial writes; restores settings afterward.
.venv/bin/python scripts/routes_probe.py
# Bidirectional digital silence and serial receive sessions.
.venv/bin/python scripts/soak.py --seconds 1800
# An eight-hour test is complete only after it actually runs and its report is checked.
.venv/bin/python scripts/soak.py --seconds 28800
```

`local.json` contains test Wi-Fi settings, device ID, forwarding secret, and IP address. `private/test-login.json` contains the test administrator password. Neither file may be committed. Tools bypass conventional proxies; TUN or transparent proxies must still allow direct LAN access. Reports are stored in Git-ignored `artifacts/`; passwords and private keys are not written into normal reports.

Audio uses negotiated-rate, mono PCM16LE with 20 ms frames and an eight-byte `AB` header. Legacy clients retain 48 kHz and 960 samples per frame. Digital-silence tests do not validate analog audio, real radio serial behavior, an RS485 bus, PTT, or mechanical power cycling. Historical 1.0.2 AIOC long-duration testing recorded drops, and its 30-minute network stability test did not pass. USB-to-RS485 and headset hardware acceptance remain outstanding. UV-K1 results do not replace AIOC endurance testing.

## Management API

Except for `/api/auth/status`, initial setup/login, the home page, and `/health`, management endpoints require a server-side session. Writes also require the same origin and an `X-CSRF-Token`. Session cookies are HttpOnly and SameSite=Strict, with a sliding 30-minute timeout. Administrator passwords use randomly salted PBKDF2-HMAC-SHA256 with 100,000 iterations. The cloudSat forwarding secret is separate from the administrator password.

| Endpoint | Behavior |
| --- | --- |
| `GET /api/status` | Network, sessions, counters, resources, firmware slot, and OTA state |
| `GET /api/devices` | Cached USB devices, topology, and driver capabilities |
| `GET/PUT /api/config` | Redacted read / revision-checked immediate apply; PUT returns a background job ID |
| `POST /api/network/scan` | Wi-Fi scan job; rejected during forwarding |
| `POST /api/network/apply` | Validate network settings and save only after a successful connection |
| `POST /api/network/setup` | Reopen the setup access point |
| `POST /api/ota/prepare` | Check image size and reserve an update job |
| `POST /api/ota/upload?id=...` | Authenticated streaming upload to the inactive slot |
| `GET /api/jobs/{id}` | Job state, progress, and redacted results |
| `POST /api/jobs/{id}/cancel` | Cancel a reserved job before upload starts |
| `POST /api/system/reboot` | Release forwarding resources and restart |

Since 1.0.5, legacy configuration migration retains the active configuration, Wi-Fi, static IP, administrator, and existing forwarding secret; unused drafts are discarded. Device selection lists actual enumerated devices and preserves a missing selection for diagnosis. A uniquely matching legacy automatic binding is shown as the specific device. CP210x, FTDI, and other devices still require the appropriate driver: recognition alone does not imply support.

Serial authentication replies may include `serialCapabilities`, reporting control-line support, read-only mode, and serial type. New Star clients honor these capabilities and stop sending UV-K1 control-line reset commands. Older clients receive `warning/CONTROL_LINES_DISABLED` for disallowed control-line commands without losing the connection. Read-only errors remain explicit so clients can stop ineffective retries. With forwarding authentication disabled, serial can accept direct binary WebSocket data; audio still performs the cloudSat metadata handshake without a secret.

Management and cloudSat currently serve trusted local networks over HTTP/WS. WSS, pan/tilt control, SDR, and separate control paths are not implemented.

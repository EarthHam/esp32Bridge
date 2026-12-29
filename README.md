# esp32Bridge

[简体中文](README.md) | [English](README.en.md)

ESP32-S3 / AIOC 独立管理固件

本仓库是独立 ESP-IDF 5.5.0 工程，面向 ESP32-S3 N16R8。
源码仓库：[EarthHam/esp32Bridge](https://github.com/EarthHam/esp32Bridge)。
固件下载：[Releases](https://github.com/EarthHam/esp32Bridge/releases)。
面向本次 ESP32-S3 N16R8，实现离线网页管理、2.4 GHz 配网、单份即生效配置、
签名 OTA，以及 cloudSat v2 的音频和串口转发。实施约束见 [功能计划](FEATURE_PLAN.md)，
实际验收状态见 [管理功能验收记录](MANAGEMENT_VALIDATION.md) 和历史 [USB 验证记录](VALIDATION.md)。

WROOM 工程及 Star 联调测试继续保留在 Star 仓库；此仓库仅包含 ESP32-S3 工程及其构建、验证工具。

## 视频演示

[![在 YouTube 观看 esp32Bridge 视频](https://img.youtube.com/vi/S2mv4zNNeiw/hqdefault.jpg)](https://youtu.be/S2mv4zNNeiw)

[点击在 YouTube 播放视频](https://youtu.be/S2mv4zNNeiw)。

## 使用

1. COM 接电脑供电；AIOC 直接接开发板原生 USB/OTG。原生 USB 为 Host：GPIO19=D−、GPIO20=D+。
2. 连接 `ESP32-AIOC-xxxxxx` 热点，默认 Wi-Fi 密码为 `12345678`，打开 `http://192.168.4.1:18080/`。
   如局域网与热点网段冲突，热点会改为 `192.168.8.1`，可再次查询 `setup-info`。
3. 首次打开时，输入并确认专用管理员密码（8–96 字节），保存后自动登录。已有管理员的设备升级后继续使用原管理密码，热点统一使用上述默认密码。
   首次上电或恢复出厂后，请在可信环境中立即设置。热点密码公开，能连接热点的人都有机会先设置管理员密码。管理页使用 HTTP，请仅在可信网络上登录。
   页面提供简体中文和英文，包含总览、网络设置、USB 设备、设备配置、固件升级、诊断。
4. 网络设置中扫描或填写 Wi-Fi；仅连接成功后保存新配置，失败恢复旧网络。
   重启后自动联网；连续连接失败会重新开放配置热点。完成初始化并联网后，热点约 60 秒后关闭；转发期间延后关闭，避免 Wi-Fi 模式切换造成丢帧。
5. 在“设备配置”中选择实际 USB 声卡、UV-K1 CDC 和串口设备。串口类型提供自动识别、普通串口／标准 CDC、UV-K1 CDC。
   点击“保存并生效”后立即校验和应用，不再保存草稿或单独激活；失败弹窗显示具体原因，原配置保留。
   设备断开、绑定多义、驱动不支持、串口参数和 USB 通道不足会分别提示。
6. cloudSat 认证开启时密钥须非空，已取消原来的 16～64 字符规则；仍受 ESP32 配置存储与消息容量限制。
   关闭转发认证后客户端无需密钥，管理页仍要求管理员登录。保留认证时，客户端填写相同设备 ID 和密钥。
   服务端口 `18080`，音频 `/media`，串口 `/serial/radio`；兼容 `/health`。
7. 默认不选设备，串口可写，手动 DTR/RTS 关闭。UV-K1 的 DTR 由固件自动管理，不能手动切换。
   开启“只读”后，CAT 写入会明确返回 `SERIAL_READ_ONLY`，需要控制电台时请关闭只读。

### 1.1.1 蓝牙开启时加载管理页

首页按每段最多 1400 字节发送 gzip 数据。N16R8 优先将 32 KiB 播放环形缓冲和 10 KiB 蓝牙转发队列放在八线 PSRAM 中，USB DMA 缓冲仍使用内部内存。若未检测到 PSRAM，则回退到内部内存，此时蓝牙与 Wi-Fi 并行运行的内存余量较少。

在对应版本构建目录执行 `.venv/bin/python scripts/page_probe.py --url http://设备IP:18080 --count 10`，可在无需登录的情况下连续校验首页。脚本解压每次响应并逐字节比对 `ui/dist/index.html`，同时检查首屏需要的认证状态接口。

### 1.1.2 手机 BLE 串口转发

1. 在管理页选择 USB 串口并保存。需要 CAT 控制或 KISS 发送时关闭只读。退出其他串口会话。
2. 打开「蓝牙转发」并启用蓝牙。空闲时会自动广播，附近兼容 BLE 的设备均可直接连接，无需配对、输入密码或绑定。
3. 在 Star 的电台连接或 APRS KISS 连接中选择 BLE，服务 UUID 填 `FFF0`，选择管理页显示的 `Star-S3-xxxxxx`。
4. 一块板同时只允许一台 BLE 设备连接。连接期间停止广播，设备断开后清理串口会话并自动恢复广播，其他设备即可搜索并连接。Star 可以启用自动重连，后台 APRS 需同时启用后台收发并授予系统权限。如果手机仍保留旧配对记录，先在系统蓝牙设置中忽略该设备再连接。
5. 默认仅启用 Wi-Fi。开启 BLE 后允许两者共存，串口由先连接的一方独占。蓝牙串口连接成功且没有网络音频时，可选「仅使用蓝牙」，本次连接期间暂停 Wi-Fi。断连、重启或 COM 执行 `setup-ap` 可恢复。停用蓝牙会断开当前连接，重启后不加载蓝牙栈。
6. UV-K1 频率主界面支持 CAT V3 和 K5Viewer 屏幕。使用 KISS 时先断开 CAT 和音频，再打开电台 KISS TNC 应用并在 Star 连接 KISS。切回 CAT 前先断开 KISS 并退出 TNC。蓝牙只转发数据，音频继续使用 Wi-Fi。

服务 `FFF0` 的 `FFF1` 特征同时提供 Write、Write Without Response、Notify。手机写入与通知都是有序原始字节流，按实际 ATT MTU 分片，不能依赖单次通知作为消息边界。BLE 数据不会解释为 DTR/RTS 操作。缓冲溢出或 USB 异常将断开会话，重连时不重发旧指令。管理页计数从开机累计，发送表示已交给蓝牙栈，接收表示已交给 USB 队列。

管理接口 `POST /api/ble` 需要管理员会话和 CSRF，JSON 字段 `action` 可取 `enable`、`disable` 或 `offline`。通过 `GET /api/status` 的 `ble` 查看状态和计数，`advertising` 表示正在广播，`linkConnected` 表示 BLE 链路已连接，`connected` 表示 USB 串口转发已建立。升级启动时清除 `app_cfg` 中旧的 `nimble_bond` 配对记录，保留其他配置。

网络不可用时，可从受信任的物理 COM 口以 115200 波特率执行 `ble-status`、`ble-enable`、`ble-disable`。

旧开发目录如果已有 1.1.1 或更早版本的 `sdkconfig.esp32s3`，编译前先将其移到 `artifacts/` 备份，让 PlatformIO 从 `sdkconfig.defaults` 重新生成。保留原签名密钥。详见[蓝牙验证记录](BLE_VALIDATION.md)。

### 1.0.7 采样率协商与原始音频直传

新客户端在音频认证中声明 `receiveSampleRates`，例如 `[8000,16000,24000,32000,44100,48000,96000]`。
ESP32 优先选双方支持的原始输入采样率，并在 `agentInfo.sampleRate` 中返回最终接收格式；
`sourceSampleRate` 为原始采样率，`outputSampleRate` 为客户端发送方向的格式，`frameDurationMs` 为帧时长。
当前 K1 原始 8 kHz 直接转成 PCM16，不插值；网络每 20 ms 发送 160 样本，帧长 328 字节，
音频净负载由 96,000 B/s 降为 16,000 B/s。频谱上限为 4 kHz，WAV 文件头和实时解码使用协商采样率。

网页、桌面和原生 App 按各自播放器支持范围声明接收能力，支持多种常用采样率，并非仅支持 8 kHz。
Android 原生引擎按实际采样率创建 AudioTrack，频谱、录音和解码器保留原始 PCM。
小程序现有播放器仍只声明 48 kHz。USB 声卡仍受当前 UAC 驱动的 48 kHz 支持范围限制。
未声明能力的旧客户端保持 48 kHz；源采样率不在能力列表但包含 48 kHz 时兼容回退；
没有共同格式返回 `AUDIO_FORMAT_UNSUPPORTED`，不会擅自按错误采样率播放。

### 1.0.6 屏幕与音频并行转发

K5Viewer 位图按完整帧边界透传，不再把位图中的 `AB CD` 字节当作嵌套音频包；
启停音频时保留在途屏幕帧。串口接收改用 8 KiB 字节缓冲，避免屏幕突发刷新时
大量短 USB 包占满原来的 32 个队列槽位。

音频握手新增可选 `agentInfo.sourceSampleRate`。UV-K1 报告原始 8 kHz、传输 48 kHz，
客户端分别显示二者，并说明原始有效频率最高约 4 kHz；旧服务端仍显示其传输格式。
这不改变 cloudSat 的 PCM 格式，也不会把 8 kHz 音源变成真正的宽带音频。

### 1.0.5 升级与客户端兼容

旧版配置自动迁移当前生效内容，保留 Wi-Fi、静态 IP、管理员及原密钥，不再迁移未激活草稿。
新页面只列实际枚举设备；旧自动绑定在唯一匹配时显示为具体设备。标准 CDC 支持与 CH34x、AIOC、
UV-K1 并列；CP210x／FTDI 等仍需对应驱动，不把“已识别”当作“驱动支持”。

串口握手响应增加可选 `serialCapabilities`，报告控制线是否可用、是否只读及串口类型。
新版桌面／网页／App 客户端据此停止发送 UV-K1 控制线复位命令；旧客户端发送不允许的控制线命令
只收到 `warning/CONTROL_LINES_DISABLED`，不会因此断链。常规 cloudSat 服务未声明能力时保留旧行为。
只读拒绝会保留错误码供客户端停止无效重试。关闭认证的串口也支持直接二进制连接，音频仍使用
cloudSat 会话元数据握手，但无需密钥。

UV-K1 原始接收音频为 8 kHz；1.0.5 使用固定 48 kHz 网络格式，1.0.7 起可协商原始采样率直传。
有效原始音频带宽仍约 4 kHz。进入电台内置 KISS TNC 应用时需暂停普通 CAT 与 CDC 音频；
退出回频率主界面后重新连接，不能把这两种电台工作模式同时使用。

### 静态 IPv4（1.0.4 起）

登录管理页，打开“网络设置”，将“IP 分配方式”从“自动获取（DHCP）”切换为“静态 IP”，
填写 IPv4 地址、子网掩码、网关和首选 DNS，备用 DNS 可留空。切换时会以当前网络参数预填空白字段，
仍需确认地址未被其他设备占用。网关必须与本机地址不同且在同一子网，掩码须连续（/1～/30）。
同一 Wi-Fi 下，密码留空保留已保存密码；更换 Wi-Fi 时留空表示连接开放网络。

点击“连接并保存”后会暂停转发，成功后保存到本应用 NVS，断电重启仍生效。页面提示新的
`http://地址:18080/` 访问入口；改地址可能断开旧页面，此时需手动打开新地址。
切回 DHCP 后，可在路由器或 COM `network-status` 中查看新地址。旧版配置自动按 DHCP 读取。

地址格式错误不会修改配置；Wi-Fi 连接失败或 NVS 保存失败会恢复原来的地址分配方式、地址和 DNS。
连接成功仅表示 Wi-Fi 已连接且本机已有地址，不检查地址冲突、网关、DNS 或外网是否可达。
若填写了格式正确但不可访问的地址，通过 COM 输入 `setup-ap` 开启配置热点，再用 `setup-info`
查询热点入口和密码，连接热点后修改网络设置，无需清除配置。

`POST /api/network/apply` 的静态模式请求示例（仍需管理会话和 CSRF）：

```json
{
  "ssid": "你的 Wi-Fi 名称",
  "ipMode": "static",
  "ip": "192.168.10.113",
  "netmask": "255.255.255.0",
  "gateway": "192.168.10.1",
  "dns": "192.168.10.1",
  "dns2": ""
}
```

示例省略密码，仅在 SSID 与已保存网络相同时保留原密码；显式传入 `"password":""` 可清除密码。
`ipMode` 省略或为 `dhcp` 时自动获取地址，静态地址字段不参与生效。COM `network` 命令也接受这些字段。

本次板子背面 USB-OTG 供电焊盘已经用户确认并焊通，VBUS 实测 4.81 V。
该口只接外设，不再接电脑或充电器。其他板型不能直接套用这项焊接操作。

## 1.1.3 板载灯与恢复出厂

适用于 RGB 灯接 GPIO48、BOOT 键接 GPIO0 的 ESP32-S3 开发板。

| 状态 | RGB 提示 |
| --- | --- |
| 固件启动 | 白灯短亮一次 |
| 等待创建管理员密码 | 青灯双闪，每 2 秒一组 |
| 已设置管理密码，热点等待配网 | 黄灯慢闪，每 2 秒一次 |
| 连接或重连 Wi-Fi | 绿灯快闪，每秒 2 次 |
| Wi-Fi 已获得 IP，空闲 | 绿灯低亮常亮 |
| 蓝牙广播等待连接 | 每 4 秒蓝灯短闪一次，同时联网时在绿灯中插入蓝闪 |
| 音频或串口转发会话已建立 | Wi-Fi 转发绿灯呼吸，蓝牙转发蓝灯呼吸，周期 2 秒 |
| OTA 更新或新固件自检 | 紫灯慢闪 |
| 更新或恢复出厂失败 | 红灯连闪三次 |
| BOOT 按满 3 秒 | 红灯持续常亮，松手后执行恢复出厂 |

多个状态同时发生时，依次优先显示升级或自检、长按重置、错误、转发、联网状态。热点和已获得 IP 的 Wi-Fi 同时开启时显示联网状态。

正常运行后按住 **BOOT**，看到红灯常亮再松手。按住不足 3 秒松手即取消。升级和自检期间的按键会被忽略，结束后需松手并重新长按。RST/EN 仍用于硬件复位。

BOOT 长按和串口 `recover-config` 都会重启并清除管理员、Wi-Fi、蓝牙及设备配置，重新生成 cloudSat 密钥。当前固件、原始 NVS 和 VFS 保留。设备随后开放默认热点，青灯双闪，提示重新创建管理员密码。

## 声音和串口选择

- AIOC：UAC2、48 kHz、PCM16，输入输出可分别启停，CDC 串口可单独选择。
- 小米 Type-C 耳机：UAC1、48 kHz、双声道 PCM16；输入可选左右平均、左或右，输出复制单声道至左右。
- CH34x：使用 Espressif 官方 VCP 组件，支持本次 `1a86:7523` 转 485；不发送自动探测数据。
  该组件的 VCP 包装器按 VID/PID 打开设备，因此多个相同 VID/PID 的 CH34x 会明确拒绝激活，避免选错设备。
- 其他 USB 设备缓存描述符和拓扑；识别成功、驱动支持和资源足够分别显示。
  每个设备 EP0、Hub 通知端点以及选中接口的全部端点都计入预算，默认另留一个枚举通道。
  当前两级 Hub 加四个外设会耗尽八个 Host 通道，不能同时启用 AIOC，属于预期拒绝案例。
- Host FIFO 自定义为 RX 80、非周期 TX 16、周期 TX 96 个 32 位字；
  输入端点上限 312 字节、周期输出上限 384 字节、非周期输出上限 64 字节。
  耳机按自己的 UAC1 描述符和包长配置，不复用 AIOC 的时钟协议。

USB 操作由 USB 所属任务处理；网页读取缓存。切网、激活、升级和重启由单一后台任务协调。
密码校验在独立任务运行，避免阻塞承载音频的 HTTP/WebSocket 服务线程。

## 构建

### UV-K1 / UV-K5 V3 原生 CDC

1.0.3 增加 `36b7:ffff` 原生 CDC 支持。配置组选择声音输入 `uvk1`（或对应 USB 设备），
声音输出 `none`，串口选择同一设备或 `none`。音频与串口共用一个 CDC 接口；
UV-K1 的 DTR 随连接自动保持，不开放手动 DTR/RTS，波特率不改变原生 USB 数据速率。

`/media` 使用 cloudSat v2 单声道 PCM16LE 协议；电台原始音频为 8 kHz、
12 位 ADC，ESP32 去除直流后按协商结果直传，旧客户端保留 48 kHz 插值兼容。需要电台固件提供 CAT V3 和
`061B/061D/0620` CDC 推送协议。校验 CRC、样点位置、帧序号及固件错误计数；
检测到不连续或两秒无音频便断开网络音频会话，避免将缺失采样拼成连续录音。
此功能仅转发接收音频，不向电台发送声音或触发 PTT。

KISS 使用已认证的 `ws://设备地址:18080/serial/radio`，二进制内容原样透传。
发送需要关闭配置组串口的“只读”；这里提供的是 cloudSat WebSocket 串口协议，
不是免认证的原始 TCP 服务。电台运行 KISS TNC 应用时，不打开 `/media` 或发送 CAT 探测；
退出该应用并回到正常频率界面后，再启动 CDC 接收音频。

```sh
# 需要已授权配置好的 local.json 和 private/test-login.json
.venv/bin/python scripts/uvk1_probe.py --configure --mode cat --seconds 4
.venv/bin/python scripts/uvk1_probe.py --mode audio --seconds 30
# 电台先进入 KISS TNC；看到 CONNECTED kiss 后按电台数字键 2（无射频测试帧）
.venv/bin/python scripts/uvk1_probe.py --mode kiss --seconds 120
# 同时验证网络到 USB 的 KISS 参数命令（仅恢复默认 P=63，不发送 AX.25 数据）
.venv/bin/python scripts/uvk1_probe.py --mode kiss --kiss-control --seconds 120
```

报告、接收到的 KISS 字节和音频 WAV 保存到被 Git 忽略的 `artifacts/`。
2026-12-08 在新电台固件上收到 39 字节 `>UV-K1 KISS TNC test` 本地测试帧；下发 4 字节默认 P 参数命令的 USB 写入完成，网络串口队列丢包为 0。
正常频率界面下，90 秒接收音频实测约 95.37 KB/s，CDC 和网络丢帧计数均为 0。
这些结果不包含模拟音质、精密采样时钟或射频发射验收。

电台升级模式 `36b7:0001 / K1 CPS` 只提供串口透传，不显示为声音输入。
串口重新声明端点时同步主机与电台的 USB DATA toggle，避免重连后的请求被当成重复包忽略。

### 通过 ESP32 安装电台固件

`scripts/uvk1_install.py` 复用相邻 UV-K1 固件仓库的封包和构建校验工具。
仅接受镜像、资源、ELF build ID 和 CRC 完全配套的开发构建目录；当前刷写流程已核实的电台启动器为 `7.02.02`。
电台先进入升级模式，配置组的串口选 `uvk1` 并关闭只读，然后运行：

```sh
.venv/bin/python scripts/uvk1_install.py --build-dir /绝对路径/配套构建目录 --verify-only
.venv/bin/python scripts/uvk1_install.py --build-dir /绝对路径/配套构建目录 --inspect
.venv/bin/python scripts/uvk1_install.py --build-dir /绝对路径/配套构建目录
# 内部镜像已安装、资源阶段中断时，仅恢复匹配资源：
.venv/bin/python scripts/uvk1_install.py --build-dir /绝对路径/配套构建目录 --assets-only
# 已安装完成后，只读验证镜像/资源身份、资源 CRC 和 CAT/音频能力：
.venv/bin/python scripts/uvk1_install.py --build-dir /绝对路径/配套构建目录 --verify-installed
.venv/bin/python -m unittest discover -s tests -p test_uvk1_install.py -v
```

逐页检查电台返回的会话标识、页号和状态，未确认不前进；资源只写对应资源区、最后提交有效头，随后校验 CRC。
资源安装前后只读比较校准区 SHA-256，不把 USB 写入完成作为安装成功。
电台的传统编程版本字符串可以仍为 `F4HWN v7.0.0`，定制协议能力由 `RHI3 ... CRV3V7` 和精确 build ID 核实。

### 构建和签名

```sh
cd /Users/liuyinglong/WebstormProjects/esp32Bridge
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt
npm --prefix ui ci
mkdir -p private
# 仅全新安装生成一次。已有设备升级必须保留原私钥，不能重新生成。
.venv/bin/python -m espsecure generate-signing-key --version 2 --scheme rsa3072 private/ota-signing-key.pem
chmod 600 private/ota-signing-key.pem
PLATFORMIO_CORE_DIR="$PWD/.platformio" .venv/bin/pio run
```

构建自动打包 Vue 单页、gzip 压缩并嵌入应用，不依赖 CDN 或网络资源。
使用本地 `ui` 的 Vite，主题样式位于 `ui/src/style.scss`，主题变量保存在本仓库的 `ui/src/v.scss`（迁移自 Star，保持原值）。正式升级文件为
`.pio/build/esp32s3/firmware.signed.bin`；`firmware.bin` 是未签名的中间产物，不能用于网页升级。
仓库和发布包已更名为 `esp32Bridge`；固件内部工程标识仍为 `cloudsat_aioc_validation`，用于兼容已有设备的签名 OTA 校验。
固定 PlatformIO espressif32 6.12.0，N16R8 使用 40 MHz 八线 PSRAM，仅供显式申请的缓冲使用。

采用 SDK RSA-3072 软件签名校验，升级信任锚取自运行镜像的签名；
不启用硬件 Secure Boot、Flash 加密或 eFuse 烧写。私钥、凭据、Flash 备份和设备日志均被 Git 忽略。
请另行妥善保留签名私钥和完整备份；丢失私钥后需走 COM 恢复流程。
1.0.3 增加 UV-K1 CDC 音频和串口支持，实测范围见 [UV-K1 验证记录](UVK1_VALIDATION.md)。历史 1.0.2 的 AIOC 网络长测存在丢弃，不能用本次 UV-K1 测试替代 AIOC 长时间稳定性验收。

## 网页烧录包

已有签名构建后运行 `.venv/bin/python scripts/package_firmware.py`，在 `artifacts/releases/`
生成带版本号的 ZIP。打包时校验 SDK 签名、应用版本、分区位置、空白数据区和 ZIP 完整性；
不连接硬件，不携带本机凭据、签名私钥或设备备份。包内包含中文说明和 SHA-256 校验清单。

- `factory-reset.bin`：完整 16 MiB 镜像，供电脑 Chrome/Edge 的
  [乐鑫网页烧录工具](https://espressif.github.io/esptool-js/) 使用。只添加此文件，地址 `0x0`，
  选择 DIO / 40 MHz / 16MB。它会覆盖全部 Flash，清除现有固件和所有配置、原数据。
- `ota.signed.bin`：设备管理页的签名 OTA 文件；正常升级保留配置，不能替代首次安装的完整镜像。

网页烧录包只完成离线校验，首次全量安装仍需实板验证。普通保留数据恢复继续使用下文的 COM 工具。

## 首次迁移与 COM 恢复

本次完整 16 MiB 备份已另存并校验，原先的局部备份仍保留。
迁移工具要求两份备份清单和校验值有效，检查 4 KiB 擦除边界、镜像签名和镜像是否过期。
它保留原 NVS `0x9000–0xefff` 和 VFS `0x200000–0x7fffff`，不整片擦除。

```sh
# 首次准备，每项只执行一次；已有备份会拒绝覆盖。
.venv/bin/python scripts/flash.py --backup --port /dev/cu.usbmodem5CF91101441
.venv/bin/python scripts/flash.py --backup-full --port /dev/cu.usbmodem5CF91101441
.venv/bin/python scripts/flash.py --migrate --port /dev/cu.usbmodem5CF91101441
# 已迁移设备通过 COM 恢复到 factory，保留管理配置与原始数据。
.venv/bin/python scripts/flash.py --select-factory --port /dev/cu.usbmodem5CF91101441
```

后续优先网页 OTA：流式写入非运行槽，检查芯片、布局、容量、校验和签名后切换。
两个 OTA 槽均为 2 MiB；页面资源与应用同镜像升级，普通 OTA 不更新分区表。
新镜像自检前处于维护状态，未确认便重启时由 SDK 回退上一有效镜像。

COM 命令：`status`、`usb-list`、`capture`、`duplex`、`stop`、`serial-config`、
`network-status`、`setup-info`、`setup-ap`、`preserve-check`、`help`。
`preserve-check` 只读计算原 NVS/VFS 的 SHA-256；`recover-config` 清除本应用配置及管理员信息并重启，
只在需要恢复管理访问时手动使用。BOOT 长按恢复出厂的接线与操作见上文“板载灯与恢复出厂”。

## 验证工具

```sh
sh scripts/check.sh
npm --prefix ui test
.venv/bin/python -m py_compile scripts/*.py tests/ui_mock.py
# 静态 IP 实板验收：使用当前租约测试，结束恢复原网络；可选 --ota 路径安装签名镜像。
.venv/bin/python scripts/static_network_probe.py --url http://设备地址:18080
# USB 枚举、CDC 参数和静音双向传输
.venv/bin/python scripts/probe.py --port /dev/cu.usbmodem5CF91101441 --reset
# 管理功能：先自行设置管理员密码，再填入私有 test-login.json
.venv/bin/python scripts/manage_probe.py --reject-images
# 1.0.5：保留配置 OTA、关闭认证的音频/CAT并发、桌面连接稳定性；测试后恢复原认证
.venv/bin/python scripts/single_device_probe.py --url http://设备地址:18080 --ota .pio/build/esp32s3/firmware.signed.bin
# 1.0.7：原始采样率、旧版回退、屏幕/音频/CAT 并发；仅查询，不触发射频
.venv/bin/python scripts/viewer_probe.py --url http://设备地址:18080
# AIOC 输入/输出选择、只读与 USB 串口写入；测试后恢复原配置
.venv/bin/python scripts/routes_probe.py
# 30 分钟双向静音音频及串口接收会话
.venv/bin/python scripts/soak.py --seconds 1800
# 八小时稳定性验收（需实际运行完成后检查报告）
.venv/bin/python scripts/soak.py --seconds 28800
```

`local.json` 保存测试用 Wi-Fi、设备 `deviceId`、`secret`、`ipAddress`，
`private/test-login.json` 仅保存测试用管理员密码，两者不得提交。
工具显式绕过常规代理；TUN 或透明代理仍需允许局域网直连。
报告在 `artifacts/`，不会把密码或私钥写入普通报告。

音频协议采用协商采样率、单声道 PCM16LE、20 ms/帧、8 字节 AB 音频头；旧客户端仍为 48 kHz、960 样本/帧。
数字静音传输不能代替模拟声音、真实电台串口、485 总线、电台 PTT 或机械断电验收。

## 管理 API

除 `/api/auth/status`、首次初始化/登录、首页和兼容 `/health` 外，管理 API 都需要服务端会话。
写入还要求同源与 `X-CSRF-Token`。会话为 HttpOnly、SameSite=Strict Cookie，30 分钟滑动过期。
密码使用带随机盐的 PBKDF2-HMAC-SHA256（100000 次）；cloudSat 密钥与管理密码独立。

| 接口 | 行为 |
| --- | --- |
| `GET /api/status` | 网络、会话、计数、资源、固件槽和 OTA 状态 |
| `GET /api/devices` | USB 缓存清单、拓扑和驱动能力 |
| `GET/PUT /api/config` | 脱敏读取 / 带修订号校验并立即应用；PUT 返回后台任务 ID |
| `POST /api/network/scan` | 扫描任务；传输中拒绝扫描 |
| `POST /api/network/apply` | 验证新网络，成功才保存 |
| `POST /api/network/setup` | 重新打开配置热点 |
| `POST /api/ota/prepare` | 校验大小并预留升级任务 |
| `POST /api/ota/upload?id=...` | 认证流式上传到备用槽 |
| `GET /api/jobs/{id}` | 任务状态、进度和脱敏结果 |
| `POST /api/jobs/{id}/cancel` | 取消尚未开始上传的预留任务 |
| `POST /api/system/reboot` | 释放转发资源后重启 |

管理和 cloudSat 当前服务于可信局域网，使用 HTTP/WS；没有 WSS、云台、SDR 或独立控制路径。

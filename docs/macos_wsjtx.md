# macOS 端接入 WSJT-X 跑 FT8 操作指南

本指南说明如何在 macOS 上使用零依赖原生桥接工具 [tools/ft817pp_bridge/main.swift](../tools/ft817pp_bridge/main.swift)，将 **ft817pp（ESP32-C3 BLE）** 无缝接入 **WSJT-X** 进行 FT8 收发。

---

## 1. 安装虚拟声卡（仅需一次）

在终端安装开源免费虚拟声卡 **BlackHole 2ch**（无需重启，重启 `coreaudiod` 立即生效）：

```bash
brew install blackhole-2ch
sudo killall -9 coreaudiod
```

安装完成后运行以下命令确认 `BlackHole 2ch` 已出现（`In=2ch Out=2ch`）：

```bash
./tools/ft817pp_bridge/ft817pp_bridge --list-audio
```

---

## 2. 编译与启动 macOS 桥接程序

```bash
bash tools/ft817pp_bridge/build.sh
./tools/ft817pp_bridge/ft817pp_bridge --monitor
```

说明：
- 默认自动匹配 `BlackHole 2ch`（**单声卡左右分道零回环**：`Left` = 电台 RX 进 WSJT-X，`Right` = WSJT-X TX 进电台）。
- 默认使用 **16-bit 无损 PCM（`--codec pcm16`）**，保证 -24 dB 弱信号 FT8 / -30 dB WSPR 解码灵敏度。
- 如跑 **WSPR 发射**（单帧 110.6 秒），启动时加上 **`--ptt-tot 130`**（可配 `5~180s`，会自动同步写入 ESP32 NVS；FT8 用默认 `30s` 即可）。
- 自动创建固定虚拟串口 **`/tmp/ft817pp_cat`** 供 WSJT-X 连接。
- 加上 `--monitor` 可同时在 Mac 扬声器监听收到的 FT8 音调（不影响虚拟声卡通路）。
- 如需查看每条 CAT 指令可加 `--verbose-cat`；按 `Ctrl+C` 自动释放硬件 PTT 并清理虚拟串口。

---

## 3. FT-817 电台端设置

1. 接回 FT-817 ACC（CAT）与 DATA（音频 + PTT）线缆，确认已接好谐振天线或假负载。
2. 确认电台菜单：
   - **Menu `#14 CAT RATE`**: `9600`（与 ESP32 默认/NVS 一致，或按需切换）
   - **Menu `#26 DIG MODE`**: **`USER-U`**（FT8 固定使用上边带 USB，DATA 口音频输入）
   - **Menu `#25 DIG MIC`**: 默认 `50`（发射时配合 WSJT-X 右侧 `Pwr` 滑块调节，使 FT-817 **ALC 表刚起格或 0–1 格**，切勿过调制！）
3. 电台切到 **`DIG`** 模式（或由 WSJT-X 自动通过 CAT 切换），频率如 20m `14.074 MHz` / 40m `7.074 MHz` / 15m `21.074 MHz` / 10m `28.074 MHz` / 2m `144.174 MHz`（测试假负载可用）。

---

## 4. WSJT-X 配置（仅需设置一次）

打开 `/Applications/wsjtx.app` → **Settings (⌘,)**：

### 4.1 Radio（电台控制与硬件 PTT 安全联动）
- **Rig**: `Yaesu FT-817`
- **Serial Port**: `/tmp/ft817pp_cat`（若下拉框未列出，直接手动输入 `/tmp/ft817pp_cat`）
- **Baud Rate**: `9600`
- **Data Bits**: `Eight` | **Stop Bits**: `Two` | **Handshake**: `None`
- **PTT Method**: **`CAT`**（`ft817pp_bridge` 会自动拦截 `0x08/0x88` 转为 ESP32 **硬件 D4 DATA PTT**，同时享有 30s 硬超时与 BLE 断连毫秒级急停保护！）
- **Mode**: `Data/Pkt`（或 `USB`）
- **Split Operation**: `Fake It`（推荐，保证 FT8 发射音调始终处于 1500–2000Hz 滤波器最平坦区间）
- 点击 **Test CAT** 变绿即表示无线 CAT 打通；点击 **Test PTT** 变红即触发电台硬件 PTT 发射。

### 4.2 Audio（单 BlackHole 2ch 左右分道，零回环）
- **Input**: `BlackHole 2ch` — 通道选 **`Left`**（接收来自电台的音频）
- **Output**: `BlackHole 2ch` — 通道选 **`Right`**（发射音频送往电台）

> 提示：macOS 需保证系统时间精确（系统设置 → 通用 → 日期与时间 → 自动设置），FT8 要求时钟误差 `< 1.0 s`。

---

## 5. 终端实时仪表盘解读

运行期间每 2 秒输出一行状态：

```text
[LIVE] BLE=2M/MTU247/30ms PTT=OFF | RX: 8022.4Hz buf=60ms pk=-18dB gaps=0(esp=0) | TX: pk=-99dB pkts=0 espBuf=0ms underrun=0 | CAT: tx=25B rx=25B
```

- `RX: 8022.4Hz buf=60ms`：自适应三次样条重采样器已自动锁定 ESP32 实际 ADC 晶振频率，消除频率偏移与长时间缓冲滑移。
- `pk=-18dB`：RX 峰值电平；理想 FT8 接收在 WSJT-X 左下角绿条 **30–60 dB** 区间（若偏低可用 `--rx-gain 2` 提高）。
- `TX: pk=-6dB`：发射时观察 WSJT-X 右下角 `Pwr` 滑块与电台 ALC 表，调至无削顶且 ALC 刚起格。

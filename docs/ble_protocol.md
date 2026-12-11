# ft817pp BLE GATT 协议规范（v1）

本文档定义 **Seeed Studio XIAO ESP32-C3** 与上位机（macOS / iOS `CoreBluetooth` 等 BLE 5.0 客户端）之间的自定义 GATT 服务、音频分包格式、CAT 透传通道与硬件 PTT 安全控制协议。代码常量集中定义在 [include/ble_protocol.h](../include/ble_protocol.h)。

---

## 1. GAP 广播与连接参数（Apple CoreBluetooth 兼容）

| 参数 | 设定值 | 说明 |
|---|---|---|
| 设备名（Scan Response） | `ft817pp` | 完整本地名称置于 Scan Response |
| 主广播包内容 | Flags + 128-bit Primary Service UUID | 总长 21B ≤ 31B，支持 iOS `scanForPeripherals(withServices:)` 前/后台发现 |
| 首选 ATT MTU | `247`（底线兼容 `185`） | `MTU ≥ 247` 自动打包 15ms 帧（244B，66.7 pkt/s）；`MTU 185–246` 自动回落 10ms 帧（164B） |
| 连接间隔请求 | `15 ms`（`12 × 1.25ms`，`Min = Max = 15ms`） | 遵守 Apple Accessory Design Guidelines（支持 `Min=Max=15ms`），显著降低每间隔包数与抖动 |
| Peripheral Latency | `0` | 最小化音频与 CAT 往返延迟 |
| Supervision Timeout | `4000 ms`（`400 × 10ms`） | 符合 Apple 建议 2–6s；超时断链立即自动关断 PTT |
| BLE 5.0 增强 | 建链后外设主动请求 **2M PHY** + **DLE (251B / 2120µs)** | iOS CoreBluetooth 无公开切 PHY API，需外设主动发起 |

---

## 2. GATT 服务与特征值

**主服务 UUID (`FT817PP_SVC`)**: `F7817000-8170-4A3B-9C2D-465438313700`

| 特征名称 | UUID | 属性 | 方向 | 说明 |
|---|---|---|---|---|
| `AUDIO_RX` | `F7817001-8170-4A3B-9C2D-465438313700` | `Notify` | ESP32 → 主机 | 8kHz 3kHz 带宽接收音频流（默认 10ms PCM16 = 164B） |
| `AUDIO_TX` | `F7817002-8170-4A3B-9C2D-465438313700` | `Write Without Response`, `Write` | 主机 → ESP32 | 8kHz 发射音频流（推荐 `WriteWithoutResponse`） |
| `CAT_TX` | `F7817003-8170-4A3B-9C2D-465438313700` | `Write`, `Write Without Response` | 主机 → ESP32 | 原始 FT-817 CAT 指令字节流（典型 5 字节/指令） |
| `CAT_RX` | `F7817004-8170-4A3B-9C2D-465438313700` | `Notify` | ESP32 → 主机 | FT-817 UART1 应答原始字节流（15ms 合并帧） |
| `CTRL_STATUS` | `F7817005-8170-4A3B-9C2D-465438313700` | `Read`, `Write`, `Notify` | 双向 | 硬件 PTT 控制、CAT 波特率、音频增益与链路状态遥测 |
| `OTA_CTRL` | `F7817006-8170-4A3B-9C2D-465438313700` | `Read`, `Write`, `Notify` | 双向 | BLE OTA 固件升级控制指令、窗口 ACK 与防变砖状态遥测（24B） |
| `OTA_DATA` | `F7817007-8170-4A3B-9C2D-465438313700` | `Write Without Response`, `Write` | 主机 → ESP32 | 固件分片数据流（`[offset(u32 LE), payload(1..240B)]`） |

> 注：处于独立不可变 `factory` BLE 救砖 Bootloader 时，广播名为 `ft817pp-boot`，主服务 UUID 保持一致，仅暴露 `OTA_CTRL` 与 `OTA_DATA` 两个特征。

---

## 3. 音频帧格式（`AUDIO_RX` & `AUDIO_TX`）

所有数值均采用 **小端序（Little-Endian）**。

```
Offset  Size   Field
0       2B     seq      uint16  单调递增帧序号（用于检测丢包与抖动统计）
2       1B     codec    uint8   0x00 = PCM16LE @ 8kHz mono；0x01 = 帧独立 4-bit IMA-ADPCM @ 8kHz mono
3       1B     flags    uint8   方向相关标志位
4       N B    payload  bytes   音频负载（见下）
```

- **PCM16LE (`codec = 0x00`)**：`2 × S` 字节有符号 16-bit 小端采样；`MTU ≥ 247` 时默认 `S = 120`（15ms = 244B，66.7 pkt/s），`MTU 185–246` 自动回落 `S = 80`（10ms = 164B）。适用于半双工弱信号数字模式（FT8/JS8Call 等，实测半双工 RX/TX 均为 0 丢包/0 欠载）。
- **帧独立 4-bit IMA-ADPCM (`codec = 0x01`)**：`[int16_t initSample(LE), uint8_t stepIndex(0..88), uint8_t sampleCount]`（4B 块头）+ 打包 4-bit nibble（低 4 位在前）。默认 `S = 160`（20ms = 84B + 4B 帧头 = **88B**，50 pkt/s = **4.4 KB/s**），单帧自包含不扩散丢包，适用于全双工环回、SSB 语音及弱信号/iOS 后台 30ms 间隔抗抖动。

### 3.1 `AUDIO_RX` flags（ESP32 → 主机）
- `bit 0` (`0x01`): `ADC_OVERFLOW` — 上一帧至今出现过 ADC DMA 缓冲溢出。
- `bit 1` (`0x02`): `CLIPPED` — 本帧有采样达到 ±32767 削顶。

### 3.2 `AUDIO_TX` flags（主机 → ESP32）
- `bit 0` (`0x01`): `AUTO_PTT` — 随 TX 音频流自动触发并维持硬件 PTT（主机停流超过 250ms 自动拉低 PTT）。
- `bit 1` (`0x02`): `END_OF_TX` — 指示本包为发射末尾，TX 抖动缓冲播空后立即关闭自动 PTT 并静音 PWM。

### 3.3 吞吐与抖动缓冲设计
- **基带参数**：8kHz 16-bit 单声道无损 PCM（满足 ≤3kHz 语音及 FT8/SSTV/APRS/JS8Call 弱信号解调）。
- **单向码率**：`164 B × 100 pkt/s = 16.4 KB/s`（`131.2 kbps`），双向同时全双工仅 `32.8 KB/s`（2M PHY 有效吞吐 >150 KB/s，余量充足）。
- **TX 抖动缓冲**：设备端静态 SPSC 环形缓冲 2048 采样（256ms），默认预缓冲 60ms（480 采样）后启动 40kHz 5× 线性插值 + 一阶 Σ-Δ LEDC PWM 输出，平滑吸收 15–30ms BLE 连接间隔抖动；欠载时平滑回到中点静音（无爆音）。

---

## 4. CAT 透传通道（`CAT_TX` & `CAT_RX`）

- `CAT_TX` 写入 1–64 字节原始 FT-817 CAT 指令（不强制校验固定应答长度，兼容无应答/1 字节 ACK/5 字节频率读取指令）。
- `CAT_RX` 异步推送 UART1 收到的字节：收满 16 字节或字节间隔超过 **15ms** 即发送一次 `Notify`，使 5 字节 `0x03` 频率读取应答尽量合为一包送达。

---

## 5. 控制与状态通道（`CTRL_STATUS`）

### 5.1 下行控制指令（Write）

| Opcode | 名称 | 载荷格式 | 说明 |
|---|---|---|---|
| `0x01` | `CMD_SET_PTT` | `[0x01, enable(0/1), timeout_lo, timeout_hi]` | 手动控制硬件 PTT；受当前 NVS 配置的硬 TOT 上限约束；`enable=0` 立即关闭 PTT 并静音 PWM |
| `0x02` | `CMD_SET_CAT_BAUD` | `[0x02, baud_code]` | `0=4800`, `1=9600`, `2=38400`, `0xFF=自动探测`；设置成功后持久化至 NVS |
| `0x03` | `CMD_SET_AUDIO_CFG` | `[0x03, rx_gain(1..8), tx_gain_pct(0..100), codec(0/1)]` | 动态调整 RX 数字增益、TX 调制幅度与音频编码 |
| `0x04` | `CMD_REQUEST_STATUS` | `[0x04]` | 立即推送最新 `StatusPacket` |
| `0x05` | `CMD_PTT_KEEPALIVE` | `[0x05, timeout_lo, timeout_hi]` | 续期手动 PTT（仍受绝对硬超时看门狗约束） |
| `0x06` | `CMD_SET_PTT_TOT` | `[0x06, tot_sec_lo, tot_sec_hi]` | 动态配置硬件 PTT 绝对硬超时秒数（`5..180s`，默认 `30s`，WSPR 建议 `130s`，持久化至 NVS） |

### 5.2 上行状态遥测（Read / Notify，20 字节小端）

```
Offset  Size   Field
0       1B     version             uint8   协议版本 (=1)
1       1B     stateFlags          uint8   bit0=PTT, bit1=RX_STREAM, bit2=TX_PLAY, bit3=AUTO_PTT, bit4=TOT_TRIPPED, bit5=BLE_CONN
2       1B     txPhy               uint8   1=1M, 2=2M, 3=Coded
3       1B     rxPhy               uint8   1=1M, 2=2M, 3=Coded
4       2B     mtu                 uint16  当前协商 ATT MTU
6       2B     connIntervalUnits   uint16  连接间隔 (×1.25ms)
8       4B     catBaud             uint32  当前 CAT 波特率
12      1B     rxGain              uint8   RX 数字增益 (1..8)
13      1B     txGainPct           uint8   TX 幅度百分比 (0..100)
14      2B     txBufLevelMs        uint16  TX 抖动缓冲当前水位 (ms)
16      2B     rxDroppedFrames     uint16  RX 累计丢帧
18      2B     txUnderruns         uint16  TX 累计欠载次数
```

---

## 6. PTT 安全约束（硬性保障）

1. **BLE 断连急停**：任何原因触发 BLE Disconnect，固件立即执行 `PIN_PTT = LOW`、清空 TX 抖动缓冲、PWM 回归中点静音。
2. **TX 流断流自动关断**：启用 `AUTO_PTT` 时，若超过 **250ms** 未收到新 `AUDIO_TX` 包且缓冲已播空，自动释放 PTT。
3. **可配置绝对硬超时看门狗（TOT）**：无论手动 PTT、Keepalive 还是 `AUTO_PTT`，连续发射绝对时间超过当前 NVS 配置的 TOT 上限（默认 `30s`，可通过 `0x06` 指令或串口 `ptt tot` 在 `5~180s` 内配置，如 WSPR 设为 `130s`）即强制关断 PTT 并置位 `TOT_TRIPPED`。硬件 PTT 激活期间自动抑制 `AUDIO_RX` BLE 通知以保障半双工 16-bit 无损 PCM 零丢包发射。

---

## 7. BLE OTA 无线升级与防变砖救砖协议（`OTA_CTRL` / `OTA_DATA`）

针对模块封入 FT-817 机身内部、不便插线更新的场景，4MB Flash 采用 [partitions.csv](../partitions.csv) 的 **不可变 `factory` 救砖 Bootloader + 双区 `ota_0/ota_1` + 原生 `APP_ROLLBACK`** 方案：

- `factory` (`0x010000`, 896 KB)：极简独立 BLE DFU Bootloader（`ft817pp-boot`），永不被 OTA 覆盖，强制 `PIN_PTT = LOW`。
- `ota_0` (`0x0F0000`, 1536 KB) & `ota_1` (`0x270000`, 1536 KB)：双区主应用槽位。

### 7.1 `OTA_CTRL` 控制指令（Write）

| Opcode | 名称 | 载荷格式 | 说明 |
|---|---|---|---|
| `0x01` | `OTA_CMD_BEGIN` | `[0x01, total_size(u32 LE), sha256(32B)]` (37B) | 立即关断 PTT、暂停音频/CAT，打开非活动槽位开始接收 |
| `0x02` | `OTA_CMD_FINISH` | `[0x02]` | 校验整包长度、SHA-256 与 ESP32 镜像头，置位 `need_conf=1` 并切槽重启 |
| `0x03` | `OTA_CMD_ABORT` | `[0x03]` | 中止当前 OTA 会话并恢复正常音频/CAT |
| `0x04` | `OTA_CMD_CONFIRM` | `[0x04]` | 确认新固件有效（调用 `esp_ota_mark_app_valid_cancel_rollback()` 取消自动回滚） |
| `0x05` | `OTA_CMD_ENTER_BOOTLOADER` | `[0x05]` | 保存当前槽位并切入不可变 `factory` 救砖 Bootloader 重启 |
| `0x06` | `OTA_CMD_EXIT_BOOTLOADER` | `[0x06]` | 从 `factory` 退出返回上一个有效业务槽位 |
| `0x07` | `OTA_CMD_ROLLBACK` | `[0x07]` | 立即回滚到上一版有效固件（或兜底回 `factory`）并重启 |
| `0x08` | `OTA_CMD_QUERY` | `[0x08]` | 立即上报一次 `OtaStatusPacket` |

### 7.2 `OTA_DATA` 窗口流控与 `OtaStatusPacket`（24B）

- `OTA_DATA` 每包格式：`[offset(u32 LE), payload(1..240B)]`。主机按 `chunkWindowBytes`（`4096 B`，与 Flash 扇区对齐）发送一个窗口的 `Write Without Response`，等待 ESP32 写盘完成后通过 `OTA_CTRL` Notify 回传最新 `bytesReceived` 作为 ACK；若发生丢包（`ERR_OFFSET_MISMATCH`），主机回退至设备回报的 `bytesReceived` 重传该窗口。
- `OtaStatusPacket`（24 字节，小端）：
  `protoVer(1B) | runningSlot(1B: 0=factory,1=ota_0,2=ota_1) | otaState(1B) | flags(1B: bit0=PENDING_VERIFY, bit1=NEED_BLE_CONFIRM, bit2=IS_BOOTLOADER, bit3=HAS_VALID_APP) | lastError(1B) | confirmRemainSec(1B) | chunkWindowBytes(2B) | bytesReceived(4B) | totalBytes(4B) | maxSlotBytes(4B) | fwVersionCode(4B)`。

### 7.3 四重防变砖机制

1. **写非活动槽 + SHA-256 校验**：断连或断电不影响当前运行槽位。
2. **60 秒 BLE 重连确认 + 硬件级自动回滚**：覆盖 `verifyRollbackLater()`；BLE 新刷固件重启后处于 `PENDING_VERIFY`，若崩溃、死机或 60 秒内未收到 `OTA_CMD_CONFIRM`，二级 Bootloader 自动回滚到上一版正常固件。
3. **无按键连续 3 次快速开关机救砖**：主应用每次上电计数并在稳定运行 5 秒后清零；若连续 3 次在 5 秒内断电重启（或在裸板时上电拉低 `D9/GPIO9`），自动切入不可变 `factory` (`ft817pp-boot`)。
4. **`factory` 空闲 180 秒自动退出**：若误触发进 `factory` 且 3 分钟无 BLE 连接、Flash 中存在有效主应用，自动切回主应用恢复工作。

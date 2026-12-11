# AGENTS.md — ft817pp

本文件为 AI 编码代理（Agent）提供本项目的核心上下文与开发规范。开始任何任务前请先阅读本文件；修改代码时必须遵守其中的约定。

## 项目概述

**ft817pp** 是一个嵌入式业余无线电无线桥接项目：使用 **Seeed Studio XIAO ESP32-C3** 连接 **Yaesu FT-817**，**需要并且只需要通过 BLE 实时收发 3kHz 带宽音频与 CAT 控制信号**（含硬件 PTT 控制）。

系统目标（明确范围）：

- **BLE 实时双向音频（带宽 3kHz）**：
  - **RX 上行**：从 FT-817 DATA 口实时采集接收音频，经 BLE 推送至配套 **iPhone App（iOS CoreBluetooth）**（兼顾其他 BLE 客户端）。
  - **TX 下行**：从 iPhone App 经 BLE 实时接收发射音频流，经 PWM + 低通滤波输出至 FT-817 DATA 口。
  - 目标有效音频带宽 **≤3kHz**（适配 SSB 语音及各类客户端数字模式，如 iOS/PC 端运行的 FT8、APRS、SSTV、JS8Call 等）。
- **BLE CAT 控制与硬件 PTT**：
  - 经 BLE 实时透传/收发 FT-817 5 字节 CAT 指令及应答数据，实现频率、模式、状态读取等控制。
  - 经 BLE 控制硬件 PTT（或与 TX 音频流联动），并具备断连与超时保护。

> **范围边界（明确不做）**：不在设备端实现 APRS/FT8 等数字模式编解码，不启用 WiFi，不接 GPS，无本地屏幕/触摸 UI。所有上层应用与编解码均由配套 iPhone App 等 BLE 客户端负责；ESP32-C3 仅支持 BLE 5.0（无经典蓝牙 A2DP/HFP），通过自定义 GATT 服务与 iOS CoreBluetooth 通信（无需 MFi）。

## 硬件平台

> **当前固件目标板**：**Seeed Studio XIAO ESP32-C3**（仅使用 BLE，无 WiFi 需求，无板载屏幕与触摸）。本地 `doc/` 目录中的 Waveshare ESP32-S3-LCD-1.47B 资料为早期方案历史归档，**不再适用**，请勿引用其引脚或驱动配置。

| 部件 | 规格 / 说明 |
|---|---|
| 主控 | **ESP32-C3**（单核 32-bit RISC-V RV32IMC @160MHz，**无硬件 FPU**，使用 **BLE 5.0**，不启用 WiFi） |
| 存储 | **4MB Flash**、**400KB SRAM**（**无 PSRAM**） |
| 调试与烧录 | 板载 USB-C 接口走 ESP32-C3 内置 **USB Serial/JTAG**（GPIO18/19），不占用硬件 UART |
| 硬件串口 | `UART1` 经 GPIO 矩阵映射到 D2/D3 用于 FT-817 CAT；`UART0`（D6/D7）空闲预留 |
| 电台接口 | FT-817 ACC（CAT 4800 8N2，5 字节指令 + 应答/状态读回）+ FT-817 DATA（RX/TX 音频 + 硬件 PTT） |

### 引脚分配（Seeed Studio XIAO ESP32-C3，实板接线定稿）

完整外围电路原理图、电平参数与调试注意事项见 [docs/pinout.md](docs/pinout.md)。**代码与文档均以以下实际接线为准**（与初版参考原理图的丝印编号有调整）：

```c
// ===== 电台接口（FT-817，PCB v1.2 含 1200 + 9600bps）=====
#define PIN_AUDIO_ADC      2 // D0 (GPIO2,  ADC1_CH2) ← FT-817 DATA Pin 5 (1200bps DATA OUT)，经 AO3400A 放大 + RC 滤波
#define PIN_AUDIO_DAC      3 // D1 (GPIO3,  LEDC PWM) → FT-817 DATA Pin 1 (DATA IN)，经 4.7nF 宽带二阶低通 + 1/17 衰减
#define PIN_AUDIO_ADC_9600 4 // D2 (GPIO4,  ADC1_CH4) ← FT-817 DATA Pin 4 (9600bps DATA OUT)，经 AO3400A 放大(~2.6x→1.3Vpp) + RC 滤波
#define PIN_CAT_RX         5 // D3 (GPIO5,  UART1 RX) ← FT-817 ACC Pin 4 (CAT TXD)，经 10kΩ/20kΩ 分压 + 100pF 滤波
#define PIN_PTT            6 // D4 (GPIO6)            → FT-817 DATA Pin 3 (PTT)，经 AO3400A 低电平触发（高电平发射）
#define PIN_CAT_TX         7 // D5 (GPIO7,  UART1 TX) → FT-817 ACC Pin 5 (CAT RXD)，经 1kΩ + 220pF 边沿钝化（注：早期实板原型在 D2/GPIO4）

// ===== 预留引脚 =====
// D6  = GPIO21         空闲（默认 UART0 TX，备用串口日志）
// D7  = GPIO20         空闲（默认 UART0 RX，备用串口日志）
// D8  = GPIO8          空闲（Strapping Pin，慎用外部下拉）
// D9  = GPIO9          空闲（Strapping Pin / BOOT 键，板载 10kΩ 上拉，拉低进下载模式）
// D10 = GPIO10         空闲（普通 GPIO）
// USB-C = GPIO18/19    内置 USB Serial/JTAG（烧录与日志口，勿作他用）
```

说明：

- **CAT 用 `UART1`**（PCB v1.2 通过 ESP32-C3 GPIO 矩阵映射到 `TX=GPIO7/D5`、`RX=GPIO5/D3`；早期未含 9600bps 原型板 `TX=GPIO4/D2`）。默认 4800 8N2（兼容 9600/38400 配置）；驱动层按字节流/5 字节帧透传并带超时处理，不假设每条写指令均有固定应答帧。
- **RX 音频输入（1200bps `D0 / GPIO2` + 9600bps `D2 / GPIO4`）**：双独立 `ADC1` 通道（12-bit DMA 连续采样）。1200bps 通道走 `Q1 AO3400A` 放大（~2.8×，静态 2.02V），32kHz 过采样抽取至 8kHz；9600bps 通道走 `Q3 AO3400A` 放大（`R20=470kΩ/R21=1MΩ, R22=3.3kΩ`，增益 ~2.6× 将 500mVpp 抬升至 ~1.3Vpp，静态 `~1.7V`，通带 `1.3Hz~14.5kHz`）接入 `D2/GPIO4`（非 Strapping Pin）。**⚠️ `GPIO2` 为 ESP32-C3 Strapping Pin**，需关注热复位时 `Q1` 静态电压（详见 `docs/pinout.md`）。
- **TX 音频输出（`D1 / GPIO3`）**：ESP32-C3 无内置 DAC，使用 LEDC PWM（8-bit @ 312.5kHz 载波 + 一阶 Σ-Δ 噪声整形）驱动外部两级 `2.2kΩ/4.7nF` 宽带低通 + `10kΩ/1kΩ`（1/17）衰减 + `4.7µF` 隔直，满幅输出约 `196 mVpp`（`5 Hz ~ 6 kHz` 平坦，同时支持 SSB/FT8 与 9600bps 调制，312.5kHz 载波抑制 `-49.4 dB`）。
- **硬件 PTT（`D4 / GPIO6`）**：高电平经 AO3400 拉低 FT-817 DATA Pin 3 触发发射；栅极有 `100kΩ` 下拉电阻，且 GPIO6 非 Strapping Pin，确保上电/复位期间不误触发发射。
- **供电与共地**：当前为外部 5V 测试模式（防倒灌二极管断开，USB-C 外部 5V → XIAO 5V，XIAO GND 共接 FT-817 DATA Pin 2 与 ACC Pin 3）；连接电脑 USB 调试时注意避免双路 5V 倒灌。

## 目录结构

```
ft817pp/
├── AGENTS.md               # 本文件
├── platformio.ini          # PlatformIO 构建配置（主应用 seeed_xiao_esp32c3 + 不可变救砖 bootloader_ble）
├── partitions.csv          # 4MB 自定义分区表（factory 896KB + ota_0 1536KB + ota_1 1536KB）
├── include/                # 公共头文件与引脚/协议/无锁缓冲/编解码
│   ├── pins.h              #   引脚与外设默认参数
│   ├── ft817_cat.h         #   FT-817 5 字节 CAT 协议常量与 BCD 解码
│   ├── ble_protocol.h      #   BLE GATT UUID、音频帧、控制/状态包与 BLE OTA 协议定义
│   ├── ring_buffer.h       #   静态无锁 SPSC 环形缓冲（ISR-safe）
│   └── ima_adpcm.h         #   帧独立定点 4-bit IMA-ADPCM 编解码
├── src/                    # 应用层代码
│   ├── main.cpp            #   主应用入口、BLE 桥接调度、OTA 集成与 USB CDC 诊断控制台
│   ├── bootloader_main.cpp #   不可变 factory 独立 BLE 救砖 Bootloader 入口（ft817pp-boot）
│   └── app/                # 业务桥接模块
│       ├── app_audio_bridge.*  # BLE ↔ ADC/PWM 实时音频流桥接（PCM16 / IMA-ADPCM 自适应分包）
│       ├── app_cat_bridge.*    # BLE ↔ FT-817 CAT 透传、NVS 波特率持久化与 PTT 安全看门狗
│       └── app_ota.*           # BLE OTA 引擎（4KB 窗口流控、SHA-256、60s 回滚看门狗与 3 次快开关机救砖）
├── drivers/                # 驱动层（与具体外设绑定的底层代码）
│   ├── drv_radio_ft817.*   #   FT-817 接口驱动（UART1 CAT 异步/同步收发与硬件 PTT 看门狗）
│   ├── drv_audio.*         #   音频采集（32kHz ADC1 DMA→8kHz FIR）与发射（40kHz 5x插值+Σ-Δ PWM）
│   └── drv_ble.*           #   ESP-IDF 原生 NimBLE 5.0 GATT 服务（支持主应用全特征与 factory 纯 OTA 模式）
├── test/                   # 主机端 C++17 单元测试（host_unit_test.cpp）
├── tools/                  # macOS 上位机工具
│   ├── ft817pp_bridge/     #   macOS 原生 BLE ↔ CoreAudio(BlackHole) + 虚拟串口 CAT 桥接工具（接入 WSJT-X/FT8）
│   └── ft817pp_ota/        #   macOS 原生 BLE 5.0 无线固件升级与救砖工具（ft817pp_ota）
├── hardware/               # 硬件设计文件
│   └── kicad/              #   ESP32-S3 v2.5 工程、XIAO ESP32-C3 v1.3 原理图、库与生成脚本
├── scripts/                # 烧录、测试与验证脚本
│   ├── flash_initial.sh    #   首次 USB-C 整机烧录（bootloader + partitions + otadata + factory + ota_0）
│   ├── ft817pp_ble.swift   #   macOS 原生 CoreBluetooth CLI 测试客户端（收发/环回/扫频/CAT/PTT安全）
│   └── record_rx_audio.py  #   USB CDC 串口音频采集与播放脚本
└── docs/                   # 设计文档、引脚表（pinout.md）、BLE 协议（ble_protocol.md）、WSJT-X 指南（macos_wsjtx.md）
```

`hardware/kicad/ft817pp.kicad_pro` 对应 ESP32-S3-MINI-1 + ES8311 v2.5 的原理图和 PCB。当前 XIAO ESP32-C3 固件对应的 v1.3 原理图是 `hardware/kicad/ft817pp2.kicad_sch`。`generate_kicad.py` 生成 XIAO 版本，会覆盖同目录的 `ft817pp.kicad_*` 文件，运行前先将脚本复制到单独的输出目录。

## 架构分层

系统采用清晰的分层架构，**依赖只能向下，禁止跨层/反向依赖**：

```
┌───────────────────────────────────────────────┐
│ 应用层  app_audio_bridge / app_cat_bridge     │
│         实时音频流调度、CAT 透传、PTT 安全策略 │
├───────────────────────────────────────────────┤
│ 服务层  无锁环形缓冲、配置存储(NVS)、日志      │
├───────────────────────────────────────────────┤
│ 驱动层  drv_radio_ft817 / drv_audio / drv_ble │
├───────────────────────────────────────────────┤
│ 平台层  ESP-IDF / Arduino-ESP32 + NimBLE      │
└───────────────────────────────────────────────┘
```

- 应用层之间通过明确接口或轻量队列/状态标志协作，不直接操纵底层硬件寄存器或 UART/ADC/LEDC。
- 驱动层只被服务层/应用层调用，驱动之间不互相依赖。
- 所有对 FT-817 的操作（CAT 与 PTT）必须经过 `drv_radio_ft817` 封装，应用层不得直接操作 UART 或 PTT GPIO。

## 开发环境与构建

- **构建系统**：PlatformIO（`platform = espressif32`，框架首选 **Arduino-ESP32** 或 **ESP-IDF**；BLE 协议栈优先 **NimBLE**，切换框架时更新本文件）。
- **目标板**：`board = seeed_xiao_esp32c3`（ESP32-C3，4MB Flash，400KB SRAM，无 PSRAM）；串口日志走内置 USB CDC（`ARDUINO_USB_MODE=1`、`ARDUINO_USB_CDC_ON_BOOT=1`）。
- 常用命令：

```bash
pio run                    # 编译
pio run -t upload          # 编译并烧录
pio device monitor         # 串口监视器（115200，USB CDC 日志口）
pio test -e esp32c3        # 运行测试
```

- 所有代码提交前必须能通过编译；新增功能应附带可在主机或目标上运行的单元测试（平台相关代码可用 mock/接口抽象）。

## 编码规范

- 语言：**C++17**。命名风格：类型 `PascalCase`，函数 `camelCase`，常量 `kPascalCase` 或 `UPPER_SNAKE`，文件名小写下划线（`app_audio_bridge.cpp`）。
- 头文件使用 `#pragma once`。
- 内存与算力：ESP32-C3 仅有 **400KB SRAM（无 PSRAM）且无硬件 FPU**；音频通道全程使用静态环形缓冲与定点数（`int16_t` / `int32_t`）滤波/编解码，严禁在音频热路径中动态分配堆内存或做浮点运算。
- 任务模型：FreeRTOS 任务命名清晰（如 `t_audio_rx`、`t_audio_tx`、`t_cat`），单核环境下合理设置任务优先级（音频 DMA/定时输出 > BLE 收发 > CAT/日志），音频流使用单生产者单消费者无锁环形缓冲，控制通道使用队列，禁止跨任务共享未加锁的可变状态。
- 日志：使用 `ESP_LOGx`（或封装），带模块 tag；禁止裸 `printf`，音频热路径中禁止打高频日志。
- 中断处理函数中禁止动态分配内存和调用非 ISR-safe API。
- BLE GATT UUID、分包帧格式、FT-817 CAT 协议常量定义在独立头文件中并同步文档化（`docs/`）。

## 关键约束与注意事项

1. **FT-817 硬件接口与电平**：FT-817 ACC 为 5V TTL、DATA PTT 为低电平触发，已通过外围电路完成分压/边沿钝化/MOS 驱动（详见 `docs/pinout.md`）；禁止取消外部保护直连。
2. **D0 (GPIO2) 启动电平约束**：`GPIO2` 为 ESP32-C3 Strapping Pin，复位采样时须为高电平；热复位/烧录阶段需关注 AO3400 静态漏极电压（详见 `docs/pinout.md`）。
3. **PTT 安全（最高优先级）**：任何发射（硬件 `PIN_PTT` 与 CAT PTT）路径必须具备 **硬超时看门狗（TOT）**；**BLE 断开连接、或 TX 音频流断流超时时，必须立即自动拉低 `PIN_PTT` 并停止 PWM 音频输出**；上电初始化先将 `PIN_PTT` 置 `LOW` 再设为输出。
4. **BLE 实时音频吞吐、延迟与 iPhone（iOS CoreBluetooth）兼容约束（3kHz 带宽）**：
   - **NimBLE 协议栈 + 主动参数协商**：建链后由 ESP32-C3 主动发起 **2M PHY** 请求（iOS CoreBluetooth 不开放切 PHY API，由外设发起，iPhone 8+ 自动接受）与 **Data Length Extension（DLE）**。
   - **遵守 Apple Accessory Design Guidelines**：连接间隔请求须满足 `Interval Min ≥ 15ms`（15ms 整数倍，如 `15ms–30ms`，`Supervision Timeout 2–6s`），**不得硬性依赖 7.5ms**。
   - **MTU 兼容 185 字节底线**：不写死 247 字节 MTU；按实协商 MTU（至少兼容 **185 字节 / 182 字节有效载荷**）控制单包大小（如 8kHz 16-bit PCM 取 10ms = 160B + 轻包头 ≤ 168B，确保单包直达不拆包）。
   - **音频采样与编码**：基带采样率 **8kHz**（满足 3kHz 有效带宽）：默认可用 **16-bit 无损 PCM**（128 kbps / 16 KB/s，适合弱信号 FT8 等数字模式），可选 **4-bit IMA-ADPCM**（32 kbps / 4 KB/s，抗 iOS 后台 30ms 间隔/弱信号抖动）。
   - **通道与缓冲**：音频特征使用 `Notify`（RX）与 `Write Without Response`（TX，对应 iOS `CBCharacteristicWriteWithoutResponse`），带序号与抖动缓冲（jitter buffer）防止欠载爆音；CAT 特征与 PTT 控制独立分通道，互不阻塞；广播包包含主服务 UUID，便于 iOS `CoreBluetooth` 扫描过滤与后台重连。
5. **仅启用 BLE（关闭 WiFi）**：禁用 WiFi 协议栈以最大限度保留 SRAM、避免射频共存抢占导致的音频抖动，同时降低便携供电功耗。
6. **Flash 空间与 BLE OTA 分区**：**4MB Flash** 采用自定义 [partitions.csv](partitions.csv)（移除未使用的 SPIFFS）：`factory`（896KB，不可变独立 BLE 救砖 Bootloader `ft817pp-boot`）+ `ota_0` / `ota_1`（各 1536KB 双区主应用）+ 原生 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 自动回滚（详见 [docs/ble_protocol.md](docs/ble_protocol.md)）。首次封机前通过 `scripts/flash_initial.sh` USB-C 一次性写入，后续通过 `tools/ft817pp_ota/ft817pp_ota` 纯无线升级。

## 代理工作约定（Agent Guidelines）

- 修改代码前先阅读相关驱动/应用文件，理解现有抽象，避免绕过驱动层直接操作外设。
- 新增外设或模块时：先在 `drivers/` 或 `src/app/` 建立文件，再更新本文件的目录结构与架构说明。
- 涉及引脚分配或 BLE GATT 协议的改动，必须同步更新 `docs/pinout.md` 或协议文档，并在代码中使用集中定义的宏/常量，禁止魔法数字。
- 不要在代码中提交敏感凭据；设备配置通过 NVS 存储。
- 提交信息使用祈使句、一行摘要 + 详细说明（如 `feat(ble): add 8kHz audio notify characteristic`）。
- 发现与本文件不符的实现时：以能让代码与文档一致为准，要么修正代码，要么更新本文件，不允许长期矛盾。

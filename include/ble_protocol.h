#pragma once

#include <cstddef>
#include <cstdint>

namespace ft817pp::ble {

// ============================================================================
// ft817pp BLE GATT Protocol v1
// 兼容 macOS / iOS CoreBluetooth（无需 MFi，符合 Apple Accessory Design Guidelines）
// ============================================================================

constexpr uint8_t     kProtocolVersion = 1;
constexpr uint32_t    kFirmwareVersion = 0x00010100;  // v1.1.0 (major.minor.patch << 8)
constexpr const char* kDeviceName      = "ft817pp";
constexpr const char* kBootDeviceName  = "ft817pp-boot";

// 128-bit UUID 字符串形式（供文档与主机端对齐）
// Base: F7817xxx-8170-4A3B-9C2D-465438313700 ("FT817\0" 尾缀)
constexpr const char* kServiceUuidStr      = "F7817000-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharAudioRxUuidStr  = "F7817001-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharAudioTxUuidStr  = "F7817002-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharCatTxUuidStr    = "F7817003-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharCatRxUuidStr    = "F7817004-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharCtrlStatUuidStr = "F7817005-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharOtaCtrlUuidStr  = "F7817006-8170-4A3B-9C2D-465438313700";
constexpr const char* kCharOtaDataUuidStr  = "F7817007-8170-4A3B-9C2D-465438313700";

// NimBLE 128-bit UUID 字节序（LSB-first）
// 对应 F781700x-8170-4A3B-9C2D-465438313700
#define FT817PP_UUID128_BYTES(id_byte)                                                     \
    0x00, 0x37, 0x31, 0x38, 0x54, 0x46, 0x2D, 0x9C, 0x3B, 0x4A, 0x70, 0x81, (id_byte),     \
        0x70, 0x81, 0xF7

constexpr uint8_t kUuidIdService  = 0x00;
constexpr uint8_t kUuidIdAudioRx  = 0x01;
constexpr uint8_t kUuidIdAudioTx  = 0x02;
constexpr uint8_t kUuidIdCatTx    = 0x03;
constexpr uint8_t kUuidIdCatRx    = 0x04;
constexpr uint8_t kUuidIdCtrlStat = 0x05;
constexpr uint8_t kUuidIdOtaCtrl  = 0x06;
constexpr uint8_t kUuidIdOtaData  = 0x07;

// ============================================================================
// 连接参数（遵守 Apple Accessory Design Guidelines）
// ============================================================================
constexpr uint16_t kPreferredMtu          = 247;  // 首选 MTU（实际按协商值适配，底线兼容 185B）
constexpr uint16_t kMinAudioMtu           = 167;  // 10ms PCM16 (164B) + 3B ATT header = 167B
constexpr uint16_t kConnItvlMinUnits      = 12;   // 12 * 1.25ms = 15.0 ms (Apple 允许 Min=Max=15ms)
constexpr uint16_t kConnItvlMaxUnits      = 12;   // 15.0 ms 降低音频抖动与每间隔包数
constexpr uint16_t kConnLatency           = 0;
constexpr uint16_t kSupervisionTimeout10m = 400;  // 400 * 10ms = 4.0 s (Apple 建议 2~6s)
constexpr uint16_t kDleTxOctets           = 251;
constexpr uint16_t kDleTxTimeUs           = 2120;

// ============================================================================
// 音频帧格式（AUDIO_RX Notify / AUDIO_TX Write Without Response）
// ============================================================================
constexpr uint8_t  kCodecPcm16Le          = 0x00;  // 8kHz 16-bit signed LE mono
constexpr uint8_t  kCodecImaAdpcm         = 0x01;  // 预留：8kHz 4-bit IMA-ADPCM

constexpr uint8_t  kRxFlagAdcOverflow     = (1U << 0);
constexpr uint8_t  kRxFlagClipped         = (1U << 1);

constexpr uint8_t  kTxFlagAutoPtt         = (1U << 0);  // 随 TX 音频流自动维持硬件 PTT
constexpr uint8_t  kTxFlagEndOfTx         = (1U << 1);  // 本包为发射尾包，播完立即释放自动 PTT

constexpr size_t   kAudioFrameSamples     = 80;    // 10ms @ 8kHz (MTU 185 底线兼容)
constexpr size_t   kAudioFrameSamplesHi   = 120;   // 15ms @ 8kHz (MTU >= 247 时 PCM16 使用)
constexpr size_t   kAudioAdpcmSamples     = 160;   // 20ms @ 8kHz IMA-ADPCM (84B + 4B = 88B, 50 pkt/s)
constexpr size_t   kAudioFrameHeaderBytes = 4;
constexpr size_t   kAudioFramePcmBytes    = kAudioFrameSamples * sizeof(int16_t);  // 160B
constexpr size_t   kAudioFrameTotalBytes  = kAudioFrameHeaderBytes + kAudioFramePcmBytes;  // 164B <= 182B
constexpr size_t   kAudioFrameMaxBytes    = kAudioFrameHeaderBytes + kAudioFrameSamplesHi * sizeof(int16_t);  // 244B <= 244B
constexpr size_t   kMaxAudioTxSamples     = 200;   // 单包最多接受 25ms（ADPCM 160 采样 / PCM16 120 采样）

struct __attribute__((packed)) AudioFrameHeader {
    uint16_t seq;
    uint8_t  codec;
    uint8_t  flags;
};
static_assert(sizeof(AudioFrameHeader) == kAudioFrameHeaderBytes, "AudioFrameHeader must be 4 bytes");

// ============================================================================
// CAT 透传参数（CAT_TX / CAT_RX）
// ============================================================================
constexpr size_t   kMaxCatPacketBytes     = 64;
constexpr uint32_t kCatRxCoalesceMs       = 15;  // UART 字节合并延迟，兼顾 5 字节帧整包上报与低延迟

// ============================================================================
// 控制指令与状态包（CTRL_STATUS）
// ============================================================================
enum CtrlOpcode : uint8_t {
    kCtrlCmdSetPtt         = 0x01,  // [0x01, enable(0/1), timeout_lo, timeout_hi]
    kCtrlCmdSetCatBaud     = 0x02,  // [0x02, baud_code: 0=4800, 1=9600, 2=38400, 0xFF=auto-probe]
    kCtrlCmdSetAudioCfg    = 0x03,  // [0x03, rx_gain(1..8), tx_gain_pct(0..100), codec(0=PCM16)]
    kCtrlCmdRequestStatus  = 0x04,  // [0x04] 立即触发一次 StatusPacket Notify
    kCtrlCmdPttKeepalive   = 0x05,  // [0x05, timeout_lo, timeout_hi] 续期手动 PTT（受硬 TOT 上限约束）
    kCtrlCmdSetPttTot      = 0x06,  // [0x06, tot_sec_lo, tot_sec_hi] 设置硬件 PTT TOT 上限 (5..180s，持久化至 NVS)
};

enum CatBaudCode : uint8_t {
    kBaudCode4800      = 0x00,
    kBaudCode9600      = 0x01,
    kBaudCode38400     = 0x02,
    kBaudCodeAutoProbe = 0xFF,
};

constexpr uint8_t kStateFlagPttActive     = (1U << 0);
constexpr uint8_t kStateFlagRxStreaming   = (1U << 1);
constexpr uint8_t kStateFlagTxPlaying     = (1U << 2);
constexpr uint8_t kStateFlagAutoPttActive = (1U << 3);
constexpr uint8_t kStateFlagTotTripped    = (1U << 4);
constexpr uint8_t kStateFlagBleConnected  = (1U << 5);

struct __attribute__((packed)) StatusPacket {
    uint8_t  version;
    uint8_t  stateFlags;
    uint8_t  txPhy;              // 1=1M, 2=2M, 3=Coded
    uint8_t  rxPhy;              // 1=1M, 2=2M, 3=Coded
    uint16_t mtu;                // 当前协商 ATT MTU
    uint16_t connIntervalUnits;  // 1.25ms 为单位（如 12 = 15.0ms）
    uint32_t catBaud;            // 当前 FT-817 UART1 波特率
    uint8_t  rxGain;             // RX 数字增益 (1..8)
    uint8_t  txGainPct;          // TX 音频幅度百分比 (0..100)
    uint16_t txBufLevelMs;       // 当前 TX 抖动缓冲水位 (ms)
    uint16_t rxDroppedFrames;    // RX 音频丢帧累计
    uint16_t txUnderruns;        // TX 抖动缓冲欠载累计
};
static_assert(sizeof(StatusPacket) == 20, "StatusPacket must be 20 bytes");

// ============================================================================
// BLE OTA 固件更新协议（OTA_CTRL / OTA_DATA，兼容应用内更新与独立 factory 救砖）
// ============================================================================
constexpr uint8_t  kOtaProtocolVersion  = 1;
constexpr uint16_t kOtaWindowBytes      = 4096;  // 4KB 扇区对齐窗口流控（避免擦写阻塞 NimBLE）
constexpr size_t   kOtaDataHeaderBytes  = 4;     // u32 LE offset
constexpr size_t   kOtaSha256Bytes      = 32;
constexpr uint32_t kOtaConfirmTimeoutS  = 60;    // 新固件 BLE 重连确认超时（超时自动回滚）
constexpr uint32_t kOtaBootIdleExitS    = 180;   // factory 救砖模式无人连接自动退出回主应用
constexpr uint32_t kOtaRescueWindowMs   = 5000;  // 上电 5 秒内断电计入快速开关机计数
constexpr uint8_t  kOtaRescueBootCount  = 3;     // 连续快速开关机 3 次强制进 factory 救砖

enum OtaCmd : uint8_t {
    kOtaCmdBegin           = 0x01,  // [0x01, total_size(u32 LE), sha256(32B)] -> 37 bytes
    kOtaCmdFinish          = 0x02,  // [0x02] 校验 SHA-256 + 切换启动槽 + 重启
    kOtaCmdAbort           = 0x03,  // [0x03] 中止当前传输并恢复正常业务
    kOtaCmdConfirm         = 0x04,  // [0x04] 确认新固件有效（取消自动回滚）
    kOtaCmdEnterBootloader = 0x05,  // [0x05] 切换至不可变 factory BLE 救砖 Bootloader 并重启
    kOtaCmdExitBootloader  = 0x06,  // [0x06] 从 factory 返回上一个有效业务槽位并重启
    kOtaCmdRollback        = 0x07,  // [0x07] 立即回滚至上一版固件并重启
    kOtaCmdQuery           = 0x08,  // [0x08] 立即上报一次 OtaStatusPacket Notify
};

enum OtaSlot : uint8_t {
    kOtaSlotFactory = 0,
    kOtaSlotOta0    = 1,
    kOtaSlotOta1    = 2,
    kOtaSlotUnknown = 0xFF,
};

enum OtaState : uint8_t {
    kOtaStateIdle        = 0,
    kOtaStateReceiving   = 1,
    kOtaStateVerifying   = 2,
    kOtaStateReadyReboot = 3,
    kOtaStateError       = 4,
};

enum OtaError : uint8_t {
    kOtaErrNone           = 0,
    kOtaErrInvalidParam   = 1,
    kOtaErrInvalidState   = 2,
    kOtaErrNoPartition    = 3,
    kOtaErrImageTooLarge  = 4,
    kOtaErrBadMagic       = 5,
    kOtaErrOffsetMismatch = 6,
    kOtaErrFlashWrite     = 7,
    kOtaErrSizeMismatch   = 8,
    kOtaErrSha256Mismatch = 9,
    kOtaErrImageVerify    = 10,
    kOtaErrSetBoot        = 11,
    kOtaErrNoRollback     = 12,
    kOtaErrBusy           = 13,
};

constexpr uint8_t kOtaFlagPendingVerify  = (1U << 0);  // 当前运行槽处于 ESP_OTA_IMG_PENDING_VERIFY
constexpr uint8_t kOtaFlagNeedBleConfirm = (1U << 1);  // 等待上位机发送 OTA_CMD_CONFIRM
constexpr uint8_t kOtaFlagIsBootloader   = (1U << 2);  // 当前运行的是独立 factory 救砖 Bootloader
constexpr uint8_t kOtaFlagHasValidApp    = (1U << 3);  // Flash 中存在可返回的业务 App 槽位

struct __attribute__((packed)) OtaStatusPacket {
    uint8_t  protoVer;          // kOtaProtocolVersion (1)
    uint8_t  runningSlot;       // OtaSlot (0=factory, 1=ota_0, 2=ota_1)
    uint8_t  otaState;          // OtaState
    uint8_t  flags;             // kOtaFlag*
    uint8_t  lastError;         // OtaError
    uint8_t  confirmRemainSec;  // 自动回滚倒计时剩余秒数（0 表示已确认或非待确认）
    uint16_t chunkWindowBytes;  // 窗口流控字节数（4096）
    uint32_t bytesReceived;     // 当前会话已可靠落盘字节数
    uint32_t totalBytes;        // 当前会话目标固件总大小
    uint32_t maxSlotBytes;      // 目标 OTA 槽位容量上限
    uint32_t fwVersionCode;     // 固件版本号
};
static_assert(sizeof(OtaStatusPacket) == 24, "OtaStatusPacket must be 24 bytes");

// 辅助函数（小端编码/解码）
inline uint16_t readLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline void writeLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}

inline uint32_t readLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline void writeLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

}  // namespace ft817pp::ble

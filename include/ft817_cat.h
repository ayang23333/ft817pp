#pragma once

#include <cstdint>

namespace ft817pp {

// Yaesu FT-817 CAT 协议常量（来源：FT-817 Operating Manual, CAT Operation）
// 每条下行指令固定 5 字节：[P1, P2, P3, P4, CMD]，串口配置 8N2（4800 / 9600 / 38400 bps）
namespace cat {

constexpr uint8_t kCmdLockOn       = 0x00;
constexpr uint8_t kCmdLockOff      = 0x80;
constexpr uint8_t kCmdPttOn        = 0x08;
constexpr uint8_t kCmdPttOff       = 0x88;
constexpr uint8_t kCmdSetFreq      = 0x01;
constexpr uint8_t kCmdSetMode      = 0x07;
constexpr uint8_t kCmdReadFreqMode = 0x03;  // 返回 5 字节：[BCD0..BCD3 (10Hz 步进), MODE]
constexpr uint8_t kCmdReadRxStatus = 0xE7;  // 返回 1 字节：bit7=SQL(1闭), bit3..0=S表
constexpr uint8_t kCmdReadTxStatus = 0xF7;  // 返回 1 字节：bit7=PTT(0发射/1接收), bit6=HiSWR, bit3..0=PO表

constexpr uint8_t kModeLsb = 0x00;
constexpr uint8_t kModeUsb = 0x01;
constexpr uint8_t kModeCw  = 0x02;
constexpr uint8_t kModeCwr = 0x03;
constexpr uint8_t kModeAm  = 0x04;
constexpr uint8_t kModeWfm = 0x06;
constexpr uint8_t kModeFm  = 0x08;
constexpr uint8_t kModeDig = 0x0A;
constexpr uint8_t kModePkt = 0x0C;

inline const char* modeToString(uint8_t rawMode) {
    const uint8_t base = rawMode & 0x7F;
    switch (base) {
        case kModeLsb: return "LSB";
        case kModeUsb: return "USB";
        case kModeCw:  return (rawMode & 0x80) ? "CW-N" : "CW";
        case kModeCwr: return (rawMode & 0x80) ? "CWR-N" : "CWR";
        case kModeAm:  return "AM";
        case kModeWfm: return "WFM";
        case kModeFm:  return (rawMode & 0x80) ? "FM-N" : "FM";
        case kModeDig: return "DIG";
        case kModePkt: return "PKT";
        default:       return "UNKNOWN";
    }
}

// 校验 4 字节 BCD 是否合法，并换算为 Hz（FT-817 分辨率 10 Hz）
inline bool decodeFreqBcd(const uint8_t bcd[4], uint32_t& outHz) {
    uint32_t value10Hz = 0;
    for (int i = 0; i < 4; ++i) {
        const uint8_t hi = (bcd[i] >> 4) & 0x0F;
        const uint8_t lo = bcd[i] & 0x0F;
        if (hi > 9 || lo > 9) {
            return false;
        }
        value10Hz = value10Hz * 100U + static_cast<uint32_t>(hi) * 10U + static_cast<uint32_t>(lo);
    }
    outHz = value10Hz * 10U;
    return true;
}

}  // namespace cat
}  // namespace ft817pp

#pragma once

#include <cstddef>
#include <cstdint>

#include "ft817_cat.h"
#include "pins.h"

namespace ft817pp {

struct FreqModeStatus {
    uint32_t freqHz = 0;
    uint8_t  rawMode = 0;
    uint8_t  rawBytes[5] = {};
};

struct RxStatus {
    bool    squelchClosed = false;
    bool    toneMatched   = false;
    uint8_t sMeter        = 0;
    uint8_t rawByte       = 0;
};

struct TxStatus {
    bool    txActive = false;
    bool    highSwr  = false;
    bool    splitOn  = false;
    uint8_t poMeter  = 0;
    uint8_t rawByte  = 0;
};

class DrvRadioFt817 {
public:
    void begin(uint32_t baud = kDefaultCatBaud);
    void setBaud(uint32_t baud);
    uint32_t baud() const { return baud_; }

    // 硬件 PTT 控制（带可配置硬超时看门狗，默认 30s，可配 5~180s）
    void     setHardTotMs(uint32_t totMs);
    uint32_t hardTotMs() const { return hardTotMs_; }
    void     setPtt(bool enable, uint32_t timeoutMs = 5000);
    // 续期已开启的 PTT（受自首次开启算起的绝对硬超时 kPttHardTimeoutMs 约束）
    bool refreshPttTimeout(uint32_t timeoutMs);
    bool isPttActive() const { return pttActive_; }
    bool wasTotTripped() const { return totTripped_; }
    void clearTotTripped() { totTripped_ = false; }
    uint32_t pttRemainingMs() const;

    // 主循环周期调用，执行 PTT 超时自动关断保护
    void tick();

    // 非阻塞 CAT 字节流收发（供 BLE CAT 透传使用）
    size_t writeCatBytes(const uint8_t* data, size_t len);
    size_t readCatBytes(uint8_t* buf, size_t maxLen);
    size_t availableCatBytes() const;
    void   flushCatRx();

    // 底层 5 字节 CAT 透传（返回实际读取到的应答字节数）
    size_t sendRawCat(const uint8_t cmd[5], uint8_t* resp, size_t expectedLen,
                      uint32_t timeoutMs = 250);

    // 只读诊断接口
    bool readFreqMode(FreqModeStatus& out);
    bool readRxStatus(RxStatus& out);
    bool readTxStatus(TxStatus& out);

    // 自动探测 FT-817 CAT 波特率（4800 / 9600 / 38400，只读 0x03）
    bool probeBaud(uint32_t& detectedBaud, FreqModeStatus& out);

private:
    uint32_t baud_         = kDefaultCatBaud;
    uint32_t hardTotMs_    = kPttHardTimeoutMs;
    bool     pttActive_    = false;
    bool     totTripped_   = false;
    uint32_t pttStartMs_   = 0;
    uint32_t pttExpireMs_  = 0;
    uint32_t pttHardEndMs_ = 0;
};

}  // namespace ft817pp

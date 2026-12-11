#include "drv_radio_ft817.h"

#include <Arduino.h>
#include <esp_log.h>

namespace ft817pp {

namespace {

constexpr const char* kTag = "drv_ft817";
HardwareSerial kCatSerial(1);  // UART1 映射到 D2(TX=GPIO4) / D3(RX=GPIO5)

}  // namespace

void DrvRadioFt817::begin(uint32_t baud) {
    // PTT 安全：先输出低电平再设为输出，避免上电瞬间误触发 AO3400
    digitalWrite(PIN_PTT, LOW);
    pinMode(PIN_PTT, OUTPUT);
    digitalWrite(PIN_PTT, LOW);
    pttActive_    = false;
    totTripped_   = false;
    pttStartMs_   = 0;
    pttExpireMs_  = 0;
    pttHardEndMs_ = 0;

    baud_ = baud;
    kCatSerial.begin(baud_, SERIAL_8N2, PIN_CAT_RX, PIN_CAT_TX);
    ESP_LOGI(kTag, "FT-817 init: UART1 TX=GPIO%d RX=GPIO%d @%lu 8N2, PTT=GPIO%d",
             PIN_CAT_TX, PIN_CAT_RX, static_cast<unsigned long>(baud_), PIN_PTT);
}

void DrvRadioFt817::setBaud(uint32_t baud) {
    if (baud == 0) {
        return;
    }
    baud_ = baud;
    kCatSerial.end();
    delay(20);
    kCatSerial.begin(baud_, SERIAL_8N2, PIN_CAT_RX, PIN_CAT_TX);
    ESP_LOGI(kTag, "CAT baud switched to %lu 8N2", static_cast<unsigned long>(baud_));
}

void DrvRadioFt817::setHardTotMs(uint32_t totMs) {
    constexpr uint32_t kMinMs = kMinPttTotSec * 1000U;
    constexpr uint32_t kMaxMs = kMaxPttTotSec * 1000U;
    if (totMs < kMinMs) totMs = kMinMs;
    if (totMs > kMaxMs) totMs = kMaxMs;
    hardTotMs_ = totMs;
    ESP_LOGI(kTag, "PTT hard TOT set to %lu ms", static_cast<unsigned long>(hardTotMs_));
}

void DrvRadioFt817::setPtt(bool enable, uint32_t timeoutMs) {
    if (!enable) {
        digitalWrite(PIN_PTT, LOW);
        if (pttActive_) {
            ESP_LOGI(kTag, "PTT OFF");
        }
        pttActive_    = false;
        pttStartMs_   = 0;
        pttExpireMs_  = 0;
        pttHardEndMs_ = 0;
        return;
    }

    if (timeoutMs == 0 || timeoutMs > hardTotMs_) {
        timeoutMs = hardTotMs_;
    }
    const uint32_t now = millis();
    if (!pttActive_) {
        pttStartMs_   = now;
        pttHardEndMs_ = now + hardTotMs_;
        totTripped_   = false;
        pttActive_    = true;
        digitalWrite(PIN_PTT, HIGH);
        ESP_LOGW(kTag, "PTT ON (timeout=%lu ms, hardTOT=%lu ms)",
                 static_cast<unsigned long>(timeoutMs),
                 static_cast<unsigned long>(hardTotMs_));
    }

    const uint32_t targetExpire = now + timeoutMs;
    // 软超时不得超过自首次发射算起的绝对硬超时
    const int32_t diffToHard = static_cast<int32_t>(pttHardEndMs_ - targetExpire);
    pttExpireMs_             = (diffToHard >= 0) ? targetExpire : pttHardEndMs_;
}

bool DrvRadioFt817::refreshPttTimeout(uint32_t timeoutMs) {
    if (!pttActive_) {
        return false;
    }
    if (timeoutMs == 0 || timeoutMs > hardTotMs_) {
        timeoutMs = hardTotMs_;
    }
    const uint32_t now = millis();
    if (static_cast<int32_t>(now - pttHardEndMs_) >= 0) {
        tick();
        return false;
    }
    const uint32_t targetExpire = now + timeoutMs;
    const int32_t  diffToHard   = static_cast<int32_t>(pttHardEndMs_ - targetExpire);
    pttExpireMs_                = (diffToHard >= 0) ? targetExpire : pttHardEndMs_;
    return true;
}

uint32_t DrvRadioFt817::pttRemainingMs() const {
    if (!pttActive_) {
        return 0;
    }
    const int32_t rem = static_cast<int32_t>(pttExpireMs_ - millis());
    return (rem > 0) ? static_cast<uint32_t>(rem) : 0;
}

void DrvRadioFt817::tick() {
    if (pttActive_) {
        const uint32_t now = millis();
        const bool     softExpired = static_cast<int32_t>(now - pttExpireMs_) >= 0;
        const bool     hardExpired = static_cast<int32_t>(now - pttHardEndMs_) >= 0;
        if (softExpired || hardExpired) {
            digitalWrite(PIN_PTT, LOW);
            const uint32_t elapsed = now - pttStartMs_;
            (void)elapsed;
            pttActive_             = false;
            pttStartMs_            = 0;
            pttExpireMs_           = 0;
            pttHardEndMs_          = 0;
            if (hardExpired) {
                totTripped_ = true;
            }
            ESP_LOGW(kTag, "PTT watchdog triggered (%s) after %lu ms — forced OFF",
                     hardExpired ? "HARD_TOT" : "TIMEOUT",
                     static_cast<unsigned long>(elapsed));
        }
    }
}

size_t DrvRadioFt817::writeCatBytes(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return 0;
    }
    return kCatSerial.write(data, len);
}

size_t DrvRadioFt817::readCatBytes(uint8_t* buf, size_t maxLen) {
    if (buf == nullptr || maxLen == 0) {
        return 0;
    }
    size_t n = 0;
    while (n < maxLen && kCatSerial.available() > 0) {
        const int b = kCatSerial.read();
        if (b < 0) {
            break;
        }
        buf[n++] = static_cast<uint8_t>(b);
    }
    return n;
}

size_t DrvRadioFt817::availableCatBytes() const {
    const int avail = kCatSerial.available();
    return (avail > 0) ? static_cast<size_t>(avail) : 0;
}

void DrvRadioFt817::flushCatRx() {
    while (kCatSerial.available() > 0) {
        (void)kCatSerial.read();
    }
}

size_t DrvRadioFt817::sendRawCat(const uint8_t cmd[5], uint8_t* resp, size_t expectedLen,
                                 uint32_t timeoutMs) {
    // 清空残留接收缓存
    while (kCatSerial.available() > 0) {
        (void)kCatSerial.read();
    }

    kCatSerial.write(cmd, 5);
    kCatSerial.flush();

    if (resp == nullptr || expectedLen == 0) {
        return 0;
    }

    size_t received = 0;
    const uint32_t startMs = millis();
    uint32_t lastByteMs = startMs;

    while (received < expectedLen) {
        if (kCatSerial.available() > 0) {
            resp[received++] = static_cast<uint8_t>(kCatSerial.read());
            lastByteMs = millis();
            continue;
        }
        const uint32_t now = millis();
        if (now - startMs >= timeoutMs) {
            break;
        }
        // 已收到部分字节且间隔超过 60ms，说明电台已发完
        if (received > 0 && (now - lastByteMs >= 60)) {
            break;
        }
        delay(1);
    }

    return received;
}

bool DrvRadioFt817::readFreqMode(FreqModeStatus& out) {
    const uint8_t cmd[5] = {0x00, 0x00, 0x00, 0x00, cat::kCmdReadFreqMode};
    uint8_t resp[5] = {};
    const size_t n = sendRawCat(cmd, resp, sizeof(resp), 300);
    if (n != 5) {
        return false;
    }
    uint32_t hz = 0;
    if (!cat::decodeFreqBcd(resp, hz)) {
        return false;
    }
    out.freqHz  = hz;
    out.rawMode = resp[4];
    for (int i = 0; i < 5; ++i) {
        out.rawBytes[i] = resp[i];
    }
    return true;
}

bool DrvRadioFt817::readRxStatus(RxStatus& out) {
    const uint8_t cmd[5] = {0x00, 0x00, 0x00, 0x00, cat::kCmdReadRxStatus};
    uint8_t b = 0;
    if (sendRawCat(cmd, &b, 1, 250) != 1) {
        return false;
    }
    out.rawByte       = b;
    out.squelchClosed = (b & 0x80) != 0;
    out.toneMatched   = (b & 0x40) == 0;
    out.sMeter        = b & 0x0F;
    return true;
}

bool DrvRadioFt817::readTxStatus(TxStatus& out) {
    const uint8_t cmd[5] = {0x00, 0x00, 0x00, 0x00, cat::kCmdReadTxStatus};
    uint8_t b = 0;
    if (sendRawCat(cmd, &b, 1, 250) != 1) {
        return false;
    }
    out.rawByte  = b;
    out.txActive = (b & 0x80) == 0;  // FT-817 0xF7 bit7=0 表示发射中
    out.highSwr  = (b & 0x40) != 0;
    out.splitOn  = (b & 0x20) == 0;
    out.poMeter  = b & 0x0F;
    return true;
}

bool DrvRadioFt817::probeBaud(uint32_t& detectedBaud, FreqModeStatus& out) {
    static constexpr uint32_t kCandidates[] = {4800, 9600, 38400};
    const uint32_t savedBaud = baud_;

    for (uint32_t candidate : kCandidates) {
        setBaud(candidate);
        // 等待 FT-817 内部 CAT 帧超时清零（避免上一个错误波特率的乱码残留在 5 字节状态机中）
        delay(350);
        if (readFreqMode(out)) {
            detectedBaud = candidate;
            return true;
        }
    }

    setBaud(savedBaud);
    return false;
}

}  // namespace ft817pp

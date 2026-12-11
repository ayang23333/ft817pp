#pragma once

#include <cstddef>
#include <cstdint>

namespace ft817pp {

struct RxAudioStats {
    int32_t  dcMeanMv           = 0;
    int32_t  minMv              = 0;
    int32_t  maxMv              = 0;
    int32_t  vppMv              = 0;
    int32_t  rmsMv              = 0;
    uint32_t estFreqHz          = 0;
    uint32_t sampleCount        = 0;
    uint32_t actualSampleRateHz = 0;
    uint32_t overflows          = 0;
};

struct RxRecordStats {
    int32_t  dcMeanMv   = 0;
    int32_t  rawMin     = 0;
    int32_t  rawMax     = 0;
    int32_t  pcmPeak    = 0;
    uint32_t samplesOut = 0;
    uint32_t overflows  = 0;
    uint32_t elapsedMs  = 0;
};

struct LoopbackResult {
    uint32_t freqHz             = 0;
    int32_t  dcMeanMv           = 0;
    int32_t  rawVppMv           = 0;
    int32_t  toneVppMv          = 0;  // 相干锁定测得的基波峰峰值（抗宽带噪声）
    uint32_t actualSampleRateHz = 0;
};

using AbortCheckFn     = bool (*)();
using PcmChunkCallback = void (*)(const int16_t* samples, size_t count);

// 实时 RX 音频流回调（每帧 80 采样 = 10ms @ 8kHz；flags: bit0=ADC溢出, bit1=削顶）
using RxStreamCallback = void (*)(const int16_t* samples, size_t count, uint8_t flags, void* ctx);

class DrvAudio {
public:
    static constexpr size_t kTxRingCapacitySamples = 2048;  // 256ms @ 8kHz

    bool begin();

    // TX PWM 输出回到中点静音（避免隔直电容充放电爆音）
    void setTxMidpoint();

    // ===== 实时全双工音频流接口（供 BLE 音频桥接使用）=====
    // 启动 32kHz ADC DMA + 31 阶 3kHz 低通 FIR 4x 抽取 → 8kHz 实时回调任务 (t_audio_rx)
    bool startRxStream(uint8_t digitalGain, RxStreamCallback cb, void* ctx);
    void stopRxStream();
    bool isRxStreamRunning() const;
    void setRxDigitalGain(uint8_t digitalGain);
    uint8_t rxDigitalGain() const;

    // 启动 40kHz 硬件定时 5x 线性插值 + 一阶 Σ-Δ LEDC PWM 实时发射流
    bool startTxStream(uint8_t gainPct = 80, uint16_t prefillMs = 40);
    void stopTxStream();
    bool isTxStreamRunning() const;
    bool isTxStreamPlaying() const;

    // 写入 8kHz 16-bit PCM 样本到 TX 抖动缓冲（返回实际写入采样数）
    size_t pushTxPcm8k(const int16_t* samples, size_t count);
    // 立即清空 TX 抖动缓冲并静音输出（PTT 关闭 / BLE 断连急停调用）
    void flushTxStream();
    void setTxGainPct(uint8_t gainPct);
    uint8_t txGainPct() const;
    uint16_t txBufferedMs() const;
    uint32_t txUnderrunCount() const;
    uint32_t rxOverflowCount() const;

    // ===== 串口硬件诊断接口（保留供调试使用，调用时会自动暂停实时流）=====
    bool sampleRxStats(uint32_t durationMs, RxAudioStats& out);
    bool recordRxPcm8k(uint32_t durationSec, uint8_t digitalGain,
                       PcmChunkCallback onChunk, RxRecordStats& outStats);
    bool playToneBlocking(uint32_t freqHz, uint8_t ampPct, uint32_t durationMs,
                          AbortCheckFn abortCheck = nullptr);
    bool startChirpLoop(uint32_t fStartHz, uint32_t fEndHz, uint32_t periodMs, uint8_t ampPct);
    void stopChirpLoop();
    bool isChirpRunning() const;
    bool runLoopbackTone(uint32_t freqHz, uint8_t ampPct, uint32_t measureMs,
                         LoopbackResult& out, AbortCheckFn abortCheck = nullptr);

private:
    bool    ensureTxTimerRunning();
    void    stopTxTimer();
    void    writePwmDuty(uint16_t duty);
    int32_t rawToMv(int32_t raw12) const;

    bool  initialized_ = false;
    void* caliHandle_  = nullptr;
};

}  // namespace ft817pp

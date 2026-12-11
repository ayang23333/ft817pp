#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "ima_adpcm.h"

namespace ft817pp {

class DrvAudio;
class DrvBle;

struct AudioBridgeStats {
    uint32_t rxFramesSent     = 0;
    uint32_t rxFramesDropped  = 0;
    uint32_t txPacketsRecv    = 0;
    uint32_t txSeqGaps        = 0;
    uint32_t txSamplesDropped = 0;
    uint32_t txUnderruns      = 0;
    uint16_t txBufferedMs     = 0;
    uint8_t  rxGain           = 1;
    uint8_t  txGainPct        = 80;
    bool     rxStreaming      = false;
    bool     txPlaying        = false;
};

class AppAudioBridge {
public:
    void begin(DrvAudio& audio, DrvBle& ble);

    // 主循环周期调用：协调 RX/TX 流启停状态
    void tick();

    // BLE 事件入口（由 BLE 回调转发，非阻塞）
    void onBleConnect();
    void onBleDisconnect();
    void onAudioRxSubscribe(bool subscribed);
    void onAudioTxPacket(const uint8_t* data, size_t len);

    // 音频配置
    void setConfig(uint8_t rxGain, uint8_t txGainPct, uint8_t codec);
    uint8_t rxGain() const { return rxGain_.load(std::memory_order_relaxed); }
    uint8_t txGainPct() const { return txGainPct_.load(std::memory_order_relaxed); }

    // 紧急静音/停止 TX（PTT 关闭或 BLE 断连时调用）
    void emergencySilenceTx();

    // 供 AppCatBridge 查询自动 PTT 状态
    bool     isAutoPttRequested() const;
    bool     isTxAudioActive(uint32_t timeoutMs = 250) const;
    void     clearAutoPttRequest();

    // 硬件 PTT 激活期间自动抑制 AUDIO_RX BLE 推送（半双工无损 PCM 零竞争；ADC 保持热运行，松手零延迟恢复）
    void setPttActive(bool active);

    // 供串口诊断命令临时暂停 BLE 音频流（避免外设冲突）
    void suspendForDiagnostics();
    void resumeFromDiagnostics();

    AudioBridgeStats stats() const;

private:
    static void onRxPcmFrameThunk(const int16_t* samples, size_t count, uint8_t flags, void* ctx);
    void        onRxPcmFrame(const int16_t* samples, size_t count, uint8_t flags);

    DrvAudio* audio_ = nullptr;
    DrvBle*   ble_   = nullptr;

    std::atomic<bool>     bleConnected_{false};
    std::atomic<bool>     rxDesired_{false};
    std::atomic<bool>     pttActive_{false};
    std::atomic<bool>     diagSuspended_{false};
    std::atomic<uint8_t>  rxGain_{1};
    std::atomic<uint8_t>  txGainPct_{80};
    std::atomic<uint8_t>  rxCodec_{0};  // 0=PCM16LE, 1=IMA-ADPCM

    std::atomic<uint16_t> rxSeq_{0};
    std::atomic<uint32_t> rxFramesSent_{0};
    std::atomic<uint32_t> rxFramesDropped_{0};
    int16_t               rxAccumBuf_[160] = {};
    size_t                rxAccumLen_      = 0;
    uint8_t               rxAccumFlags_    = 0;
    adpcm::State          rxAdpcmState_{};

    std::atomic<uint32_t> txPacketsRecv_{0};
    std::atomic<uint32_t> txSeqGaps_{0};
    std::atomic<uint32_t> txSamplesDropped_{0};
    std::atomic<uint32_t> lastTxPacketMs_{0};
    std::atomic<bool>     autoPttRequested_{false};
    std::atomic<bool>     endOfTxFlag_{false};
    uint16_t              lastTxSeq_     = 0;
    bool                  hasLastTxSeq_  = false;
};

}  // namespace ft817pp

#include "app_audio_bridge.h"

#include <Arduino.h>
#include <esp_log.h>

#include <cstring>

#include "ble_protocol.h"
#include "drv_audio.h"
#include "drv_ble.h"

namespace ft817pp {

namespace {
constexpr const char* kTag         = "app_audio";
constexpr uint16_t    kTxPrefillMs = 60;  // 60ms 抖动预缓冲，平滑吸收 15-30ms BLE 连接间隔突发
}  // namespace

void AppAudioBridge::begin(DrvAudio& audio, DrvBle& ble) {
    audio_ = &audio;
    ble_   = &ble;
}

void AppAudioBridge::onBleConnect() {
    bleConnected_.store(true, std::memory_order_release);
    rxDesired_.store(false, std::memory_order_release);
    rxSeq_.store(0, std::memory_order_relaxed);
    rxFramesSent_.store(0, std::memory_order_relaxed);
    rxFramesDropped_.store(0, std::memory_order_relaxed);
    rxAccumLen_   = 0;
    rxAccumFlags_ = 0;
    rxAdpcmState_ = {};
    txPacketsRecv_.store(0, std::memory_order_relaxed);
    txSeqGaps_.store(0, std::memory_order_relaxed);
    txSamplesDropped_.store(0, std::memory_order_relaxed);
    autoPttRequested_.store(false, std::memory_order_release);
    endOfTxFlag_.store(false, std::memory_order_release);
    hasLastTxSeq_ = false;
}

void AppAudioBridge::onBleDisconnect() {
    bleConnected_.store(false, std::memory_order_release);
    rxDesired_.store(false, std::memory_order_release);
    pttActive_.store(false, std::memory_order_release);
    autoPttRequested_.store(false, std::memory_order_release);
    endOfTxFlag_.store(false, std::memory_order_release);
    emergencySilenceTx();
}

void AppAudioBridge::setPttActive(bool active) {
    pttActive_.store(active, std::memory_order_release);
}

void AppAudioBridge::onAudioRxSubscribe(bool subscribed) {
    rxDesired_.store(subscribed, std::memory_order_release);
}

void AppAudioBridge::emergencySilenceTx() {
    if (audio_ != nullptr) {
        audio_->flushTxStream();
    }
}

void AppAudioBridge::onAudioTxPacket(const uint8_t* data, size_t len) {
    if (audio_ == nullptr || data == nullptr || len < ble::kAudioFrameHeaderBytes) {
        return;
    }
    if (diagSuspended_.load(std::memory_order_acquire)) {
        return;
    }

    const uint16_t seq   = ble::readLe16(&data[0]);
    const uint8_t  codec = data[2];
    const uint8_t  flags = data[3];

    const size_t payloadBytes = len - ble::kAudioFrameHeaderBytes;
    int16_t      pcm[ble::kMaxAudioTxSamples];
    size_t       sampleCount  = 0;

    if (codec == ble::kCodecPcm16Le) {
        sampleCount = payloadBytes / sizeof(int16_t);
        if (sampleCount == 0 || sampleCount > ble::kMaxAudioTxSamples) {
            return;
        }
        std::memcpy(pcm, &data[ble::kAudioFrameHeaderBytes], sampleCount * sizeof(int16_t));
    } else if (codec == ble::kCodecImaAdpcm) {
        sampleCount = adpcm::decodeBlock(&data[ble::kAudioFrameHeaderBytes], payloadBytes,
                                         pcm, ble::kMaxAudioTxSamples);
        if (sampleCount == 0) {
            return;
        }
    } else {
        return;
    }

    if (hasLastTxSeq_) {
        const uint16_t expected = static_cast<uint16_t>(lastTxSeq_ + 1U);
        if (seq != expected) {
            txSeqGaps_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    lastTxSeq_    = seq;
    hasLastTxSeq_ = true;

    const size_t pushed = audio_->pushTxPcm8k(pcm, sampleCount);
    if (pushed < sampleCount) {
        txSamplesDropped_.fetch_add(static_cast<uint32_t>(sampleCount - pushed),
                                    std::memory_order_relaxed);
    }

    txPacketsRecv_.fetch_add(1, std::memory_order_relaxed);
    lastTxPacketMs_.store(millis(), std::memory_order_release);

    if ((flags & ble::kTxFlagAutoPtt) != 0) {
        autoPttRequested_.store(true, std::memory_order_release);
    }
    if ((flags & ble::kTxFlagEndOfTx) != 0) {
        endOfTxFlag_.store(true, std::memory_order_release);
    } else {
        endOfTxFlag_.store(false, std::memory_order_release);
    }
}

void AppAudioBridge::setConfig(uint8_t rxGain, uint8_t txGainPct, uint8_t codec) {
    if (rxGain < 1) rxGain = 1;
    if (rxGain > 8) rxGain = 8;
    if (txGainPct > 100) txGainPct = 100;
    if (codec != ble::kCodecPcm16Le && codec != ble::kCodecImaAdpcm) {
        codec = ble::kCodecPcm16Le;
    }

    rxGain_.store(rxGain, std::memory_order_relaxed);
    txGainPct_.store(txGainPct, std::memory_order_relaxed);
    rxCodec_.store(codec, std::memory_order_relaxed);

    if (audio_ != nullptr) {
        audio_->setRxDigitalGain(rxGain);
        audio_->setTxGainPct(txGainPct);
    }
    ESP_LOGI(kTag, "Audio config updated: rxGain=%ux, txGain=%u%%, codec=%u",
             static_cast<unsigned>(rxGain), static_cast<unsigned>(txGainPct),
             static_cast<unsigned>(codec));
}

bool AppAudioBridge::isAutoPttRequested() const {
    return autoPttRequested_.load(std::memory_order_acquire);
}

bool AppAudioBridge::isTxAudioActive(uint32_t timeoutMs) const {
    if (!bleConnected_.load(std::memory_order_acquire) || audio_ == nullptr) {
        return false;
    }
    const uint32_t lastMs = lastTxPacketMs_.load(std::memory_order_acquire);
    const bool     hasBuf = audio_->isTxStreamPlaying() || (audio_->txBufferedMs() > 0);
    if (endOfTxFlag_.load(std::memory_order_acquire)) {
        // 收到尾包标志：缓冲播空即刻认为非活跃
        return hasBuf;
    }
    if (lastMs == 0) {
        return false;
    }
    const bool recentPkt = (millis() - lastMs) < timeoutMs;
    return recentPkt || hasBuf;
}

void AppAudioBridge::clearAutoPttRequest() {
    autoPttRequested_.store(false, std::memory_order_release);
    endOfTxFlag_.store(false, std::memory_order_release);
}

void AppAudioBridge::suspendForDiagnostics() {
    diagSuspended_.store(true, std::memory_order_release);
    if (audio_ != nullptr) {
        audio_->stopRxStream();
        audio_->stopTxStream();
    }
}

void AppAudioBridge::resumeFromDiagnostics() {
    diagSuspended_.store(false, std::memory_order_release);
}

void AppAudioBridge::tick() {
    if (audio_ == nullptr || ble_ == nullptr) {
        return;
    }
    if (diagSuspended_.load(std::memory_order_acquire)) {
        return;
    }

    const bool connected = bleConnected_.load(std::memory_order_acquire) && ble_->isConnected();
    const bool wantRx    = connected && rxDesired_.load(std::memory_order_acquire);

    // 1. 协调 RX 音频采集流
    if (wantRx && !audio_->isRxStreamRunning()) {
        (void)audio_->startRxStream(rxGain_.load(std::memory_order_relaxed),
                                    onRxPcmFrameThunk, this);
    } else if (!wantRx && audio_->isRxStreamRunning()) {
        audio_->stopRxStream();
    }

    // 2. 协调 TX 音频发射定时器（BLE 连接期间待命，断连关闭省电）
    if (connected && !audio_->isTxStreamRunning() && !audio_->isChirpRunning()) {
        (void)audio_->startTxStream(txGainPct_.load(std::memory_order_relaxed), kTxPrefillMs);
    } else if (!connected && audio_->isTxStreamRunning()) {
        audio_->stopTxStream();
    }
}

void AppAudioBridge::onRxPcmFrameThunk(const int16_t* samples, size_t count, uint8_t flags,
                                       void* ctx) {
    if (ctx != nullptr) {
        static_cast<AppAudioBridge*>(ctx)->onRxPcmFrame(samples, count, flags);
    }
}

void AppAudioBridge::onRxPcmFrame(const int16_t* samples, size_t count, uint8_t flags) {
    if (ble_ == nullptr || !ble_->isAudioRxSubscribed() || samples == nullptr || count == 0 ||
        pttActive_.load(std::memory_order_acquire)) {
        rxAccumLen_   = 0;
        rxAccumFlags_ = 0;
        return;
    }

    const uint16_t mtu = ble_->negotiatedMtu();
    if (mtu <= ble::kAudioFrameHeaderBytes + 3 + sizeof(int16_t)) {
        rxFramesDropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const uint8_t codec = rxCodec_.load(std::memory_order_relaxed);
    const size_t  maxPayloadBytes = static_cast<size_t>(mtu) - 3U - ble::kAudioFrameHeaderBytes;

    size_t targetSamples = 0;
    if (codec == ble::kCodecImaAdpcm) {
        // 20ms (160 采样) -> 84B + 4B = 88B，50 pkt/s (4.4 KB/s)，全双工也能零丢包
        targetSamples = (maxPayloadBytes >= adpcm::encodedBlockBytes(ble::kAudioAdpcmSamples))
                            ? ble::kAudioAdpcmSamples
                            : ble::kAudioFrameSamples;
    } else {
        // PCM16LE：MTU >= 247 使用 15ms (120采样=244B)；MTU 167~246 使用 10ms (80采样=164B)
        const size_t maxSamplesMtu = maxPayloadBytes / sizeof(int16_t);
        targetSamples              = (maxSamplesMtu >= ble::kAudioFrameSamplesHi)
                                         ? ble::kAudioFrameSamplesHi
                                         : ((maxSamplesMtu >= ble::kAudioFrameSamples)
                                                ? ble::kAudioFrameSamples
                                                : maxSamplesMtu);
    }
    if (targetSamples == 0 || targetSamples > (sizeof(rxAccumBuf_) / sizeof(rxAccumBuf_[0]))) {
        return;
    }

    uint8_t pkt[ble::kAudioFrameMaxBytes];
    size_t  inOff = 0;
    rxAccumFlags_ |= flags;

    while (inOff < count) {
        const size_t need = (rxAccumLen_ < targetSamples) ? (targetSamples - rxAccumLen_) : 0;
        const size_t take = ((count - inOff) < need) ? (count - inOff) : need;
        if (take > 0) {
            std::memcpy(&rxAccumBuf_[rxAccumLen_], &samples[inOff], take * sizeof(int16_t));
            rxAccumLen_ += take;
            inOff += take;
        }
        if (rxAccumLen_ >= targetSamples) {
            const uint16_t seq = rxSeq_.fetch_add(1, std::memory_order_relaxed);
            ble::writeLe16(&pkt[0], seq);
            pkt[2] = codec;
            pkt[3] = rxAccumFlags_;

            size_t payloadLen = 0;
            if (codec == ble::kCodecImaAdpcm) {
                payloadLen = adpcm::encodeBlock(rxAccumBuf_, targetSamples, rxAdpcmState_,
                                                &pkt[ble::kAudioFrameHeaderBytes],
                                                sizeof(pkt) - ble::kAudioFrameHeaderBytes);
            } else {
                payloadLen = targetSamples * sizeof(int16_t);
                std::memcpy(&pkt[ble::kAudioFrameHeaderBytes], rxAccumBuf_, payloadLen);
            }

            if (payloadLen > 0 && ble_->notifyAudioRx(pkt, ble::kAudioFrameHeaderBytes + payloadLen)) {
                rxFramesSent_.fetch_add(1, std::memory_order_relaxed);
            } else {
                rxFramesDropped_.fetch_add(1, std::memory_order_relaxed);
            }
            rxAccumLen_   = 0;
            rxAccumFlags_ = 0;
        }
    }
}

AudioBridgeStats AppAudioBridge::stats() const {
    AudioBridgeStats st{};
    st.rxFramesSent     = rxFramesSent_.load(std::memory_order_relaxed);
    st.rxFramesDropped  = rxFramesDropped_.load(std::memory_order_relaxed);
    st.txPacketsRecv    = txPacketsRecv_.load(std::memory_order_relaxed);
    st.txSeqGaps        = txSeqGaps_.load(std::memory_order_relaxed);
    st.txSamplesDropped = txSamplesDropped_.load(std::memory_order_relaxed);
    st.rxGain           = rxGain_.load(std::memory_order_relaxed);
    st.txGainPct        = txGainPct_.load(std::memory_order_relaxed);
    if (audio_ != nullptr) {
        st.txUnderruns  = audio_->txUnderrunCount();
        st.txBufferedMs = audio_->txBufferedMs();
        st.rxStreaming  = audio_->isRxStreamRunning();
        st.txPlaying    = audio_->isTxStreamPlaying();
    }
    return st;
}

}  // namespace ft817pp

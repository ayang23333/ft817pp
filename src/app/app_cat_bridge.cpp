#include "app_cat_bridge.h"

#include <Arduino.h>
#include <esp_log.h>
#include <nvs.h>

#include <cstring>

#include "app_audio_bridge.h"
#include "drv_ble.h"
#include "drv_radio_ft817.h"

namespace ft817pp {

namespace {

constexpr const char* kTag             = "app_cat";
constexpr const char* kNvsNamespace    = "ft817pp";
constexpr const char* kNvsKeyCatBaud   = "cat_baud";
constexpr const char* kNvsKeyPttTotSec = "ptt_tot_s";
constexpr uint32_t    kAutoPttDropMs   = 250;   // TX 音频断流 250ms 自动拉低 PTT
constexpr uint32_t    kStatusPeriodMs  = 1000;  // 连接期间每 1s 推送一次链路遥测

}  // namespace

void AppCatBridge::begin(DrvRadioFt817& radio, DrvBle& ble, AppAudioBridge& audioBridge) {
    radio_       = &radio;
    ble_         = &ble;
    audioBridge_ = &audioBridge;

    if (ctrlQueue_ == nullptr) {
        ctrlQueue_ = xQueueCreate(8, sizeof(CtrlCmdMsg));
    }
    catTxQueue_.clear();
    catRxLen_ = 0;
}

uint32_t AppCatBridge::loadSavedCatBaud(uint32_t fallbackBaud) const {
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) {
        return fallbackBaud;
    }
    uint32_t val = fallbackBaud;
    const esp_err_t err = nvs_get_u32(h, kNvsKeyCatBaud, &val);
    nvs_close(h);
    if (err == ESP_OK && (val == 4800 || val == 9600 || val == 38400)) {
        return val;
    }
    return fallbackBaud;
}

void AppCatBridge::saveCatBaud(uint32_t baud) const {
    if (baud != 4800 && baud != 9600 && baud != 38400) {
        return;
    }
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    (void)nvs_set_u32(h, kNvsKeyCatBaud, baud);
    (void)nvs_commit(h);
    nvs_close(h);
}

uint32_t AppCatBridge::loadSavedPttTotSec(uint32_t fallbackSec) const {
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &h) != ESP_OK) {
        return fallbackSec;
    }
    uint32_t val = fallbackSec;
    const esp_err_t err = nvs_get_u32(h, kNvsKeyPttTotSec, &val);
    nvs_close(h);
    if (err == ESP_OK && val >= kMinPttTotSec && val <= kMaxPttTotSec) {
        return val;
    }
    return fallbackSec;
}

void AppCatBridge::savePttTotSec(uint32_t sec) const {
    if (sec < kMinPttTotSec) sec = kMinPttTotSec;
    if (sec > kMaxPttTotSec) sec = kMaxPttTotSec;
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    (void)nvs_set_u32(h, kNvsKeyPttTotSec, sec);
    (void)nvs_commit(h);
    nvs_close(h);
}

void AppCatBridge::onBleConnect() {
    catTxQueue_.clear();
    catRxLen_ = 0;
    autoPttActive_.store(false, std::memory_order_release);
    statusDirty_.store(true, std::memory_order_release);
}

void AppCatBridge::onBleDisconnect() {
    // 最高优先级安全保障：BLE 断连瞬间立即拉低硬件 PTT 并静音 TX PWM
    autoPttActive_.store(false, std::memory_order_release);
    if (radio_ != nullptr) {
        radio_->setPtt(false);
    }
    if (audioBridge_ != nullptr) {
        audioBridge_->emergencySilenceTx();
        audioBridge_->clearAutoPttRequest();
    }
    catTxQueue_.clear();
    catRxLen_ = 0;
    ESP_LOGW(kTag, "BLE disconnected — emergency PTT OFF & TX silenced");
}

void AppCatBridge::onCatTxWrite(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    (void)catTxQueue_.push(data, len);
}

void AppCatBridge::onCtrlWrite(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }

    // PTT 关闭指令立即生效（不等待主循环队列，最小化关断延迟）
    if (data[0] == ble::kCtrlCmdSetPtt && len >= 2 && data[1] == 0) {
        autoPttActive_.store(false, std::memory_order_release);
        if (radio_ != nullptr) {
            radio_->setPtt(false);
        }
        if (audioBridge_ != nullptr) {
            audioBridge_->emergencySilenceTx();
            audioBridge_->clearAutoPttRequest();
        }
        statusDirty_.store(true, std::memory_order_release);
        ctrlCmds_.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (ctrlQueue_ == nullptr) {
        return;
    }
    CtrlCmdMsg msg{};
    msg.len = static_cast<uint8_t>((len < sizeof(msg.data)) ? len : sizeof(msg.data));
    std::memcpy(msg.data, data, msg.len);
    (void)xQueueSend(ctrlQueue_, &msg, 0);
}

size_t AppCatBridge::onCtrlRead(uint8_t* outBuf, size_t maxLen) const {
    if (outBuf == nullptr || maxLen < sizeof(ble::StatusPacket)) {
        return 0;
    }
    ble::StatusPacket pkt{};
    fillStatusPacket(pkt);
    std::memcpy(outBuf, &pkt, sizeof(pkt));
    return sizeof(pkt);
}

void AppCatBridge::onLinkParamsUpdated() {
    statusDirty_.store(true, std::memory_order_release);
}

void AppCatBridge::suspendCatPassthrough(bool suspend) {
    catSuspended_.store(suspend, std::memory_order_release);
    if (suspend) {
        catTxQueue_.clear();
        catRxLen_ = 0;
    }
}

void AppCatBridge::handleCtrlCmd(const CtrlCmdMsg& msg) {
    if (msg.len == 0 || radio_ == nullptr) {
        return;
    }
    ctrlCmds_.fetch_add(1, std::memory_order_relaxed);
    const uint8_t opcode = msg.data[0];

    switch (opcode) {
        case ble::kCtrlCmdSetPtt: {
            if (msg.len < 2) break;
            const bool     enable    = (msg.data[1] != 0);
            const uint32_t timeoutMs = (msg.len >= 4) ? ble::readLe16(&msg.data[2]) : 5000U;
            if (enable) {
                autoPttActive_.store(false, std::memory_order_release);
                radio_->setPtt(true, timeoutMs);
            } else {
                autoPttActive_.store(false, std::memory_order_release);
                radio_->setPtt(false);
                if (audioBridge_ != nullptr) {
                    audioBridge_->emergencySilenceTx();
                    audioBridge_->clearAutoPttRequest();
                }
            }
            statusDirty_.store(true, std::memory_order_release);
            break;
        }

        case ble::kCtrlCmdPttKeepalive: {
            const uint32_t timeoutMs = (msg.len >= 3) ? ble::readLe16(&msg.data[1]) : 5000U;
            (void)radio_->refreshPttTimeout(timeoutMs);
            break;
        }

        case ble::kCtrlCmdSetPttTot: {
            if (msg.len < 3) break;
            uint32_t sec = ble::readLe16(&msg.data[1]);
            if (sec < kMinPttTotSec) sec = kMinPttTotSec;
            if (sec > kMaxPttTotSec) sec = kMaxPttTotSec;
            radio_->setHardTotMs(sec * 1000U);
            savePttTotSec(sec);
            statusDirty_.store(true, std::memory_order_release);
            break;
        }

        case ble::kCtrlCmdSetCatBaud: {
            if (msg.len < 2) break;
            const uint8_t code = msg.data[1];
            if (code == ble::kBaudCode4800) {
                radio_->setBaud(4800);
                saveCatBaud(4800);
            } else if (code == ble::kBaudCode9600) {
                radio_->setBaud(9600);
                saveCatBaud(9600);
            } else if (code == ble::kBaudCode38400) {
                radio_->setBaud(38400);
                saveCatBaud(38400);
            } else if (code == ble::kBaudCodeAutoProbe) {
                uint32_t       detected = 0;
                FreqModeStatus fm{};
                if (radio_->probeBaud(detected, fm)) {
                    saveCatBaud(detected);
                    ESP_LOGI(kTag, "BLE CAT auto-probe locked %lu bps (freq=%lu Hz)",
                             static_cast<unsigned long>(detected),
                             static_cast<unsigned long>(fm.freqHz));
                } else {
                    ESP_LOGW(kTag, "BLE CAT auto-probe found no response");
                }
            }
            statusDirty_.store(true, std::memory_order_release);
            break;
        }

        case ble::kCtrlCmdSetAudioCfg: {
            if (msg.len < 4 || audioBridge_ == nullptr) break;
            audioBridge_->setConfig(msg.data[1], msg.data[2], msg.data[3]);
            statusDirty_.store(true, std::memory_order_release);
            break;
        }

        case ble::kCtrlCmdRequestStatus: {
            statusDirty_.store(true, std::memory_order_release);
            break;
        }

        default:
            ESP_LOGW(kTag, "Unknown CTRL opcode: 0x%02X", opcode);
            break;
    }
}

void AppCatBridge::fillStatusPacket(ble::StatusPacket& pkt) const {
    pkt = {};
    pkt.version = ble::kProtocolVersion;

    uint8_t flags = 0;
    if (radio_ != nullptr) {
        if (radio_->isPttActive()) flags |= ble::kStateFlagPttActive;
        if (radio_->wasTotTripped()) flags |= ble::kStateFlagTotTripped;
        pkt.catBaud = radio_->baud();
    }
    if (autoPttActive_.load(std::memory_order_acquire)) {
        flags |= ble::kStateFlagAutoPttActive;
    }

    if (ble_ != nullptr) {
        const BleLinkInfo link = ble_->linkInfo();
        if (link.connected) flags |= ble::kStateFlagBleConnected;
        pkt.txPhy             = link.txPhy;
        pkt.rxPhy             = link.rxPhy;
        pkt.mtu               = link.mtu;
        pkt.connIntervalUnits = link.connIntervalUnits;
    }

    if (audioBridge_ != nullptr) {
        const AudioBridgeStats ast = audioBridge_->stats();
        if (ast.rxStreaming) flags |= ble::kStateFlagRxStreaming;
        if (ast.txPlaying) flags |= ble::kStateFlagTxPlaying;
        pkt.rxGain          = ast.rxGain;
        pkt.txGainPct       = ast.txGainPct;
        pkt.txBufLevelMs    = ast.txBufferedMs;
        pkt.rxDroppedFrames = static_cast<uint16_t>(ast.rxFramesDropped & 0xFFFFU);
        pkt.txUnderruns     = static_cast<uint16_t>(ast.txUnderruns & 0xFFFFU);
    }

    pkt.stateFlags = flags;
}

void AppCatBridge::pushStatusNotify() {
    if (ble_ == nullptr || !ble_->isCtrlSubscribed()) {
        return;
    }
    ble::StatusPacket pkt{};
    fillStatusPacket(pkt);
    (void)ble_->notifyCtrlStatus(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    lastStatusPushMs_ = millis();
}

void AppCatBridge::tick() {
    if (radio_ == nullptr || ble_ == nullptr) {
        return;
    }

    // 1. 硬件 PTT 看门狗（最高优先级）
    radio_->tick();

    // 若 TOT 硬看门狗强制关断了 PTT，同步静音 TX PWM 并推送状态
    if (lastPttState_ && !radio_->isPttActive()) {
        autoPttActive_.store(false, std::memory_order_release);
        if (audioBridge_ != nullptr) {
            audioBridge_->emergencySilenceTx();
            audioBridge_->clearAutoPttRequest();
        }
        statusDirty_.store(true, std::memory_order_release);
    }

    // 2. 处理队列中的 BLE 控制指令
    if (ctrlQueue_ != nullptr) {
        CtrlCmdMsg msg{};
        while (xQueueReceive(ctrlQueue_, &msg, 0) == pdTRUE) {
            handleCtrlCmd(msg);
        }
    }

    // 3. TX 音频流自动 PTT 联动与断流关断保护
    if (audioBridge_ != nullptr && ble_->isConnected()) {
        const bool wantAutoPtt = audioBridge_->isAutoPttRequested();
        const bool txActive    = audioBridge_->isTxAudioActive(kAutoPttDropMs);
        if (wantAutoPtt && txActive) {
            if (!radio_->isPttActive()) {
                radio_->setPtt(true, 1000);
                autoPttActive_.store(true, std::memory_order_release);
                statusDirty_.store(true, std::memory_order_release);
            } else if (autoPttActive_.load(std::memory_order_acquire)) {
                // 持续续期软超时（仍受绝对 15s 硬 TOT 限制）
                (void)radio_->refreshPttTimeout(1000);
            }
        } else if (autoPttActive_.load(std::memory_order_acquire) && !txActive) {
            autoPttActive_.store(false, std::memory_order_release);
            audioBridge_->clearAutoPttRequest();
            radio_->setPtt(false);
            audioBridge_->emergencySilenceTx();
            statusDirty_.store(true, std::memory_order_release);
            ESP_LOGI(kTag, "Auto-PTT released (TX audio idle)");
        }
    }

    // 4. BLE CAT_TX -> FT-817 UART1 透传
    if (!catSuspended_.load(std::memory_order_acquire)) {
        uint8_t txBuf[32];
        const size_t nTx = catTxQueue_.pop(txBuf, sizeof(txBuf));
        if (nTx > 0) {
            const size_t written = radio_->writeCatBytes(txBuf, nTx);
            catTxBytes_.fetch_add(static_cast<uint32_t>(written), std::memory_order_relaxed);
        }

        // 5. FT-817 UART1 -> BLE CAT_RX 合并推送（满 16 字节或空闲 >= 15ms 立即上报）
        if (radio_->availableCatBytes() > 0) {
            const size_t space = sizeof(catRxBuf_) - catRxLen_;
            if (space > 0) {
                const size_t nRx = radio_->readCatBytes(&catRxBuf_[catRxLen_], space);
                if (nRx > 0) {
                    catRxLen_ += nRx;
                    catRxLastByteMs_ = millis();
                    catRxBytes_.fetch_add(static_cast<uint32_t>(nRx), std::memory_order_relaxed);
                }
            }
        }

        if (catRxLen_ > 0) {
            const bool flushNow =
                (catRxLen_ >= 16) || ((millis() - catRxLastByteMs_) >= ble::kCatRxCoalesceMs);
            if (flushNow) {
                if (ble_->isCatRxSubscribed()) {
                    (void)ble_->notifyCatRx(catRxBuf_, catRxLen_);
                }
                catRxLen_ = 0;
            }
        }
    }

    const bool curPtt = radio_->isPttActive();
    if (audioBridge_ != nullptr) {
        audioBridge_->setPttActive(curPtt);
    }
    lastPttState_ = curPtt;

    // 6. 状态遥测通知（状态变化立即推，稳态每 1s 推一次）
    if (ble_->isCtrlSubscribed()) {
        const bool dirty    = statusDirty_.exchange(false, std::memory_order_acq_rel);
        const bool periodic = (millis() - lastStatusPushMs_) >= kStatusPeriodMs;
        if (dirty || periodic) {
            pushStatusNotify();
        }
    }
}

CatBridgeStats AppCatBridge::stats() const {
    CatBridgeStats st{};
    st.catTxBytes = catTxBytes_.load(std::memory_order_relaxed);
    st.catRxBytes = catRxBytes_.load(std::memory_order_relaxed);
    st.ctrlCmds   = ctrlCmds_.load(std::memory_order_relaxed);
    st.autoPttOn  = autoPttActive_.load(std::memory_order_acquire);
    return st;
}

}  // namespace ft817pp

#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "ble_protocol.h"
#include "ring_buffer.h"

namespace ft817pp {

class DrvRadioFt817;
class DrvBle;
class AppAudioBridge;

struct CatBridgeStats {
    uint32_t catTxBytes = 0;
    uint32_t catRxBytes = 0;
    uint32_t ctrlCmds   = 0;
    bool     autoPttOn  = false;
};

class AppCatBridge {
public:
    void begin(DrvRadioFt817& radio, DrvBle& ble, AppAudioBridge& audioBridge);

    // NVS 持久化配置读取与保存（CAT 波特率、PTT 硬 TOT 秒数）
    uint32_t loadSavedCatBaud(uint32_t fallbackBaud) const;
    void     saveCatBaud(uint32_t baud) const;
    uint32_t loadSavedPttTotSec(uint32_t fallbackSec) const;
    void     savePttTotSec(uint32_t sec) const;

    // 主循环周期调用：驱动 PTT 看门狗、CAT 透传、控制指令与状态推送
    void tick();

    // BLE 回调入口（非阻塞）
    void   onBleConnect();
    void   onBleDisconnect();
    void   onCatTxWrite(const uint8_t* data, size_t len);
    void   onCtrlWrite(const uint8_t* data, size_t len);
    size_t onCtrlRead(uint8_t* outBuf, size_t maxLen) const;
    void   onLinkParamsUpdated();

    // 供串口诊断命令临时暂停自动轮询/CAT 透传
    void suspendCatPassthrough(bool suspend);

    CatBridgeStats stats() const;

private:
    struct CtrlCmdMsg {
        uint8_t len      = 0;
        uint8_t data[16] = {};
    };

    void handleCtrlCmd(const CtrlCmdMsg& msg);
    void fillStatusPacket(ble::StatusPacket& pkt) const;
    void pushStatusNotify();

    DrvRadioFt817*  radio_       = nullptr;
    DrvBle*         ble_         = nullptr;
    AppAudioBridge* audioBridge_ = nullptr;

    SpscRingBuffer<uint8_t, 256> catTxQueue_;
    QueueHandle_t                ctrlQueue_ = nullptr;

    uint8_t  catRxBuf_[32]   = {};
    size_t   catRxLen_       = 0;
    uint32_t catRxLastByteMs_ = 0;

    std::atomic<bool> statusDirty_{false};
    std::atomic<bool> catSuspended_{false};
    std::atomic<bool> autoPttActive_{false};
    bool              lastPttState_     = false;
    uint32_t          lastStatusPushMs_ = 0;

    std::atomic<uint32_t> catTxBytes_{0};
    std::atomic<uint32_t> catRxBytes_{0};
    std::atomic<uint32_t> ctrlCmds_{0};
};

}  // namespace ft817pp

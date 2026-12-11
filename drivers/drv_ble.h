#pragma once

#include <cstddef>
#include <cstdint>

namespace ft817pp {

struct BleCallbacks {
    void* ctx = nullptr;

    void (*onConnect)(void* ctx)                                               = nullptr;
    void (*onDisconnect)(int reason, void* ctx)                                = nullptr;
    void (*onAudioRxSubscribe)(bool subscribed, void* ctx)                     = nullptr;
    void (*onAudioTxWrite)(const uint8_t* data, size_t len, void* ctx)         = nullptr;
    void (*onCatTxWrite)(const uint8_t* data, size_t len, void* ctx)           = nullptr;
    void (*onCtrlWrite)(const uint8_t* data, size_t len, void* ctx)            = nullptr;
    size_t (*onCtrlRead)(uint8_t* outBuf, size_t maxLen, void* ctx)            = nullptr;
    void (*onOtaCtrlSubscribe)(bool subscribed, void* ctx)                     = nullptr;
    void (*onOtaCtrlWrite)(const uint8_t* data, size_t len, void* ctx)         = nullptr;
    size_t (*onOtaCtrlRead)(uint8_t* outBuf, size_t maxLen, void* ctx)         = nullptr;
    void (*onOtaDataWrite)(const uint8_t* data, size_t len, void* ctx)         = nullptr;
    void (*onLinkParamsUpdated)(void* ctx)                                     = nullptr;
};

struct BleLinkInfo {
    bool     connected         = false;
    bool     audioRxSubscribed = false;
    bool     catRxSubscribed   = false;
    bool     ctrlSubscribed    = false;
    bool     otaCtrlSubscribed = false;
    uint16_t mtu               = 23;
    uint16_t connIntervalUnits = 0;  // 1.25ms units
    uint8_t  txPhy             = 1;  // 1=1M, 2=2M, 3=Coded
    uint8_t  rxPhy             = 1;
    uint16_t maxTxOctets       = 27;
};

class DrvBle {
public:
    bool begin(const BleCallbacks& callbacks, const char* deviceName = nullptr,
               bool otaOnly = false);

    bool isConnected() const;
    bool isAudioRxSubscribed() const;
    bool isCatRxSubscribed() const;
    bool isCtrlSubscribed() const;
    bool isOtaCtrlSubscribed() const;
    uint16_t negotiatedMtu() const;
    BleLinkInfo linkInfo() const;

    // 返回 true 表示成功入队发送，false 表示未订阅/断连/拥塞
    bool notifyAudioRx(const uint8_t* data, size_t len);
    bool notifyCatRx(const uint8_t* data, size_t len);
    bool notifyCtrlStatus(const uint8_t* data, size_t len);
    bool notifyOtaCtrl(const uint8_t* data, size_t len);

private:
    bool initialized_ = false;
};

}  // namespace ft817pp

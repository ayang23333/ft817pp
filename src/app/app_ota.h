#pragma once

#include <cstddef>
#include <cstdint>

#include "ble_protocol.h"
#include "drv_ble.h"

namespace ft817pp {

struct OtaHooks {
    void* ctx = nullptr;
    // 进入 OTA 写 Flash 前调用：必须立即关断硬件 PTT、暂停 RX/TX 音频流
    void (*onOtaStart)(void* ctx) = nullptr;
    // OTA 中止或失败恢复时调用
    void (*onOtaStop)(void* ctx) = nullptr;
};

class AppOta {
public:
    // 在 setup() 最早期（拉低 PIN_PTT 后、启动外设前）调用：
    // 检测 BOOT(GPIO9) 拉低或“连续 3 次 5 秒内快速开关机”救砖触发，满足条件直接切入 factory
    static void checkEarlyBootRescue(bool isBootloader);

    bool begin(DrvBle& ble, bool isBootloader, const OtaHooks& hooks);

    // 必须在主循环 setup() 全部初始化完毕后调用：
    // 若非 BLE 新刷固件（例如 USB 烧录或从 factory 自动返回），自动确认当前槽位取消回滚；
    // 若为 BLE 新刷固件，启动 60s 待确认倒计时，超时未收到 OTA_CMD_CONFIRM 自动回滚。
    void onSystemReady();

    // 主循环周期调用：执行 4KB Flash 落盘、SHA-256 校验、重启调度、回滚看门狗与开机计数清零
    void tick();

    // BLE 事件回调（由 main.cpp / bootloader_main.cpp 转发）
    void   onBleConnect();
    void   onBleDisconnect();
    void   onOtaCtrlSubscribe(bool subscribed);
    void   onOtaCtrlWrite(const uint8_t* data, size_t len);
    size_t onOtaCtrlRead(uint8_t* outBuf, size_t maxLen);
    void   onOtaDataWrite(const uint8_t* data, size_t len);

    // 串口/本地控制接口
    bool confirmRunningImage();
    bool enterBootloader();
    bool exitBootloader();
    bool triggerRollback();
    bool isTransferActive() const;
    bool isPendingVerify() const;

    ble::OtaStatusPacket buildStatus() const;
    static const char*   slotName(uint8_t slot);
    static const char*   stateName(uint8_t state);
    static const char*   errorName(uint8_t err);

private:
    void handlePendingCommand();
    void handleStageFlush();
    void handleCmdBegin(const uint8_t* data, size_t len);
    void handleCmdFinish();
    void handleCmdAbort(bool notifyClient);
    void notifyStatus();
    void abortActiveSessionLocked(uint8_t errCode);
    void clearBootCountIfStable();
    void checkPendingVerifyWatchdog();
    void checkBootloaderIdleExit();

    bool   isBootloader_ = false;
    DrvBle* ble_         = nullptr;
    OtaHooks hooks_{};

    uint8_t  runningSlot_      = ble::kOtaSlotUnknown;
    uint32_t maxTargetBytes_   = 0;
    bool     hasValidApp_      = false;
    bool     pendingVerify_    = false;
    bool     needBleConfirm_   = false;
    bool     bootCountCleared_ = false;
    uint32_t bootStartMs_      = 0;
    uint32_t lastActivityMs_   = 0;

    bool     rebootScheduled_  = false;
    uint32_t rebootAtMs_       = 0;
    bool     rollbackOnReboot_ = false;

    // OTA 会话状态（仅主线程写 Flash，静态缓冲零堆分配）
    uint8_t  otaState_       = ble::kOtaStateIdle;
    uint8_t  lastError_      = ble::kOtaErrNone;
    uint32_t bytesWritten_   = 0;
    uint32_t totalBytes_     = 0;
    uint8_t  expectedSha256_[ble::kOtaSha256Bytes] = {};

    // 4KB 静态窗口暂存区（NimBLE 回调写入，主线程 tick() 落盘）
    uint8_t  stageBuf_[ble::kOtaWindowBytes] = {};
    size_t   stageLen_                       = 0;
    bool     stageReadyForFlush_             = false;
    bool     notifyPending_                  = false;

    // 跨任务待处理控制命令缓冲
    bool    cmdPending_ = false;
    uint8_t cmdBuf_[64] = {};
    size_t  cmdLen_     = 0;
};

}  // namespace ft817pp

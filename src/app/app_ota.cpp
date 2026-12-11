#include "app_ota.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_app_format.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <mbedtls/build_info.h>
#if MBEDTLS_VERSION_MAJOR >= 4
#include <psa/crypto.h>
#else
#include <mbedtls/sha256.h>
#endif
#include <nvs.h>
#include <nvs_flash.h>

#include <cstring>

#include "pins.h"

// 覆盖 Arduino-ESP32 的弱符号：禁止框架在 setup() 之前自动确认新 OTA 镜像，
// 交由 AppOta 在硬件自检 + BLE 重连确认后显式调用 esp_ota_mark_app_valid_cancel_rollback()。
extern "C" bool verifyRollbackLater() {
    return true;
}

namespace ft817pp {

namespace {

constexpr const char* kTag          = "app_ota";
constexpr const char* kNvsNs        = "ota_cfg";
constexpr const char* kKeyBootCnt   = "boot_cnt";
constexpr const char* kKeyNeedConf  = "need_conf";
constexpr const char* kKeyLastSlot  = "last_slot";
constexpr int         kBootPinGpio  = 9;  // XIAO ESP32-C3 D9 / BOOT 按键（板载 10k 上拉）

portMUX_TYPE           gOtaMux        = portMUX_INITIALIZER_UNLOCKED;
esp_ota_handle_t       gOtaHandle     = 0;
bool                   gOtaHandleOpen = false;
const esp_partition_t* gTargetPart    = nullptr;
#if MBEDTLS_VERSION_MAJOR >= 4
psa_hash_operation_t   gShaOp         = PSA_HASH_OPERATION_INIT;
#else
mbedtls_sha256_context gShaCtx;
#endif
bool                   gShaActive     = false;

void shaAbort() {
    if (!gShaActive) {
        return;
    }
#if MBEDTLS_VERSION_MAJOR >= 4
    (void)psa_hash_abort(&gShaOp);
    gShaOp = psa_hash_operation_init();
#else
    mbedtls_sha256_free(&gShaCtx);
#endif
    gShaActive = false;
}

bool shaStart() {
    shaAbort();
#if MBEDTLS_VERSION_MAJOR >= 4
    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }
    gShaOp = psa_hash_operation_init();
    if (psa_hash_setup(&gShaOp, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        (void)psa_hash_abort(&gShaOp);
        gShaOp = psa_hash_operation_init();
        return false;
    }
#else
    mbedtls_sha256_init(&gShaCtx);
    if (mbedtls_sha256_starts(&gShaCtx, 0) != 0) {
        mbedtls_sha256_free(&gShaCtx);
        return false;
    }
#endif
    gShaActive = true;
    return true;
}

bool shaUpdate(const uint8_t* data, size_t len) {
    if (!gShaActive) {
        return false;
    }
#if MBEDTLS_VERSION_MAJOR >= 4
    return psa_hash_update(&gShaOp, data, len) == PSA_SUCCESS;
#else
    return mbedtls_sha256_update(&gShaCtx, data, len) == 0;
#endif
}

bool shaFinish(uint8_t outHash[32]) {
    if (!gShaActive) {
        return false;
    }
    bool ok = false;
#if MBEDTLS_VERSION_MAJOR >= 4
    size_t outLen = 0;
    ok            = (psa_hash_finish(&gShaOp, outHash, 32, &outLen) == PSA_SUCCESS && outLen == 32);
    gShaOp        = psa_hash_operation_init();
#else
    ok = (mbedtls_sha256_finish(&gShaCtx, outHash) == 0);
    mbedtls_sha256_free(&gShaCtx);
#endif
    gShaActive = false;
    return ok;
}

bool ensureNvsReady() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        if (nvs_flash_erase() != ESP_OK) {
            return false;
        }
        err = nvs_flash_init();
    }
    return err == ESP_OK;
}

uint8_t nvsReadU8(const char* key, uint8_t defaultVal) {
    nvs_handle_t h{};
    if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) {
        return defaultVal;
    }
    uint8_t val = defaultVal;
    (void)nvs_get_u8(h, key, &val);
    nvs_close(h);
    return val;
}

void nvsWriteU8(const char* key, uint8_t val) {
    nvs_handle_t h{};
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_u8(h, key, val) == ESP_OK) {
        (void)nvs_commit(h);
    }
    nvs_close(h);
}

uint8_t partitionToSlot(const esp_partition_t* p) {
    if (p == nullptr) {
        return ble::kOtaSlotUnknown;
    }
    switch (p->subtype) {
        case ESP_PARTITION_SUBTYPE_APP_FACTORY: return ble::kOtaSlotFactory;
        case ESP_PARTITION_SUBTYPE_APP_OTA_0:   return ble::kOtaSlotOta0;
        case ESP_PARTITION_SUBTYPE_APP_OTA_1:   return ble::kOtaSlotOta1;
        default:                                return ble::kOtaSlotUnknown;
    }
}

bool partitionLooksBootable(const esp_partition_t* p) {
    if (p == nullptr) {
        return false;
    }
    esp_image_header_t hdr{};
    if (esp_partition_read(p, 0, &hdr, sizeof(hdr)) != ESP_OK) {
        return false;
    }
    return hdr.magic == ESP_IMAGE_HEADER_MAGIC && hdr.segment_count > 0;
}

const esp_partition_t* findBootableAppPartition() {
    const uint8_t lastSlot = nvsReadU8(kKeyLastSlot, ble::kOtaSlotOta0);
    const esp_partition_subtype_t order[2] = {
        (lastSlot == ble::kOtaSlotOta1) ? ESP_PARTITION_SUBTYPE_APP_OTA_1
                                        : ESP_PARTITION_SUBTYPE_APP_OTA_0,
        (lastSlot == ble::kOtaSlotOta1) ? ESP_PARTITION_SUBTYPE_APP_OTA_0
                                        : ESP_PARTITION_SUBTYPE_APP_OTA_1,
    };
    for (int i = 0; i < 2; ++i) {
        const esp_partition_t* p =
            esp_partition_find_first(ESP_PARTITION_TYPE_APP, order[i], nullptr);
        if (partitionLooksBootable(p)) {
            return p;
        }
    }
    return nullptr;
}

bool isPowerCycleReset(esp_reset_reason_t reason) {
    return reason == ESP_RST_POWERON || reason == ESP_RST_BROWNOUT || reason == ESP_RST_EXT;
}

}  // namespace

void AppOta::checkEarlyBootRescue(bool isBootloader) {
    // 防御性确保 PTT 处于低电平
    pinMode(PIN_PTT, OUTPUT);
    digitalWrite(PIN_PTT, LOW);

    if (!ensureNvsReady()) {
        return;
    }

    if (isBootloader) {
        // 已在 factory 救砖模式：清零连续断电计数
        if (nvsReadU8(kKeyBootCnt, 0) != 0) {
            nvsWriteU8(kKeyBootCnt, 0);
        }
        return;
    }

    const esp_partition_t* factory =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
    if (factory == nullptr) {
        return;
    }

    // 1. 检查 D9 (GPIO9 / BOOT) 是否被外部持续拉低 200ms（台面调试或引出救砖键）
    pinMode(kBootPinGpio, INPUT_PULLUP);
    if (digitalRead(kBootPinGpio) == LOW) {
        delay(200);
        if (digitalRead(kBootPinGpio) == LOW) {
            nvsWriteU8(kKeyBootCnt, 0);
            nvsWriteU8(kKeyLastSlot, partitionToSlot(esp_ota_get_running_partition()));
            if (esp_ota_set_boot_partition(factory) == ESP_OK) {
                esp_restart();
            }
        }
    }

    // 2. 机内全密封无按键救砖：连续 3 次在 5 秒内短开关机自动切入不可变 factory BLE 救砖模式
    if (isPowerCycleReset(esp_reset_reason())) {
        const uint8_t cnt = static_cast<uint8_t>(nvsReadU8(kKeyBootCnt, 0) + 1U);
        if (cnt >= ble::kOtaRescueBootCount) {
            nvsWriteU8(kKeyBootCnt, 0);
            nvsWriteU8(kKeyLastSlot, partitionToSlot(esp_ota_get_running_partition()));
            if (esp_ota_set_boot_partition(factory) == ESP_OK) {
                esp_restart();
            }
        } else {
            nvsWriteU8(kKeyBootCnt, cnt);
        }
    }
}

bool AppOta::begin(DrvBle& ble, bool isBootloader, const OtaHooks& hooks) {
    ble_          = &ble;
    isBootloader_ = isBootloader;
    hooks_        = hooks;
    bootStartMs_  = millis();
    lastActivityMs_ = bootStartMs_;

    const esp_partition_t* running = esp_ota_get_running_partition();
    runningSlot_                   = partitionToSlot(running);

    const esp_partition_t* nextPart = esp_ota_get_next_update_partition(nullptr);
    maxTargetBytes_                 = (nextPart != nullptr) ? nextPart->size : 0;
    hasValidApp_                    = (findBootableAppPartition() != nullptr);

    esp_ota_img_states_t otaState = ESP_OTA_IMG_UNDEFINED;
    if (!isBootloader_ && running != nullptr &&
        esp_ota_get_state_partition(running, &otaState) == ESP_OK &&
        otaState == ESP_OTA_IMG_PENDING_VERIFY) {
        pendingVerify_  = true;
        needBleConfirm_ = (nvsReadU8(kKeyNeedConf, 0) != 0);
    } else {
        pendingVerify_  = false;
        needBleConfirm_ = false;
    }

    ESP_LOGI(kTag, "AppOta init: slot=%s, isBoot=%d, pendingVerify=%d, needBleConfirm=%d, maxTarget=%luB",
             slotName(runningSlot_), isBootloader_ ? 1 : 0, pendingVerify_ ? 1 : 0,
             needBleConfirm_ ? 1 : 0, static_cast<unsigned long>(maxTargetBytes_));
    return true;
}

void AppOta::onSystemReady() {
    if (isBootloader_) {
        return;
    }
    if (pendingVerify_ && !needBleConfirm_) {
        // 非 BLE 新刷固件（例如 USB 烧录或从 factory 自动返回）：
        // 外设与 BLE 已成功启动，自动确认当前镜像取消回滚。
        if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
            pendingVerify_ = false;
            ESP_LOGI(kTag, "Auto-confirmed running slot %s (non-BLE boot)", slotName(runningSlot_));
        }
    } else if (pendingVerify_ && needBleConfirm_) {
        ESP_LOGW(kTag, "Running slot %s is PENDING_VERIFY: waiting %lus for BLE OTA_CMD_CONFIRM",
                 slotName(runningSlot_), static_cast<unsigned long>(ble::kOtaConfirmTimeoutS));
    }
}

void AppOta::tick() {
    handlePendingCommand();
    handleStageFlush();

    bool shouldNotify = false;
    portENTER_CRITICAL(&gOtaMux);
    if (notifyPending_) {
        notifyPending_ = false;
        shouldNotify   = true;
    }
    portEXIT_CRITICAL(&gOtaMux);
    if (shouldNotify) {
        notifyStatus();
    }

    if (rebootScheduled_ && static_cast<int32_t>(millis() - rebootAtMs_) >= 0) {
        rebootScheduled_ = false;
        if (rollbackOnReboot_) {
            ESP_LOGW(kTag, "Executing OTA rollback and reboot...");
            (void)esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        ESP_LOGI(kTag, "Rebooting now...");
        esp_restart();
    }

    clearBootCountIfStable();
    checkPendingVerifyWatchdog();
    checkBootloaderIdleExit();
}

void AppOta::onBleConnect() {
    lastActivityMs_ = millis();
}

void AppOta::onBleDisconnect() {
    lastActivityMs_ = millis();
    if (otaState_ == ble::kOtaStateReceiving || otaState_ == ble::kOtaStateVerifying) {
        ESP_LOGW(kTag, "BLE disconnected mid-OTA, aborting safely");
        handleCmdAbort(false);
    }
}

void AppOta::onOtaCtrlSubscribe(bool subscribed) {
    if (subscribed) {
        portENTER_CRITICAL(&gOtaMux);
        notifyPending_ = true;
        portEXIT_CRITICAL(&gOtaMux);
    }
}

void AppOta::onOtaCtrlWrite(const uint8_t* data, size_t len) {
    if (data == nullptr || len == 0 || len > sizeof(cmdBuf_)) {
        return;
    }
    portENTER_CRITICAL(&gOtaMux);
    if (!cmdPending_) {
        std::memcpy(cmdBuf_, data, len);
        cmdLen_     = len;
        cmdPending_ = true;
    }
    portEXIT_CRITICAL(&gOtaMux);
}

size_t AppOta::onOtaCtrlRead(uint8_t* outBuf, size_t maxLen) {
    const ble::OtaStatusPacket pkt = buildStatus();
    if (outBuf == nullptr || maxLen < sizeof(pkt)) {
        return 0;
    }
    std::memcpy(outBuf, &pkt, sizeof(pkt));
    return sizeof(pkt);
}

void AppOta::onOtaDataWrite(const uint8_t* data, size_t len) {
    if (data == nullptr || len <= ble::kOtaDataHeaderBytes) {
        return;
    }
    const uint32_t offset     = ble::readLe32(data);
    const uint8_t* payload    = data + ble::kOtaDataHeaderBytes;
    const size_t   payloadLen = len - ble::kOtaDataHeaderBytes;

    portENTER_CRITICAL(&gOtaMux);
    if (otaState_ != ble::kOtaStateReceiving) {
        lastError_     = ble::kOtaErrInvalidState;
        notifyPending_ = true;
        portEXIT_CRITICAL(&gOtaMux);
        return;
    }
    if (stageReadyForFlush_) {
        // 上一窗口尚在刷写 Flash，要求主机等待 ACK 后再续传
        lastError_     = ble::kOtaErrBusy;
        notifyPending_ = true;
        portEXIT_CRITICAL(&gOtaMux);
        return;
    }

    const uint32_t expectedOffset = bytesWritten_ + static_cast<uint32_t>(stageLen_);
    if (offset != expectedOffset) {
        // 丢包/乱序：丢弃本窗口未落盘缓存，回退到已可靠落盘的 bytesWritten_，通知主机重传窗口
        stageLen_      = 0;
        lastError_     = ble::kOtaErrOffsetMismatch;
        notifyPending_ = true;
        portEXIT_CRITICAL(&gOtaMux);
        return;
    }

    if (stageLen_ + payloadLen > sizeof(stageBuf_) ||
        expectedOffset + static_cast<uint32_t>(payloadLen) > totalBytes_) {
        stageLen_      = 0;
        lastError_     = ble::kOtaErrOffsetMismatch;
        notifyPending_ = true;
        portEXIT_CRITICAL(&gOtaMux);
        return;
    }

    std::memcpy(stageBuf_ + stageLen_, payload, payloadLen);
    stageLen_ += payloadLen;
    lastError_ = ble::kOtaErrNone;

    if (stageLen_ >= sizeof(stageBuf_) ||
        (bytesWritten_ + static_cast<uint32_t>(stageLen_)) >= totalBytes_) {
        stageReadyForFlush_ = true;
    }
    portEXIT_CRITICAL(&gOtaMux);
}

void AppOta::handlePendingCommand() {
    uint8_t localBuf[64];
    size_t  localLen = 0;

    portENTER_CRITICAL(&gOtaMux);
    if (cmdPending_) {
        localLen = cmdLen_;
        std::memcpy(localBuf, cmdBuf_, localLen);
        cmdPending_ = false;
    }
    portEXIT_CRITICAL(&gOtaMux);

    if (localLen == 0) {
        return;
    }

    lastActivityMs_ = millis();
    const uint8_t op = localBuf[0];
    switch (op) {
        case ble::kOtaCmdBegin:
            handleCmdBegin(localBuf, localLen);
            break;
        case ble::kOtaCmdFinish:
            handleCmdFinish();
            break;
        case ble::kOtaCmdAbort:
            handleCmdAbort(true);
            break;
        case ble::kOtaCmdConfirm:
            (void)confirmRunningImage();
            notifyStatus();
            break;
        case ble::kOtaCmdEnterBootloader:
            if (!enterBootloader()) {
                notifyStatus();
            }
            break;
        case ble::kOtaCmdExitBootloader:
            if (!exitBootloader()) {
                notifyStatus();
            }
            break;
        case ble::kOtaCmdRollback:
            if (!triggerRollback()) {
                notifyStatus();
            }
            break;
        case ble::kOtaCmdQuery:
            notifyStatus();
            break;
        default:
            lastError_ = ble::kOtaErrInvalidParam;
            notifyStatus();
            break;
    }
}

void AppOta::handleCmdBegin(const uint8_t* data, size_t len) {
    if (len != 1U + 4U + ble::kOtaSha256Bytes) {
        lastError_ = ble::kOtaErrInvalidParam;
        otaState_  = ble::kOtaStateError;
        notifyStatus();
        return;
    }

    // 若之前有残留会话，先清理
    if (gOtaHandleOpen) {
        (void)esp_ota_abort(gOtaHandle);
        gOtaHandleOpen = false;
        gOtaHandle     = 0;
    }
    shaAbort();

    const uint32_t imgSize = ble::readLe32(data + 1);
    const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
    if (target == nullptr) {
        lastError_ = ble::kOtaErrNoPartition;
        otaState_  = ble::kOtaStateError;
        notifyStatus();
        return;
    }
    if (imgSize == 0 || imgSize > target->size) {
        lastError_ = ble::kOtaErrImageTooLarge;
        otaState_  = ble::kOtaStateError;
        notifyStatus();
        return;
    }

    // 最高优先级安全措施：进入 OTA 前立刻拉低硬件 PTT 并暂停音频/CAT
    if (hooks_.onOtaStart != nullptr) {
        hooks_.onOtaStart(hooks_.ctx);
    }

    // 使用 OTA_WITH_SEQUENTIAL_WRITES：按写入进度逐扇区擦除，避免 BEGIN 时长时间阻塞 BLE
    const esp_err_t err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &gOtaHandle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_ota_begin failed: %s", esp_err_to_name(err));
        lastError_ = ble::kOtaErrFlashWrite;
        otaState_  = ble::kOtaStateError;
        if (hooks_.onOtaStop != nullptr) {
            hooks_.onOtaStop(hooks_.ctx);
        }
        notifyStatus();
        return;
    }

    gOtaHandleOpen = true;
    gTargetPart    = target;
    if (!shaStart()) {
        ESP_LOGE(kTag, "SHA-256 init failed");
        abortActiveSessionLocked(ble::kOtaErrImageVerify);
        notifyStatus();
        return;
    }

    portENTER_CRITICAL(&gOtaMux);
    std::memcpy(expectedSha256_, data + 5, ble::kOtaSha256Bytes);
    totalBytes_         = imgSize;
    bytesWritten_       = 0;
    stageLen_           = 0;
    stageReadyForFlush_ = false;
    lastError_          = ble::kOtaErrNone;
    otaState_           = ble::kOtaStateReceiving;
    portEXIT_CRITICAL(&gOtaMux);

    ESP_LOGI(kTag, "OTA BEGIN: target=%s (0x%06lx, max=%luB), image=%luB",
             target->label, static_cast<unsigned long>(target->address),
             static_cast<unsigned long>(target->size), static_cast<unsigned long>(imgSize));
    notifyStatus();
}

void AppOta::handleStageFlush() {
    size_t   lenToWrite = 0;
    uint32_t writeOff   = 0;

    portENTER_CRITICAL(&gOtaMux);
    if (otaState_ == ble::kOtaStateReceiving && stageReadyForFlush_ && stageLen_ > 0) {
        lenToWrite = stageLen_;
        writeOff   = bytesWritten_;
    }
    portEXIT_CRITICAL(&gOtaMux);

    if (lenToWrite == 0) {
        return;
    }

    lastActivityMs_ = millis();

    // 首包魔数检查（ESP32 固件头首字节固定为 0xE9）
    if (writeOff == 0 && stageBuf_[0] != ESP_IMAGE_HEADER_MAGIC) {
        ESP_LOGE(kTag, "Invalid ESP32 image magic: 0x%02X", stageBuf_[0]);
        abortActiveSessionLocked(ble::kOtaErrBadMagic);
        notifyStatus();
        return;
    }

    const esp_err_t err = esp_ota_write(gOtaHandle, stageBuf_, lenToWrite);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_ota_write failed at %lu: %s",
                 static_cast<unsigned long>(writeOff), esp_err_to_name(err));
        abortActiveSessionLocked(ble::kOtaErrFlashWrite);
        notifyStatus();
        return;
    }

    (void)shaUpdate(stageBuf_, lenToWrite);

    portENTER_CRITICAL(&gOtaMux);
    bytesWritten_ += static_cast<uint32_t>(lenToWrite);
    stageLen_           = 0;
    stageReadyForFlush_ = false;
    lastError_          = ble::kOtaErrNone;
    portEXIT_CRITICAL(&gOtaMux);

    // 窗口落盘完成，推送 ACK（携带精确 bytesReceived）让主机继续发送下一 4KB 窗口
    notifyStatus();
}

void AppOta::handleCmdFinish() {
    // 若最后有未满窗口的残余数据，先刷盘
    portENTER_CRITICAL(&gOtaMux);
    if (otaState_ == ble::kOtaStateReceiving && stageLen_ > 0) {
        stageReadyForFlush_ = true;
    }
    portEXIT_CRITICAL(&gOtaMux);
    handleStageFlush();

    if (otaState_ != ble::kOtaStateReceiving || !gOtaHandleOpen || gTargetPart == nullptr) {
        lastError_ = ble::kOtaErrInvalidState;
        notifyStatus();
        return;
    }

    if (bytesWritten_ != totalBytes_) {
        ESP_LOGE(kTag, "OTA size mismatch: got %lu, expected %lu",
                 static_cast<unsigned long>(bytesWritten_), static_cast<unsigned long>(totalBytes_));
        abortActiveSessionLocked(ble::kOtaErrSizeMismatch);
        notifyStatus();
        return;
    }

    otaState_ = ble::kOtaStateVerifying;

    uint8_t actualSha256[ble::kOtaSha256Bytes] = {};
    if (!shaFinish(actualSha256) ||
        std::memcmp(actualSha256, expectedSha256_, ble::kOtaSha256Bytes) != 0) {
        ESP_LOGE(kTag, "OTA SHA-256 mismatch!");
        abortActiveSessionLocked(ble::kOtaErrSha256Mismatch);
        notifyStatus();
        return;
    }

    esp_err_t err = esp_ota_end(gOtaHandle);
    gOtaHandleOpen = false;
    gOtaHandle     = 0;
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_ota_end verification failed: %s", esp_err_to_name(err));
        otaState_  = ble::kOtaStateError;
        lastError_ = ble::kOtaErrImageVerify;
        if (hooks_.onOtaStop != nullptr) {
            hooks_.onOtaStop(hooks_.ctx);
        }
        notifyStatus();
        return;
    }

    // 标记下一启动镜像为“BLE 新刷待确认”，要求重启后 60 秒内完成 BLE 重连确认，否则自动回滚
    nvsWriteU8(kKeyNeedConf, 1);
    nvsWriteU8(kKeyBootCnt, 0);
    if (!isBootloader_) {
        nvsWriteU8(kKeyLastSlot, runningSlot_);
    }

    err = esp_ota_set_boot_partition(gTargetPart);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        nvsWriteU8(kKeyNeedConf, 0);
        otaState_  = ble::kOtaStateError;
        lastError_ = ble::kOtaErrSetBoot;
        if (hooks_.onOtaStop != nullptr) {
            hooks_.onOtaStop(hooks_.ctx);
        }
        notifyStatus();
        return;
    }

    otaState_         = ble::kOtaStateReadyReboot;
    lastError_        = ble::kOtaErrNone;
    rollbackOnReboot_ = false;
    rebootScheduled_  = true;
    rebootAtMs_       = millis() + 350U;

    ESP_LOGI(kTag, "OTA SUCCESS! SHA-256 verified (%luB), switching to %s and rebooting...",
             static_cast<unsigned long>(bytesWritten_), gTargetPart->label);
    notifyStatus();
}

void AppOta::handleCmdAbort(bool notifyClient) {
    abortActiveSessionLocked(ble::kOtaErrNone);
    otaState_ = ble::kOtaStateIdle;
    if (notifyClient) {
        notifyStatus();
    }
}

void AppOta::abortActiveSessionLocked(uint8_t errCode) {
    if (gOtaHandleOpen) {
        (void)esp_ota_abort(gOtaHandle);
        gOtaHandleOpen = false;
        gOtaHandle     = 0;
    }
    shaAbort();
    gTargetPart = nullptr;

    portENTER_CRITICAL(&gOtaMux);
    stageLen_           = 0;
    stageReadyForFlush_ = false;
    bytesWritten_       = 0;
    totalBytes_         = 0;
    lastError_          = errCode;
    otaState_           = (errCode == ble::kOtaErrNone) ? ble::kOtaStateIdle : ble::kOtaStateError;
    portEXIT_CRITICAL(&gOtaMux);

    if (hooks_.onOtaStop != nullptr) {
        hooks_.onOtaStop(hooks_.ctx);
    }
}

bool AppOta::confirmRunningImage() {
    if (isBootloader_) {
        lastError_ = ble::kOtaErrInvalidState;
        return false;
    }
    nvsWriteU8(kKeyNeedConf, 0);
    nvsWriteU8(kKeyBootCnt, 0);
    if (pendingVerify_) {
        const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "esp_ota_mark_app_valid_cancel_rollback failed: %s", esp_err_to_name(err));
            lastError_ = ble::kOtaErrSetBoot;
            return false;
        }
        pendingVerify_  = false;
        needBleConfirm_ = false;
        ESP_LOGI(kTag, "Confirmed running slot %s! Auto-rollback cancelled.", slotName(runningSlot_));
    }
    lastError_ = ble::kOtaErrNone;
    return true;
}

bool AppOta::enterBootloader() {
    if (isBootloader_) {
        lastError_ = ble::kOtaErrNone;
        notifyStatus();
        return true;
    }
    const esp_partition_t* factory =
        esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
    if (factory == nullptr) {
        lastError_ = ble::kOtaErrNoPartition;
        return false;
    }
    if (hooks_.onOtaStart != nullptr) {
        hooks_.onOtaStart(hooks_.ctx);
    }
    nvsWriteU8(kKeyLastSlot, runningSlot_);
    nvsWriteU8(kKeyBootCnt, 0);
    if (esp_ota_set_boot_partition(factory) != ESP_OK) {
        lastError_ = ble::kOtaErrSetBoot;
        return false;
    }
    otaState_         = ble::kOtaStateReadyReboot;
    lastError_        = ble::kOtaErrNone;
    rollbackOnReboot_ = false;
    rebootScheduled_  = true;
    rebootAtMs_       = millis() + 300U;
    ESP_LOGI(kTag, "Switching to immutable factory BLE bootloader...");
    notifyStatus();
    return true;
}

bool AppOta::exitBootloader() {
    if (!isBootloader_) {
        lastError_ = ble::kOtaErrInvalidState;
        return false;
    }
    const esp_partition_t* app = findBootableAppPartition();
    if (app == nullptr) {
        lastError_ = ble::kOtaErrNoPartition;
        return false;
    }
    // 退出救砖返回已有业务应用，不需要重新走 60s BLE 强确认
    nvsWriteU8(kKeyNeedConf, 0);
    nvsWriteU8(kKeyBootCnt, 0);
    if (esp_ota_set_boot_partition(app) != ESP_OK) {
        lastError_ = ble::kOtaErrSetBoot;
        return false;
    }
    otaState_         = ble::kOtaStateReadyReboot;
    lastError_        = ble::kOtaErrNone;
    rollbackOnReboot_ = false;
    rebootScheduled_  = true;
    rebootAtMs_       = millis() + 300U;
    ESP_LOGI(kTag, "Exiting factory bootloader -> %s", app->label);
    notifyStatus();
    return true;
}

bool AppOta::triggerRollback() {
    if (isBootloader_) {
        return exitBootloader();
    }
    if (!esp_ota_check_rollback_is_possible()) {
        lastError_ = ble::kOtaErrNoRollback;
        return false;
    }
    if (hooks_.onOtaStart != nullptr) {
        hooks_.onOtaStart(hooks_.ctx);
    }
    nvsWriteU8(kKeyNeedConf, 0);
    otaState_         = ble::kOtaStateReadyReboot;
    lastError_        = ble::kOtaErrNone;
    rollbackOnReboot_ = true;
    rebootScheduled_  = true;
    rebootAtMs_       = millis() + 300U;
    ESP_LOGW(kTag, "Manual rollback scheduled...");
    notifyStatus();
    return true;
}

bool AppOta::isTransferActive() const {
    return otaState_ == ble::kOtaStateReceiving || otaState_ == ble::kOtaStateVerifying ||
           otaState_ == ble::kOtaStateReadyReboot;
}

bool AppOta::isPendingVerify() const {
    return pendingVerify_;
}

void AppOta::clearBootCountIfStable() {
    if (bootCountCleared_ || isBootloader_) {
        return;
    }
    if (millis() - bootStartMs_ >= ble::kOtaRescueWindowMs) {
        bootCountCleared_ = true;
        if (nvsReadU8(kKeyBootCnt, 0) != 0) {
            nvsWriteU8(kKeyBootCnt, 0);
            ESP_LOGI(kTag, "Boot stable (>=%lums), cleared rapid power-cycle counter",
                     static_cast<unsigned long>(ble::kOtaRescueWindowMs));
        }
    }
}

void AppOta::checkPendingVerifyWatchdog() {
    if (!pendingVerify_ || !needBleConfirm_ || isBootloader_ || rebootScheduled_) {
        return;
    }
    const uint32_t elapsedSec = (millis() - bootStartMs_) / 1000U;
    if (elapsedSec >= ble::kOtaConfirmTimeoutS) {
        ESP_LOGE(kTag, "PENDING_VERIFY confirmation timeout (%lus)! Rolling back to previous firmware!",
                 static_cast<unsigned long>(ble::kOtaConfirmTimeoutS));
        nvsWriteU8(kKeyNeedConf, 0);
        if (hooks_.onOtaStart != nullptr) {
            hooks_.onOtaStart(hooks_.ctx);
        }
        (void)esp_ota_mark_app_invalid_rollback_and_reboot();
        // 若无上一版可回滚，兜底重启
        esp_restart();
    }
}

void AppOta::checkBootloaderIdleExit() {
    if (!isBootloader_ || !hasValidApp_ || rebootScheduled_) {
        return;
    }
    // 只要有 BLE 连接或正在刷机，永不触发空闲退出
    if ((ble_ != nullptr && ble_->isConnected()) || isTransferActive()) {
        lastActivityMs_ = millis();
        return;
    }
    const uint32_t idleSec = (millis() - lastActivityMs_) / 1000U;
    if (idleSec >= ble::kOtaBootIdleExitS) {
        ESP_LOGI(kTag, "Factory bootloader idle for %lus with valid app, auto-exiting...",
                 static_cast<unsigned long>(idleSec));
        (void)exitBootloader();
    }
}

ble::OtaStatusPacket AppOta::buildStatus() const {
    ble::OtaStatusPacket pkt{};
    pkt.protoVer    = ble::kOtaProtocolVersion;
    pkt.runningSlot = runningSlot_;

    uint8_t flags = 0;
    if (pendingVerify_) flags |= ble::kOtaFlagPendingVerify;
    if (needBleConfirm_) flags |= ble::kOtaFlagNeedBleConfirm;
    if (isBootloader_) flags |= ble::kOtaFlagIsBootloader;
    if (hasValidApp_) flags |= ble::kOtaFlagHasValidApp;
    pkt.flags = flags;

    if (pendingVerify_ && needBleConfirm_) {
        const uint32_t elapsed = (millis() - bootStartMs_) / 1000U;
        pkt.confirmRemainSec   = (elapsed < ble::kOtaConfirmTimeoutS)
                                     ? static_cast<uint8_t>(ble::kOtaConfirmTimeoutS - elapsed)
                                     : 0;
    } else {
        pkt.confirmRemainSec = 0;
    }

    pkt.chunkWindowBytes = ble::kOtaWindowBytes;
    pkt.maxSlotBytes     = maxTargetBytes_;
    pkt.fwVersionCode    = ble::kFirmwareVersion;

    portENTER_CRITICAL(&gOtaMux);
    pkt.otaState      = otaState_;
    pkt.lastError     = lastError_;
    pkt.bytesReceived = bytesWritten_;
    pkt.totalBytes    = totalBytes_;
    portEXIT_CRITICAL(&gOtaMux);

    return pkt;
}

void AppOta::notifyStatus() {
    if (ble_ == nullptr || !ble_->isOtaCtrlSubscribed()) {
        return;
    }
    const ble::OtaStatusPacket pkt = buildStatus();
    (void)ble_->notifyOtaCtrl(reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
}

const char* AppOta::slotName(uint8_t slot) {
    switch (slot) {
        case ble::kOtaSlotFactory: return "factory";
        case ble::kOtaSlotOta0:    return "ota_0";
        case ble::kOtaSlotOta1:    return "ota_1";
        default:                   return "unknown";
    }
}

const char* AppOta::stateName(uint8_t state) {
    switch (state) {
        case ble::kOtaStateIdle:        return "IDLE";
        case ble::kOtaStateReceiving:   return "RECEIVING";
        case ble::kOtaStateVerifying:   return "VERIFYING";
        case ble::kOtaStateReadyReboot: return "READY_REBOOT";
        case ble::kOtaStateError:       return "ERROR";
        default:                        return "UNKNOWN";
    }
}

const char* AppOta::errorName(uint8_t err) {
    switch (err) {
        case ble::kOtaErrNone:           return "OK";
        case ble::kOtaErrInvalidParam:   return "INVALID_PARAM";
        case ble::kOtaErrInvalidState:   return "INVALID_STATE";
        case ble::kOtaErrNoPartition:    return "NO_PARTITION";
        case ble::kOtaErrImageTooLarge:  return "IMAGE_TOO_LARGE";
        case ble::kOtaErrBadMagic:       return "BAD_MAGIC";
        case ble::kOtaErrOffsetMismatch: return "OFFSET_MISMATCH";
        case ble::kOtaErrFlashWrite:     return "FLASH_WRITE";
        case ble::kOtaErrSizeMismatch:   return "SIZE_MISMATCH";
        case ble::kOtaErrSha256Mismatch: return "SHA256_MISMATCH";
        case ble::kOtaErrImageVerify:    return "IMAGE_VERIFY";
        case ble::kOtaErrSetBoot:        return "SET_BOOT";
        case ble::kOtaErrNoRollback:     return "NO_ROLLBACK";
        case ble::kOtaErrBusy:           return "BUSY";
        default:                         return "UNKNOWN";
    }
}

}  // namespace ft817pp

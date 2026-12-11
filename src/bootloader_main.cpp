#include <Arduino.h>
#include <esp_system.h>

#include <cstring>

#include "app/app_ota.h"
#include "ble_protocol.h"
#include "drv_ble.h"
#include "pins.h"

// ============================================================================
// ft817pp 不可变 factory 独立 BLE 救砖 Bootloader (广播名: ft817pp-boot)
// 仅运行 NimBLE + OTA Flash 写入，不加载音频/CAT 业务代码，永不被 OTA 覆盖。
// ============================================================================

namespace {

using namespace ft817pp;

DrvBle gBle;
AppOta gOta;

void onBleConnect(void* /*ctx*/) {
    gOta.onBleConnect();
}

void onBleDisconnect(int /*reason*/, void* /*ctx*/) {
    gOta.onBleDisconnect();
}

void onBleOtaCtrlSub(bool subscribed, void* /*ctx*/) {
    gOta.onOtaCtrlSubscribe(subscribed);
}

void onBleOtaCtrlWrite(const uint8_t* data, size_t len, void* /*ctx*/) {
    gOta.onOtaCtrlWrite(data, len);
}

size_t onBleOtaCtrlRead(uint8_t* outBuf, size_t maxLen, void* /*ctx*/) {
    return gOta.onOtaCtrlRead(outBuf, maxLen);
}

void onBleOtaDataWrite(const uint8_t* data, size_t len, void* /*ctx*/) {
    gOta.onOtaDataWrite(data, len);
}

void printBootStatus() {
    const BleLinkInfo          link = gBle.linkInfo();
    const ble::OtaStatusPacket ost  = gOta.buildStatus();
    Serial.printf("[BOOTLOADER] Name='%s', Connected=%d (MTU=%u, PHY=%uM/%uM), "
                  "Slot=%s, State=%s, Err=%s, Recv=%lu/%lu, HasApp=%d\n",
                  ble::kBootDeviceName, link.connected ? 1 : 0, link.mtu, link.txPhy, link.rxPhy,
                  AppOta::slotName(ost.runningSlot), AppOta::stateName(ost.otaState),
                  AppOta::errorName(ost.lastError), static_cast<unsigned long>(ost.bytesReceived),
                  static_cast<unsigned long>(ost.totalBytes),
                  (ost.flags & ble::kOtaFlagHasValidApp) ? 1 : 0);
}

}  // namespace

void setup() {
    // 1. 最高优先级：永久拉低硬件 PTT，TX PWM 引脚设为高阻静音
    pinMode(PIN_PTT, OUTPUT);
    digitalWrite(PIN_PTT, LOW);
    pinMode(PIN_AUDIO_DAC, INPUT);

    // 2. 清零快速开关机救砖计数
    AppOta::checkEarlyBootRescue(true);

    // 3. 轻量串口提示（无头模式下不阻塞超过 500ms）
    Serial.begin(115200);
    const uint32_t t0 = millis();
    while (!Serial && (millis() - t0 < 500U)) {
        delay(10);
    }

    // 4. 初始化 OTA 引擎与极简 NimBLE GATT (仅 OTA_CTRL + OTA_DATA)
    OtaHooks hooks{};
    gOta.begin(gBle, true, hooks);

    BleCallbacks cbs{};
    cbs.onConnect          = onBleConnect;
    cbs.onDisconnect       = onBleDisconnect;
    cbs.onOtaCtrlSubscribe = onBleOtaCtrlSub;
    cbs.onOtaCtrlWrite     = onBleOtaCtrlWrite;
    cbs.onOtaCtrlRead      = onBleOtaCtrlRead;
    cbs.onOtaDataWrite     = onBleOtaDataWrite;

    const bool bleOk = gBle.begin(cbs, ble::kBootDeviceName, true);
    if (Serial) {
        delay(50);
        Serial.printf("\n========================================================\n");
        Serial.printf("  ft817pp Immutable BLE Recovery Bootloader (factory)\n");
        Serial.printf("  BLE='%s' (%s), PTT=LOCKED LOW, FreeHeap=%luB\n",
                      ble::kBootDeviceName, bleOk ? "OK" : "FAIL",
                      static_cast<unsigned long>(ESP.getFreeHeap()));
        Serial.printf("  Serial cmds: status | exit | reboot\n");
        Serial.printf("========================================================\n");
        printBootStatus();
    }
}

void loop() {
    gOta.tick();

    if (Serial.available() > 0) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        if (cmd == "status" || cmd == "info") {
            printBootStatus();
        } else if (cmd == "exit") {
            if (!gOta.exitBootloader()) {
                Serial.println("[BOOTLOADER] No valid app slot to exit to.");
            }
        } else if (cmd == "reboot") {
            esp_restart();
        }
    }

    delay(2);
}

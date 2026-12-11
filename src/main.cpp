#include <Arduino.h>
#include <esp_system.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/app_audio_bridge.h"
#include "app/app_cat_bridge.h"
#include "app/app_ota.h"
#include "ble_protocol.h"
#include "drv_audio.h"
#include "drv_ble.h"
#include "drv_radio_ft817.h"
#include "ft817_cat.h"
#include "pins.h"

namespace {

using namespace ft817pp;

DrvRadioFt817  gRadio;
DrvAudio       gAudio;
DrvBle         gBle;
AppAudioBridge gAudioBridge;
AppCatBridge   gCatBridge;
AppOta         gOta;

char   gLineBuf[128];
size_t gLineLen = 0;

void onOtaStart(void* /*ctx*/) {
    // 最高优先级安全策略：进入 OTA 立即强制关断 PTT 并停止收发音频流
    gCatBridge.onBleDisconnect();
    gAudioBridge.suspendForDiagnostics();
}

void onOtaStop(void* /*ctx*/) {
    gAudioBridge.resumeFromDiagnostics();
}

// BLE 驱动事件分发到应用桥接层
void onBleConnect(void* /*ctx*/) {
    gAudioBridge.onBleConnect();
    gCatBridge.onBleConnect();
    gOta.onBleConnect();
}

void onBleDisconnect(int /*reason*/, void* /*ctx*/) {
    // 顺序关键：第一时间执行 CAT/PTT 紧急关断与 TX 静音
    gCatBridge.onBleDisconnect();
    gAudioBridge.onBleDisconnect();
    gOta.onBleDisconnect();
}

void onBleAudioRxSub(bool subscribed, void* /*ctx*/) {
    if (gOta.isTransferActive()) {
        return;
    }
    gAudioBridge.onAudioRxSubscribe(subscribed);
    gCatBridge.onLinkParamsUpdated();
}

void onBleAudioTxWrite(const uint8_t* data, size_t len, void* /*ctx*/) {
    if (gOta.isTransferActive()) {
        return;
    }
    gAudioBridge.onAudioTxPacket(data, len);
}

void onBleCatTxWrite(const uint8_t* data, size_t len, void* /*ctx*/) {
    if (gOta.isTransferActive()) {
        return;
    }
    gCatBridge.onCatTxWrite(data, len);
}

void onBleCtrlWrite(const uint8_t* data, size_t len, void* /*ctx*/) {
    if (gOta.isTransferActive()) {
        return;
    }
    gCatBridge.onCtrlWrite(data, len);
}

size_t onBleCtrlRead(uint8_t* outBuf, size_t maxLen, void* /*ctx*/) {
    return gCatBridge.onCtrlRead(outBuf, maxLen);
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

void onBleLinkParamsUpdated(void* /*ctx*/) {
    gCatBridge.onLinkParamsUpdated();
}

bool checkSerialAbort() {
    gRadio.tick();
    if (Serial.available() > 0) {
        while (Serial.available() > 0) {
            (void)Serial.read();
        }
        return true;
    }
    return false;
}

const char* resetReasonStr(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON:  return "POWERON";
        case ESP_RST_EXT:      return "EXT_PIN";
        case ESP_RST_SW:       return "SW_RESET";
        case ESP_RST_PANIC:    return "PANIC";
        case ESP_RST_INT_WDT:  return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT:      return "OTHER_WDT";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        case ESP_RST_USB:      return "USB_RESET";
        default:               return "OTHER";
    }
}

void printHelp() {
    Serial.println();
    Serial.println("================ ft817pp BLE 音频/CAT 桥接控制台 ================");
    Serial.println("  ble                          查看 BLE 链路状态 (PHY/MTU/间隔/收发统计)");
    Serial.println("  info                         打印硬件引脚/内存/复位原因/状态");
    Serial.println("  adc [sec]                    测 D0 直流偏置、峰峰值、RMS、频率");
    Serial.println("  rec_pcm [sec] [gain]         通过串口录制 8kHz 16-bit PCM");
    Serial.println("  cat scan                     自动探测 FT-817 波特率并保存到 NVS");
    Serial.println("  cat baud <4800|9600|38400>   设置 CAT 波特率并保存到 NVS");
    Serial.println("  cat freq / rx / tx           读取电台频率模式 / S表 / PO表");
    Serial.println("  cat raw b0 b1 b2 b3 b4       发送任意 5 字节 HEX 指令");
    Serial.println("  tone [hz] [amp%] [sec]       D1 输出单音 (不拉PTT)");
    Serial.println("  chirp [f0] [f1] [ms] [amp%]  D1 后台循环扫频 (chirp off 停止)");
    Serial.println("  sweep / loop [amp%]          D1 步进扫频 / D1->D0 环回测试");
    Serial.println("  ptt pulse/on/off/tone        硬件 D4 PTT 测试 (带硬超时保护)");
    Serial.println("  ota [confirm|boot|rollback]  查看 OTA 槽位/手动确认/进救砖 Bootloader/回滚");
    Serial.println("  help                         显示本帮助");
    Serial.println("=================================================================");
}

void printBleStatus() {
    const BleLinkInfo      link = gBle.linkInfo();
    const AudioBridgeStats ast  = gAudioBridge.stats();
    const CatBridgeStats   cst  = gCatBridge.stats();

    Serial.println();
    Serial.printf("BLE State   : %s (Name='%s', Svc=%s)\n",
                  link.connected ? "CONNECTED" : "ADVERTISING",
                  ble::kDeviceName, ble::kServiceUuidStr);
    Serial.printf("BLE Link    : MTU=%u, PHY=TX:%uM/RX:%uM, DLE=%uB, Interval=%.2fms\n",
                  link.mtu, link.txPhy, link.rxPhy, link.maxTxOctets,
                  link.connIntervalUnits * 1.25f);
    Serial.printf("Subscribes  : AUDIO_RX=%d, CAT_RX=%d, CTRL_STATUS=%d\n",
                  link.audioRxSubscribed ? 1 : 0,
                  link.catRxSubscribed ? 1 : 0,
                  link.ctrlSubscribed ? 1 : 0);
    Serial.printf("Audio RX    : streaming=%d, gain=%ux, sent=%lu, dropped=%lu, adc_ovf=%lu\n",
                  ast.rxStreaming ? 1 : 0,
                  static_cast<unsigned>(ast.rxGain),
                  static_cast<unsigned long>(ast.rxFramesSent),
                  static_cast<unsigned long>(ast.rxFramesDropped),
                  static_cast<unsigned long>(gAudio.rxOverflowCount()));
    Serial.printf("Audio TX    : playing=%d, gain=%u%%, buf=%ums, pkts=%lu, gaps=%lu, underruns=%lu\n",
                  ast.txPlaying ? 1 : 0,
                  static_cast<unsigned>(ast.txGainPct),
                  ast.txBufferedMs,
                  static_cast<unsigned long>(ast.txPacketsRecv),
                  static_cast<unsigned long>(ast.txSeqGaps),
                  static_cast<unsigned long>(ast.txUnderruns));
    Serial.printf("CAT / PTT   : baud=%lu, tx=%luB, rx=%luB, ctrl=%lu, PTT=%s%s (TOT=%lus)\n",
                  static_cast<unsigned long>(gRadio.baud()),
                  static_cast<unsigned long>(cst.catTxBytes),
                  static_cast<unsigned long>(cst.catRxBytes),
                  static_cast<unsigned long>(cst.ctrlCmds),
                  gRadio.isPttActive() ? "ON" : "OFF",
                  cst.autoPttOn ? " (AUTO)" : "",
                  static_cast<unsigned long>(gRadio.hardTotMs() / 1000U));
}

void printInfo() {
    Serial.println();
    Serial.printf("Board       : Seeed Studio XIAO ESP32-C3 (CPU %lu MHz, BLE 5.0 Only)\n",
                  static_cast<unsigned long>(getCpuFrequencyMhz()));
    Serial.printf("ResetReason : %s\n", resetReasonStr(esp_reset_reason()));
    Serial.printf("Free Heap   : %lu bytes (MinFree %lu bytes)\n",
                  static_cast<unsigned long>(ESP.getFreeHeap()),
                  static_cast<unsigned long>(ESP.getMinFreeHeap()));
    Serial.printf("Pins        : RX_ADC=D0(GPIO%d), TX_PWM=D1(GPIO%d), CAT_TX=D2(GPIO%d), "
                  "CAT_RX=D3(GPIO%d), PTT=D4(GPIO%d)\n",
                  PIN_AUDIO_ADC, PIN_AUDIO_DAC, PIN_CAT_TX, PIN_CAT_RX, PIN_PTT);
    Serial.printf("CAT UART1   : %lu bps, 8N2\n", static_cast<unsigned long>(gRadio.baud()));
    Serial.printf("TX PWM      : %lu Hz, %u-bit + %lu Hz SD\n",
                  static_cast<unsigned long>(kAudioPwmCarrierHz),
                  kAudioPwmResolution,
                  static_cast<unsigned long>(kAudioTxSampleRateHz));
    const ble::OtaStatusPacket ost = gOta.buildStatus();
    Serial.printf("OTA Slot    : %s (state=%s, pendingVerify=%d, confirmRemain=%us, maxSlot=%luKB)\n",
                  AppOta::slotName(ost.runningSlot), AppOta::stateName(ost.otaState),
                  (ost.flags & ble::kOtaFlagPendingVerify) ? 1 : 0,
                  static_cast<unsigned>(ost.confirmRemainSec),
                  static_cast<unsigned long>(ost.maxSlotBytes / 1024U));
    Serial.printf("PTT State   : %s\n", gRadio.isPttActive() ? "ON (TX)" : "OFF (RX)");
    printBleStatus();
}

void printVuBar(int32_t vppMv) {
    constexpr int kWidth = 24;
    int bars = (vppMv * kWidth) / 2000;
    if (bars < 0) bars = 0;
    if (bars > kWidth) bars = kWidth;
    Serial.print('[');
    for (int i = 0; i < kWidth; ++i) {
        Serial.print(i < bars ? '#' : '.');
    }
    Serial.print(']');
}

void cmdAdc(int argc, char* argv[]) {
    gAudioBridge.suspendForDiagnostics();
    uint32_t seconds = 1;
    if (argc >= 2) {
        seconds = static_cast<uint32_t>(strtoul(argv[1], nullptr, 10));
        if (seconds == 0) seconds = 1;
        if (seconds > 60) seconds = 60;
    }

    const uint32_t iterations = (seconds == 1) ? 1U : (seconds * 4U);
    if (iterations > 1) {
        Serial.printf("[ADC] 连续监控 D0(GPIO%d) %lu 秒（按任意键停止）...\n",
                      PIN_AUDIO_ADC, static_cast<unsigned long>(seconds));
    }

    RxAudioStats st{};
    for (uint32_t i = 0; i < iterations; ++i) {
        if (!gAudio.sampleRxStats(250, st)) {
            Serial.println("[ADC FAIL] ADC DMA 采样失败。");
            break;
        }
        Serial.printf("D0(GPIO%d) DC=%4ldmV  Min=%4ld  Max=%4ld  Vpp=%4ldmV  RMS=%3ldmV  "
                      "EstF=%4luHz  Fs=%luHz  ",
                      PIN_AUDIO_ADC,
                      static_cast<long>(st.dcMeanMv),
                      static_cast<long>(st.minMv),
                      static_cast<long>(st.maxMv),
                      static_cast<long>(st.vppMv),
                      static_cast<long>(st.rmsMv),
                      static_cast<unsigned long>(st.estFreqHz),
                      static_cast<unsigned long>(st.actualSampleRateHz));
        printVuBar(st.vppMv);
        Serial.println();

        if (iterations > 1 && checkSerialAbort()) {
            Serial.println("[ADC] 已中止。");
            break;
        }
    }
    gAudioBridge.resumeFromDiagnostics();
}

void printFreqMode(const FreqModeStatus& fm) {
    const uint32_t mhz = fm.freqHz / 1000000U;
    const uint32_t rem = fm.freqHz % 1000000U;
    Serial.printf("[CAT OK] Freq = %lu.%06lu MHz | Mode = %s (0x%02X) | Raw: %02X %02X %02X %02X %02X\n",
                  static_cast<unsigned long>(mhz),
                  static_cast<unsigned long>(rem),
                  cat::modeToString(fm.rawMode),
                  fm.rawMode,
                  fm.rawBytes[0], fm.rawBytes[1], fm.rawBytes[2], fm.rawBytes[3], fm.rawBytes[4]);
}

void writePcmChunkToSerial(const int16_t* samples, size_t count) {
    const auto* bytes     = reinterpret_cast<const uint8_t*>(samples);
    size_t      remaining = count * sizeof(int16_t);
    while (remaining > 0) {
        const size_t written = Serial.write(bytes, remaining);
        if (written > 0) {
            bytes += written;
            remaining -= written;
        } else {
            delay(1);
        }
    }
}

void cmdRecPcm(int argc, char* argv[]) {
    gAudioBridge.suspendForDiagnostics();
    uint32_t seconds = 10;
    uint8_t  gain    = 1;
    if (argc >= 2) seconds = static_cast<uint32_t>(strtoul(argv[1], nullptr, 10));
    if (argc >= 3) gain    = static_cast<uint8_t>(strtoul(argv[2], nullptr, 10));
    if (seconds == 0) seconds = 10;
    if (seconds > 30) seconds = 30;
    if (gain == 0) gain = 1;
    if (gain > 8) gain = 8;

    const uint32_t totalSamples = seconds * kAudioBasebandRateHz;
    Serial.printf("AUDIO_START sr=%lu ch=1 bits=16 samples=%lu gain=%u\n",
                  static_cast<unsigned long>(kAudioBasebandRateHz),
                  static_cast<unsigned long>(totalSamples),
                  gain);
    Serial.flush();

    RxRecordStats stats{};
    const bool    ok = gAudio.recordRxPcm8k(seconds, gain, writePcmChunkToSerial, stats);
    Serial.flush();
    Serial.printf("AUDIO_END ok=%d samples=%lu dc_mv=%ld raw_min=%ld raw_max=%ld pcm_peak=%ld "
                  "overflows=%lu elapsed_ms=%lu\n",
                  ok ? 1 : 0,
                  static_cast<unsigned long>(stats.samplesOut),
                  static_cast<long>(stats.dcMeanMv),
                  static_cast<long>(stats.rawMin),
                  static_cast<long>(stats.rawMax),
                  static_cast<long>(stats.pcmPeak),
                  static_cast<unsigned long>(stats.overflows),
                  static_cast<unsigned long>(stats.elapsedMs));
    gAudioBridge.resumeFromDiagnostics();
}

void cmdCat(int argc, char* argv[]) {
    if (argc < 2) {
        Serial.println("用法: cat <scan|baud|freq|rx|tx|raw>");
        return;
    }

    gCatBridge.suspendCatPassthrough(true);

    if (strcmp(argv[1], "scan") == 0) {
        Serial.println("[CAT] 正在依次探测 4800 / 9600 / 38400 bps (8N2)...");
        uint32_t       detected = 0;
        FreqModeStatus fm{};
        if (gRadio.probeBaud(detected, fm)) {
            gCatBridge.saveCatBaud(detected);
            Serial.printf("[CAT] 探测成功！波特率锁定为 %lu bps（已保存至 NVS）\n",
                          static_cast<unsigned long>(detected));
            printFreqMode(fm);
        } else {
            Serial.println("[CAT FAIL] 三个波特率均无有效应答。");
        }
    } else if (strcmp(argv[1], "baud") == 0) {
        if (argc < 3) {
            Serial.printf("当前 CAT 波特率: %lu bps\n", static_cast<unsigned long>(gRadio.baud()));
        } else {
            const uint32_t b = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
            if (b != 4800 && b != 9600 && b != 38400) {
                Serial.println("FT-817 支持波特率: 4800 / 9600 / 38400");
            } else {
                gRadio.setBaud(b);
                gCatBridge.saveCatBaud(b);
                Serial.printf("[CAT] 已切换为 %lu bps 8N2（已保存至 NVS）\n",
                              static_cast<unsigned long>(b));
            }
        }
    } else if (strcmp(argv[1], "freq") == 0) {
        FreqModeStatus fm{};
        if (gRadio.readFreqMode(fm)) {
            printFreqMode(fm);
        } else {
            Serial.printf("[CAT FAIL] 未收到有效 5 字节频率应答 (当前 %lu 8N2)\n",
                          static_cast<unsigned long>(gRadio.baud()));
        }
    } else if (strcmp(argv[1], "rx") == 0) {
        RxStatus st{};
        if (gRadio.readRxStatus(st)) {
            Serial.printf("[CAT OK] RX Status=0x%02X | Squelch=%s | Tone=%s | S-Meter=%u/15\n",
                          st.rawByte, st.squelchClosed ? "CLOSED" : "OPEN",
                          st.toneMatched ? "MATCH" : "NO", st.sMeter);
        } else {
            Serial.println("[CAT FAIL] 读取 RX 状态超时");
        }
    } else if (strcmp(argv[1], "tx") == 0) {
        TxStatus st{};
        if (gRadio.readTxStatus(st)) {
            Serial.printf("[CAT OK] TX Status=0x%02X | PTT=%s | HiSWR=%s | Split=%s | PO=%u/15\n",
                          st.rawByte, st.txActive ? "TX_ON" : "RX",
                          st.highSwr ? "YES" : "NO", st.splitOn ? "ON" : "OFF", st.poMeter);
        } else {
            Serial.println("[CAT FAIL] 读取 TX 状态超时");
        }
    } else if (strcmp(argv[1], "raw") == 0) {
        if (argc < 7) {
            Serial.println("用法: cat raw <b0> <b1> <b2> <b3> <b4>");
        } else {
            uint8_t cmd[5] = {};
            for (int i = 0; i < 5; ++i) {
                cmd[i] = static_cast<uint8_t>(strtoul(argv[2 + i], nullptr, 16));
            }
            uint8_t      resp[16] = {};
            const size_t n        = gRadio.sendRawCat(cmd, resp, sizeof(resp), 300);
            Serial.printf("[CAT RAW] TX: %02X %02X %02X %02X %02X -> RX (%u bytes):",
                          cmd[0], cmd[1], cmd[2], cmd[3], cmd[4], static_cast<unsigned>(n));
            for (size_t i = 0; i < n; ++i) {
                Serial.printf(" %02X", resp[i]);
            }
            Serial.println();
        }
    } else {
        Serial.println("未知 cat 子命令，输入 help 查看帮助。");
    }

    gCatBridge.suspendCatPassthrough(false);
}

void cmdChirp(int argc, char* argv[]) {
    if (argc >= 2 && strcmp(argv[1], "off") == 0) {
        gAudio.stopChirpLoop();
        gAudioBridge.resumeFromDiagnostics();
        Serial.println("[CHIRP] 已停止扫频，D1 恢复中点静音。");
        return;
    }

    gAudioBridge.suspendForDiagnostics();
    uint32_t fStart   = 100;
    uint32_t fEnd     = 3000;
    uint32_t periodMs = 10000;
    uint8_t  ampPct   = 90;

    if (argc >= 2) fStart   = static_cast<uint32_t>(strtoul(argv[1], nullptr, 10));
    if (argc >= 3) fEnd     = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
    if (argc >= 4) periodMs = static_cast<uint32_t>(strtoul(argv[3], nullptr, 10));
    if (argc >= 5) ampPct   = static_cast<uint8_t>(strtoul(argv[4], nullptr, 10));

    if (fStart < 20 || fStart > 6000 || fEnd < 20 || fEnd > 6000) {
        Serial.println("频率范围需在 20 ~ 6000 Hz");
        gAudioBridge.resumeFromDiagnostics();
        return;
    }
    if (periodMs < 200) periodMs = 200;
    if (ampPct == 0) ampPct = 90;
    if (ampPct > 100) ampPct = 100;

    if (gAudio.startChirpLoop(fStart, fEnd, periodMs, ampPct)) {
        Serial.printf("[CHIRP ON] D1(GPIO%d): %lu -> %lu Hz, period %lu ms, amp %u%%\n",
                      PIN_AUDIO_DAC, static_cast<unsigned long>(fStart),
                      static_cast<unsigned long>(fEnd), static_cast<unsigned long>(periodMs),
                      ampPct);
    } else {
        Serial.println("[CHIRP FAIL] 启动扫频失败。");
        gAudioBridge.resumeFromDiagnostics();
    }
}

void cmdTone(int argc, char* argv[]) {
    gAudioBridge.suspendForDiagnostics();
    gAudio.stopChirpLoop();
    uint32_t freqHz = 1000;
    uint8_t  ampPct = 80;
    uint32_t sec    = 3;

    if (argc >= 2) freqHz = static_cast<uint32_t>(strtoul(argv[1], nullptr, 10));
    if (argc >= 3) ampPct = static_cast<uint8_t>(strtoul(argv[2], nullptr, 10));
    if (argc >= 4) sec    = static_cast<uint32_t>(strtoul(argv[3], nullptr, 10));

    if (freqHz < 100 || freqHz > 4000) freqHz = 1000;
    if (ampPct > 100) ampPct = 100;
    if (sec == 0) sec = 1;
    if (sec > 30) sec = 30;

    Serial.printf("[TONE] D1 输出 %lu Hz, %u%%, %lu s（按任意键停止）...\n",
                  static_cast<unsigned long>(freqHz), ampPct, static_cast<unsigned long>(sec));
    const bool done = gAudio.playToneBlocking(freqHz, ampPct, sec * 1000U, checkSerialAbort);
    Serial.println(done ? "[TONE] 完成。" : "[TONE] 已停止。");
    gAudioBridge.resumeFromDiagnostics();
}

void cmdSweep() {
    gAudioBridge.suspendForDiagnostics();
    gAudio.stopChirpLoop();
    static constexpr uint32_t kFreqs[] = {300, 500, 800, 1000, 1500, 2000, 2500, 3000, 3500};
    Serial.println("[SWEEP] D1 步进扫频 300~3500 Hz...");
    for (uint32_t f : kFreqs) {
        Serial.printf("  -> %4lu Hz\n", static_cast<unsigned long>(f));
        if (!gAudio.playToneBlocking(f, 80, 800, checkSerialAbort)) {
            Serial.println("[SWEEP] 已中止。");
            break;
        }
        delay(50);
    }
    gAudioBridge.resumeFromDiagnostics();
}

void cmdLoop(int argc, char* argv[]) {
    gAudioBridge.suspendForDiagnostics();
    gAudio.stopChirpLoop();
    uint8_t ampPct = 80;
    if (argc >= 2) {
        ampPct = static_cast<uint8_t>(strtoul(argv[1], nullptr, 10));
        if (ampPct == 0) ampPct = 80;
        if (ampPct > 100) ampPct = 100;
    }

    static constexpr uint32_t kFreqs[] = {300, 500, 800, 1000, 1500, 2000, 2500, 3000, 3500};
    LoopbackResult            results[sizeof(kFreqs) / sizeof(kFreqs[0])]{};
    size_t                    count   = 0;
    int32_t                   ref1kMv = 0;

    for (uint32_t f : kFreqs) {
        LoopbackResult r{};
        if (!gAudio.runLoopbackTone(f, ampPct, 180, r, checkSerialAbort)) {
            Serial.println("[LOOP] 已中止。");
            gAudioBridge.resumeFromDiagnostics();
            return;
        }
        results[count++] = r;
        if (f == 1000) ref1kMv = r.toneVppMv;
        delay(20);
    }

    for (size_t i = 0; i < count; ++i) {
        const auto& r = results[i];
        char        relBuf[12];
        if (ref1kMv > 0 && r.toneVppMv > 0) {
            const double db = 20.0 * log10(static_cast<double>(r.toneVppMv) /
                                           static_cast<double>(ref1kMv));
            snprintf(relBuf, sizeof(relBuf), "%+6.1fdB", db);
        } else {
            snprintf(relBuf, sizeof(relBuf), "   N/A  ");
        }
        Serial.printf(" %4lu Hz | DC=%4ldmV | ToneVpp=%4ldmV | %8s | ",
                      static_cast<unsigned long>(r.freqHz), static_cast<long>(r.dcMeanMv),
                      static_cast<long>(r.toneVppMv), relBuf);
        printVuBar(r.toneVppMv);
        Serial.println();
    }
    gAudioBridge.resumeFromDiagnostics();
}

void cmdPtt(int argc, char* argv[]) {
    if (argc < 2) {
        Serial.printf("当前 PTT 状态: %s\n", gRadio.isPttActive() ? "ON" : "OFF");
        return;
    }

    if (strcmp(argv[1], "off") == 0) {
        gAudioBridge.emergencySilenceTx();
        gRadio.setPtt(false);
        Serial.println("[PTT] 已关闭 (D4=LOW)。");
        return;
    }

    if (strcmp(argv[1], "pulse") == 0) {
        uint32_t ms = 500;
        if (argc >= 3) ms = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
        if (ms < 50) ms = 50;
        if (ms > 3000) ms = 3000;
        gCatBridge.suspendCatPassthrough(true);
        gRadio.setPtt(true, ms + 200);
        delay(ms / 2);
        TxStatus txSt{};
        if (gRadio.readTxStatus(txSt)) {
            Serial.printf("  -> CAT 0xF7: PTT=%s, HiSWR=%s, PO=%u/15\n",
                          txSt.txActive ? "TX_ON" : "RX", txSt.highSwr ? "YES" : "NO",
                          txSt.poMeter);
        }
        delay(ms - (ms / 2));
        gRadio.setPtt(false);
        gCatBridge.suspendCatPassthrough(false);
        Serial.println("[PTT] 点动结束。");
        return;
    }

    if (strcmp(argv[1], "tot") == 0) {
        if (argc < 3) {
            Serial.printf("当前硬件 PTT TOT 上限: %lu s (可配范围 %lu ~ %lu s)\n",
                          static_cast<unsigned long>(gRadio.hardTotMs() / 1000U),
                          static_cast<unsigned long>(kMinPttTotSec),
                          static_cast<unsigned long>(kMaxPttTotSec));
            return;
        }
        uint32_t sec = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
        if (sec < kMinPttTotSec) sec = kMinPttTotSec;
        if (sec > kMaxPttTotSec) sec = kMaxPttTotSec;
        gRadio.setHardTotMs(sec * 1000U);
        gCatBridge.savePttTotSec(sec);
        Serial.printf("[PTT] 硬件 TOT 上限已设为 %lu s（已保存至 NVS）\n",
                      static_cast<unsigned long>(sec));
        return;
    }

    if (strcmp(argv[1], "on") == 0) {
        uint32_t sec = 5;
        if (argc >= 3) sec = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
        if (sec == 0) sec = 1;
        const uint32_t maxSec = gRadio.hardTotMs() / 1000U;
        if (sec > maxSec) sec = maxSec;
        gRadio.setPtt(true, sec * 1000U);
        Serial.printf("[PTT WARN] PTT ON (%lu s, hardTOT=%lu s)\n",
                      static_cast<unsigned long>(sec), static_cast<unsigned long>(maxSec));
        return;
    }

    if (strcmp(argv[1], "tone") == 0) {
        gAudioBridge.suspendForDiagnostics();
        uint32_t freqHz = 1000;
        uint8_t  ampPct = 50;
        uint32_t sec    = 3;
        if (argc >= 3) freqHz = static_cast<uint32_t>(strtoul(argv[2], nullptr, 10));
        if (argc >= 4) ampPct = static_cast<uint8_t>(strtoul(argv[3], nullptr, 10));
        if (argc >= 5) sec    = static_cast<uint32_t>(strtoul(argv[4], nullptr, 10));
        if (freqHz < 300 || freqHz > 3000) freqHz = 1000;
        if (ampPct > 100) ampPct = 100;
        if (sec == 0) sec = 1;
        if (sec > 10) sec = 10;

        gRadio.setPtt(true, sec * 1000U + 500U);
        delay(80);
        (void)gAudio.playToneBlocking(freqHz, ampPct, sec * 1000U, checkSerialAbort);
        gAudio.setTxMidpoint();
        gRadio.setPtt(false);
        gAudioBridge.resumeFromDiagnostics();
        Serial.println("[PTT+TONE] 已静音并关闭 PTT。");
        return;
    }

    Serial.println("未知 ptt 子命令。");
}

void cmdOta(int argc, char* argv[]) {
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        const ble::OtaStatusPacket st = gOta.buildStatus();
        Serial.printf("[OTA] Slot=%s, State=%s, Err=%s, PendingVerify=%d, NeedBleConfirm=%d, "
                      "Remain=%us, MaxSlot=%luKB, FW=0x%08lX\n",
                      AppOta::slotName(st.runningSlot), AppOta::stateName(st.otaState),
                      AppOta::errorName(st.lastError),
                      (st.flags & ble::kOtaFlagPendingVerify) ? 1 : 0,
                      (st.flags & ble::kOtaFlagNeedBleConfirm) ? 1 : 0,
                      static_cast<unsigned>(st.confirmRemainSec),
                      static_cast<unsigned long>(st.maxSlotBytes / 1024U),
                      static_cast<unsigned long>(st.fwVersionCode));
        return;
    }
    if (strcmp(argv[1], "confirm") == 0) {
        Serial.printf("[OTA] Confirm: %s\n", gOta.confirmRunningImage() ? "OK" : "FAILED");
        return;
    }
    if (strcmp(argv[1], "boot") == 0) {
        Serial.println("[OTA] Entering immutable factory BLE bootloader (ft817pp-boot)...");
        if (!gOta.enterBootloader()) {
            Serial.println("[OTA FAIL] No factory partition found.");
        }
        return;
    }
    if (strcmp(argv[1], "rollback") == 0) {
        Serial.println("[OTA] Triggering rollback to previous slot...");
        if (!gOta.triggerRollback()) {
            Serial.println("[OTA FAIL] Rollback not available.");
        }
        return;
    }
    Serial.println("用法: ota [status|confirm|boot|rollback]");
}

void processCommand(char* line) {
    char* argv[10] = {};
    int   argc     = 0;

    char* p = line;
    while (*p != '\0' && argc < 10) {
        while (*p != '\0' && isspace(static_cast<unsigned char>(*p))) ++p;
        if (*p == '\0') break;
        argv[argc++] = p;
        while (*p != '\0' && !isspace(static_cast<unsigned char>(*p))) ++p;
        if (*p != '\0') *p++ = '\0';
    }
    if (argc == 0) return;

    if (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0) {
        printHelp();
    } else if (strcmp(argv[0], "ble") == 0) {
        printBleStatus();
    } else if (strcmp(argv[0], "info") == 0) {
        printInfo();
    } else if (strcmp(argv[0], "adc") == 0) {
        cmdAdc(argc, argv);
    } else if (strcmp(argv[0], "rec_pcm") == 0) {
        cmdRecPcm(argc, argv);
    } else if (strcmp(argv[0], "cat") == 0) {
        cmdCat(argc, argv);
    } else if (strcmp(argv[0], "tone") == 0) {
        cmdTone(argc, argv);
    } else if (strcmp(argv[0], "chirp") == 0) {
        cmdChirp(argc, argv);
    } else if (strcmp(argv[0], "sweep") == 0) {
        cmdSweep();
    } else if (strcmp(argv[0], "loop") == 0) {
        cmdLoop(argc, argv);
    } else if (strcmp(argv[0], "ptt") == 0) {
        cmdPtt(argc, argv);
    } else if (strcmp(argv[0], "ota") == 0) {
        cmdOta(argc, argv);
    } else {
        Serial.printf("未知命令: '%s'，输入 help 查看可用命令。\n", argv[0]);
    }
}

void printPrompt() {
    Serial.print("\nft817pp> ");
}

}  // namespace

void setup() {
    // 0. 最高优先级救砖检测：立即拉低 PIN_PTT，检查 BOOT(GPIO9) 或 3 次快速开关机进入 factory
    AppOta::checkEarlyBootRescue(false);

    // 1. 拉低 PIN_PTT 并初始化 UART1
    gRadio.begin(kDefaultCatBaud);

    // 2. USB CDC 串口日志（未接电脑时最多等待 1s 不阻塞无头启动）
    Serial.begin(115200);
    const uint32_t waitStart = millis();
    while (!Serial && (millis() - waitStart < 1000U)) {
        delay(10);
    }

    // 3. 音频硬件驱动（TX PWM 归中点静音，ADC 校准初始化）
    gAudio.begin();

    // 4. 先绑定应用层桥接（防止 BLE 任务启动后出现回调竞态）
    gAudioBridge.begin(gAudio, gBle);
    gCatBridge.begin(gRadio, gBle, gAudioBridge);
    OtaHooks otaHooks{};
    otaHooks.onOtaStart = onOtaStart;
    otaHooks.onOtaStop  = onOtaStop;
    gOta.begin(gBle, false, otaHooks);

    // 5. 启动 NimBLE GATT 外设服务（同时初始化 NVS；仅 BLE 5.0，不启用 WiFi）
    BleCallbacks bleCbs{};
    bleCbs.onConnect           = onBleConnect;
    bleCbs.onDisconnect        = onBleDisconnect;
    bleCbs.onAudioRxSubscribe  = onBleAudioRxSub;
    bleCbs.onAudioTxWrite      = onBleAudioTxWrite;
    bleCbs.onCatTxWrite        = onBleCatTxWrite;
    bleCbs.onCtrlWrite         = onBleCtrlWrite;
    bleCbs.onCtrlRead          = onBleCtrlRead;
    bleCbs.onOtaCtrlSubscribe  = onBleOtaCtrlSub;
    bleCbs.onOtaCtrlWrite      = onBleOtaCtrlWrite;
    bleCbs.onOtaCtrlRead       = onBleOtaCtrlRead;
    bleCbs.onOtaDataWrite      = onBleOtaDataWrite;
    bleCbs.onLinkParamsUpdated = onBleLinkParamsUpdated;

    const bool bleOk = gBle.begin(bleCbs, ble::kDeviceName, false);
    if (bleOk) {
        gOta.onSystemReady();
    }

    // 6. 从 NVS 加载上次保存的 CAT 波特率与 PTT TOT 上限
    const uint32_t savedBaud = gCatBridge.loadSavedCatBaud(kDefaultCatBaud);
    if (savedBaud != gRadio.baud()) {
        gRadio.setBaud(savedBaud);
    }
    const uint32_t savedTotSec = gCatBridge.loadSavedPttTotSec(kDefaultPttTotSec);
    gRadio.setHardTotMs(savedTotSec * 1000U);

    if (Serial) {
        delay(100);
        const ble::OtaStatusPacket ost = gOta.buildStatus();
        Serial.printf("\n[BOOT] ft817pp BLE Bridge ready (Slot=%s, BLE=%s, CAT=%lu 8N2, PendingVerify=%d)\n",
                      AppOta::slotName(ost.runningSlot), bleOk ? "OK" : "FAIL",
                      static_cast<unsigned long>(gRadio.baud()),
                      (ost.flags & ble::kOtaFlagPendingVerify) ? 1 : 0);
        printInfo();
        printPrompt();
    }
}

void loop() {
    gOta.tick();
    if (!gOta.isTransferActive()) {
        gCatBridge.tick();
        gAudioBridge.tick();
    }

    while (Serial.available() > 0) {
        const char ch = static_cast<char>(Serial.read());
        if (ch == '\r' || ch == '\n') {
            if (gLineLen > 0) {
                Serial.println();
                gLineBuf[gLineLen] = '\0';
                processCommand(gLineBuf);
                gLineLen = 0;
                printPrompt();
            }
        } else if (ch == '\b' || ch == 0x7F) {
            if (gLineLen > 0) {
                --gLineLen;
                Serial.print("\b \b");
            }
        } else if (isprint(static_cast<unsigned char>(ch)) && gLineLen < sizeof(gLineBuf) - 1) {
            gLineBuf[gLineLen++] = ch;
            Serial.print(ch);
        }
    }

    delay(2);
}

#include "drv_audio.h"

#include <Arduino.h>
#include <driver/gptimer.h>
#include <driver/ledc.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_continuous.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <hal/ledc_ll.h>
#include <soc/ledc_struct.h>

#include <atomic>

#include "ble_protocol.h"
#include "pins.h"
#include "ring_buffer.h"

namespace ft817pp {

namespace {

constexpr const char*    kTag           = "drv_audio";
constexpr ledc_mode_t    kTxLedcMode    = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t   kTxLedcTimer   = LEDC_TIMER_0;
constexpr ledc_channel_t kTxLedcChannel = LEDC_CHANNEL_0;
constexpr uint16_t       kPwmMaxDuty    = (1U << kAudioPwmResolution) - 1U;    // 255
constexpr uint16_t       kPwmMidDuty    = (1U << (kAudioPwmResolution - 1U));  // 128
constexpr uint32_t       kTxIsrFsHz     = kAudioTxSampleRateHz;                // 40kHz (25us)
constexpr uint32_t       kTxInterpRatio = kTxIsrFsHz / kAudioBasebandRateHz;   // 5

constexpr adc_unit_t    kRxAdcUnit    = ADC_UNIT_1;
constexpr adc_channel_t kRxAdcChannel = ADC_CHANNEL_2;  // D0 = GPIO2 = ADC1_CH2
constexpr adc_atten_t   kRxAdcAtten   = ADC_ATTEN_DB_12;

// 256 点定点正弦查表（放 DRAM，供 ISR 安全高速读取）：round(511 * sin(2*pi*i/256))
DRAM_ATTR const int16_t kSineLut[256] = {
       0,   13,   25,   38,   50,   63,   75,   87,  100,  112,  124,  136,  148,  160,  172,  184,
     196,  207,  218,  230,  241,  252,  263,  273,  284,  294,  304,  314,  324,  334,  343,  352,
     361,  370,  379,  387,  395,  403,  410,  418,  425,  432,  438,  445,  451,  457,  462,  467,
     472,  477,  481,  485,  489,  492,  496,  499,  501,  503,  505,  507,  509,  510,  510,  511,
     511,  511,  510,  510,  509,  507,  505,  503,  501,  499,  496,  492,  489,  485,  481,  477,
     472,  467,  462,  457,  451,  445,  438,  432,  425,  418,  410,  403,  395,  387,  379,  370,
     361,  352,  343,  334,  324,  314,  304,  294,  284,  273,  263,  252,  241,  230,  218,  207,
     196,  184,  172,  160,  148,  136,  124,  112,  100,   87,   75,   63,   50,   38,   25,   13,
       0,  -13,  -25,  -38,  -50,  -63,  -75,  -87, -100, -112, -124, -136, -148, -160, -172, -184,
    -196, -207, -218, -230, -241, -252, -263, -273, -284, -294, -304, -314, -324, -334, -343, -352,
    -361, -370, -379, -387, -395, -403, -410, -418, -425, -432, -438, -445, -451, -457, -462, -467,
    -472, -477, -481, -485, -489, -492, -496, -499, -501, -503, -505, -507, -509, -510, -510, -511,
    -511, -511, -510, -510, -509, -507, -505, -503, -501, -499, -496, -492, -489, -485, -481, -477,
    -472, -467, -462, -457, -451, -445, -438, -432, -425, -418, -410, -403, -395, -387, -379, -370,
    -361, -352, -343, -334, -324, -314, -304, -294, -284, -273, -263, -252, -241, -230, -218, -207,
    -196, -184, -172, -160, -148, -136, -124, -112, -100,  -87,  -75,  -63,  -50,  -38,  -25,  -13,
};

// 31 阶线性相位定点低通 FIR（Fs=32kHz, -3dB@3.0kHz, -41dB@5kHz, 系数和 = 16384）
constexpr size_t  kFirTaps = 31;
constexpr int16_t kFirCoeffs[kFirTaps] = {
    -15,    3,   33,   72,   96,   62,  -63, -259,
   -438, -451, -157,  502, 1439, 2434, 3195, 3478,
   3195, 2434, 1439,  502, -157, -451, -438, -259,
    -63,   62,   96,   72,   33,    3,  -15,
};

enum class TxIsrMode : uint8_t {
    kIdle   = 0,
    kChirp  = 1,
    kStream = 2,
};

struct TxIsrState {
    volatile TxIsrMode mode        = TxIsrMode::kIdle;
    int32_t            sigmaErrQ8  = 0;

    // Chirp 模式状态
    uint32_t phase       = 0;
    uint32_t step        = 0;
    uint32_t totalSteps  = 1;
    uint32_t incStart    = 0;
    int64_t  incDeltaQ16 = 0;
    int32_t  ampPct      = 90;

    // 实时 TX PCM 流模式状态（8kHz -> 40kHz 5x 线性插值）
    volatile bool     streamPlaying    = false;
    volatile uint16_t prefillSamples   = 320;    // 默认 40ms 预缓冲
    volatile int32_t  gainScaleQ15     = 26010;  // 80% * 32512
    volatile uint8_t  gainPct          = 80;
    volatile uint32_t underrunCount    = 0;
    volatile bool     flushRequested   = false;
    int32_t           prevSample       = 0;
    int32_t           curSample        = 0;
    int32_t           interpValQ16     = 0;
    int32_t           interpDeltaQ16   = 0;
    uint8_t           subStep          = 0;
};

DRAM_ATTR TxIsrState                                           gTxState;
DRAM_ATTR SpscRingBuffer<int16_t, DrvAudio::kTxRingCapacitySamples> gTxRing;
gptimer_handle_t                                               gTxTimer = nullptr;

// 实时 RX 音频流任务状态
struct RxStreamState {
    TaskHandle_t       taskHandle    = nullptr;
    std::atomic<bool>  stopRequested{false};
    std::atomic<bool>  running{false};
    std::atomic<uint8_t> digitalGain{1};
    volatile uint32_t  overflowCount = 0;
    RxStreamCallback   callback      = nullptr;
    void*              callbackCtx   = nullptr;
};

RxStreamState gRxStream;

inline void IRAM_ATTR writeLedcDutyFastIsr(uint32_t duty) {
    if (duty > kPwmMaxDuty) {
        duty = kPwmMaxDuty;
    }
    ledc_ll_set_duty_int_part(&LEDC, kTxLedcMode, kTxLedcChannel, duty);
    ledc_ll_set_duty_start(&LEDC, kTxLedcMode, kTxLedcChannel);
    ledc_ll_ls_channel_update(&LEDC, kTxLedcMode, kTxLedcChannel);
}

inline void IRAM_ATTR outputSigmaDeltaIsr(int32_t swingQ8, int32_t& sigmaErrQ8) {
    const int32_t targetQ8 = (static_cast<int32_t>(kPwmMidDuty) << 8) + swingQ8;
    const int32_t acc      = targetQ8 + sigmaErrQ8;
    int32_t       duty     = (acc + 128) >> 8;
    if (duty < 0) duty = 0;
    if (duty > kPwmMaxDuty) duty = kPwmMaxDuty;
    sigmaErrQ8 = acc - (duty << 8);
    writeLedcDutyFastIsr(static_cast<uint32_t>(duty));
}

bool IRAM_ATTR onTxTimerAlarm(gptimer_handle_t /*timer*/,
                              const gptimer_alarm_event_data_t* /*edata*/,
                              void* /*userCtx*/) {
    auto& st = gTxState;
    const TxIsrMode mode = st.mode;

    if (mode == TxIsrMode::kChirp) {
        const int64_t  deltaInc = (st.incDeltaQ16 * static_cast<int64_t>(st.step)) >> 16;
        const uint32_t phaseInc = static_cast<uint32_t>(static_cast<int64_t>(st.incStart) + deltaInc);
        st.phase += phaseInc;

        const uint8_t idx0 = static_cast<uint8_t>(st.phase >> 24);
        const uint8_t idx1 = static_cast<uint8_t>(idx0 + 1U);
        const int32_t frac = static_cast<int32_t>((st.phase >> 16) & 0xFFU);
        const int32_t s0   = kSineLut[idx0];
        const int32_t s1   = kSineLut[idx1];
        const int32_t sine = s0 + (((s1 - s0) * frac) >> 8);

        const int32_t swingQ8 = (sine * 64 * st.ampPct) / 100;
        outputSigmaDeltaIsr(swingQ8, st.sigmaErrQ8);

        if (++st.step >= st.totalSteps) {
            st.step = 0;
        }
        return false;
    }

    if (mode == TxIsrMode::kStream) {
        if (st.flushRequested) {
            st.flushRequested = false;
            st.streamPlaying  = false;
            st.prevSample     = 0;
            st.curSample      = 0;
            st.interpValQ16   = 0;
            st.interpDeltaQ16 = 0;
            st.subStep        = 0;
            st.sigmaErrQ8     = 0;
            writeLedcDutyFastIsr(kPwmMidDuty);
            return false;
        }

        if (!st.streamPlaying) {
            if (gTxRing.available() >= st.prefillSamples) {
                int16_t first = 0;
                if (gTxRing.popOne(first)) {
                    st.streamPlaying  = true;
                    st.prevSample     = 0;
                    st.curSample      = first;
                    st.interpValQ16   = 0;
                    st.interpDeltaQ16 = static_cast<int32_t>(first) * 13107;  // 1/5 in Q16
                    st.subStep        = 0;
                }
            }
            if (!st.streamPlaying) {
                writeLedcDutyFastIsr(kPwmMidDuty);
                return false;
            }
        }

        if (st.subStep >= kTxInterpRatio) {
            st.subStep = 0;
            int16_t nextSample = 0;
            if (gTxRing.popOne(nextSample)) {
                st.prevSample     = st.curSample;
                st.curSample      = nextSample;
                st.interpValQ16   = st.prevSample << 16;
                st.interpDeltaQ16 = (st.curSample - st.prevSample) * 13107;
            } else {
                // 抖动缓冲欠载：最后一个样本平滑回归 0 后进入 PREFILLING，消除爆音
                if (st.curSample != 0) {
                    st.prevSample     = st.curSample;
                    st.curSample      = 0;
                    st.interpValQ16   = st.prevSample << 16;
                    st.interpDeltaQ16 = (0 - st.prevSample) * 13107;
                } else {
                    st.streamPlaying = false;
                    st.underrunCount = st.underrunCount + 1U;
                    st.sigmaErrQ8    = 0;
                    writeLedcDutyFastIsr(kPwmMidDuty);
                    return false;
                }
            }
        }

        st.interpValQ16 += st.interpDeltaQ16;
        ++st.subStep;

        const int32_t sample  = st.interpValQ16 >> 16;  // -32768..+32767
        const int32_t swingQ8 = (sample * st.gainScaleQ15) >> 15;
        outputSigmaDeltaIsr(swingQ8, st.sigmaErrQ8);
        return false;
    }

    return false;
}

uint64_t isqrt64(uint64_t n) {
    uint64_t x = n;
    uint64_t y = (x + 1ULL) >> 1;
    while (y < x) {
        x = y;
        y = (x + n / x) >> 1;
    }
    return x;
}

bool IRAM_ATTR onAdcPoolOverflow(adc_continuous_handle_t /*handle*/,
                                 const adc_continuous_evt_data_t* /*edata*/,
                                 void* userData) {
    auto* counter = static_cast<volatile uint32_t*>(userData);
    if (counter != nullptr) {
        *counter = *counter + 1U;
    }
    return false;
}

bool startAdcContinuous(uint32_t sampleFreqHz, uint32_t frameBytes, uint32_t storeBufBytes,
                        volatile uint32_t* ovfCounter, adc_continuous_handle_t& outHandle) {
    adc_continuous_handle_cfg_t handleCfg = {};
    handleCfg.max_store_buf_size = storeBufBytes;
    handleCfg.conv_frame_size    = frameBytes;

    esp_err_t err = adc_continuous_new_handle(&handleCfg, &outHandle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "adc_continuous_new_handle failed: %s", esp_err_to_name(err));
        return false;
    }

    adc_digi_pattern_config_t pattern = {};
    pattern.atten     = kRxAdcAtten;
    pattern.channel   = kRxAdcChannel;
    pattern.unit      = kRxAdcUnit;
    pattern.bit_width = ADC_BITWIDTH_12;

    adc_continuous_config_t digCfg = {};
    digCfg.pattern_num    = 1;
    digCfg.adc_pattern    = &pattern;
    digCfg.sample_freq_hz = sampleFreqHz;
    digCfg.conv_mode      = ADC_CONV_SINGLE_UNIT_1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    digCfg.format = ADC_DIGI_OUTPUT_FORMAT_TYPE2;
#pragma GCC diagnostic pop

    err = adc_continuous_config(outHandle, &digCfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "adc_continuous_config failed: %s", esp_err_to_name(err));
        adc_continuous_deinit(outHandle);
        outHandle = nullptr;
        return false;
    }

    if (ovfCounter != nullptr) {
        adc_continuous_evt_cbs_t cbs = {};
        cbs.on_pool_ovf = onAdcPoolOverflow;
        (void)adc_continuous_register_event_callbacks(outHandle, &cbs,
                                                      const_cast<uint32_t*>(ovfCounter));
    }

    err = adc_continuous_start(outHandle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "adc_continuous_start failed: %s", esp_err_to_name(err));
        adc_continuous_deinit(outHandle);
        outHandle = nullptr;
        return false;
    }

    return true;
}

void stopAdcContinuous(adc_continuous_handle_t& handle) {
    if (handle == nullptr) {
        return;
    }
    (void)adc_continuous_stop(handle);
    (void)adc_continuous_deinit(handle);
    handle = nullptr;
}

void audioRxStreamTask(void* /*arg*/) {
    constexpr uint32_t kFrameBytes  = 512;  // 128 samples @ 32kHz = 4ms -> 32 samples @ 8kHz
    constexpr uint32_t kDecimFactor = kAudioAdcDmaRateHz / kAudioBasebandRateHz;  // 4
    constexpr uint32_t kWarmupOut   = 32;   // 丢弃前 4ms 让 FIR 与去直流稳定

    adc_continuous_handle_t adc = nullptr;
    if (!startAdcContinuous(kAudioAdcDmaRateHz, kFrameBytes, 8192, &gRxStream.overflowCount, adc)) {
        ESP_LOGE(kTag, "t_audio_rx: failed to start ADC DMA");
        gRxStream.running.store(false, std::memory_order_release);
        gRxStream.taskHandle = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    uint8_t  dmaBuf[kFrameBytes];
    int16_t  firRing[kFirTaps] = {};
    size_t   firPos            = 0;
    uint32_t decimPhase        = 0;

    bool     dcInit       = false;
    int32_t  prevX        = 0;
    int64_t  dcYQ8        = 0;
    uint32_t warmupDone   = 0;

    constexpr size_t kChunkSamples = 40;  // 5ms @ 8kHz，便于上层按 MTU 自由拼装 10ms/15ms 帧
    int16_t          frameBuf[kChunkSamples];
    size_t           frameLen     = 0;
    bool             frameClipped = false;
    uint32_t         lastOvfSeen  = gRxStream.overflowCount;

    while (!gRxStream.stopRequested.load(std::memory_order_acquire)) {
        uint32_t        retBytes = 0;
        const esp_err_t err      = adc_continuous_read(adc, dmaBuf, sizeof(dmaBuf), &retBytes, 50);
        if (err == ESP_ERR_TIMEOUT) {
            continue;
        }
        if (err != ESP_OK) {
            break;
        }

        const int32_t gain = static_cast<int32_t>(gRxStream.digitalGain.load(std::memory_order_relaxed));

        for (uint32_t off = 0; off + SOC_ADC_DIGI_RESULT_BYTES <= retBytes;
             off += SOC_ADC_DIGI_RESULT_BYTES) {
            const auto* p = reinterpret_cast<const adc_digi_output_data_t*>(&dmaBuf[off]);
            if (p->type2.channel != kRxAdcChannel) {
                continue;
            }

            const int32_t raw = static_cast<int32_t>(p->type2.data);
            firRing[firPos]   = static_cast<int16_t>(raw);
            if (++firPos >= kFirTaps) {
                firPos = 0;
            }

            if (++decimPhase < kDecimFactor) {
                continue;
            }
            decimPhase = 0;

            int32_t acc = 0;
            size_t  idx = firPos;
            for (size_t k = 0; k < kFirTaps; ++k) {
                acc += static_cast<int32_t>(firRing[idx]) * static_cast<int32_t>(kFirCoeffs[k]);
                if (++idx >= kFirTaps) {
                    idx = 0;
                }
            }
            const int32_t x16 = acc >> 10;

            if (warmupDone < kWarmupOut) {
                ++warmupDone;
                if (warmupDone == kWarmupOut) {
                    prevX  = x16;
                    dcYQ8  = 0;
                    dcInit = true;
                }
                continue;
            }

            if (!dcInit) {
                prevX  = x16;
                dcYQ8  = 0;
                dcInit = true;
            }
            const int64_t diff = static_cast<int64_t>(x16 - prevX);
            prevX              = x16;
            dcYQ8              = ((dcYQ8 * 255LL) >> 8) + (diff << 8);

            int32_t pcm = static_cast<int32_t>(dcYQ8 >> 8) * gain;
            if (pcm > 32767) {
                pcm          = 32767;
                frameClipped = true;
            } else if (pcm < -32768) {
                pcm          = -32768;
                frameClipped = true;
            }

            frameBuf[frameLen++] = static_cast<int16_t>(pcm);
            if (frameLen >= kChunkSamples) {
                uint8_t        flags  = 0;
                const uint32_t curOvf = gRxStream.overflowCount;
                if (curOvf != lastOvfSeen) {
                    flags |= ble::kRxFlagAdcOverflow;
                    lastOvfSeen = curOvf;
                }
                if (frameClipped) {
                    flags |= ble::kRxFlagClipped;
                }

                if (gRxStream.callback != nullptr &&
                    !gRxStream.stopRequested.load(std::memory_order_acquire)) {
                    gRxStream.callback(frameBuf, frameLen, flags, gRxStream.callbackCtx);
                }
                frameLen     = 0;
                frameClipped = false;
            }
        }
    }

    stopAdcContinuous(adc);
    gRxStream.running.store(false, std::memory_order_release);
    gRxStream.taskHandle = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace

bool DrvAudio::begin() {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t caliCfg = {};
    caliCfg.unit_id                         = kRxAdcUnit;
    caliCfg.atten                           = kRxAdcAtten;
    caliCfg.bitwidth                        = ADC_BITWIDTH_12;
    adc_cali_handle_t handle                = nullptr;
    if (adc_cali_create_scheme_curve_fitting(&caliCfg, &handle) == ESP_OK) {
        caliHandle_ = handle;
    } else {
        ESP_LOGW(kTag, "ADC curve-fitting cali unavailable; using linear fallback");
    }
#endif

    ledc_timer_config_t timerCfg = {};
    timerCfg.speed_mode          = kTxLedcMode;
    timerCfg.duty_resolution     = static_cast<ledc_timer_bit_t>(kAudioPwmResolution);
    timerCfg.timer_num           = kTxLedcTimer;
    timerCfg.freq_hz             = kAudioPwmCarrierHz;
    timerCfg.clk_cfg             = LEDC_USE_APB_CLK;
    esp_err_t err                = ledc_timer_config(&timerCfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "ledc_timer_config failed: %s", esp_err_to_name(err));
        return false;
    }

    ledc_channel_config_t chCfg = {};
    chCfg.gpio_num              = PIN_AUDIO_DAC;
    chCfg.speed_mode            = kTxLedcMode;
    chCfg.channel               = kTxLedcChannel;
    chCfg.timer_sel             = kTxLedcTimer;
    chCfg.duty                  = kPwmMidDuty;
    chCfg.hpoint                = 0;
    err                         = ledc_channel_config(&chCfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "ledc_channel_config failed: %s", esp_err_to_name(err));
        return false;
    }

    initialized_ = true;
    setTxMidpoint();
    ESP_LOGI(kTag, "Audio init: RX=GPIO%d(ADC1_CH2 DMA), TX=GPIO%d(LEDC %luHz %u-bit + 40kHz SD)",
             PIN_AUDIO_ADC, PIN_AUDIO_DAC,
             static_cast<unsigned long>(kAudioPwmCarrierHz), kAudioPwmResolution);
    return true;
}

int32_t DrvAudio::rawToMv(int32_t raw12) const {
    if (caliHandle_ != nullptr) {
        int mv = 0;
        if (adc_cali_raw_to_voltage(static_cast<adc_cali_handle_t>(caliHandle_), raw12, &mv) == ESP_OK) {
            return static_cast<int32_t>(mv);
        }
    }
    return (raw12 * 3100) / 4095;
}

void DrvAudio::writePwmDuty(uint16_t duty) {
    if (duty > kPwmMaxDuty) {
        duty = kPwmMaxDuty;
    }
    ledc_set_duty(kTxLedcMode, kTxLedcChannel, duty);
    ledc_update_duty(kTxLedcMode, kTxLedcChannel);
}

void DrvAudio::setTxMidpoint() {
    if (!initialized_) {
        return;
    }
    writePwmDuty(kPwmMidDuty);
}

bool DrvAudio::ensureTxTimerRunning() {
    if (gTxTimer != nullptr) {
        return true;
    }

    gptimer_config_t tcfg = {};
    tcfg.clk_src          = GPTIMER_CLK_SRC_DEFAULT;
    tcfg.direction        = GPTIMER_COUNT_UP;
    tcfg.resolution_hz    = 1000000;  // 1MHz (1us tick)
    esp_err_t err         = gptimer_new_timer(&tcfg, &gTxTimer);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "gptimer_new_timer failed: %s", esp_err_to_name(err));
        return false;
    }

    gptimer_event_callbacks_t cbs = {};
    cbs.on_alarm                  = onTxTimerAlarm;
    err                           = gptimer_register_event_callbacks(gTxTimer, &cbs, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "gptimer_register_event_callbacks failed: %s", esp_err_to_name(err));
        gptimer_del_timer(gTxTimer);
        gTxTimer = nullptr;
        return false;
    }

    gptimer_alarm_config_t acfg     = {};
    acfg.reload_count               = 0;
    acfg.alarm_count                = 1000000U / kTxIsrFsHz;  // 25us (40kHz)
    acfg.flags.auto_reload_on_alarm = true;
    err                             = gptimer_set_alarm_action(gTxTimer, &acfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "gptimer_set_alarm_action failed: %s", esp_err_to_name(err));
        gptimer_del_timer(gTxTimer);
        gTxTimer = nullptr;
        return false;
    }

    err = gptimer_enable(gTxTimer);
    if (err == ESP_OK) {
        err = gptimer_start(gTxTimer);
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "gptimer start failed: %s", esp_err_to_name(err));
        stopTxTimer();
        return false;
    }
    return true;
}

void DrvAudio::stopTxTimer() {
    gTxState.mode = TxIsrMode::kIdle;
    if (gTxTimer != nullptr) {
        (void)gptimer_stop(gTxTimer);
        (void)gptimer_disable(gTxTimer);
        (void)gptimer_del_timer(gTxTimer);
        gTxTimer = nullptr;
    }
    setTxMidpoint();
}

// ============================================================================
// 实时全双工音频流接口
// ============================================================================

bool DrvAudio::startRxStream(uint8_t digitalGain, RxStreamCallback cb, void* ctx) {
    if (!initialized_ || cb == nullptr) {
        return false;
    }
    if (isRxStreamRunning()) {
        setRxDigitalGain(digitalGain);
        return true;
    }
    setRxDigitalGain(digitalGain);
    gRxStream.callback      = cb;
    gRxStream.callbackCtx   = ctx;
    gRxStream.overflowCount = 0;
    gRxStream.stopRequested.store(false, std::memory_order_release);
    gRxStream.running.store(true, std::memory_order_release);

    const BaseType_t ok = xTaskCreate(audioRxStreamTask, "t_audio_rx", 4096, nullptr, 6,
                                      &gRxStream.taskHandle);
    if (ok != pdPASS) {
        ESP_LOGE(kTag, "Failed to create t_audio_rx task");
        gRxStream.running.store(false, std::memory_order_release);
        gRxStream.taskHandle = nullptr;
        return false;
    }
    ESP_LOGI(kTag, "RX audio stream started (32kHz DMA -> 8kHz PCM, gain=%ux)",
             static_cast<unsigned>(rxDigitalGain()));
    return true;
}

void DrvAudio::stopRxStream() {
    if (!gRxStream.running.load(std::memory_order_acquire) && gRxStream.taskHandle == nullptr) {
        return;
    }
    gRxStream.stopRequested.store(true, std::memory_order_release);
    const uint32_t t0 = millis();
    while (gRxStream.running.load(std::memory_order_acquire) && (millis() - t0 < 500U)) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    ESP_LOGI(kTag, "RX audio stream stopped");
}

bool DrvAudio::isRxStreamRunning() const {
    return gRxStream.running.load(std::memory_order_acquire);
}

void DrvAudio::setRxDigitalGain(uint8_t digitalGain) {
    if (digitalGain < 1) digitalGain = 1;
    if (digitalGain > 8) digitalGain = 8;
    gRxStream.digitalGain.store(digitalGain, std::memory_order_relaxed);
}

uint8_t DrvAudio::rxDigitalGain() const {
    return gRxStream.digitalGain.load(std::memory_order_relaxed);
}

bool DrvAudio::startTxStream(uint8_t gainPct, uint16_t prefillMs) {
    if (!initialized_) {
        return false;
    }
    if (prefillMs < 10) prefillMs = 10;
    if (prefillMs > 120) prefillMs = 120;

    gTxState.mode = TxIsrMode::kIdle;
    gTxRing.clear();

    setTxGainPct(gainPct);
    gTxState.prefillSamples = static_cast<uint16_t>((prefillMs * kAudioBasebandRateHz) / 1000U);
    gTxState.streamPlaying  = false;
    gTxState.flushRequested = false;
    gTxState.prevSample     = 0;
    gTxState.curSample      = 0;
    gTxState.interpValQ16   = 0;
    gTxState.interpDeltaQ16 = 0;
    gTxState.subStep        = 0;
    gTxState.sigmaErrQ8     = 0;
    gTxState.underrunCount  = 0;

    if (!ensureTxTimerRunning()) {
        return false;
    }
    gTxState.mode = TxIsrMode::kStream;
    ESP_LOGI(kTag, "TX audio stream armed (8kHz->40kHz 5x interp + SD, gain=%u%%, prefill=%ums)",
             static_cast<unsigned>(txGainPct()), static_cast<unsigned>(prefillMs));
    return true;
}

void DrvAudio::stopTxStream() {
    if (gTxState.mode == TxIsrMode::kStream) {
        stopTxTimer();
        gTxRing.clear();
        gTxState.streamPlaying = false;
        ESP_LOGI(kTag, "TX audio stream stopped");
    }
}

bool DrvAudio::isTxStreamRunning() const {
    return (gTxState.mode == TxIsrMode::kStream) && (gTxTimer != nullptr);
}

bool DrvAudio::isTxStreamPlaying() const {
    return isTxStreamRunning() && gTxState.streamPlaying;
}

size_t DrvAudio::pushTxPcm8k(const int16_t* samples, size_t count) {
    if (!isTxStreamRunning() || samples == nullptr || count == 0) {
        return 0;
    }
    return gTxRing.push(samples, count);
}

void DrvAudio::flushTxStream() {
    gTxState.flushRequested = true;
    gTxRing.clear();
    if (!isTxStreamRunning()) {
        setTxMidpoint();
    }
}

void DrvAudio::setTxGainPct(uint8_t gainPct) {
    if (gainPct > 100) gainPct = 100;
    gTxState.gainPct      = gainPct;
    gTxState.gainScaleQ15 = (static_cast<int32_t>(gainPct) * 32512) / 100;
}

uint8_t DrvAudio::txGainPct() const {
    return gTxState.gainPct;
}

uint16_t DrvAudio::txBufferedMs() const {
    return static_cast<uint16_t>((gTxRing.available() * 1000U) / kAudioBasebandRateHz);
}

uint32_t DrvAudio::txUnderrunCount() const {
    return gTxState.underrunCount;
}

uint32_t DrvAudio::rxOverflowCount() const {
    return gRxStream.overflowCount;
}

// ============================================================================
// 串口硬件诊断接口（保留）
// ============================================================================

bool DrvAudio::sampleRxStats(uint32_t durationMs, RxAudioStats& out) {
    stopRxStream();
    out = {};
    if (durationMs < 20) durationMs = 20;
    if (durationMs > 2000) durationMs = 2000;

    constexpr uint32_t      kFrameBytes = 512;
    volatile uint32_t       ovfCount    = 0;
    adc_continuous_handle_t adc         = nullptr;
    if (!startAdcContinuous(kAudioAdcDmaRateHz, kFrameBytes, 4096, &ovfCount, adc)) {
        return false;
    }

    const uint32_t warmupSamples = 256;
    const uint32_t targetSamples = (durationMs * kAudioAdcDmaRateHz) / 1000U;
    uint8_t        dmaBuf[kFrameBytes];

    int64_t  sumMv       = 0;
    int64_t  sumSqMv     = 0;
    int32_t  minMv       = 100000;
    int32_t  maxMv       = -100000;
    uint32_t seen        = 0;
    uint32_t count       = 0;
    int32_t  dcEstSum    = 0;
    uint32_t dcEstCount  = 0;
    int32_t  dcEstimate  = 2000;
    bool     above       = false;
    uint32_t risingCross = 0;
    constexpr int32_t kHysteresisMv = 12;
    int64_t t0 = 0;

    while (count < targetSamples) {
        uint32_t        retBytes = 0;
        const esp_err_t err      = adc_continuous_read(adc, dmaBuf, sizeof(dmaBuf), &retBytes, 100);
        if (err == ESP_ERR_TIMEOUT) continue;
        if (err != ESP_OK) break;

        for (uint32_t off = 0; off + SOC_ADC_DIGI_RESULT_BYTES <= retBytes;
             off += SOC_ADC_DIGI_RESULT_BYTES) {
            const auto* p = reinterpret_cast<const adc_digi_output_data_t*>(&dmaBuf[off]);
            if (p->type2.channel != kRxAdcChannel) continue;

            const int32_t mv = rawToMv(static_cast<int32_t>(p->type2.data));
            if (seen < warmupSamples) {
                dcEstSum += mv;
                ++dcEstCount;
                ++seen;
                if (seen == warmupSamples) {
                    dcEstimate = dcEstSum / static_cast<int32_t>(dcEstCount);
                    t0         = esp_timer_get_time();
                }
                continue;
            }

            sumMv += mv;
            sumSqMv += static_cast<int64_t>(mv) * mv;
            if (mv < minMv) minMv = mv;
            if (mv > maxMv) maxMv = mv;
            ++count;

            if (!above && mv > dcEstimate + kHysteresisMv) {
                above = true;
                ++risingCross;
            } else if (above && mv < dcEstimate - kHysteresisMv) {
                above = false;
            }

            if (count >= targetSamples) break;
        }
    }

    const int64_t elapsedUs = esp_timer_get_time() - t0;
    stopAdcContinuous(adc);

    if (count == 0 || elapsedUs <= 0) {
        return false;
    }

    const int32_t meanMv = static_cast<int32_t>(sumMv / static_cast<int64_t>(count));
    const int64_t meanSq = sumSqMv / static_cast<int64_t>(count);
    const int64_t varMv2 = meanSq - static_cast<int64_t>(meanMv) * meanMv;

    out.dcMeanMv           = meanMv;
    out.minMv              = minMv;
    out.maxMv              = maxMv;
    out.vppMv              = maxMv - minMv;
    out.rmsMv              = (varMv2 > 0) ? static_cast<int32_t>(isqrt64(static_cast<uint64_t>(varMv2))) : 0;
    out.sampleCount        = count;
    out.actualSampleRateHz = static_cast<uint32_t>((static_cast<uint64_t>(count) * 1000000ULL) /
                                                   static_cast<uint64_t>(elapsedUs));
    out.estFreqHz          = (out.vppMv >= 40)
                                 ? static_cast<uint32_t>((static_cast<uint64_t>(risingCross) * 1000000ULL) /
                                                         static_cast<uint64_t>(elapsedUs))
                                 : 0;
    out.overflows          = ovfCount;
    return true;
}

bool DrvAudio::recordRxPcm8k(uint32_t durationSec, uint8_t digitalGain,
                             PcmChunkCallback onChunk, RxRecordStats& outStats) {
    stopRxStream();
    outStats = {};
    if (onChunk == nullptr || durationSec == 0) return false;
    if (durationSec > 30) durationSec = 30;
    if (digitalGain == 0) digitalGain = 1;
    if (digitalGain > 8) digitalGain = 8;

    constexpr uint32_t      kFrameBytes    = 512;
    constexpr uint32_t      kDecimFactor   = kAudioAdcDmaRateHz / kAudioBasebandRateHz;
    constexpr uint32_t      kWarmupOut     = 32;
    const uint32_t          targetOutTotal = durationSec * kAudioBasebandRateHz;
    volatile uint32_t       ovfCount       = 0;
    adc_continuous_handle_t adc            = nullptr;
    if (!startAdcContinuous(kAudioAdcDmaRateHz, kFrameBytes, 8192, &ovfCount, adc)) {
        return false;
    }

    uint8_t  dmaBuf[kFrameBytes];
    int16_t  firRing[kFirTaps] = {};
    size_t   firPos            = 0;
    uint32_t decimPhase        = 0;
    bool     dcInit            = false;
    int32_t  prevX             = 0;
    int64_t  dcYQ8             = 0;
    int16_t  outChunk[64];
    size_t   outChunkLen       = 0;
    uint32_t warmupDone        = 0;
    uint32_t samplesOut        = 0;
    int64_t  rawSum            = 0;
    uint32_t rawCount          = 0;
    int32_t  rawMin            = 4095;
    int32_t  rawMax            = 0;
    int32_t  pcmPeak           = 0;
    const int64_t tStart       = esp_timer_get_time();

    while (samplesOut < targetOutTotal) {
        uint32_t        retBytes = 0;
        const esp_err_t err      = adc_continuous_read(adc, dmaBuf, sizeof(dmaBuf), &retBytes, 100);
        if (err == ESP_ERR_TIMEOUT) continue;
        if (err != ESP_OK) break;

        for (uint32_t off = 0; off + SOC_ADC_DIGI_RESULT_BYTES <= retBytes;
             off += SOC_ADC_DIGI_RESULT_BYTES) {
            const auto* p = reinterpret_cast<const adc_digi_output_data_t*>(&dmaBuf[off]);
            if (p->type2.channel != kRxAdcChannel) continue;

            const int32_t raw = static_cast<int32_t>(p->type2.data);
            firRing[firPos]   = static_cast<int16_t>(raw);
            if (++firPos >= kFirTaps) firPos = 0;

            if (++decimPhase < kDecimFactor) continue;
            decimPhase = 0;

            int32_t acc = 0;
            size_t  idx = firPos;
            for (size_t k = 0; k < kFirTaps; ++k) {
                acc += static_cast<int32_t>(firRing[idx]) * static_cast<int32_t>(kFirCoeffs[k]);
                if (++idx >= kFirTaps) idx = 0;
            }
            const int32_t x16 = acc >> 10;

            if (warmupDone < kWarmupOut) {
                ++warmupDone;
                if (warmupDone == kWarmupOut) {
                    prevX  = x16;
                    dcYQ8  = 0;
                    dcInit = true;
                }
                continue;
            }

            rawSum += raw;
            ++rawCount;
            if (raw < rawMin) rawMin = raw;
            if (raw > rawMax) rawMax = raw;

            if (!dcInit) {
                prevX  = x16;
                dcYQ8  = 0;
                dcInit = true;
            }
            const int64_t diff = static_cast<int64_t>(x16 - prevX);
            prevX              = x16;
            dcYQ8              = ((dcYQ8 * 255LL) >> 8) + (diff << 8);

            int32_t pcm = static_cast<int32_t>(dcYQ8 >> 8) * static_cast<int32_t>(digitalGain);
            if (pcm > 32767) pcm = 32767;
            if (pcm < -32768) pcm = -32768;

            const int32_t absPcm = (pcm < 0) ? -pcm : pcm;
            if (absPcm > pcmPeak) pcmPeak = absPcm;

            outChunk[outChunkLen++] = static_cast<int16_t>(pcm);
            ++samplesOut;

            if (outChunkLen >= (sizeof(outChunk) / sizeof(outChunk[0])) || samplesOut >= targetOutTotal) {
                onChunk(outChunk, outChunkLen);
                outChunkLen = 0;
            }
            if (samplesOut >= targetOutTotal) break;
        }
    }

    const int64_t elapsedUs = esp_timer_get_time() - tStart;
    stopAdcContinuous(adc);

    outStats.dcMeanMv   = (rawCount > 0) ? rawToMv(static_cast<int32_t>(rawSum / rawCount)) : 0;
    outStats.rawMin     = (rawCount > 0) ? rawMin : 0;
    outStats.rawMax     = (rawCount > 0) ? rawMax : 0;
    outStats.pcmPeak    = pcmPeak;
    outStats.samplesOut = samplesOut;
    outStats.overflows  = ovfCount;
    outStats.elapsedMs  = static_cast<uint32_t>(elapsedUs / 1000LL);
    return (samplesOut == targetOutTotal);
}

bool DrvAudio::playToneBlocking(uint32_t freqHz, uint8_t ampPct, uint32_t durationMs,
                                AbortCheckFn abortCheck) {
    if (!initialized_ || freqHz == 0 || durationMs == 0) return false;
    stopTxTimer();
    if (ampPct > 100) ampPct = 100;

    const uint32_t phaseInc     = static_cast<uint32_t>((static_cast<uint64_t>(freqHz) << 32) /
                                                        kAudioTxSampleRateHz);
    const uint32_t totalSamples = (static_cast<uint64_t>(durationMs) * kAudioTxSampleRateHz) / 1000ULL;
    uint32_t       phase        = 0;
    int64_t        t0           = esp_timer_get_time();
    uint32_t       segmentStart = 0;
    bool           completed    = true;
    int32_t        sigmaErrQ8   = 0;

    for (uint32_t i = 0; i < totalSamples; ++i) {
        const int64_t dueUs =
            t0 + (static_cast<int64_t>(i - segmentStart) * 1000000LL) / kAudioTxSampleRateHz;
        while (esp_timer_get_time() < dueUs) {
        }

        const int32_t swingQ8  = (static_cast<int32_t>(kSineLut[phase >> 24]) * 64 * ampPct) / 100;
        const int32_t targetQ8 = (static_cast<int32_t>(kPwmMidDuty) << 8) + swingQ8;
        const int32_t acc      = targetQ8 + sigmaErrQ8;
        int32_t       duty     = (acc + 128) >> 8;
        if (duty < 0) duty = 0;
        if (duty > kPwmMaxDuty) duty = kPwmMaxDuty;
        sigmaErrQ8 = acc - (duty << 8);
        writePwmDuty(static_cast<uint16_t>(duty));
        phase += phaseInc;

        if ((i & 0xFFU) == 0xFFU && abortCheck != nullptr && abortCheck()) {
            completed = false;
            break;
        }
        if ((i & 0x7FFFU) == 0x7FFFU) {
            delay(1);
            t0           = esp_timer_get_time();
            segmentStart = i + 1;
        }
    }

    setTxMidpoint();
    return completed;
}

bool DrvAudio::startChirpLoop(uint32_t fStartHz, uint32_t fEndHz, uint32_t periodMs, uint8_t ampPct) {
    if (!initialized_ || periodMs < 100) return false;
    if (ampPct > 100) ampPct = 100;

    gTxState.mode = TxIsrMode::kIdle;

    const uint32_t totalSteps = (static_cast<uint64_t>(periodMs) * kTxIsrFsHz) / 1000ULL;
    const uint32_t inc0       = static_cast<uint32_t>((static_cast<uint64_t>(fStartHz) << 32) / kTxIsrFsHz);
    const uint32_t inc1       = static_cast<uint32_t>((static_cast<uint64_t>(fEndHz) << 32) / kTxIsrFsHz);
    const int64_t  diffInc    = static_cast<int64_t>(inc1) - static_cast<int64_t>(inc0);

    gTxState.phase       = 0;
    gTxState.step        = 0;
    gTxState.totalSteps  = (totalSteps > 0) ? totalSteps : 1;
    gTxState.incStart    = inc0;
    gTxState.incDeltaQ16 = (diffInc << 16) / static_cast<int64_t>(gTxState.totalSteps);
    gTxState.ampPct      = ampPct;
    gTxState.sigmaErrQ8  = 0;

    if (!ensureTxTimerRunning()) {
        return false;
    }
    gTxState.mode = TxIsrMode::kChirp;

    ESP_LOGI(kTag, "Chirp loop started: %lu->%lu Hz, period=%lu ms, amp=%u%%, Fs=%lu Hz",
             static_cast<unsigned long>(fStartHz), static_cast<unsigned long>(fEndHz),
             static_cast<unsigned long>(periodMs), ampPct, static_cast<unsigned long>(kTxIsrFsHz));
    return true;
}

void DrvAudio::stopChirpLoop() {
    if (gTxState.mode == TxIsrMode::kChirp) {
        stopTxTimer();
    }
}

bool DrvAudio::isChirpRunning() const {
    return (gTxState.mode == TxIsrMode::kChirp) && (gTxTimer != nullptr);
}

bool DrvAudio::runLoopbackTone(uint32_t freqHz, uint8_t ampPct, uint32_t measureMs,
                               LoopbackResult& out, AbortCheckFn abortCheck) {
    stopRxStream();
    stopTxTimer();
    out = {};
    if (!initialized_ || freqHz == 0) return false;
    if (ampPct > 100) ampPct = 100;
    if (measureMs < 50) measureMs = 50;

    constexpr uint32_t      kLoopFsHz   = 16000;
    constexpr uint32_t      kFrameBytes = 256;
    volatile uint32_t       ovfCount    = 0;
    adc_continuous_handle_t adc         = nullptr;
    if (!startAdcContinuous(kLoopFsHz, kFrameBytes, 4096, &ovfCount, adc)) {
        return false;
    }

    const uint32_t phaseInc       = static_cast<uint32_t>((static_cast<uint64_t>(freqHz) << 32) / kLoopFsHz);
    const uint32_t settleSamples  = (30U * kLoopFsHz) / 1000U;
    const uint32_t measureSamples = (measureMs * kLoopFsHz) / 1000U;
    const uint32_t totalTxSamples = settleSamples + measureSamples + 128U;

    uint32_t txPhase        = 0;
    uint32_t rxPhase        = 0;
    uint32_t rxSeen         = 0;
    uint32_t rxCount        = 0;
    int32_t  sigmaErrQ8     = 0;
    int64_t  sumX           = 0;
    int64_t  sumS           = 0;
    int64_t  sumC           = 0;
    int64_t  sumXS          = 0;
    int64_t  sumXC          = 0;
    int32_t  minMv          = 100000;
    int32_t  maxMv          = -100000;
    uint8_t  dmaBuf[kFrameBytes];

    const int64_t t0             = esp_timer_get_time();
    int64_t       measureStartUs = t0;
    int64_t       measureEndUs   = t0;
    bool          completed      = true;

    for (uint32_t i = 0; i < totalTxSamples && rxCount < measureSamples; ++i) {
        const int64_t dueUs = t0 + (static_cast<int64_t>(i) * 1000000LL) / kLoopFsHz;
        while (esp_timer_get_time() < dueUs) {
        }

        const int32_t swingQ8  = (static_cast<int32_t>(kSineLut[txPhase >> 24]) * 64 * ampPct) / 100;
        const int32_t targetQ8 = (static_cast<int32_t>(kPwmMidDuty) << 8) + swingQ8;
        const int32_t acc      = targetQ8 + sigmaErrQ8;
        int32_t       duty     = (acc + 128) >> 8;
        if (duty < 0) duty = 0;
        if (duty > kPwmMaxDuty) duty = kPwmMaxDuty;
        sigmaErrQ8 = acc - (duty << 8);
        writePwmDuty(static_cast<uint16_t>(duty));
        txPhase += phaseInc;

        if ((i & 0x3FU) == 0x3FU) {
            uint32_t retBytes = 0;
            while (adc_continuous_read(adc, dmaBuf, sizeof(dmaBuf), &retBytes, 0) == ESP_OK &&
                   retBytes > 0) {
                for (uint32_t off = 0; off + SOC_ADC_DIGI_RESULT_BYTES <= retBytes;
                     off += SOC_ADC_DIGI_RESULT_BYTES) {
                    const auto* p = reinterpret_cast<const adc_digi_output_data_t*>(&dmaBuf[off]);
                    if (p->type2.channel != kRxAdcChannel) continue;
                    ++rxSeen;
                    if (rxSeen <= settleSamples) {
                        if (rxSeen == settleSamples) measureStartUs = esp_timer_get_time();
                        continue;
                    }
                    if (rxCount < measureSamples) {
                        const int32_t mv  = rawToMv(static_cast<int32_t>(p->type2.data));
                        const uint8_t idx = static_cast<uint8_t>(rxPhase >> 24);
                        const int32_t s   = kSineLut[idx];
                        const int32_t c   = kSineLut[static_cast<uint8_t>(idx + 64U)];
                        sumX += mv;
                        sumS += s;
                        sumC += c;
                        sumXS += static_cast<int64_t>(mv) * s;
                        sumXC += static_cast<int64_t>(mv) * c;
                        if (mv < minMv) minMv = mv;
                        if (mv > maxMv) maxMv = mv;
                        rxPhase += phaseInc;
                        ++rxCount;
                        if (rxCount == measureSamples) measureEndUs = esp_timer_get_time();
                    }
                }
            }
            if (abortCheck != nullptr && abortCheck()) {
                completed = false;
                break;
            }
        }
    }

    setTxMidpoint();
    stopAdcContinuous(adc);

    const int64_t elapsedUs = measureEndUs - measureStartUs;
    if (!completed || rxCount == 0 || elapsedUs <= 0) return false;

    const int64_t  n      = static_cast<int64_t>(rxCount);
    const int64_t  meanMv = sumX / n;
    const int64_t  accI   = sumXS - meanMv * sumS;
    const int64_t  accQ   = sumXC - meanMv * sumC;
    const int64_t  normI  = accI / n;
    const int64_t  normQ  = accQ / n;
    const uint64_t mag    = isqrt64(static_cast<uint64_t>(normI * normI + normQ * normQ));

    out.freqHz             = freqHz;
    out.dcMeanMv           = static_cast<int32_t>(meanMv);
    out.rawVppMv           = maxMv - minMv;
    out.toneVppMv          = static_cast<int32_t>((4ULL * mag) / 511ULL);
    out.actualSampleRateHz = static_cast<uint32_t>((static_cast<uint64_t>(rxCount) * 1000000ULL) /
                                                   static_cast<uint64_t>(elapsedUs));
    return true;
}

}  // namespace ft817pp

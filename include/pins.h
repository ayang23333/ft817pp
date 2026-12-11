#pragma once

#include <cstdint>

namespace ft817pp {

// ===== FT-817 接口引脚（Seeed Studio XIAO ESP32-C3，实板接线定稿）=====
// 详见 docs/pinout.md
constexpr int PIN_AUDIO_ADC = 2;  // D0 (GPIO2,  ADC1_CH2) ← FT-817 DATA Pin 5 (1200bps DATA OUT)
constexpr int PIN_AUDIO_DAC = 3;  // D1 (GPIO3,  LEDC PWM) → FT-817 DATA Pin 1 (DATA IN)
constexpr int PIN_CAT_TX    = 4;  // D2 (GPIO4,  UART1 TX) → FT-817 ACC  Pin 5 (CAT RXD)
constexpr int PIN_CAT_RX    = 5;  // D3 (GPIO5,  UART1 RX) ← FT-817 ACC  Pin 4 (CAT TXD)
constexpr int PIN_PTT       = 6;  // D4 (GPIO6)            → FT-817 DATA Pin 3 (PTT，高电平触发发射)

// ===== 外设默认参数 =====
constexpr uint32_t kDefaultCatBaud       = 9600;    // 默认 9600 8N2（NVS 持久化，兼容 4800 / 9600 / 38400）
constexpr uint32_t kAudioPwmCarrierHz    = 312500;  // ESP32-C3 APB 80MHz / 256 (8-bit 最高载波，残余纹波降 16x)
constexpr uint8_t  kAudioPwmResolution   = 8;       // 8-bit + 40kHz 一阶 Σ-Δ 噪声整形（带内等效 >10-bit）
constexpr uint32_t kAudioTxSampleRateHz  = 40000;   // 40kHz TX 更新率（25us 硬件定时）
constexpr uint32_t kAudioAdcDmaRateHz    = 32000;   // 32kHz ADC1 DMA 过采样（4x 抽取至 8kHz）
constexpr uint32_t kAudioBasebandRateHz  = 8000;    // 8kHz 基带音频输出（Nyquist 4kHz，满足 3kHz 带宽）
constexpr uint32_t kDefaultPttTotSec     = 30;      // 默认硬件 PTT TOT (30s，适合 FT8/SSB)
constexpr uint32_t kMinPttTotSec         = 5;       // 硬件 PTT TOT 最小允许值 (5s)
constexpr uint32_t kMaxPttTotSec         = 180;     // 硬件 PTT TOT 绝对上限 (180s，覆盖 110.6s WSPR 与 120s SSTV)
constexpr uint32_t kPttHardTimeoutMs     = kDefaultPttTotSec * 1000U;

}  // namespace ft817pp

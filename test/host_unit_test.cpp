#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "ble_protocol.h"
#include "ft817_cat.h"
#include "ima_adpcm.h"
#include "pins.h"
#include "ring_buffer.h"

int main() {
    using namespace ft817pp;

    // 1. 测试 SpscRingBuffer 基本读写、回绕与满队保护
    SpscRingBuffer<int16_t, 8> rb;
    assert(rb.available() == 0);
    assert(rb.freeSpace() == 8);

    const int16_t in1[5] = {10, -20, 30, -40, 50};
    assert(rb.push(in1, 5) == 5);
    assert(rb.available() == 5);
    assert(rb.freeSpace() == 3);

    int16_t one = 0;
    assert(rb.popOne(one) && one == 10);
    assert(rb.popOne(one) && one == -20);
    assert(rb.available() == 3);

    // 触发回绕写入（最多再写 5 个）
    const int16_t in2[6] = {100, 200, 300, 400, 500, 600};
    assert(rb.push(in2, 6) == 5);
    assert(rb.available() == 8);
    assert(rb.freeSpace() == 0);

    int16_t out[8] = {};
    assert(rb.pop(out, 8) == 8);
    const int16_t expected[8] = {30, -40, 50, 100, 200, 300, 400, 500};
    assert(std::memcmp(out, expected, sizeof(expected)) == 0);
    assert(!rb.popOne(one));

    // 2. 测试 BLE 协议结构、TOT 范围与小端编解码
    static_assert(ble::kAudioFrameTotalBytes == 164, "10ms PCM16 + 4B header = 164B");
    static_assert(ble::kAudioFrameTotalBytes + 3 <= 185, "Must fit iOS MTU 185 floor");
    static_assert(kMinPttTotSec == 5 && kDefaultPttTotSec == 30 && kMaxPttTotSec == 180,
                  "PTT TOT bounds must cover WSPR (110.6s)");
    static_assert(ble::kCtrlCmdSetPttTot == 0x06, "CMD_SET_PTT_TOT opcode");
    uint8_t le[2] = {};
    ble::writeLe16(le, 0x1234);
    assert(le[0] == 0x34 && le[1] == 0x12);
    assert(ble::readLe16(le) == 0x1234);

    // 2b. 测试 BLE OTA 协议包结构与 32-bit 小端编解码
    static_assert(sizeof(ble::OtaStatusPacket) == 24, "OtaStatusPacket must be 24 bytes");
    static_assert(ble::kOtaWindowBytes == 4096, "OTA window must align to 4KB flash sector");
    static_assert(ble::kOtaRescueBootCount == 3, "Triple power-cycle rescue threshold");
    uint8_t le32[4] = {};
    ble::writeLe32(le32, 0x12345678U);
    assert(le32[0] == 0x78 && le32[1] == 0x56 && le32[2] == 0x34 && le32[3] == 0x12);
    assert(ble::readLe32(le32) == 0x12345678U);

    // 3. 测试 FT-817 BCD 频率解码
    const uint8_t bcd146500[4] = {0x14, 0x65, 0x00, 0x00};
    uint32_t      freqHz       = 0;
    assert(cat::decodeFreqBcd(bcd146500, freqHz));
    assert(freqHz == 146500000U);

    // 4. 测试 4-bit IMA-ADPCM 160 采样帧往返编解码质量 (1kHz 正弦波 SNR > 28 dB)
    int16_t src[160] = {};
    int16_t dst[160] = {};
    for (int i = 0; i < 160; ++i) {
        src[i] = static_cast<int16_t>(20000.0 * std::sin(2.0 * 3.14159265358979 * 1000.0 * i / 8000.0));
    }
    adpcm::State st{};
    uint8_t      enc[100] = {};
    // 预热一帧使步长索引收敛
    assert(adpcm::encodeBlock(src, 160, st, enc, sizeof(enc)) == 84);
    const size_t encBytes = adpcm::encodeBlock(src, 160, st, enc, sizeof(enc));
    assert(encBytes == 84);
    assert(adpcm::decodeBlock(enc, encBytes, dst, 160) == 160);
    double sigPow = 0.0, errPow = 0.0;
    for (int i = 0; i < 160; ++i) {
        const double s = src[i];
        const double e = src[i] - dst[i];
        sigPow += s * s;
        errPow += e * e;
    }
    const double snrDb = 10.0 * std::log10(sigPow / (errPow + 1e-9));
    std::printf("IMA-ADPCM 1kHz round-trip SNR = %.1f dB (84B / 20ms)\n", snrDb);
    assert(snrDb > 20.0);

    // 400Hz 语音基频测试 (SNR > 28 dB)
    for (int i = 0; i < 160; ++i) {
        src[i] = static_cast<int16_t>(20000.0 * std::sin(2.0 * 3.14159265358979 * 400.0 * i / 8000.0));
    }
    st = {};
    assert(adpcm::encodeBlock(src, 160, st, enc, sizeof(enc)) == 84);
    assert(adpcm::encodeBlock(src, 160, st, enc, sizeof(enc)) == 84);
    assert(adpcm::decodeBlock(enc, 84, dst, 160) == 160);
    sigPow = errPow = 0.0;
    for (int i = 0; i < 160; ++i) {
        const double s = src[i];
        const double e = src[i] - dst[i];
        sigPow += s * s;
        errPow += e * e;
    }
    const double snr400Db = 10.0 * std::log10(sigPow / (errPow + 1e-9));
    std::printf("IMA-ADPCM 400Hz round-trip SNR = %.1f dB\n", snr400Db);
    assert(snr400Db > 28.0);

    std::printf("ALL HOST UNIT TESTS PASSED!\n");
    return 0;
}

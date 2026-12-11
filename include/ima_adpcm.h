#pragma once

#include <cstddef>
#include <cstdint>

namespace ft817pp::adpcm {

// 帧独立 4-bit IMA-ADPCM（无浮点、无堆分配，每帧携带初始预测值与步长索引，丢包不扩散）
// 块格式：[int16_t initSample (LE), uint8_t stepIndex (0..88), uint8_t sampleCount] + packed nibbles (低4位先)
constexpr size_t kBlockHeaderBytes = 4;

inline constexpr int8_t kIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
};

inline constexpr int16_t kStepTable[89] = {
        7,     8,     9,    10,    11,    12,    13,    14,    16,    17,
       19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
       50,    55,    60,    66,    73,    80,    88,    97,   107,   118,
      130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
      337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
      876,   963,  1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
     2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
     5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

struct State {
    int32_t predictor = 0;
    int32_t stepIndex = 0;
};

inline size_t encodedBlockBytes(size_t sampleCount) {
    if (sampleCount == 0) return 0;
    const size_t nibbles = sampleCount - 1U;
    return kBlockHeaderBytes + ((nibbles + 1U) / 2U);
}

inline size_t encodeBlock(const int16_t* pcm, size_t sampleCount, State& state,
                          uint8_t* outBuf, size_t outMaxBytes) {
    if (pcm == nullptr || outBuf == nullptr || sampleCount == 0 || sampleCount > 240) {
        return 0;
    }
    const size_t needed = encodedBlockBytes(sampleCount);
    if (outMaxBytes < needed) {
        return 0;
    }

    int32_t pred  = pcm[0];
    int32_t index = state.stepIndex;
    if (index < 0) index = 0;
    if (index > 88) index = 88;

    const uint16_t p16 = static_cast<uint16_t>(static_cast<int16_t>(pred));
    outBuf[0]          = static_cast<uint8_t>(p16 & 0xFFU);
    outBuf[1]          = static_cast<uint8_t>((p16 >> 8) & 0xFFU);
    outBuf[2]          = static_cast<uint8_t>(index);
    outBuf[3]          = static_cast<uint8_t>(sampleCount);

    size_t  outPos   = kBlockHeaderBytes;
    uint8_t packByte = 0;
    bool    highNib  = false;

    for (size_t i = 1; i < sampleCount; ++i) {
        int32_t step = kStepTable[index];
        int32_t diff = static_cast<int32_t>(pcm[i]) - pred;
        uint8_t code = 0;
        if (diff < 0) {
            code = 8;
            diff = -diff;
        }

        int32_t delta = step >> 3;
        if (diff >= step) {
            code |= 4;
            diff -= step;
            delta += step;
        }
        step >>= 1;
        if (diff >= step) {
            code |= 2;
            diff -= step;
            delta += step;
        }
        step >>= 1;
        if (diff >= step) {
            code |= 1;
            delta += step;
        }

        pred += (code & 8) ? -delta : delta;
        if (pred > 32767) pred = 32767;
        if (pred < -32768) pred = -32768;

        index += kIndexTable[code];
        if (index < 0) index = 0;
        if (index > 88) index = 88;

        if (!highNib) {
            packByte = code & 0x0FU;
            highNib  = true;
        } else {
            packByte |= static_cast<uint8_t>((code & 0x0FU) << 4);
            outBuf[outPos++] = packByte;
            highNib          = false;
        }
    }
    if (highNib) {
        outBuf[outPos++] = packByte;
    }

    state.predictor = pred;
    state.stepIndex = index;
    return outPos;
}

inline size_t decodeBlock(const uint8_t* inBuf, size_t inBytes, int16_t* outPcm, size_t maxSamples) {
    if (inBuf == nullptr || outPcm == nullptr || inBytes < kBlockHeaderBytes) {
        return 0;
    }

    const uint16_t rawPred     = static_cast<uint16_t>(inBuf[0]) | (static_cast<uint16_t>(inBuf[1]) << 8);
    int32_t        pred        = static_cast<int16_t>(rawPred);
    int32_t        index       = inBuf[2];
    const size_t   sampleCount = inBuf[3];
    if (index > 88) index = 88;
    if (sampleCount == 0 || sampleCount > maxSamples) {
        return 0;
    }
    if (inBytes < encodedBlockBytes(sampleCount)) {
        return 0;
    }

    outPcm[0]     = static_cast<int16_t>(pred);
    size_t inPos  = kBlockHeaderBytes;
    bool   high   = false;
    uint8_t cur   = 0;

    for (size_t i = 1; i < sampleCount; ++i) {
        uint8_t code = 0;
        if (!high) {
            cur  = inBuf[inPos++];
            code = cur & 0x0FU;
            high = true;
        } else {
            code = (cur >> 4) & 0x0FU;
            high = false;
        }

        const int32_t step  = kStepTable[index];
        int32_t       delta = step >> 3;
        if (code & 4) delta += step;
        if (code & 2) delta += step >> 1;
        if (code & 1) delta += step >> 2;

        pred += (code & 8) ? -delta : delta;
        if (pred > 32767) pred = 32767;
        if (pred < -32768) pred = -32768;

        index += kIndexTable[code];
        if (index < 0) index = 0;
        if (index > 88) index = 88;

        outPcm[i] = static_cast<int16_t>(pred);
    }

    return sampleCount;
}

}  // namespace ft817pp::adpcm

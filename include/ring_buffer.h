#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#if defined(ESP_PLATFORM)
#include <esp_attr.h>
#define FT817PP_IRAM IRAM_ATTR
#else
#define FT817PP_IRAM
#endif

namespace ft817pp {

// 静态无锁单生产者单消费者（SPSC）环形缓冲
// 容量必须为 2 的幂次；全程无堆内存分配，popOne() 可在 ISR 中安全调用
template <typename T, size_t kCapacity>
class SpscRingBuffer {
    static_assert((kCapacity >= 2) && ((kCapacity & (kCapacity - 1)) == 0),
                  "kCapacity must be a power of 2");

public:
    static constexpr size_t kMask = kCapacity - 1;

    void clear() {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_release);
    }

    size_t FT817PP_IRAM available() const {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return h - t;
    }

    size_t freeSpace() const {
        return kCapacity - available();
    }

    static constexpr size_t capacity() {
        return kCapacity;
    }

    // 生产者调用：写入最多 count 个元素，返回实际写入个数
    size_t push(const T* data, size_t count) {
        if (data == nullptr || count == 0) {
            return 0;
        }
        const size_t h     = head_.load(std::memory_order_relaxed);
        const size_t t     = tail_.load(std::memory_order_acquire);
        const size_t space = kCapacity - (h - t);
        const size_t n     = (count < space) ? count : space;
        for (size_t i = 0; i < n; ++i) {
            buf_[(h + i) & kMask] = data[i];
        }
        head_.store(h + n, std::memory_order_release);
        return n;
    }

    // 消费者调用（ISR-safe）：弹出单个元素
    bool FT817PP_IRAM popOne(T& out) {
        const size_t t = tail_.load(std::memory_order_relaxed);
        const size_t h = head_.load(std::memory_order_acquire);
        if (h == t) {
            return false;
        }
        out = buf_[t & kMask];
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    // 消费者调用：读取最多 count 个元素，返回实际读取个数
    size_t pop(T* out, size_t count) {
        if (out == nullptr || count == 0) {
            return 0;
        }
        const size_t t     = tail_.load(std::memory_order_relaxed);
        const size_t h     = head_.load(std::memory_order_acquire);
        const size_t avail = h - t;
        const size_t n     = (count < avail) ? count : avail;
        for (size_t i = 0; i < n; ++i) {
            out[i] = buf_[(t + i) & kMask];
        }
        tail_.store(t + n, std::memory_order_release);
        return n;
    }

private:
    T                   buf_[kCapacity] = {};
    std::atomic<size_t> head_{0};
    std::atomic<size_t> tail_{0};
};

}  // namespace ft817pp

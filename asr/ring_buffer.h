#ifdef FEATURE_ASR
#pragma once
#include <atomic>
#include <cstring>
#include <cstdint>

// Lock-Free SPSC RingBuffer（单生产者、单消费者）
// 48kHz mono S16LE: 960 samples/帧 = 1920B，容量 2^18 ≈ 5.4s 缓冲
class RingBuffer {
public:
    static constexpr size_t CAPACITY = 1 << 18;  // 262144 samples
    static constexpr size_t CAPACITY_BYTES = CAPACITY * sizeof(int16_t);

    RingBuffer() : m_writePos(0), m_readPos(0) {
        m_buf = new int16_t[CAPACITY];
        memset(m_buf, 0, CAPACITY_BYTES);
    }
    ~RingBuffer() { delete[] m_buf; }

    RingBuffer(const RingBuffer&) = delete;
    RingBuffer& operator=(const RingBuffer&) = delete;

    // 生产者写入（音频回调线程），满时丢弃最旧数据
    bool write(const int16_t* data, size_t samples) {
        size_t w = m_writePos.load(std::memory_order_relaxed);
        size_t r = m_readPos.load(std::memory_order_acquire);
        size_t avail = (r + CAPACITY - w - 1) % CAPACITY;
        if (samples > avail) {
            // 缓冲区满，丢弃整个旧帧（消费端跟不上）
            return false;
        }
        size_t wEnd = w + samples;
        size_t first = samples;
        if (wEnd > CAPACITY) {
            first = CAPACITY - w;
            memcpy(m_buf + w, data, first * sizeof(int16_t));
            memcpy(m_buf, data + first, (samples - first) * sizeof(int16_t));
        } else {
            memcpy(m_buf + w, data, samples * sizeof(int16_t));
        }
        m_writePos.store((w + samples) % CAPACITY, std::memory_order_release);
        return true;
    }

    // 消费者读取（VAD 线程），返回实际读取的样本数
    size_t read(int16_t* out, size_t maxSamples) {
        size_t w = m_writePos.load(std::memory_order_acquire);
        size_t r = m_readPos.load(std::memory_order_relaxed);
        size_t avail = (w + CAPACITY - r) % CAPACITY;
        size_t n = maxSamples < avail ? maxSamples : avail;
        if (n == 0) return 0;

        size_t rEnd = r + n;
        if (rEnd > CAPACITY) {
            size_t first = CAPACITY - r;
            memcpy(out, m_buf + r, first * sizeof(int16_t));
            memcpy(out + first, m_buf, (n - first) * sizeof(int16_t));
        } else {
            memcpy(out, m_buf + r, n * sizeof(int16_t));
        }
        m_readPos.store((r + n) % CAPACITY, std::memory_order_release);
        return n;
    }

    size_t available() const {
        size_t w = m_writePos.load(std::memory_order_acquire);
        size_t r = m_readPos.load(std::memory_order_relaxed);
        return (w + CAPACITY - r) % CAPACITY;
    }

    void reset() {
        m_writePos.store(0, std::memory_order_release);
        m_readPos.store(0, std::memory_order_release);
    }

private:
    int16_t* m_buf;
    std::atomic<size_t> m_writePos;
    std::atomic<size_t> m_readPos;
};

#endif // FEATURE_ASR

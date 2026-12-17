// PlayerMusica — ring buffer SPSC (um produtor, um consumidor) sem locks, estéreo float.
#pragma once
#include <atomic>
#include <cstdint>
#include <vector>
#include <cstring>
#include <algorithm>

namespace pm {

class RingBuffer {
public:
    void init(int capacityFrames) {
        cap_ = capacityFrames;
        data_.assign((size_t)cap_ * 2, 0.f);
        write_.store(0); read_.store(0);
    }
    int capacity() const { return cap_; }
    int64_t writeCount() const { return write_.load(std::memory_order_acquire); }
    int64_t readCount() const { return read_.load(std::memory_order_acquire); }
    int available() const { return (int)(writeCount() - readCount()); }
    int space() const { return cap_ - available(); }

    // produtor
    int write(const float* src, int frames) {
        int64_t w = write_.load(std::memory_order_relaxed);
        int64_t r = read_.load(std::memory_order_acquire);
        int n = std::min(frames, cap_ - (int)(w - r));
        for (int i = 0; i < n;) {
            int idx = (int)((w + i) % cap_);
            int run = std::min(n - i, cap_ - idx);
            memcpy(&data_[(size_t)idx * 2], src + (size_t)i * 2, sizeof(float) * 2 * run);
            i += run;
        }
        write_.store(w + n, std::memory_order_release);
        return n;
    }
    // consumidor
    int read(float* dst, int frames) {
        int64_t r = read_.load(std::memory_order_relaxed);
        int64_t w = write_.load(std::memory_order_acquire);
        int n = std::min(frames, (int)(w - r));
        for (int i = 0; i < n;) {
            int idx = (int)((r + i) % cap_);
            int run = std::min(n - i, cap_ - idx);
            memcpy(dst + (size_t)i * 2, &data_[(size_t)idx * 2], sizeof(float) * 2 * run);
            i += run;
        }
        read_.store(r + n, std::memory_order_release);
        return n;
    }
    // Descarta tudo que não foi lido. Só pode ser chamado com o consumidor bloqueado.
    void dropAll() { read_.store(write_.load(std::memory_order_acquire), std::memory_order_release); }

private:
    int cap_ = 0;
    std::vector<float> data_;
    std::atomic<int64_t> write_{0}, read_{0};
};

} // namespace pm

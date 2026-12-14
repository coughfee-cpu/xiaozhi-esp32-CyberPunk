#ifndef CYBERDECK_PCM_RING_H
#define CYBERDECK_PCM_RING_H

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Lock-free single-producer / single-consumer ring (PcmRing: 16-bit PCM
// samples; ByteRing: compressed stream bytes from the network).
// Exactly one task may Write() (the decoder) and one task may Read() (the
// writer); size() / free_space() may be read from anywhere. No mutex is ever
// taken, so neither audio task can block the other (or the UI) through it.
// The caller owns the storage (the music player puts it in PSRAM).
//
// head_ / tail_ are free-running counters; their difference is the fill level.
template <typename T>
class SpscRing {
public:
    // Call before either task starts using the ring.
    void Init(T* storage, size_t capacity) {
        buf_ = storage;
        cap_ = storage != nullptr ? capacity : 0;
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
    }

    size_t capacity() const { return cap_; }

    size_t size() const {
        size_t tail = tail_.load(std::memory_order_acquire);
        size_t head = head_.load(std::memory_order_acquire);
        return std::min(head - tail, cap_);
    }

    size_t free_space() const { return cap_ - size(); }

    // Either side (e.g. the decoder on seek / track change, or the consumer
    // skipping stale live audio): drops everything queued. A Read() racing with it may still hand out up to one
    // chunk of the old audio, which is harmless.
    void Clear() { tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release); }

    // Producer only.
    size_t Write(const T* data, size_t count) {
        if (cap_ == 0) {
            return 0;
        }
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t tail = tail_.load(std::memory_order_acquire);
        count = std::min(count, cap_ - std::min(head - tail, cap_));
        const size_t pos = head % cap_;
        const size_t first = std::min(count, cap_ - pos);
        memcpy(buf_ + pos, data, first * sizeof(T));
        if (count > first) {
            memcpy(buf_, data + first, (count - first) * sizeof(T));
        }
        head_.store(head + count, std::memory_order_release);
        return count;
    }

    // Consumer only.
    size_t Read(T* out, size_t count) {
        if (cap_ == 0) {
            return 0;
        }
        const size_t tail = tail_.load(std::memory_order_acquire);
        const size_t head = head_.load(std::memory_order_acquire);
        count = std::min(count, std::min(head - tail, cap_));
        const size_t pos = tail % cap_;
        const size_t first = std::min(count, cap_ - pos);
        memcpy(out, buf_ + pos, first * sizeof(T));
        if (count > first) {
            memcpy(out + first, buf_, (count - first) * sizeof(T));
        }
        // If Clear() moved tail_ meanwhile, keep its value.
        size_t expected = tail;
        tail_.compare_exchange_strong(expected, tail + count, std::memory_order_acq_rel);
        return count;
    }

private:
    T* buf_ = nullptr;
    size_t cap_ = 0;
    std::atomic<size_t> head_{0};
    std::atomic<size_t> tail_{0};
};

using PcmRing = SpscRing<int16_t>;
using ByteRing = SpscRing<uint8_t>;

#endif  // CYBERDECK_PCM_RING_H

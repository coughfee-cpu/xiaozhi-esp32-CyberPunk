#ifndef CYBERDECK_PCM_RING_H
#define CYBERDECK_PCM_RING_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

// Single-producer / single-consumer ring of 16-bit PCM samples. The caller
// owns the storage (the music player puts it in PSRAM). Non-blocking: Write()
// and Read() move as much as fits / is available and return the count.
class PcmRing {
public:
    void Init(int16_t* storage, size_t capacity) {
        std::lock_guard<std::mutex> lock(mutex_);
        buf_ = storage;
        cap_ = storage != nullptr ? capacity : 0;
        head_ = tail_ = size_ = 0;
    }

    size_t capacity() const { return cap_; }

    size_t size() {
        std::lock_guard<std::mutex> lock(mutex_);
        return size_;
    }

    size_t free_space() {
        std::lock_guard<std::mutex> lock(mutex_);
        return cap_ - size_;
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        head_ = tail_ = size_ = 0;
    }

    size_t Write(const int16_t* data, size_t count) {
        std::lock_guard<std::mutex> lock(mutex_);
        count = std::min(count, cap_ - size_);
        size_t first = std::min(count, cap_ - head_);
        if (first > 0) {
            memcpy(buf_ + head_, data, first * sizeof(int16_t));
        }
        if (count > first) {
            memcpy(buf_, data + first, (count - first) * sizeof(int16_t));
        }
        if (cap_ > 0) {
            head_ = (head_ + count) % cap_;
        }
        size_ += count;
        return count;
    }

    size_t Read(int16_t* out, size_t count) {
        std::lock_guard<std::mutex> lock(mutex_);
        count = std::min(count, size_);
        size_t first = std::min(count, cap_ - tail_);
        if (first > 0) {
            memcpy(out, buf_ + tail_, first * sizeof(int16_t));
        }
        if (count > first) {
            memcpy(out + first, buf_, (count - first) * sizeof(int16_t));
        }
        if (cap_ > 0) {
            tail_ = (tail_ + count) % cap_;
        }
        size_ -= count;
        return count;
    }

private:
    std::mutex mutex_;
    int16_t* buf_ = nullptr;
    size_t cap_ = 0;
    size_t head_ = 0;
    size_t tail_ = 0;
    size_t size_ = 0;
};

#endif  // CYBERDECK_PCM_RING_H

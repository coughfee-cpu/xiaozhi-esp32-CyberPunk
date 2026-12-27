// AFE "behind" detector (PR #53), pure C++ (no ESP-IDF), host-tested by
// scripts/tests/test_cyberdeck_afe_rate.py.
//
// esp-sr gives no fill level for its feed ring buffer, and its "Ringbuffer of
// AFE(FEED) is full" warning is muted on the cyberdeck board (esp_log level
// ERROR). Instead the fetch side is measured against the wall clock: in 1 s
// windows during which audio kept being fed, the AFE task must fetch about real
// time (16 kHz). A window under kMinPercent means the AFE / MultiNet task could
// not keep up, which is exactly when esp-sr's feed buffer fills and drops audio.
// Gaps in the feed (input paused, AFE disabled) restart the window, so a
// stopped microphone never counts as "behind".
#pragma once

#include <cstdint>

class AfeRateMeter {
public:
    static constexpr int64_t kWindowUs = 1000000;
    static constexpr int kMinPercent = 90;
    static constexpr int64_t kInputIdleUs = 200000;  // no feed this long = input paused

    // Unarms the window (AFE disabled / reset): the next fetch starts a new one.
    void Reset() { start_us_ = -1; samples_ = 0; }

    // One successful fetch of `samples` (per channel, at rate_hz). Returns true
    // when this fetch closed a window that was behind real time.
    bool OnFetch(uint32_t samples, int64_t now_us, int64_t last_feed_us, int rate_hz) {
        if (start_us_ < 0 || rate_hz <= 0 || now_us - last_feed_us > kInputIdleUs) {
            start_us_ = now_us;  // this fetch only marks the window start
            samples_ = 0;
            return false;
        }
        samples_ += samples;
        const int64_t span = now_us - start_us_;
        if (span < kWindowUs) {
            return false;
        }
        const int64_t percent = static_cast<int64_t>(samples_) * 1000000LL * 100 / (static_cast<int64_t>(rate_hz) * span);
        windows_++;
        if (percent < worst_percent_) {
            worst_percent_ = static_cast<int>(percent);
        }
        const bool behind = percent < kMinPercent;
        if (behind) {
            behind_++;
        }
        start_us_ = now_us;
        samples_ = 0;
        return behind;
    }

    uint32_t behind() const { return behind_; }    // windows (~seconds) behind real time
    uint32_t windows() const { return windows_; }  // windows measured
    int worst_percent() const { return worst_percent_; }

private:
    int64_t start_us_ = -1;
    uint64_t samples_ = 0;
    uint32_t behind_ = 0;
    uint32_t windows_ = 0;
    int worst_percent_ = 100;
};

#ifndef CYBERDECK_LOCK_GESTURE_H
#define CYBERDECK_LOCK_GESTURE_H

#include <cstdint>

// Double-tap unlock for the locked screen (pure C++, host-tested by
// scripts/tests/test_cyberdeck_lock.py). Feed every press while locked; it
// returns true for the press that completes a double tap: the second press
// within `max_gap_us` of the first and closer than `max_dist_px`. Any other
// press starts a new first tap, so a stray touch never unlocks.
class DoubleTapDetector {
public:
    DoubleTapDetector(int64_t max_gap_us, int32_t max_dist_px)
        : max_gap_us_(max_gap_us), max_dist_px_(max_dist_px) {}

    bool Press(int64_t now_us, int32_t x, int32_t y) {
        int64_t dx = x - x_;
        int64_t dy = y - y_;
        bool second = armed_ && now_us - first_us_ <= max_gap_us_ && now_us >= first_us_ &&
                      dx * dx + dy * dy < static_cast<int64_t>(max_dist_px_) * max_dist_px_;
        if (second) {
            armed_ = false;
            return true;
        }
        armed_ = true;
        first_us_ = now_us;
        x_ = x;
        y_ = y;
        return false;
    }

    void Reset() { armed_ = false; }

private:
    int64_t max_gap_us_;
    int32_t max_dist_px_;
    bool armed_ = false;
    int64_t first_us_ = 0;
    int32_t x_ = 0;
    int32_t y_ = 0;
};

#endif  // CYBERDECK_LOCK_GESTURE_H

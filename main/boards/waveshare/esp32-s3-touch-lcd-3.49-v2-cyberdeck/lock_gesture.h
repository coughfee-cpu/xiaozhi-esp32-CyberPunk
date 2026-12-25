#ifndef CYBERDECK_LOCK_GESTURE_H
#define CYBERDECK_LOCK_GESTURE_H

#include <cstdint>

// Double-tap unlock for the locked screen (pure C++, host-tested by
// scripts/tests/test_cyberdeck_lock.py). Feed every touch-down and touch-up
// seen while locked; a tap counts when the finger lifts.
//
//   - Up() returns kDoubleTap for the release that completes a double tap: the
//     second tap released within `max_gap_us` of the first tap's release, and
//     its press point within `max_dist_px` of the first tap's press point.
//   - Any other tap is a new first tap (kFirstTap), so one stray touch never
//     unlocks. A touch held longer than `max_hold_us` is not a tap.
//   - Debounce: a press that follows a release within `debounce_us` is the
//     same touch (a one-sample dropout of the touch controller, or a finger
//     that bounced), so a bouncy first tap can't count as two taps.
class DoubleTapDetector {
public:
    enum Result : uint8_t { kNone = 0, kFirstTap, kDoubleTap };
    // Why the last Up() returned what it did (serial log, PR #34).
    enum Why : uint8_t { kWhyNone = 0, kWhyFresh, kWhyTooLate, kWhyTooFar, kWhyDouble, kWhyBounce,
                         kWhyHeldTooLong, kWhyNoPress };
    static const char* WhyName(Why w) {
        switch (w) {
            case kWhyFresh: return "new first tap";
            case kWhyTooLate: return "too late for a double tap: new first tap";
            case kWhyTooFar: return "too far from tap 1: new first tap";
            case kWhyDouble: return "double tap";
            case kWhyBounce: return "bounce of tap 1 (same touch)";
            case kWhyHeldTooLong: return "held too long";
            case kWhyNoPress: return "release without press";
            default: return "-";
        }
    }
    Why why() const { return why_; }

    DoubleTapDetector(int64_t max_gap_us, int32_t max_dist_px, int64_t debounce_us,
                      int64_t max_hold_us)
        : max_gap_us_(max_gap_us),
          max_dist_px_(max_dist_px),
          debounce_us_(debounce_us),
          max_hold_us_(max_hold_us) {}

    void Down(int64_t now_us, int32_t x, int32_t y) {
        if (touching_) {
            return;
        }
        touching_ = true;
        if (released_ && now_us >= up_us_ && now_us - up_us_ <= debounce_us_) {
            merged_ = true;  // bounce: the previous touch continues (keeps its start)
            return;
        }
        merged_ = false;
        down_us_ = now_us;
        down_x_ = x;
        down_y_ = y;
    }

    Result Up(int64_t now_us) {
        if (!touching_) {
            why_ = kWhyNoPress;
            return kNone;
        }
        touching_ = false;
        released_ = true;
        up_us_ = now_us;
        if (merged_) {
            merged_ = false;
            if (armed_ && arm_down_us_ == down_us_) {
                tap_us_ = now_us;  // the first tap bounced: still one tap
                why_ = kWhyBounce;
                return kNone;
            }
        }
        int64_t hold = now_us - down_us_;
        if (hold < 0 || hold > max_hold_us_) {
            armed_ = false;  // a long press (pocket, palm) is not a tap
            why_ = kWhyHeldTooLong;
            return kNone;
        }
        int64_t dx = down_x_ - tap_x_;
        int64_t dy = down_y_ - tap_y_;
        int64_t gap = now_us - tap_us_;
        const bool near = dx * dx + dy * dy <= static_cast<int64_t>(max_dist_px_) * max_dist_px_;
        if (armed_ && gap >= 0 && gap <= max_gap_us_ && near) {
            armed_ = false;
            why_ = kWhyDouble;
            return kDoubleTap;
        }
        why_ = !armed_ ? kWhyFresh : (gap < 0 || gap > max_gap_us_) ? kWhyTooLate : kWhyTooFar;
        armed_ = true;
        arm_down_us_ = down_us_;
        tap_us_ = now_us;
        tap_x_ = down_x_;
        tap_y_ = down_y_;
        return kFirstTap;
    }

    void Reset() {
        armed_ = false;
        touching_ = false;
        merged_ = false;
        released_ = false;
        why_ = kWhyNone;
    }

private:
    int64_t max_gap_us_;
    int32_t max_dist_px_;
    int64_t debounce_us_;
    int64_t max_hold_us_;

    bool touching_ = false;  // finger down (as reported)
    bool merged_ = false;    // the current touch is a bounce of the previous one
    bool released_ = false;  // up_us_ is valid
    int64_t down_us_ = 0;
    int32_t down_x_ = 0;
    int32_t down_y_ = 0;
    int64_t up_us_ = 0;

    bool armed_ = false;  // a first tap is waiting for its partner
    int64_t arm_down_us_ = 0;
    int64_t tap_us_ = 0;
    int32_t tap_x_ = 0;
    int32_t tap_y_ = 0;
    Why why_ = kWhyNone;
};

#endif  // CYBERDECK_LOCK_GESTURE_H

#ifndef CYBERDECK_MOTION_DETECT_H
#define CYBERDECK_MOTION_DETECT_H

#include <cmath>
#include <cstdint>

// Pure motion logic on QMI8658 samples (no ESP-IDF calls, host-testable).
// Both detectors are fed from AnyaBehaviorManager's 20 Hz (50 ms) IMU poll.

// ------------------------------------------------------------------ steps
// Peak-and-cadence pedometer on |a|:
// - |a| is lightly smoothed; a step is a peak that rises above 1.12 g and
//   falls back below 1.04 g, with a peak of at most 1.80 g.
// - Steps must be 250 ms - 2000 ms apart. A walk is only counted once 4 steps
//   in a row have a valid cadence (those 4 are then added at once), so a
//   single bump, a pick-up or setting the deck down never counts.
// - A violent sample (> 2.2 g, the DIZZY shake) voids the walk and mutes the
//   detector for 1 s.
// - The |a| low-pass is one pole per sample (alpha 0.5 at the 16-62.5 Hz
//   rates it was tuned on). A slower stream passes a time-equivalent alpha:
//   the locked 31.25 Hz FIFO uses 0.65 (lock_power.h kLockStepAlpha), which
//   counts the same steps as 62.5 Hz on the host walk models.
class StepDetector {
public:
    explicit StepDetector(float lp_alpha = 0.5f) : alpha_(lp_alpha) {}

    static constexpr int32_t kRiseMg = 1120;
    static constexpr int32_t kFallMg = 1040;
    static constexpr int32_t kMaxPeakMg = 1800;
    static constexpr int32_t kShakeMg = 2200;
    static constexpr int64_t kMinIntervalMs = 250;
    static constexpr int64_t kMaxIntervalMs = 2000;
    static constexpr int kConfirmSteps = 4;
    static constexpr int64_t kShakeMuteMs = 1000;

    // Returns how many steps to add for this sample (0, 1 or kConfirmSteps).
    int Feed(int32_t mag_mg, int64_t now_ms) {
        if (mag_mg > kShakeMg) {
            mute_until_ms_ = now_ms + kShakeMuteMs;
            streak_ = 0;
            in_peak_ = false;
            lp_ = 1000.0f;
            return 0;
        }
        lp_ += alpha_ * (static_cast<float>(mag_mg) - lp_);
        if (now_ms < mute_until_ms_) {
            return 0;
        }
        const int32_t v = static_cast<int32_t>(lp_);
        if (!in_peak_) {
            if (v >= kRiseMg) {
                in_peak_ = true;
                peak_mg_ = v;
                peak_ms_ = now_ms;
            }
            return 0;
        }
        if (v > peak_mg_) {
            peak_mg_ = v;
            peak_ms_ = now_ms;
        }
        if (v > kFallMg) {
            return 0;
        }
        // Peak complete.
        in_peak_ = false;
        if (peak_mg_ > kMaxPeakMg) {
            streak_ = 0;  // a jolt, not a step
            return 0;
        }
        const int64_t interval = peak_ms_ - last_step_ms_;
        if (streak_ > 0 && interval < kMinIntervalMs) {
            return 0;  // double peak inside one step
        }
        last_step_ms_ = peak_ms_;
        if (streak_ == 0 || interval > kMaxIntervalMs) {
            streak_ = 1;  // first step of a (new) walk: not counted yet
            return 0;
        }
        streak_++;
        if (streak_ < kConfirmSteps) {
            return 0;
        }
        return streak_ == kConfirmSteps ? kConfirmSteps : 1;
    }

private:
    float alpha_ = 0.5f;
    float lp_ = 1000.0f;
    bool in_peak_ = false;
    int32_t peak_mg_ = 0;
    int64_t peak_ms_ = 0;
    int64_t last_step_ms_ = 0;
    int streak_ = 0;
    int64_t mute_until_ms_ = 0;
};

// ------------------------------------------------------------------ pick-up
// Resting: 0.95 g <= |a| <= 1.05 g and |gyro| < 15 dps for >= 2 s.
// Pick-up: from resting, within 600 ms of the first movement, a peak |a| of
// 1.15 g - 1.95 g together with |gyro| > 40 dps or a tilt of > 20 degrees
// from the resting orientation, and no sample above 2.2 g (that is a shake,
// handled as DIZZY). It fires once the 600 ms window closes, and at most
// every 15 s; the cooldown is cleared once the deck lies flat at rest again.
class PickupDetector {
public:
    static constexpr int32_t kRestMinMg = 950;
    static constexpr int32_t kRestMaxMg = 1050;
    static constexpr int32_t kRestGyroCdps = 1500;   // 15 dps
    static constexpr int64_t kRestMs = 2000;
    static constexpr int64_t kWindowMs = 600;
    static constexpr int32_t kPeakMinMg = 1150;
    static constexpr int32_t kPeakMaxMg = 1950;
    static constexpr int32_t kShakeMg = 2200;
    static constexpr int32_t kLiftGyroCdps = 4000;   // 40 dps
    static constexpr float kTiltCos = 0.9397f;       // cos(20 deg)
    static constexpr int64_t kCooldownMs = 15000;
    static constexpr int32_t kFlatMg = 900;          // |az| for "lying flat"

    // gyro_cdps: |gyro| in centi-dps (0 if the gyro is off). Returns true
    // when a pick-up is confirmed.
    bool Feed(int32_t ax, int32_t ay, int32_t az, int32_t gyro_cdps, int64_t now_ms) {
        const float mag = std::sqrt(static_cast<float>(ax) * ax + static_cast<float>(ay) * ay +
                                    static_cast<float>(az) * az);
        const int32_t mag_mg = static_cast<int32_t>(mag);
        const bool rest_sample =
            mag_mg >= kRestMinMg && mag_mg <= kRestMaxMg && gyro_cdps < kRestGyroCdps;

        if (window_start_ms_ >= 0) {
            // Inside the lift window.
            peak_mg_ = mag_mg > peak_mg_ ? mag_mg : peak_mg_;
            shake_ = shake_ || mag_mg > kShakeMg;
            gyro_hit_ = gyro_hit_ || gyro_cdps > kLiftGyroCdps;
            if (mag > 1.0f && rest_mag_ > 1.0f) {
                float cos = (ax * rest_x_ + ay * rest_y_ + az * rest_z_) / (mag * rest_mag_);
                tilt_hit_ = tilt_hit_ || cos < kTiltCos;
            }
            if (now_ms - window_start_ms_ < kWindowMs) {
                return false;
            }
            const bool lift = !shake_ && peak_mg_ >= kPeakMinMg && peak_mg_ <= kPeakMaxMg &&
                              (gyro_hit_ || tilt_hit_);
            window_start_ms_ = -1;
            rest_since_ms_ = -1;
            resting_ = false;
            if (lift && (last_fire_ms_ < 0 || now_ms - last_fire_ms_ >= kCooldownMs)) {
                last_fire_ms_ = now_ms;
                return true;
            }
            return false;
        }

        if (rest_sample) {
            if (rest_since_ms_ < 0) {
                rest_since_ms_ = now_ms;
            }
            if (now_ms - rest_since_ms_ >= kRestMs) {
                resting_ = true;
                rest_x_ = static_cast<float>(ax);
                rest_y_ = static_cast<float>(ay);
                rest_z_ = static_cast<float>(az);
                rest_mag_ = mag;
                if (az > kFlatMg || az < -kFlatMg) {
                    last_fire_ms_ = -1;  // put down flat: re-arm at once
                }
            }
            return false;
        }

        rest_since_ms_ = -1;
        if (resting_) {
            // First movement after a rest: open the lift window on this sample.
            resting_ = false;
            window_start_ms_ = now_ms;
            peak_mg_ = mag_mg;
            shake_ = mag_mg > kShakeMg;
            gyro_hit_ = gyro_cdps > kLiftGyroCdps;
            tilt_hit_ = false;
            if (mag > 1.0f && rest_mag_ > 1.0f) {
                float cos = (ax * rest_x_ + ay * rest_y_ + az * rest_z_) / (mag * rest_mag_);
                tilt_hit_ = cos < kTiltCos;
            }
        }
        return false;
    }

    bool resting() const { return resting_; }

private:
    bool resting_ = false;
    int64_t rest_since_ms_ = -1;
    float rest_x_ = 0, rest_y_ = 0, rest_z_ = 1000, rest_mag_ = 1000;
    int64_t window_start_ms_ = -1;
    int32_t peak_mg_ = 0;
    bool shake_ = false;
    bool gyro_hit_ = false;
    bool tilt_hit_ = false;
    int64_t last_fire_ms_ = -1;
};

// Timestamps for accelerometer FIFO bursts (screen lock, rule 20). The chip
// samples at a fixed rate, so the n-th sample is n periods after the first:
// the clock counts samples instead of anchoring each burst to "now" (PR #25
// did, so a drain that came early or late squeezed or stretched the gap
// between bursts and the step intervals with it). It resyncs to the wall
// clock only when a burst arrives far later than the samples it carries
// (FIFO overflow: samples were lost, so the old count is wrong) or when the
// counted time has run ahead of the wall clock. Fed burst by burst, a
// StepDetector then sees exactly the timestamps of continuous polling.
class FifoClock {
public:
    explicit FifoClock(int period_ms = 16, int slack_ms = 600) : period_(period_ms), slack_(slack_ms) {}

    void Reset() { next_ms_ = -1; }

    // Timestamp of the first of `n` samples read at `now_ms`; the rest follow
    // at period_ms steps. Advances the clock past the burst.
    int64_t Burst(int n, int64_t now_ms) {
        if (n <= 0) {
            return next_ms_;
        }
        const int64_t span = static_cast<int64_t>(n - 1) * period_;
        const int64_t anchored = now_ms - span;
        if (next_ms_ < 0 || anchored > next_ms_ + slack_ || next_ms_ + span > now_ms + slack_) {
            next_ms_ = anchored;  // first burst, lost samples, or counted time ran ahead
        }
        const int64_t first = next_ms_;
        next_ms_ = first + span + period_;
        return first;
    }

private:
    int period_;
    int slack_;
    int64_t next_ms_ = -1;
};

#endif  // CYBERDECK_MOTION_DETECT_H

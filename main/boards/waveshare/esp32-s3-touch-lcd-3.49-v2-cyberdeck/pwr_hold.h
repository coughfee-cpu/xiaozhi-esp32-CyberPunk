#ifndef CYBERDECK_PWR_HOLD_H
#define CYBERDECK_PWR_HOLD_H

#include <cstdint>

// PWR (GPIO16) hold tracker: pure C++, host-tested by
// scripts/tests/test_cyberdeck_power.py. The board samples the pin every
// PWR_SAMPLE_MS while a press is in progress and feeds the level here; the
// button driver's own press-up event is never trusted (a contact bounce during
// a long hold used to look like a click and locked the screen).
//
//   - A release counts only after the pin has read "released" continuously
//     for `debounce_us`; a shorter gap is a glitch and the press continues
//     with its original start time.
//   - kShortRelease: a debounced release of a press shorter than `click_us`
//     (lock / wake). A release at or after `click_us` is kLongRelease (does
//     nothing), so a hold past the click limit can never lock.
//   - kCue: once, when the hold passes `cue_us` (the "hold to power off" hint).
//   - kPowerOff: once, when the hold reaches `off_us` while still pressed.
//     Afterwards the tracker is latched off: every later sample returns kNone.
class PwrHoldTracker {
public:
    enum Event : uint8_t { kNone = 0, kShortRelease, kLongRelease, kCue, kPowerOff };

    PwrHoldTracker(int64_t debounce_us, int64_t click_us, int64_t cue_us, int64_t off_us)
        : debounce_us_(debounce_us), click_us_(click_us), cue_us_(cue_us), off_us_(off_us) {}

    // A new press (press-down event with the pin low). Ignored while a press
    // is already being tracked (a bounce re-press) or after power-off.
    void Down(int64_t now_us) {
        if (off_ || active_) {
            if (active_) {
                released_since_ = -1;  // pin low again: the "release" was a glitch
            }
            return;
        }
        active_ = true;
        start_us_ = now_us;
        released_since_ = -1;
        cued_ = false;
    }

    // One sample of the pin while a press is tracked.
    Event Sample(int64_t now_us, bool pressed) {
        if (off_ || !active_) {
            return kNone;
        }
        if (pressed) {
            released_since_ = -1;
            const int64_t held = now_us - start_us_;
            if (held >= off_us_) {
                off_ = true;
                active_ = false;
                return kPowerOff;
            }
            if (held >= cue_us_ && !cued_) {
                cued_ = true;
                return kCue;
            }
            return kNone;
        }
        if (released_since_ < 0) {
            released_since_ = now_us;
        }
        if (now_us - released_since_ < debounce_us_) {
            return kNone;  // maybe a glitch: wait
        }
        // Debounced release: the hold ended when the pin first went high.
        active_ = false;
        const int64_t held = released_since_ - start_us_;
        released_since_ = -1;
        return held < click_us_ ? kShortRelease : kLongRelease;
    }

    bool active() const { return active_; }
    bool off() const { return off_; }
    bool cued() const { return cued_; }
    int64_t held_us(int64_t now_us) const { return active_ ? now_us - start_us_ : 0; }

    // Drop any press in progress (e.g. the one that switched the board on).
    void Cancel() {
        active_ = false;
        released_since_ = -1;
    }

private:
    int64_t debounce_us_;
    int64_t click_us_;
    int64_t cue_us_;
    int64_t off_us_;
    bool active_ = false;
    bool off_ = false;
    bool cued_ = false;
    int64_t start_us_ = 0;
    int64_t released_since_ = -1;
};

#endif  // CYBERDECK_PWR_HOLD_H

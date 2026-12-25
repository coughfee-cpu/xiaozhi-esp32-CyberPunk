// Ghost-touch filter for the AXS15231B touch read (pure C++, host-tested by
// scripts/tests/test_cyberdeck_touch.py).
//
// The controller sometimes returns a frame that claims a touch but carries a
// zero or out-of-range point, and an I2C read can fail mid-press. The old
// read callback took every frame at face value, so one bad sample became a
// press somewhere else: (0, 0) maps to the top-left corner, i.e. the ANYA tab
// (PR #33: taps on the TAMA icon bar sometimes switched to ANYA), and a failed
// read released the finger and pressed it again.
//
//  - (0, 0) or out-of-range points and failed reads are glitches: the previous
//    state is kept; kMaxGlitches in a row end a press.
//  - At the normal fast poll (gaps < kSlowPollMs), a new press is reported only
//    after two touch samples in a row within kConfirmPx of each other (+10 ms).
//    At the slow locked poll (80 ms) one sample is enough, so the double-tap
//    unlock keeps working with ~80 ms touches.
//  - A single-sample jump of more than kJumpPx during a press is held until
//    the next sample confirms it.
#pragma once

#include <cstdint>
#include <cstdlib>

namespace cyberdeck {

class TouchFilter {
public:
    static constexpr int kWidth = 640;   // raw X range 0..639 (long axis)
    static constexpr int kHeight = 172;  // raw Y range 0..171 (short axis)
    static constexpr int kConfirmPx = 40;
    static constexpr int kJumpPx = 160;
    static constexpr uint32_t kSlowPollMs = 40;
    static constexpr int kMaxGlitches = 3;

    enum class Sample : uint8_t { kTouch, kNone, kGlitch };

    // Raw controller frame (buf[1] = points, buf[2..5] = X / Y) to a sample.
    static Sample Decode(bool read_ok, const uint8_t* buf, int& raw_x, int& raw_y) {
        if (!read_ok || buf == nullptr) {
            return Sample::kGlitch;
        }
        if (buf[1] == 0) {
            return Sample::kNone;
        }
        if (buf[1] > 4) {
            return Sample::kGlitch;  // garbage count
        }
        raw_x = ((buf[2] & 0x0f) << 8) | buf[3];
        raw_y = ((buf[4] & 0x0f) << 8) | buf[5];
        if (raw_x >= kWidth || raw_y >= kHeight || (raw_x == 0 && raw_y == 0)) {
            return Sample::kGlitch;
        }
        return Sample::kTouch;
    }

    struct Out {
        bool pressed = false;
        int x = 0, y = 0;  // raw (landscape) point, valid while / after pressed
    };

    Out Step(uint32_t now_ms, Sample sample, int raw_x = 0, int raw_y = 0) {
        const uint32_t gap = have_time_ ? now_ms - last_ms_ : 0;
        have_time_ = true;
        last_ms_ = now_ms;
        if (sample == Sample::kGlitch) {
            if (++glitches_ >= kMaxGlitches) {
                out_.pressed = false;
                pending_ = jump_ = false;
            }
            return out_;
        }
        glitches_ = 0;
        if (sample == Sample::kNone) {
            out_.pressed = false;
            pending_ = jump_ = false;
            return out_;
        }
        if (out_.pressed) {
            if (Far(raw_x, raw_y, out_.x, out_.y, kJumpPx)) {
                if (!jump_ || Far(raw_x, raw_y, jx_, jy_, kConfirmPx)) {
                    jump_ = true;  // wait for the next sample to confirm
                    jx_ = raw_x;
                    jy_ = raw_y;
                    return out_;
                }
            }
            jump_ = false;
            out_.x = raw_x;
            out_.y = raw_y;
            return out_;
        }
        const bool slow = gap >= kSlowPollMs;
        if (slow || (pending_ && !Far(raw_x, raw_y, px_, py_, kConfirmPx))) {
            pending_ = false;
            out_.pressed = true;
            out_.x = raw_x;
            out_.y = raw_y;
            return out_;
        }
        pending_ = true;
        px_ = raw_x;
        py_ = raw_y;
        return out_;
    }

private:
    static bool Far(int ax, int ay, int bx, int by, int d) { return std::abs(ax - bx) > d || std::abs(ay - by) > d; }

    Out out_;
    bool have_time_ = false;
    uint32_t last_ms_ = 0;
    int glitches_ = 0;
    bool pending_ = false;
    int px_ = 0, py_ = 0;
    bool jump_ = false;
    int jx_ = 0, jy_ = 0;
};

}  // namespace cyberdeck

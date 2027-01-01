#ifndef CYBERDECK_RPG_PROFILE_H
#define CYBERDECK_RPG_PROFILE_H

#include <cstdint>
#include <cstdio>

// [ RPG ] page tick cost by stage (PR #72, pure C++, host-tested by
// test_cyberdeck_rpg_assets.py). The page adds microseconds per stage each
// tick; `UI frame` on the RPG tab prints average / worst ms per stage since
// the previous line, then the window restarts. Only the LVGL task touches it.
namespace rpg::profile {

enum Stage : uint8_t { kUpdate = 0, kLane, kHud, kHash, kStages };
constexpr const char* kStageName[kStages] = {"upd", "lane", "hud", "hash"};

class TickProfile {
public:
    void Add(Stage s, int64_t us) {
        if (s >= kStages || us < 0) return;
        const uint32_t v = us > 0x7FFFFFFF ? 0x7FFFFFFFu : static_cast<uint32_t>(us);
        sum_[s] += v;
        n_[s]++;
        if (v > max_[s]) max_[s] = v;
    }
    void CountHashSkip() { hash_skips_++; }
    void CountTick() { ticks_++; }
    // ", rpg ms upd 0.4/1 lane 6.1/9 hud 1.2/2 hash 3.0/3 (skip 41/60)" and
    // a new window. Stages with no sample print "-".
    int Format(char* out, size_t size) {
        if (out == nullptr || size == 0) return 0;
        int n = snprintf(out, size, ", rpg ms");
        for (int s = 0; s < kStages && n > 0 && static_cast<size_t>(n) < size; s++) {
            if (n_[s] == 0) {
                n += snprintf(out + n, size - n, " %s -", kStageName[s]);
            } else {
                const uint32_t avg10 = sum_[s] / n_[s] / 100;  // 0.1 ms
                n += snprintf(out + n, size - n, " %s %u.%u/%u", kStageName[s], static_cast<unsigned>(avg10 / 10),
                              static_cast<unsigned>(avg10 % 10), static_cast<unsigned>((max_[s] + 999) / 1000));
            }
        }
        if (n > 0 && static_cast<size_t>(n) < size) {
            n += snprintf(out + n, size - n, " (hash skip %u/%u)", static_cast<unsigned>(hash_skips_),
                          static_cast<unsigned>(ticks_));
        }
        Reset();
        return n;
    }
    void Reset() {
        for (int s = 0; s < kStages; s++) sum_[s] = n_[s] = max_[s] = 0;
        hash_skips_ = ticks_ = 0;
    }
    uint32_t max_us(Stage s) const { return s < kStages ? max_[s] : 0; }
    uint32_t count(Stage s) const { return s < kStages ? n_[s] : 0; }

private:
    uint32_t sum_[kStages] = {};
    uint32_t n_[kStages] = {};
    uint32_t max_[kStages] = {};
    uint32_t hash_skips_ = 0;
    uint32_t ticks_ = 0;
};

// PR #72: hashing the 192 KB view (to skip an unchanged frame) only pays off
// when nothing moves; while something animates the frame changes anyway, so
// the hash is skipped and the view is invalidated directly.
// PR #73: the board log showed the hash still ran on 1 tick in 10 during play
// (2.6 ms each, between two moving frames). Now it runs only while the idle
// redraw throttle is on (PR #54: ~2 fps, where a skipped flush saves ~38 ms),
// or once the view has stood still for kHashAfterStillTicks (1 s at 25 fps:
// a long pause with the wake word parked); never during play.
constexpr int kHashAfterStillTicks = 25;
constexpr bool NeedHash(bool idle_redraw, int still_ticks) {
    return idle_redraw || still_ticks >= kHashAfterStillTicks;
}

}  // namespace rpg::profile

#endif  // CYBERDECK_RPG_PROFILE_H

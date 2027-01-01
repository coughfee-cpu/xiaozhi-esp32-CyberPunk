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
    void CountHashSame() { hash_same_++; }  // PR #74: a hash that saved a flush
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
            n += snprintf(out + n, size - n, " (hash skip %u/%u) same %u", static_cast<unsigned>(hash_skips_),
                          static_cast<unsigned>(ticks_), static_cast<unsigned>(hash_same_));
        }
        Reset();
        return n;
    }
    void Reset() {
        for (int s = 0; s < kStages; s++) sum_[s] = n_[s] = max_[s] = 0;
        hash_skips_ = ticks_ = hash_same_ = 0;
    }
    uint32_t max_us(Stage s) const { return s < kStages ? max_[s] : 0; }
    uint32_t count(Stage s) const { return s < kStages ? n_[s] : 0; }

private:
    uint32_t sum_[kStages] = {};
    uint32_t n_[kStages] = {};
    uint32_t max_[kStages] = {};
    uint32_t hash_skips_ = 0;
    uint32_t ticks_ = 0;
    uint32_t hash_same_ = 0;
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

// PR #74: the PR #73 board log still hashed 284 of 591 ticks with the wake
// word parked (offline): standing still for 1 s turned NeedHash on, and it
// stayed on while mobs / NPC bobs kept changing the frame, so most of those
// 2.6 ms hashes saved nothing. HashPolicy keeps NeedHash's rule but backs off
// kHashBackoffTicks (1 s) after kHashMissRun changed frames in a row outside
// the idle throttle: a truly still view keeps skipping flushes every tick,
// an animated "still" view pays at most one hash a second.
constexpr int kHashMissRun = 3;
constexpr int kHashBackoffTicks = 25;
class HashPolicy {
public:
    bool Want(bool idle_redraw, int still_ticks) {
        if (!NeedHash(idle_redraw, still_ticks)) {
            misses_ = 0;
            backoff_ = 0;
            return false;
        }
        if (idle_redraw) return true;
        if (backoff_ > 0) {
            backoff_--;
            return false;
        }
        return true;
    }
    void Result(bool idle_redraw, bool changed) {
        if (idle_redraw || !changed) {
            misses_ = 0;
            return;
        }
        if (++misses_ >= kHashMissRun) {
            misses_ = 0;
            backoff_ = kHashBackoffTicks;
        }
    }
    int backoff() const { return backoff_; }

private:
    int misses_ = 0;
    int backoff_ = 0;
};

}  // namespace rpg::profile

#endif  // CYBERDECK_RPG_PROFILE_H

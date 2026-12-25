#ifndef CYBERDECK_TAMA_OUTING_H
#define CYBERDECK_TAMA_OUTING_H

#include <algorithm>
#include <cstdint>
#include <cstdio>

// [ TAMA ] EXPLORE outings (PR #41). Pure, host-tested by
// scripts/tests/test_cyberdeck_tama_pr41.py.
//
// The pet leaves for one of the 5 places for 1 hunger heart (no DP, weight
// or battle record). The trip runs on the minute tick and the pedometer, so
// it keeps going while the screen is locked or the deck is off (offline
// catch-up): it is back when kOutingMinutes have passed OR kOutingSteps were
// walked since departure, whichever comes first. Then it waits in the
// kBack (CLAIM) state, saved, until the player claims it; the find is rolled
// on claim: an NPC heart, coins (earn::kExplore, capped per day), an item
// (meals, snacks, supplements, an accessory not owned yet) or a wild foe
// handed to SPAR's pending_foe slot. CANCEL during the trip brings the pet
// home with its hunger heart back and no find.
namespace tama::outing {

constexpr uint16_t kOutingMinutes = 20;  // a trip lasts at most this long ...
constexpr uint32_t kOutingSteps = 300;   // ... or ends early after this many steps walked

enum class State : uint8_t { kNone = 0, kAway, kBack };

// Progress 0..100: the larger of the time and the step share.
inline int ProgressPercent(uint16_t minutes_left, uint32_t steps) {
    const int by_time =
        100 * (kOutingMinutes - std::min<int>(minutes_left, kOutingMinutes)) / static_cast<int>(kOutingMinutes);
    const int by_steps = static_cast<int>(100 * std::min<uint32_t>(steps, kOutingSteps) / kOutingSteps);
    return std::max(by_time, by_steps);
}
inline int TimePercent(uint16_t minutes_left, int seconds_into_minute = 0) {
    const int total = kOutingMinutes * 60;
    const int left = std::clamp(static_cast<int>(minutes_left) * 60 - seconds_into_minute, 0, total);
    return 100 * (total - left) / total;
}
inline int StepPercent(uint32_t steps) {
    return static_cast<int>(100 * std::min<uint32_t>(steps, kOutingSteps) / kOutingSteps);
}

// Done once either goal is reached.
inline bool Arrived(uint16_t minutes_left, uint32_t steps) { return minutes_left == 0 || steps >= kOutingSteps; }

// "MM:SS" left: the sim counts whole minutes, the page interpolates the
// seconds since the last minute tick (0..59). Never below 00:00.
inline void FormatLeft(char* out, size_t n, uint16_t minutes_left, int seconds_into_minute) {
    int left = static_cast<int>(minutes_left) * 60 - std::clamp(seconds_into_minute, 0, 59);
    left = std::max(0, left);
    snprintf(out, n, "%02d:%02d", left / 60, left % 60);
}

// What a claimed outing found.
enum class Find : uint8_t { kNpc = 0, kCoins, kItem, kWild };

// Wild foe chance on a claim: 12 % + 1 % per 200 steps walked today (TRAIN's
// flavour) + 1 % per 100 steps on the trip, at most 35 %.
inline int WildPercent(uint32_t steps_today, uint32_t trip_steps) {
    return static_cast<int>(std::min<uint32_t>(35, 12 + steps_today / 200 + trip_steps / 100));
}

// roll_wild, roll: 0..99. Wild first (only when a foe can be handed over),
// then NPC 35 % / coins 30 % / item 35 %.
inline Find Outcome(uint32_t roll_wild, uint32_t roll, int wild_percent, bool wild_allowed) {
    if (wild_allowed && static_cast<int>(roll_wild % 100) < wild_percent) return Find::kWild;
    const uint32_t r = roll % 100;
    return r < 35 ? Find::kNpc : r < 65 ? Find::kCoins : Find::kItem;
}

}  // namespace tama::outing

#endif  // CYBERDECK_TAMA_OUTING_H

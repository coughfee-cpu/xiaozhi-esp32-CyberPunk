#ifndef CYBERDECK_TAMA_LIFE_H
#define CYBERDECK_TAMA_LIFE_H

#include <cstdint>

// [ TAMA ] "return to egg" (PR #59). Pure, host-tested by
// scripts/tests/test_cyberdeck_pr59.py.
//
// A badly kept pet passes away and the player starts a fresh egg; credits,
// trophies, the Field Guide, inventory, rooms and furniture stay (account
// progress). Only checked on awake minutes (resting / napping pets, eggs and
// pets away exploring never pass), so a night with the lights off is safe.
//   - untreated sickness: kSickPassMinutes awake minutes in a row without
//     MEDICINE (or a Balm / day care) -> kSickness
//   - neglect: NeglectScore() >= kPassScore -> kNeglect. 20 care mistakes do
//     it alone; sick episodes, battle injuries and defeats add to it, each
//     part capped at kExtraCap, so battling (or getting sick) a lot never
//     kills a pet by itself: neglect always needs >= 8 real care mistakes.
// The farewell (name, stage reached, age, care mistakes) waits for the player
// to confirm, then the egg picker opens. tama.sav stays v8: the counters live
// in bytes that were reserved (always 0) in every v8 save.
namespace tama::life {

constexpr int kPassScore = 20;
constexpr uint8_t kLifeArmed = 1u << 0;  // PetState::life_flags: cm_base is valid
constexpr uint16_t kSickPassMinutes = 12 * 60;

enum class Cause : uint8_t { kNone = 0, kNeglect, kSickness };

constexpr int kExtraCap = 6;  // per part: sickness, battles

constexpr int CapExtra(int v) { return v < 0 ? 0 : (v > kExtraCap ? kExtraCap : v); }

constexpr int NeglectScore(int care_mistakes, int sick_episodes, int injuries, int defeats) {
    return care_mistakes + CapExtra(sick_episodes / 2) + CapExtra(injuries / 2 + defeats / 10);
}

constexpr Cause PassCause(int care_mistakes, int sick_episodes, int injuries, int defeats,
                          int sick_awake_minutes) {
    if (sick_awake_minutes >= kSickPassMinutes) return Cause::kSickness;
    if (NeglectScore(care_mistakes, sick_episodes, injuries, defeats) >= kPassScore) return Cause::kNeglect;
    return Cause::kNone;
}

constexpr const char* CauseText(Cause c) {
    return c == Cause::kSickness ? "untreated sickness" : (c == Cause::kNeglect ? "neglect" : "none");
}

}  // namespace tama::life

#endif  // CYBERDECK_TAMA_LIFE_H

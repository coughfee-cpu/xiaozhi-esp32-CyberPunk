#ifndef CYBERDECK_TAMA_EARN_H
#define CYBERDECK_TAMA_EARN_H

#include <algorithm>
#include <cstdint>

// Coin (credit) payouts for everyday play (PR #38). Pure, host-tested.
// The engine routes every credit it hands out through Engine::Earn(source,
// amount): a source with a daily cap pays at most kDailyCap per day key (the
// local date, or the pet's age in days without a clock; shop::SeedDay), and
// every payout is counted in today's per-source breakdown and the lifetime
// total (PetState v7). Values are tuned so the shop stays meaningful: a day
// of ordinary care, a walk and a few fights buys one or two shelf items; the
// big purses come from first area clears and cup championships.
namespace tama::earn {

enum Source : uint8_t {
    kSteps = 0,   // the old 1 credit per 50 steps (unchanged, uncapped)
    kStepBonus,   // +10 per 500 steps walked today (capped)
    kTrain,       // TRAIN drill with 2+ hits (capped: no cooldown, no DP)
    kSpar,        // SPAR / wild fights: win prize + bonus, consolation on a loss
    kAdventure,   // waves, area bosses, first clears
    kColosseum,   // cup rounds and champion purses
    kCare,        // WC flush / DEEP CLEAN cure (capped)
    kEvolve,      // one-off bonus on reaching a higher stage
    kOther,       // play tips
    kExplore,     // EXPLORE outing coin finds (capped; PR #41)
    kRpg,         // [ RPG ] kills, bosses, SALVAGE ALL, scrap sales (capped; Phase 4A)
    kSources
};
// Sources the v7 save's earn_today[] array holds (kSteps..kOther). kExplore
// (PR #41) is counted in PetState v8's earn_explore, so the v7 layout stays.
constexpr int kV7Sources = 9;
static_assert(kExplore == kV7Sources, "new sources go after the v7 ones");
// kRpg (Phase 4A) lives in PetState v8's former reserved11 (earn_rpg): same
// size, still save v8.
static_assert(kRpg == kExplore + 1 && kSources == kV7Sources + 2, "v8 holds exactly two later sources");

inline const char* SourceId(int s) {
    static const char* const kIds[kSources] = {"steps",     "step_bonus", "train", "spar", "adventure",
                                               "colosseum", "care",       "evolve", "other", "explore", "rpg"};
    return s >= 0 && s < kSources ? kIds[s] : "?";
}

// EXPLORE coin finds (PR #41): at most this much a day.
constexpr uint16_t kExploreDailyCapValue = 80;
// [ RPG ] coins (Phase 4A): at most this much a day into the shared wallet.
constexpr uint16_t kRpgDailyCapValue = 250;

// Daily caps in credits (0: uncapped; those are limited by DP, cooldowns or
// one-off events).
inline constexpr uint16_t kDailyCap[kSources] = {0, 100, 150, 0, 0, 0, 40, 0, 0, kExploreDailyCapValue,
                                                     kRpgDailyCapValue};

// What is still payable today: min(want, cap - earned), never negative.
inline int Capped(int want, int earned_today, int cap) {
    if (want <= 0) return 0;
    if (cap <= 0) return want;
    return std::clamp(cap - earned_today, 0, want);
}

// ---- payouts

// TRAIN: hits 0..3; a good session (2+) pays, a perfect one a little more.
inline int TrainPay(int hits) { return hits >= 3 ? 15 : hits == 2 ? 10 : 0; }

// SPAR / wild: on top of the base prize (5 + 5 x foe stage for a win, 1 for a
// loss): a win bonus, or a small consolation so a lost fight still pays.
constexpr int kSparWinBonus = 15;
constexpr int kSparLossPay = 3;
inline int SparBonus(bool won) { return won ? kSparWinBonus : kSparLossPay; }

// ADVENTURE (area 1..7).
inline int WavePay(int area) { return 8 + 2 * area; }        // a non-boss wave won
inline int BossBonus(int area) { return 20 + 10 * area; }    // the boss wave, every clear
inline int FirstClearPay(int area) { return 60 * area + (area >= 7 ? 500 : 0); }  // once per area

// COLOSSEUM (cup 0..5: Rookie, Champion, Ultimate, Mega Masters, Tag, Tag Masters).
inline int RoundPay(int cup) { return 10 + 10 * std::clamp(cup, 0, 5); }  // a round won before the final
inline int ChampionBonus(int cup) {                                         // on top of the cup's purse
    switch (cup) {
        case 3: return 400;  // Mega Masters
        case 4: return 150;  // Tag Cup (2v2)
        case 5: return 300;  // Tag Masters (2v2)
        default: return 0;
    }
}

// WC / DEEP CLEAN.
constexpr int kFlushPayPerPile = 3;
constexpr int kCurePay = 15;
inline int FlushPay(int piles) { return kFlushPayPerPile * std::clamp(piles, 0, 4); }

// Steps: one milestone per kStepMilestone steps walked today.
constexpr uint32_t kStepMilestone = 500;
constexpr int kStepMilestonePay = 10;
inline int StepMilestones(uint32_t daily_steps) {
    return static_cast<int>(std::min<uint32_t>(daily_steps / kStepMilestone, 255));
}

// EXPLORE (PR #41): a coin find on a claimed outing, 5..40 before the cap.
constexpr int kExploreCoinMin = 5;
constexpr int kExploreCoinMax = 40;
inline int ExploreCoins(uint32_t roll) {  // roll: any random number
    return kExploreCoinMin + static_cast<int>(roll % static_cast<uint32_t>(kExploreCoinMax - kExploreCoinMin + 1));
}

// Evolution: stage_number 1 (Stage I) .. 7 (Super).
inline int EvolvePay(int stage_number) { return stage_number <= 0 ? 0 : 20 * stage_number; }

}  // namespace tama::earn

#endif  // CYBERDECK_TAMA_EARN_H

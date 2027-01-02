#ifndef CYBERDECK_SAVE_GUARD_H
#define CYBERDECK_SAVE_GUARD_H

// Which copy of a save to load at boot: NVS (the main store) or the microSD
// mirror (/sdcard/save/tama.sav, rpg.sav). Pure C++, no ESP-IDF (host-tested by
// test_cyberdeck_save_guard.py).
//
// Why: a boot that ran without the card (not inserted, or it failed to mount)
// after a full flash (merged-binary.bin at 0x0 erases NVS) starts a brand-new
// pet / character and saves it to NVS. On the next boot with the card, NVS
// "had a save", so the old rule (the card only when NVS has none) loaded the
// new one and the mirror then wrote it over the card's real progress. Now a
// brand-new NVS save never wins over a card save that holds progress.

#include <cstddef>
#include <cstdint>

#include "rpg_progress.h"
#include "rpg_save.h"
#include "tama_engine.h"

namespace save_guard {

// kNone: missing, unreadable or rejected by the loader.
// kFresh: a brand-new default save (nothing the player would miss).
// kProgress: anything else.
enum class Have : uint8_t { kNone = 0, kFresh, kProgress };
enum class Pick : uint8_t { kNvs = 0, kSd, kNew };

constexpr Pick PickSave(Have nvs, Have sd) {
    if (nvs == Have::kProgress) return Pick::kNvs;  // NVS stays the main store
    if (sd == Have::kProgress) return Pick::kSd;    // never lose the card's progress
    if (nvs == Have::kFresh) return Pick::kNvs;
    if (sd == Have::kFresh) return Pick::kSd;
    return Pick::kNew;
}

inline const char* PickName(Pick p) {
    switch (p) {
        case Pick::kNvs: return "nvs";
        case Pick::kSd: return "microsd";
        default: return "new";
    }
}

template <size_t N>
inline bool AnyNonZero(const uint8_t (&a)[N]) {
    for (uint8_t v : a) {
        if (v != 0) return true;
    }
    return false;
}

// A TAMA save the player never touched: GEN 1, still at the egg choice,
// nothing bought, won or stocked. Passive fields don't count: the clock, the
// wallet (steps and the RPG pay into it while the egg choice waits) and NPC
// hearts / met bits (a 3,000-step day unlocks a hidden NPC by itself), so a
// card-less boot spent walking still reads as fresh.
inline bool IsFreshPet(const tama::PetState& s) {
    if (s.gen != 1 || s.choosing_egg == 0) return false;
    if (s.battles_total != 0 || s.trainings_total != 0 || s.xp != 0 || s.trophy_bits != 0) return false;
    if (s.bg_owned > 1 || s.acc_owned != 0 || AnyNonZero(s.trophies)) return false;
    if (AnyNonZero(s.food_inv) || AnyNonZero(s.snack_inv) || AnyNonZero(s.meal_inv2) || AnyNonZero(s.snack_inv2) ||
        AnyNonZero(s.supp_inv)) {
        return false;
    }
    if (AnyNonZero(s.guide_seen) || AnyNonZero(s.guide_beaten)) return false;
    return true;
}

// An RPG character the player never touched (save v3): Lv 1 Novice, no EXP,
// kills, knock-outs, coins, gifts, pick-ups, materials, items, equipped weapon,
// class advancement or spent / pending points. Passive fields don't count: the
// step XP (athletics_xp, last_rpg_steps, steps_day), HP / MP, facing and which
// map it stands on.
inline bool IsFreshRpg(const rpg::SaveData& s) {
    if (s.level > 1 || s.exp != 0 || s.kills != 0 || s.defeats != 0) return false;
    if (s.coins_earned != 0 || s.gifts_given != 0 || s.drops != 0 || s.scrap != 0) return false;
    if (s.player_class != 0 || s.job_tier != 0 || s.ap != 0 || s.sp != 0) return false;
    if (s.str != rpg::kBaseStat || s.dex != rpg::kBaseStat || s.intel != rpg::kBaseStat || s.luk != rpg::kBaseStat) {
        return false;
    }
    if (s.weapon != rpg::kNoItem) return false;
    for (const auto& it : s.inv) {
        if (it.key != rpg::kNoItem) return false;
    }
    return !rpg::progress::AnyProgress(s);  // PR D: a quest accepted / done, a skill learned
}

inline Have HavePet(bool loaded, const tama::PetState& s) {
    return !loaded ? Have::kNone : IsFreshPet(s) ? Have::kFresh : Have::kProgress;
}
inline Have HaveRpg(bool loaded, const rpg::SaveData& s) {
    return !loaded ? Have::kNone : IsFreshRpg(s) ? Have::kFresh : Have::kProgress;
}

// PR #72: SaveMirror waits while the RPG streams the art it shows next
// (Tier 1, a zone's map) so both don't share the SD bus; ms to wait now, 0 =
// write. Polls every kDeferPollMs, never longer than kDeferCapMs in total, so
// a mirror write is late, never lost (FlushNow on power-off never waits).
constexpr int kDeferPollMs = 50;
constexpr int kDeferCapMs = 2000;
constexpr int DeferMs(bool rpg_busy, int waited_ms) {
    if (!rpg_busy || waited_ms >= kDeferCapMs) return 0;
    const int left = kDeferCapMs - waited_ms;
    return left < kDeferPollMs ? left : kDeferPollMs;
}

// PR #76: routine flash / SD writes wait while a fight is on screen (RPG lane
// combat, a TAMA fight). An NVS commit pauses the flash cache on BOTH cores,
// so LVGL's render on core 1 stalled for its duration (the 67-85 ms renders
// right before a SaveMirror write). Bounded: a routine save waits at most
// kCombatHoldCapMs since the last one; an SD mirror write at most
// kCombatDeferCapMs. Urgent saves and FlushNow (PWR power-off) never wait.
constexpr int kCombatDeferCapMs = 10000;
constexpr int kCombatDeferPollMs = 100;
constexpr int CombatDeferMs(bool combat, int waited_ms) {
    if (!combat || waited_ms >= kCombatDeferCapMs) return 0;
    const int left = kCombatDeferCapMs - waited_ms;
    return left < kCombatDeferPollMs ? left : kCombatDeferPollMs;
}
constexpr int64_t kCombatHoldCapMs = 120000;
// A routine (periodic) NVS save is held while `combat`, until the last one is
// kCombatHoldCapMs old.
constexpr bool RoutineSaveHeld(bool combat, int64_t since_last_ms) {
    return combat && since_last_ms >= 0 && since_last_ms < kCombatHoldCapMs;
}

}  // namespace save_guard

#endif  // CYBERDECK_SAVE_GUARD_H

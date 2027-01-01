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

// An RPG character the player never touched: Lv 1, no EXP, kills, patrols,
// coins, materials, items, promotions or chests. Passive fields don't count:
// aging (age_s) and the step XP (athletics_xp, the training slot's life_xp).
inline bool IsFreshRpg(const rpg::SaveData& s) {
    if (s.level > 1 || s.exp != 0 || s.kills != 0 || s.elite_kills != 0 || s.relics != 0) return false;
    if (s.patrols != 0 || s.defeats != 0 || s.coins_earned != 0 || s.snacks_given != 0) return false;
    if (s.bosses != 0 || s.scrap != 0 || s.blueprints != 0) return false;
    if (s.weapon != rpg::kEmpty || s.cyber != rpg::kEmpty) return false;
    for (const auto& it : s.inv) {
        if (it.cat != rpg::kEmpty) return false;
    }
    for (uint8_t t : s.job_tier) {
        if (t > 1) return false;
    }
    if (s.herbs != 0 || s.chips != 0 || s.plans != 0 || s.chests_total != 0) return false;
    return true;
}

inline Have HavePet(bool loaded, const tama::PetState& s) {
    return !loaded ? Have::kNone : IsFreshPet(s) ? Have::kFresh : Have::kProgress;
}
inline Have HaveRpg(bool loaded, const rpg::SaveData& s) {
    return !loaded ? Have::kNone : IsFreshRpg(s) ? Have::kFresh : Have::kProgress;
}

}  // namespace save_guard

#endif  // CYBERDECK_SAVE_GUARD_H

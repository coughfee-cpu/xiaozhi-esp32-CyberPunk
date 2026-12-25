#ifndef CYBERDECK_RPG_TYPES_H
#define CYBERDECK_RPG_TYPES_H

#include <cstdint>

// [ RPG ] Phase 4A: shared enums for the side-scrolling lane RPG. Pure C++
// (no ESP-IDF / LVGL), host-tested by scripts/tests/test_cyberdeck_rpg.py.
// Original names only (no franchise terms; the test greps for them).
namespace rpg {

// The five zones reuse [ TAMA ] EXPLORE's five places (tama::kDestinationNames),
// in RPG progression order.
enum class Zone : uint8_t { kNeonAlley = 0, kAkibaGrid, kUndercitySewer, kChromeDocks, kSkySpire, kCount };
constexpr int kZones = static_cast<int>(Zone::kCount);

enum class Job : uint8_t { kMerc = 0, kDecker, kTechie, kMedtech, kScav, kCount };
constexpr int kJobs = static_cast<int>(Job::kCount);
constexpr int kTiers = 3;  // Tier 1; Tier 2 at Lv 10, Tier 3 at Lv 25 (Phase 4B promotions)

enum class Rarity : uint8_t { kSalvage = 0, kMilSpec, kPrototype, kBlackMarket, kRelic, kCount };
constexpr int kRarities = static_cast<int>(Rarity::kCount);

enum class LootCat : uint8_t { kWeapon = 0, kCyberware, kMaterial, kBlueprint, kDataSnack, kCount };
constexpr int kLootCats = static_cast<int>(LootCat::kCount);

// Six original enemy archetypes, plus the two zone bosses (same AI, bigger).
enum class Foe : uint8_t {
    kStreetPunk = 0,   // pipe lunge
    kRogueDrone,       // laser sweep
    kMireCrawler,      // acid spit
    kExoTrooper,       // shield bash
    kNetSpecter,       // signal burst
    kOverloadRogue,    // Reflex Surge triple dash (mini-boss, elite)
    kScrapGoliath,     // boss: Akiba Grid
    kDeadGridWarden,   // boss: Chrome Docks
    kCount
};
constexpr int kFoeKinds = static_cast<int>(Foe::kCount);
constexpr int kArchetypes = 6;

// Things standing on the lane.
enum class Thing : uint8_t {
    kNone = 0,
    kEnemy,
    kKiosk,      // Metro Kiosk: fast travel (ZONE drawer)
    kNpc,        // talk / service (Npc below)
    kNode,       // resource node: materials, once per patrol
    kCrate,      // loot crate: one roll, once per patrol
    kBird,       // ambient: flutters off when the player gets close
    kExit,       // the patrol's far end: a new patrol starts
};

enum class Npc : uint8_t {
    kSafeRoom = 0,  // Safehouse door: 3 FURN spots, Rest, Cooking (Phase 4B)
    kRamenStall,    // free halal veggie ramen: HP full
    kModDoc,        // Mod-Doc K: equips the best cyberware
    kFixer,         // Fixer Mama-V: jobs (JOB drawer)
    kMerchant,      // sells scrap for coins (shared wallet)
    kHazmat,        // Undercity Sewer worker (ambient line)
    kOldKato,       // Old Man Kato: tips
    kCitizen,       // Neon Alley passer-by (ambient line)
    kGuard,         // Neon Alley guard (ambient line)
    kCount
};
constexpr int kNpcKinds = static_cast<int>(Npc::kCount);

// Buttons / inputs, named as actions (page -> engine).
enum class Input : uint8_t { kAttack = 0, kSkill1, kSkill2, kDash };

// What happened, for the page (FX, SFX, log) and the glue (saves, coins).
enum class EventType : uint8_t {
    kNone = 0,
    kHit,        // a = damage dealt to enemy slot b
    kCrit,       // a = damage, b = slot
    kHurt,       // a = damage taken
    kDodge,      // DASH i-frames ate a hit
    kCounter,    // DASH during a telegraph: counter-crit, a = damage, b = slot
    kTelegraph,  // b = slot starts its 1.2 s warning
    kKill,       // b = slot, a = exp
    kLoot,       // a = inventory index (or -1 for materials), b = rarity
    kLevelUp,    // a = new level
    kDefeat,     // back in Neon Alley, nothing lost
    kZone,       // a = zone entered
    kBoss,       // a = zone whose boss fell
    kHeal,       // a = HP restored
    kSkill,      // a = skill 1 / 2
    kMessage,    // see Engine::message()
    kWorld,      // Phase 4B: a = WorldEvent started (chime)
    kChest,      // Phase 4B: a = chests claimed
    kPromote,    // Phase 4B: a = new tier (0..2)
};

}  // namespace rpg

#endif  // CYBERDECK_RPG_TYPES_H

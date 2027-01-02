#ifndef CYBERDECK_RPG_TYPES_H
#define CYBERDECK_RPG_TYPES_H

#include <cstdint>

// [ RPG ] v2 shared enums (PR B: side-scrolling platformer core). Pure C++
// (no ESP-IDF / LVGL), host-tested by scripts/tests/test_cyberdeck_rpg.py.
// Original names only (the test greps for franchise terms).
// The world, loot and asset contracts are PR A's rpg_world_defs.h /
// rpg_loot_types.h / rpg_sprite_bin.h (namespace rpg::v2).
namespace rpg {

// A new character is a Novice (job_tier 0). At Lv 10 it picks one of the four
// classes (job_tier 1), then advances twice more inside that class (Lv 30 /
// Lv 60). The four classes match the four weapon classes of rpg_loot_types.h.
enum class PlayerClass : uint8_t { kNovice = 0, kVanguard, kStriker, kCipher, kGhost, kCount };
constexpr int kPlayerClasses = static_cast<int>(PlayerClass::kCount);
constexpr int kJobTiers = 4;  // job_tier 0..3 (0 = Novice)

enum class Stat : uint8_t { kStr = 0, kDex, kInt, kLuk, kCount };
constexpr int kStats = static_cast<int>(Stat::kCount);

enum class Facing : uint8_t { kRight = 0, kLeft };

// Held directions (the page sets / clears them) and one-shot presses (latched
// until the next fixed step consumes them, so a frame with no step loses none).
enum HoldBit : uint8_t { kHoldLeft = 1, kHoldRight = 2, kHoldUp = 4, kHoldDown = 8 };
// kDrop (PR C): drop through the one-way ledge underfoot (the page's quick DOWN
// tap: one touch point can't hold DOWN and press JUMP together).
enum class Press : uint8_t { kJump = 0, kAttack, kSkill, kEvade, kInteract, kDrop };

// What happened, for the page (FX, SFX, log) and the glue (saves, coins).
enum class EventType : uint8_t {
    kNone = 0,
    kHit,       // a = damage, b = mob slot
    kCrit,      // a = damage, b = mob slot
    kHurt,      // a = damage taken
    kDodge,     // evade i-frames ate a mob's contact hit (b = slot)
    kKill,      // a = exp, b = mob slot
    kLoot,      // a = item key (0..499), b = rarity (v2::Rarity)
    kLevelUp,   // a = new level
    kDefeat,    // knocked out: back at the region's camp, nothing lost
    kZone,      // a = zone index entered (v2::kZoneDefs)
    kHeal,      // a = HP restored
    kSkill,     // a = kSkillEv* (D.2: cast / recharging / no MP), b = aoe | ms left | MP needed
    kJump,      // a = 1 ground jump, 2 double jump
    kAdvance,   // a = new job_tier (1..3), b = PlayerClass
    kEquip,     // a = item key or -1 (unequipped)
    kMessage,   // see Engine::message()
    kBagFull,   // a drop waits on the ground
    kScrap,     // a = scrap added (audit: scrap drops go straight to the pouch)
    kMiss,      // PR C: a swing hit nothing (the page shows a swish, never a silent tap)
    kShot,      // PR #73: a ranged weapon fired (a = weapon item class, b = direction -1 / +1)
    kQuest,     // PR D: a = quest id, b = 1 accepted, 2 ready to turn in, 3 turned in
};

// D.2: EventType::kSkill's a, and the engine's answer to a SKILL tap.
constexpr int kSkillEvCast = 1;
constexpr int kSkillEvWait = 2;
constexpr int kSkillEvNoMp = 3;
enum class SkillTap : uint8_t { kCast, kRecharging, kNoMp };
constexpr SkillTap SkillTapOf(int cooldown_ms, int mp, int mp_cost) {
    return cooldown_ms > 0 ? SkillTap::kRecharging : mp < mp_cost ? SkillTap::kNoMp : SkillTap::kCast;
}

}  // namespace rpg

#endif  // CYBERDECK_RPG_TYPES_H

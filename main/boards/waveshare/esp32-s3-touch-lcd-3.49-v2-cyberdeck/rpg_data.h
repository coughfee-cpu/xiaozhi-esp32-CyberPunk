#ifndef CYBERDECK_RPG_DATA_H
#define CYBERDECK_RPG_DATA_H

#include <cstdint>

#include "rpg_balance_tables.h"
#include "rpg_loot_types.h"
#include "rpg_save.h"
#include "rpg_types.h"
#include "rpg_world_defs.h"

// [ RPG ] v2 data tables (PR B): classes and their 3-tier chains, physics,
// monsters per region, NPC roles, the EXP curve, weapon power and the
// consumables. Pure C++, host-tested. Every name is original; consumables are
// halal (no pork, gelatin or alcohol: scripts/tests/test_cyberdeck_rpg.py
// greps this file).
namespace rpg {

// ------------------------------------------------------------------ timing
constexpr int kStepMs = 20;           // fixed simulation step
constexpr int kMaxFrameMs = 250;      // Update() clamps a stall (no spiral)
constexpr int kAttackCooldownMs = 420;
constexpr int kAttackAnimMs = 260;
constexpr int kEvadeCooldownMs = 1800;
constexpr int kEvadeIframeMs = 350;   // mob contact damage is ignored inside
constexpr int kEvadeDashMs = 200;     // the burst of speed inside the i-frames
constexpr int kHurtIframeMs = 800;    // after a hit (knock-back, blink)
constexpr int kKnockMs = 110;         // PR #75: the hit's push-back (input overridden); PR #76: 150 -> 110
constexpr int kKnockSteerMs = 80;     // PR #75: a held LEFT / RIGHT takes over after this
constexpr int kPostHitGraceMs = 300;  // PR #75: no mob touches again until the blink + this
constexpr int kCoyoteMs = 100;        // a jump still counts this long after a ledge
constexpr int kAttackBufferMs = 200;  // PR C: an ATTACK tapped during the cooldown fires when it ends
constexpr int kJumpBufferMs = 100;    // a jump pressed this early fires on landing
constexpr int kJumpCarryMs = 220;     // PR #73: a jump keeps a LEFT / RIGHT released this recently
constexpr int kDropThroughMs = 250;   // one-way platforms ignored after DOWN + JUMP
constexpr int kMobRespawnMinMs = 4000;
constexpr int kMobRespawnMaxMs = 8000;
constexpr int kMobDeathMs = 400;      // fade-out before a slot waits to respawn
constexpr int kMobAttackCdMs = 1100;  // contact damage at most this often per mob
constexpr int kLootBounceMs = 450;    // a drop hops before the magnet can take it
constexpr int kLootSweepMs = 2000;    // ... and flies to the player after this long
constexpr int kLootDespawnMs = 30000; // a drop left on the ground (bag full)

// ------------------------------------------------------------------ physics
// Positions are milli-pixels (int32), velocities milli-pixels per second.
// Screen-style y: down is +, the feet line of the ground is kGroundY.
constexpr int kGroundY = 112;         // == rpg::art::kFeetY (PR C: the HUD band below it)
constexpr int kViewW = 430;           // the visible lane (page)
constexpr int kWalkSpeed = 96000;
constexpr int kAirControlPct = 85;
constexpr int kGravity = 1500000;     // px / s^2 * 1000
constexpr int kJumpSpeed = 440000;    // apex ~64 px
constexpr int kDoubleJumpSpeed = 380000;
constexpr int kMaxFall = 620000;
constexpr int kClimbSpeed = 64000;
constexpr int kEvadeSpeed = 260000;
constexpr int kKnockback = 90000;      // PR #76: 140 -> 90 px/s (a push, not a shove)
constexpr int kKnockHopVy = 100000;    // PR #76: the hit's hop, 150 -> 100 px/s up (~130 ms airborne)
constexpr int kHeroHalfW = 7;         // hit box: 14 x 28 px above the feet
constexpr int kHeroH = 28;
constexpr int kLadderGrab = 8;        // |dx| to grab a ladder / rope
constexpr int kMagnetPx = 72;         // loot flies to the player inside this
constexpr int kCollectPx = 10;
constexpr int kLootFlySpeed = 260000;
constexpr int kTalkPx = 40;           // NPC / portal reach
constexpr int kMapMargin = 12;        // the player never leaves [margin, width - margin]

// ------------------------------------------------------------------ levels
constexpr int kMaxLevel = v2::kMaxLevel;  // 120
static_assert(kMaxLevel == balance::kMaxLevel, "EXP table length");
// Experience to the next level: the generated table (scripts/rpg_balance.py,
// rpg_balance_tables.h). 0 at the level cap.
constexpr uint32_t ExpToNext(int level) {
    const int l = level < 1 ? 1 : (level > kMaxLevel ? kMaxLevel : level);
    return balance::kExpToNext[l];
}
constexpr int kApPerLevel = 5;
constexpr int kSpPerLevel = 1;
constexpr uint16_t kMaxStat = 999;

// ------------------------------------------------------------------ classes
// job_tier 0 = Novice (any class's Common weapons), 1..3 = the class chain.
constexpr uint8_t kTierLevel[kJobTiers] = {1, 10, 30, 60};
// Derived bonuses of a tier (never stored: the save keeps only job_tier).
constexpr uint16_t kTierMainStat[kJobTiers] = {0, 10, 25, 45};  // + the class's main stat
constexpr uint16_t kTierHp[kJobTiers] = {0, 40, 120, 260};
constexpr uint16_t kTierMp[kJobTiers] = {0, 20, 60, 130};
constexpr uint8_t kTierSkillPct[kJobTiers] = {100, 125, 155, 190};  // skill damage scale
constexpr int kDoubleJumpTier = 1;

struct Anchor {
    int8_t x;  // weapon grip, sprite px from the hero's bottom-centre (facing right)
    int8_t y;  // negative = up
};

struct SkillInfo {
    const char* name;
    uint8_t mp;
    uint16_t cooldown_ms;
    uint16_t mult_pct;   // % of ATK per target
    uint8_t range;       // px in front of the hero
    bool aoe;            // every mob in range, else the nearest
};

struct ClassInfo {
    const char* titles[kJobTiers];  // job_tier 0..3
    const char* key;                // SD file key: h_<key>_<tier>.bin
    Stat main;
    v2::ItemClass weapon;           // the class's weapons (Novice: none of its own)
    uint32_t color;                 // HUD / trim accent
    uint8_t reach;                  // unarmed attack reach (px)
    bool ranged;                    // attacks fire a visible shot (render only)
    Anchor anchor[kJobTiers];       // weapon grip per tier
    bool layer_behind;              // weapon drawn behind the body while idle
    SkillInfo skill;
    uint8_t look;                   // rpg::look::Job outfit for the procedural art
};

inline constexpr ClassInfo kClassTable[kPlayerClasses] = {
    {{"Novice", "Novice", "Novice", "Novice"}, "novice", Stat::kStr, v2::ItemClass::kConsumable, 0xE8F7FF, 28,
     false, {{7, -13}, {7, -13}, {7, -13}, {7, -13}}, false,
     {"Rally Swing", 4, 3000, 160, 40, false}, 0},
    {{"Novice", "Vanguard", "Ironclad", "Aegis Lord"}, "van", Stat::kStr, v2::ItemClass::kVanguard, 0xFF3B3B, 36,
     false, {{7, -13}, {8, -14}, {8, -15}, {9, -16}}, false,
     {"Shield Rush", 8, 5000, 220, 60, true}, 0},
    {{"Novice", "Striker", "Deadeye", "Storm Ranger"}, "str", Stat::kDex, v2::ItemClass::kStriker, 0x39FF14, 150,
     true, {{7, -13}, {9, -14}, {9, -14}, {10, -15}}, false,
     {"Piercing Volley", 8, 5000, 180, 180, true}, 4},
    {{"Novice", "Cipher", "Arcanist", "Grand Oracle"}, "cip", Stat::kInt, v2::ItemClass::kCipher, 0x3DA5FF, 120,
     true, {{7, -13}, {6, -15}, {6, -16}, {6, -17}}, true,
     {"Arc Burst", 10, 6000, 200, 120, true}, 1},
    {{"Novice", "Ghost", "Nightblade", "Phantom Reaper"}, "gho", Stat::kLuk, v2::ItemClass::kGhost, 0xC040FF, 30,
     false, {{7, -13}, {8, -12}, {8, -12}, {9, -13}}, false,
     {"Shadow Flurry", 7, 4000, 280, 44, false}, 2},
};
inline constexpr const char* kStatNames[kStats] = {"STR", "DEX", "INT", "LUK"};

// Weapon reach by weapon class (Vanguard, Striker, Cipher, Ghost).
inline constexpr uint8_t kWeaponReach[v2::kWeaponClasses] = {38, 150, 120, 32};
// Weapon power: rarity base + the number's place inside its band.
inline constexpr uint8_t kRarityPower[v2::kRarities] = {6, 12, 20, 30, 44, 62};
constexpr int WeaponPower(v2::ItemId id) {
    if (!v2::ItemValid(id) || !v2::IsWeapon(id.cls)) return 0;
    const int r = static_cast<int>(v2::RarityOfNum(id.num));
    return kRarityPower[r] + (id.num - v2::kRarityBands[r].first);
}
inline constexpr const char* kWeaponNoun[v2::kWeaponClasses] = {"Blade", "Rifle", "Staff", "Dagger"};
inline constexpr uint32_t kRarityColor[v2::kRarities] = {0x9AA0A8, 0x39FF14, 0x3DA5FF, 0xC040FF, 0xFFD23F,
                                                         0xFF3B3B};

// Consumables (c_001..c_100): numbers divisible by 3 restore MP, the rest HP,
// by the rarity band. All halal.
inline constexpr const char* kHpItemNames[v2::kRarities] = {"Rice Ball", "Fruit Tonic", "Herbal Elixir",
                                                           "Vital Serum", "Phoenix Tea", "Starlight Nectar"};
inline constexpr const char* kMpItemNames[v2::kRarities] = {"Mint Water", "Focus Tea", "Mind Tonic",
                                                           "Clarity Serum", "Aether Drops", "Celestial Dew"};
inline constexpr uint8_t kRestorePct[v2::kRarities] = {20, 30, 45, 60, 80, 100};
constexpr bool RestoresMp(int num) { return num % 3 == 0; }
constexpr int kGiftAffection = 15;  // GIVE ANYA a consumable

// ------------------------------------------------------------------ mobs
struct MobInfo {
    const char* name;
    uint8_t look;      // rpg::look::Foe body
    uint8_t speed;     // px / s patrol
    uint8_t coins;     // shared wallet (earn::kRpg), per kill
    uint8_t half_w;    // hit box
    uint8_t h;
    uint8_t pct;       // audit balance: HP, damage and EXP scale (90 / 100 / 110)
};
constexpr int kMobsPerRegion = 3;
inline constexpr MobInfo kMobTable[v2::kRegions][kMobsPerRegion] = {
    {{"Alley Rat-Bot", 0, 28, 1, 9, 20, 90}, {"Pigeon Drone", 1, 36, 1, 8, 18, 100}, {"Scrap Crawler", 2, 20, 2, 10, 16, 110}},
    {{"Moss Sprite", 4, 30, 2, 8, 20, 90}, {"Bark Beetle", 2, 22, 2, 11, 16, 110}, {"Vine Stalker", 0, 34, 3, 9, 24, 100}},
    {{"Dust Scorpion", 2, 30, 3, 11, 16, 100}, {"Rust Golem", 3, 18, 4, 11, 26, 110}, {"Sand Wisp", 4, 40, 3, 8, 20, 90}},
    {{"Frost Drone", 1, 38, 4, 8, 18, 90}, {"Ice Shell", 3, 16, 5, 11, 24, 110}, {"Cryo Specter", 4, 34, 5, 8, 22, 100}},
    {{"Sludge Crawler", 2, 22, 6, 11, 16, 100}, {"Lab Sentinel", 5, 30, 6, 9, 26, 110}, {"Void Spark", 4, 44, 6, 8, 20, 90}},
    {{"Sky Sentinel", 5, 34, 8, 9, 26, 100}, {"Clockwork Knight", 3, 22, 9, 11, 26, 110}, {"Star Wisp", 4, 46, 8, 8, 20, 90}},
};

// ---- audit balance: mob stats follow the level, not a fixed table --------
// A mob of level L takes ~kMobHits hits from an on-level player (all AP in
// the class's main stat, an on-level weapon) and hits for ~kMobHitPct % of
// that player's max HP after defense. Pure constexpr, host-tested.
constexpr int kMobHits = 3;
constexpr int kMobHitPct = 7;
constexpr int TierAtLevel(int level) { return level >= 60 ? 3 : level >= 30 ? 2 : level >= 10 ? 1 : 0; }
// A Novice under Lv 5 usually fights unarmed; then roughly the power of the
// weapons that drop around that level.
constexpr int ExpectedWeaponPower(int level) { return level < 5 ? 0 : 6 + level / 2; }
// Mirrors Engine::atk() / max_hp() / defense() for that expected build.
constexpr int ExpectedAtk(int level) {
    const int main = kBaseStat + kApPerLevel * (level - 1) + kTierMainStat[TierAtLevel(level)];
    return 4 + level * 2 + main * 3 / 2 + ExpectedWeaponPower(level) * 2;
}
constexpr int ExpectedMaxHp(int level) { return 50 + level * 10 + kBaseStat * 2 + kTierHp[TierAtLevel(level)]; }
constexpr int ExpectedDefense(int level) { return level / 2 + kBaseStat / 6; }
constexpr int MobHp(int level, int pct) { return ExpectedAtk(level) * kMobHits * pct / 100; }
constexpr int MobAtk(int level, int pct) {
    return (ExpectedMaxHp(level) * kMobHitPct * pct + 5000) / 10000 + ExpectedDefense(level);  // rounded
}
// EXP of a mob of `level` in `region` (1..6): the region base, +5 % per level
// above the region's lowest level (max +100 %), scaled by the mob's pct.
constexpr int MobExp(int region, int level, int pct) {
    const int r = region < 1 ? 0 : (region > balance::kRegions ? balance::kRegions - 1 : region - 1);
    int over = level - balance::kRegionMinLevel[r];
    over = over < 0 ? 0 : (over > balance::kExpStepCap ? balance::kExpStepCap : over);
    return balance::kRegionBaseExp[r] * (100 + balance::kExpStepPct * over) / 100 * pct / 100;
}
constexpr int kDropPct = 35;          // audit: chance a kill drops anything (kDropSplit decides what)
constexpr int kCareExpBonusPct = 10;  // good pet care: +10 % EXP ...
constexpr int kCareDropBonusPct = 10; // ... +10 % drop chance (45 %) ...
constexpr int kCareCritBonus = 5;     // ... and +5 % crit
constexpr int kMaxScrap = 999;
constexpr int ScrapPerDrop(int tier) { return 1 + tier / 2; }  // a scrap drop: 1..4 by region

// ------------------------------------------------------------------ npcs
// One NPC per role bit of rpg_world_defs.h's npc_roles (safe zones only).
constexpr int kNpcRoles = 10;
struct NpcRoleInfo {
    uint16_t role;     // v2::NpcRole bit
    const char* name;
    const char* key;   // SD file key: npcs/npc_<key>.bin
    uint8_t look;      // rpg::look::Npc
};
inline constexpr NpcRoleInfo kNpcRoleTable[kNpcRoles] = {
    {v2::kNpcMerchant, "Merchant", "merchant", 4},
    {v2::kNpcBlacksmith, "Blacksmith", "blacksmith", 5},
    {v2::kNpcAlchemist, "Alchemist", "alchemist", 2},
    {v2::kNpcClassTrainer, "Class Trainer", "trainer", 3},
    {v2::kNpcQuestElder, "Quest Elder", "elder", 6},
    {v2::kNpcStorage, "Storage Keeper", "storage", 7},
    {v2::kNpcGuard, "Guard", "guard", 8},
    {v2::kNpcGateKeeper, "Gate Keeper", "gatekeeper", 8},
    {v2::kNpcFieldMedic, "Field Medic", "medic", 2},
    {v2::kNpcRegionMerchant, "Region Merchant", "merchant_r", 4},
};

// ------------------------------------------------------------------ helpers
constexpr const ClassInfo& ClassOf(PlayerClass c) {
    const int i = static_cast<int>(c);
    return kClassTable[i >= 0 && i < kPlayerClasses ? i : 0];
}
constexpr PlayerClass ClassForWeapon(v2::ItemClass w) {
    return v2::IsWeapon(w) ? static_cast<PlayerClass>(static_cast<int>(w) + 1) : PlayerClass::kNovice;
}

static_assert(kTierLevel[1] == 10 && kTierLevel[2] == 30 && kTierLevel[3] == 60, "advancement levels");
static_assert(kGroundY == 112, "feet line shared with rpg_art.h kFeetY");

}  // namespace rpg

#endif  // CYBERDECK_RPG_DATA_H

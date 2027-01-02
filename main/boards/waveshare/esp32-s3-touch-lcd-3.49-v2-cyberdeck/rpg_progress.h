#ifndef CYBERDECK_RPG_PROGRESS_H
#define CYBERDECK_RPG_PROGRESS_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>

#include "rpg_data.h"
#include "rpg_loot_types.h"
#include "rpg_save.h"
#include "rpg_world_defs.h"

// [ RPG ] v2 PR D: progression data + rules (pure C++, no ESP-IDF / LVGL,
// host-tested by test_cyberdeck_pr_d.py). Original names only; every quest
// references a zone, mob, NPC role and item that exists in the v2 tables
// (static_asserted below). rpg.sav stays v3 / 320 bytes: the progress block
// lives in SaveData::reserved (zero in every older save = nothing done yet).
namespace rpg::progress {

// ---------------------------------------------------------------- advancement
// Job tier t (1..3) needs: level kTierLevel[t], a safe zone (tier 1: hub_city),
// the class's advancement quest done, and stat() (what STATS shows, tier bonus
// included) at or above these. AP math (kApPerLevel 5 from Lv 2, base 4):
//   Lv 10:  45 AP. T1 primary 20           -> 16 AP            = 36 % of AP
//   Lv 30: 145 AP. T2 primary 50 (+10 tier bonus at T1) -> 36 AP,
//                  secondary 20 -> 16 AP:   52 AP            = 36 % of AP
//   Lv 60: 295 AP. T3 primary 100 (+25 at T2) -> 71 AP,
//                  secondary 35 -> 31 AP:  102 AP            = 35 % of AP
// About a third of the points: a focused build passes at once, a spread one
// needs a RESET AP (the first one is free), nobody is soft-locked.
struct AdvanceReq {
    uint8_t level;
    uint16_t primary;
    uint16_t secondary;  // 0 = none
};
inline constexpr AdvanceReq kAdvanceReq[kJobTiers] = {{1, 0, 0}, {10, 20, 0}, {30, 50, 20}, {60, 100, 35}};
// Secondary stat per class: Vanguard DEX, Striker STR, Cipher LUK, Ghost DEX.
inline constexpr Stat kSecondary[kPlayerClasses] = {Stat::kDex, Stat::kDex, Stat::kStr, Stat::kLuk, Stat::kDex};
constexpr Stat PrimaryOf(PlayerClass c) { return ClassOf(c).main; }
constexpr Stat SecondaryOf(PlayerClass c) {
    const int i = static_cast<int>(c);
    return kSecondary[i >= 0 && i < kPlayerClasses ? i : 0];
}
// AP a build needs on top of the base stats to meet tier t (tests / report).
constexpr int ApForTier(int t) {
    const int bonus = t >= 2 ? kTierMainStat[t - 1] : 0;  // the tier bonus held while applying
    const int p = kAdvanceReq[t].primary - bonus - kBaseStat;
    const int s = kAdvanceReq[t].secondary > 0 ? kAdvanceReq[t].secondary - kBaseStat : 0;
    return (p > 0 ? p : 0) + (s > 0 ? s : 0);
}
constexpr int ApAtLevel(int level) { return kApPerLevel * (level - 1); }
static_assert(ApForTier(1) * 100 <= ApAtLevel(10) * 40, "T1 stats take at most 40 % of the AP at Lv 10");
static_assert(ApForTier(2) * 100 <= ApAtLevel(30) * 40, "T2 stats take at most 40 % of the AP at Lv 30");
static_assert(ApForTier(3) * 100 <= ApAtLevel(60) * 40, "T3 stats take at most 40 % of the AP at Lv 60");

// AP reset: the first one is free, then kRespecScrap scrap each.
constexpr int kRespecScrap = 50;

// ---------------------------------------------------------------- weapons
// 48 weapons: 4 classes x 6 tiers (rarity bands) x 2 archetypes. Every item
// number 1..100 of a class maps onto one of them (zero orphans): archetype A =
// the first half of its band, B = the second half. Base ATK stays the
// number's WeaponPower (audit balance, rule 57); the archetype adds a
// secondary-stat scaling bonus. Level and job-tier locks by tier.
constexpr int kWeaponTiers = v2::kRarities;  // 6
constexpr int kArchetypes = 2;
constexpr int kWeaponKinds = v2::kWeaponClasses * kWeaponTiers * kArchetypes;
static_assert(kWeaponKinds == 48, "48 tiered weapons");
inline constexpr const char* kTierPrefix[kWeaponTiers] = {"Rustbit", "Alloy", "Neon", "Plasma", "Aurora",
                                                          "Singularity"};
inline constexpr const char* kArchetypeNoun[v2::kWeaponClasses][kArchetypes] = {
    {"Blade", "Maul"}, {"Bow", "Rifle"}, {"Staff", "Orb"}, {"Dagger", "Claw"}};
inline constexpr uint8_t kWeaponLevel[kWeaponTiers] = {1, 10, 20, 30, 45, 60};
inline constexpr uint8_t kWeaponJobTier[kWeaponTiers] = {0, 1, 1, 2, 2, 3};
// Ranged shot range (px): reach + 90 (rpg_engine.cc FireShot): bows / guns 240,
// staves / orbs 210. Shots fly at kShotSpeed 480 px/s from the 4-shot pool.
constexpr int kShotRangeExtra = 90;

struct WeaponInfo {
    bool valid = false;
    int tier = 0;         // 0..5 (rarity)
    int archetype = 0;    // 0 A, 1 B
    int index = 0;        // 0..47
    Stat main = Stat::kStr;
    Stat scale_stat = Stat::kStr;
    int main_pct = 150;   // ATK per main stat point, % (Engine::atk: 1.5 x main)
    int scale_pct = 0;    // extra % of scale_stat added to ATK
    int level = 1;
    int job_tier = 0;
    bool ranged = false;
    int reach = 0;        // px (melee hit reach, or the shot's start reach)
    int range = 0;        // px, ranged: how far the shot flies
    int base_atk = 0;     // WeaponPower
};
constexpr WeaponInfo WeaponInfoOf(v2::ItemId id) {
    WeaponInfo w;
    if (!v2::ItemValid(id) || !v2::IsWeapon(id.cls)) return w;
    const int c = static_cast<int>(id.cls);
    const int r = static_cast<int>(v2::RarityOfNum(id.num));
    const v2::NumBand band = v2::kRarityBands[r];
    const int half = (band.last - band.first + 1 + 1) / 2;
    w.valid = true;
    w.tier = r;
    w.archetype = id.num - band.first < half ? 0 : 1;
    w.index = (c * kWeaponTiers + r) * kArchetypes + w.archetype;
    const PlayerClass pc = ClassForWeapon(id.cls);
    w.main = PrimaryOf(pc);
    // A: the class's secondary stat, 20 % + 4 % per tier. B: more of the main
    // stat, 10 % + 3 % per tier.
    w.scale_stat = w.archetype == 0 ? SecondaryOf(pc) : w.main;
    w.scale_pct = w.archetype == 0 ? 20 + 4 * r : 10 + 3 * r;
    w.level = kWeaponLevel[r];
    w.job_tier = kWeaponJobTier[r];
    w.reach = kWeaponReach[c];
    w.ranged = w.reach >= 100;  // rpg_data.h kRangedReach
    w.range = w.ranged ? w.reach + kShotRangeExtra : w.reach;
    w.base_atk = WeaponPower(id);
    return w;
}
// "Neon Maul" etc. (unique per class and tier).
inline const char* WeaponName(v2::ItemId id, char* out, size_t size) {
    if (out == nullptr || size == 0) return "";
    const WeaponInfo w = WeaponInfoOf(id);
    if (!w.valid) {
        out[0] = 0;
        return out;
    }
    snprintf(out, size, "%s %s", kTierPrefix[w.tier], kArchetypeNoun[static_cast<int>(id.cls)][w.archetype]);
    return out;
}
// Level / job-tier lock on top of the class rule (CanEquipWhy). 0 = ok.
enum class WeaponLock : uint8_t { kOk = 0, kLevel, kJobTier };
constexpr WeaponLock WeaponLockOf(int level, int job_tier, v2::ItemId id) {
    const WeaponInfo w = WeaponInfoOf(id);
    if (!w.valid) return WeaponLock::kOk;  // consumables
    if (job_tier < w.job_tier) return WeaponLock::kJobTier;
    if (level < w.level) return WeaponLock::kLevel;
    return WeaponLock::kOk;
}
// ATK bonus of the archetype scaling (added to Engine::atk()).
constexpr int ScaleBonus(const WeaponInfo& w, int scale_stat_value) {
    return w.valid ? scale_stat_value * w.scale_pct / 100 : 0;
}

// ---------------------------------------------------------------- skill tree
// 8 nodes per character: 2 Novice nodes everyone keeps, then 6 class nodes
// (tier 1-3 x active / passive). The Novice active and the class's tier-1
// active are innate (rank 1 free); SP buys ranks 1 per rank up to kMaxRank.
enum class NodeKind : uint8_t { kActive = 0, kPassive };
enum class Passive : uint8_t { kNone = 0, kHpPct, kMpPct, kAtkPct, kCritPts, kDefPts, kSkillCdPct, kEvadeCdPct };
struct SkillNode {
    const char* name;
    NodeKind kind;
    uint8_t tier;       // job tier needed (0 Novice)
    uint8_t level;      // level needed
    int8_t prereq;      // node index (0..7) that needs rank >= 1, -1 none
    bool innate;        // rank 1 without SP
    // active
    uint8_t mp;
    uint16_t cooldown_ms;
    uint16_t mult_pct;  // % of ATK per target at rank 1 (+kRankMultPct per extra rank)
    uint8_t range;
    bool aoe;
    // passive
    Passive passive;
    uint8_t per_rank;   // value per rank (% or points)
};
constexpr int kNodes = 8;
constexpr int kNoviceNodes = 2;
constexpr int kMaxRank = 5;
constexpr int kRankMultPct = 15;
constexpr int kInnateClassNode = 2;  // the class's tier-1 active

inline constexpr SkillNode kNoviceTree[kNoviceNodes] = {
    {"Rally Swing", NodeKind::kActive, 0, 1, -1, true, 4, 3000, 160, 40, false, Passive::kNone, 0},
    {"Tough Skin", NodeKind::kPassive, 0, 3, -1, false, 0, 0, 0, 0, false, Passive::kHpPct, 4},
};
// Class nodes 2..7: A1, P1, A2, P2, A3, P3. A1 = the PR B class skill, same numbers.
inline constexpr SkillNode kClassTree[kPlayerClasses - 1][kNodes - kNoviceNodes] = {
    {{"Shield Rush", NodeKind::kActive, 1, 10, -1, true, 8, 5000, 220, 60, true, Passive::kNone, 0},
     {"Iron Hide", NodeKind::kPassive, 1, 12, -1, false, 0, 0, 0, 0, false, Passive::kHpPct, 5},
     {"Quake Slam", NodeKind::kActive, 2, 30, 2, false, 14, 7000, 300, 80, true, Passive::kNone, 0},
     {"Bulwark", NodeKind::kPassive, 2, 32, 3, false, 0, 0, 0, 0, false, Passive::kDefPts, 2},
     {"Aegis Breaker", NodeKind::kActive, 3, 60, 4, false, 22, 9000, 420, 100, true, Passive::kNone, 0},
     {"Titan Will", NodeKind::kPassive, 3, 62, 5, false, 0, 0, 0, 0, false, Passive::kAtkPct, 4}},
    {{"Piercing Volley", NodeKind::kActive, 1, 10, -1, true, 8, 5000, 180, 180, true, Passive::kNone, 0},
     {"Steady Aim", NodeKind::kPassive, 1, 12, -1, false, 0, 0, 0, 0, false, Passive::kCritPts, 2},
     {"Rain of Bolts", NodeKind::kActive, 2, 30, 2, false, 12, 6500, 260, 220, true, Passive::kNone, 0},
     {"Fleet Foot", NodeKind::kPassive, 2, 32, 3, false, 0, 0, 0, 0, false, Passive::kEvadeCdPct, 5},
     {"Tempest Shot", NodeKind::kActive, 3, 60, 4, false, 20, 8500, 380, 240, true, Passive::kNone, 0},
     {"Eagle Eye", NodeKind::kPassive, 3, 62, 5, false, 0, 0, 0, 0, false, Passive::kAtkPct, 4}},
    {{"Arc Burst", NodeKind::kActive, 1, 10, -1, true, 10, 6000, 200, 120, true, Passive::kNone, 0},
     {"Mana Well", NodeKind::kPassive, 1, 12, -1, false, 0, 0, 0, 0, false, Passive::kMpPct, 6},
     {"Frost Lattice", NodeKind::kActive, 2, 30, 2, false, 16, 7000, 280, 160, true, Passive::kNone, 0},
     {"Quick Cast", NodeKind::kPassive, 2, 32, 3, false, 0, 0, 0, 0, false, Passive::kSkillCdPct, 5},
     {"Star Cascade", NodeKind::kActive, 3, 60, 4, false, 26, 9000, 440, 200, true, Passive::kNone, 0},
     {"Deep Focus", NodeKind::kPassive, 3, 62, 5, false, 0, 0, 0, 0, false, Passive::kAtkPct, 4}},
    {{"Shadow Flurry", NodeKind::kActive, 1, 10, -1, true, 7, 4000, 280, 44, false, Passive::kNone, 0},
     {"Lucky Edge", NodeKind::kPassive, 1, 12, -1, false, 0, 0, 0, 0, false, Passive::kCritPts, 2},
     {"Phantom Step", NodeKind::kActive, 2, 30, 2, false, 10, 5000, 340, 60, false, Passive::kNone, 0},
     {"Smoke Veil", NodeKind::kPassive, 2, 32, 3, false, 0, 0, 0, 0, false, Passive::kEvadeCdPct, 5},
     {"Reaper's Mark", NodeKind::kActive, 3, 60, 4, false, 18, 7000, 500, 70, false, Passive::kNone, 0},
     {"Killer Instinct", NodeKind::kPassive, 3, 62, 5, false, 0, 0, 0, 0, false, Passive::kAtkPct, 4}},
};
// Node n of a class's tree (0-1 Novice, 2-7 the class; a Novice sees only 0-1).
constexpr const SkillNode* NodeOf(PlayerClass c, int n) {
    if (n < 0 || n >= kNodes) return nullptr;
    if (n < kNoviceNodes) return &kNoviceTree[n];
    const int ci = static_cast<int>(c);
    if (ci < 1 || ci >= kPlayerClasses) return nullptr;
    return &kClassTree[ci - 1][n - kNoviceNodes];
}

// ---------------------------------------------------------------- quests
enum class QuestKind : uint8_t { kAdvance = 0, kGuide, kStory, kSide, kBounty, kRepeat };
inline constexpr const char* kQuestKindNames[] = {"CLASS", "GUIDE", "STORY", "HUNT", "BOUNTY", "DAILY"};
enum class Goal : uint8_t {
    kKillKind = 0,  // a: region 1..6, b: mob kind 0..2, anywhere in that region
    kKillZone,      // a: zone index, any mob there
    kKillRegion,    // a: region, any mob
    kReachZone,     // a: zone index
    kSpendAp,       // AP spent after accepting
    kLearnSkill,    // SP spent after accepting
    kEquip,         // have a weapon in hand
    kPickup,        // items picked up
    kScrap,         // scrap gathered
};
struct QuestDef {
    const char* title;
    QuestKind kind;
    uint8_t giver;      // kNpcRoleTable index
    uint8_t zone;       // the giver's safe zone (kZoneDefs index)
    uint8_t min_level;
    int8_t prereq;      // quest id that must be done, -1 none
    uint8_t cls;        // kAdvance: PlayerClass; else 0
    uint8_t tier;       // kAdvance: job tier it unlocks
    Goal goal;
    uint8_t a, b;
    uint16_t count;
    uint8_t exp_pct;    // reward: % of ExpToNext(min_level)
    uint8_t scrap;
    uint8_t item_num;   // reward consumable number (c_NNN), 0 none
    uint8_t item_count;
    uint8_t coins;      // shared wallet via earn::kRpg (daily cap applies)
};
// Zone indices (kZoneDefs order) and NPC role indices (kNpcRoleTable order).
namespace z {
constexpr uint8_t kHub = 0, kCamp1 = 1, kCamp2 = 2, kCamp3 = 3, kCamp4 = 4, kCamp5 = 5, kCamp6 = 6;
constexpr uint8_t kMap11 = 7, kMap12 = 8, kMap13 = 9, kMap14 = 10, kMap21 = 11, kMap24 = 14, kMap43 = 21;
}  // namespace z
namespace role {
constexpr uint8_t kMerchant = 0, kBlacksmith = 1, kAlchemist = 2, kTrainer = 3, kElder = 4, kStorage = 5, kGuard = 6;
constexpr uint8_t kGate = 7, kMedic = 8, kMerchantR = 9;
}  // namespace role

using QK = QuestKind;
using G = Goal;
inline constexpr QuestDef kQuests[] = {
    // ---- 0-11 advancement (class x tier): tier 1 at the hub trainer, tier 2
    // at the Sandport gatekeeper, tier 3 at the Frostgate gatekeeper.
    {"Iron Oath", QK::kAdvance, role::kTrainer, z::kHub, 8, -1, 1, 1, G::kKillKind, 1, 2, 12, 60, 10, 1, 3, 20},
    {"Sharp Eyes", QK::kAdvance, role::kTrainer, z::kHub, 8, -1, 2, 1, G::kKillKind, 1, 1, 12, 60, 10, 1, 3, 20},
    {"Signal Trace", QK::kAdvance, role::kTrainer, z::kHub, 8, -1, 3, 1, G::kKillKind, 1, 0, 12, 60, 10, 3, 3, 20},
    {"Quiet Steps", QK::kAdvance, role::kTrainer, z::kHub, 8, -1, 4, 1, G::kKillZone, z::kMap13, 0, 20, 60, 10, 1, 3, 20},
    {"Ironclad Trial", QK::kAdvance, role::kGate, z::kCamp3, 28, 0, 1, 2, G::kKillKind, 3, 1, 25, 50, 30, 56, 3, 40},
    {"Deadeye Trial", QK::kAdvance, role::kGate, z::kCamp3, 28, 1, 2, 2, G::kKillKind, 2, 2, 25, 50, 30, 56, 3, 40},
    {"Arcanist Trial", QK::kAdvance, role::kGate, z::kCamp3, 28, 2, 3, 2, G::kKillKind, 3, 2, 25, 50, 30, 57, 3, 40},
    {"Nightblade Trial", QK::kAdvance, role::kGate, z::kCamp3, 28, 3, 4, 2, G::kKillKind, 3, 0, 25, 50, 30, 56, 3, 40},
    {"Aegis Rite", QK::kAdvance, role::kGate, z::kCamp4, 58, 4, 1, 3, G::kKillKind, 4, 1, 40, 40, 60, 89, 3, 60},
    {"Storm Rite", QK::kAdvance, role::kGate, z::kCamp4, 58, 5, 2, 3, G::kKillKind, 4, 0, 40, 40, 60, 89, 3, 60},
    {"Oracle Rite", QK::kAdvance, role::kGate, z::kCamp4, 58, 6, 3, 3, G::kKillKind, 4, 2, 40, 40, 60, 90, 3, 60},
    {"Reaper Rite", QK::kAdvance, role::kGate, z::kCamp4, 58, 7, 4, 3, G::kKillZone, z::kMap43, 0, 40, 40, 60, 89, 3, 60},
    // ---- 12-17 onboarding / gear (hub)
    {"Welcome, Runner", QK::kGuide, role::kGuard, z::kHub, 1, -1, 0, 0, G::kReachZone, z::kMap11, 0, 1, 40, 2, 1, 3, 5},
    {"Points to Spend", QK::kGuide, role::kTrainer, z::kHub, 2, -1, 0, 0, G::kSpendAp, 0, 0, 3, 40, 2, 3, 2, 5},
    {"Arm Yourself", QK::kGuide, role::kBlacksmith, z::kHub, 1, -1, 0, 0, G::kEquip, 0, 0, 1, 30, 5, 1, 2, 5},
    {"Skill Basics", QK::kGuide, role::kTrainer, z::kHub, 3, 13, 0, 0, G::kLearnSkill, 0, 0, 1, 40, 2, 3, 2, 5},
    {"Pack Rat", QK::kGuide, role::kStorage, z::kHub, 2, -1, 0, 0, G::kPickup, 0, 0, 5, 40, 5, 1, 3, 5},
    {"Scrap for Tonics", QK::kGuide, role::kAlchemist, z::kHub, 3, -1, 0, 0, G::kScrap, 0, 0, 10, 40, 0, 3, 4, 10},
    // ---- 18-27 main story (chained)
    {"The Outskirts", QK::kStory, role::kElder, z::kHub, 1, 12, 0, 0, G::kKillZone, z::kMap11, 0, 10, 60, 5, 1, 3, 10},
    {"Rooftop Pests", QK::kStory, role::kElder, z::kHub, 4, 18, 0, 0, G::kKillZone, z::kMap12, 0, 15, 60, 5, 1, 3, 10},
    {"Campfire Signal", QK::kStory, role::kElder, z::kHub, 4, 19, 0, 0, G::kReachZone, z::kCamp1, 0, 1, 40, 5, 3, 3, 10},
    {"Scrapyard Gate", QK::kStory, role::kGate, z::kCamp1, 8, 20, 0, 0, G::kKillZone, z::kMap13, 0, 20, 60, 10, 1, 3, 15},
    {"Down the Drain", QK::kStory, role::kGate, z::kCamp1, 11, 21, 0, 0, G::kKillZone, z::kMap14, 0, 20, 60, 10, 31, 3, 15},
    {"Into the Moss", QK::kStory, role::kGate, z::kCamp1, 12, 22, 0, 0, G::kReachZone, z::kCamp2, 0, 1, 40, 10, 33, 3, 15},
    {"Whispering Woods", QK::kStory, role::kGate, z::kCamp2, 12, 23, 0, 0, G::kKillZone, z::kMap21, 0, 25, 60, 15, 31, 3, 20},
    {"Great-Tree Guardians", QK::kStory, role::kGate, z::kCamp2, 25, 24, 0, 0, G::kKillZone, z::kMap24, 0, 30, 60, 20, 31, 3, 25},
    {"Sandport Road", QK::kStory, role::kGate, z::kCamp2, 28, 25, 0, 0, G::kReachZone, z::kCamp3, 0, 1, 40, 20, 56, 3, 25},
    {"Frostgate Beckons", QK::kStory, role::kGate, z::kCamp3, 48, 26, 0, 0, G::kReachZone, z::kCamp4, 0, 1, 40, 30, 76, 3, 40},
    // ---- 28-37 hunts and collections
    {"Rat Control", QK::kSide, role::kGuard, z::kHub, 1, -1, 0, 0, G::kKillKind, 1, 0, 15, 50, 5, 1, 3, 10},
    {"Scrap Sweep", QK::kSide, role::kMerchant, z::kHub, 5, -1, 0, 0, G::kScrap, 0, 0, 30, 50, 0, 3, 3, 15},
    {"Moss Clearing", QK::kSide, role::kMerchantR, z::kCamp2, 12, -1, 0, 0, G::kKillKind, 2, 0, 20, 50, 10, 31, 3, 15},
    {"Dune Hunters", QK::kSide, role::kMerchantR, z::kCamp3, 28, -1, 0, 0, G::kKillKind, 3, 0, 25, 50, 20, 56, 3, 20},
    {"Salvage Haul", QK::kSide, role::kMerchantR, z::kCamp3, 30, -1, 0, 0, G::kPickup, 0, 0, 15, 50, 20, 57, 3, 20},
    {"Frost Patrol", QK::kSide, role::kMerchantR, z::kCamp4, 48, -1, 0, 0, G::kKillKind, 4, 0, 30, 50, 30, 76, 3, 30},
    {"Sludge Duty", QK::kSide, role::kGate, z::kCamp5, 70, -1, 0, 0, G::kKillKind, 5, 0, 30, 50, 40, 89, 3, 40},
    {"Sky Watch", QK::kSide, role::kGate, z::kCamp6, 88, -1, 0, 0, G::kKillKind, 6, 0, 30, 50, 50, 97, 2, 50},
    {"Root Tunnel Sweep", QK::kSide, role::kMerchantR, z::kCamp2, 21, 30, 0, 0, G::kKillRegion, 2, 0, 35, 50, 15, 31, 3, 15},
    {"Ore for the Smith", QK::kSide, role::kBlacksmith, z::kHub, 15, 29, 0, 0, G::kScrap, 0, 0, 60, 50, 0, 33, 3, 25},
    // ---- 38-41 elite bounties
    {"Beetle Bounty", QK::kBounty, role::kGate, z::kCamp2, 16, -1, 0, 0, G::kKillKind, 2, 1, 30, 70, 20, 56, 2, 30},
    {"Cryo Specter Bounty", QK::kBounty, role::kMerchantR, z::kCamp4, 55, -1, 0, 0, G::kKillKind, 4, 2, 35, 70, 40, 89, 2, 50},
    {"Lab Sentinel Bounty", QK::kBounty, role::kMerchantR, z::kCamp5, 74, -1, 0, 0, G::kKillKind, 5, 1, 35, 70, 50, 90, 2, 60},
    {"Clockwork Bounty", QK::kBounty, role::kMerchantR, z::kCamp6, 97, -1, 0, 0, G::kKillKind, 6, 1, 40, 70, 60, 97, 3, 80},
    // ---- 42-47 repeatable camp patrols (turned in any number of times)
    {"Outskirts Patrol", QK::kRepeat, role::kMedic, z::kCamp1, 4, -1, 0, 0, G::kKillRegion, 1, 0, 15, 25, 5, 1, 2, 5},
    {"Moss Patrol", QK::kRepeat, role::kMedic, z::kCamp2, 12, -1, 0, 0, G::kKillRegion, 2, 0, 20, 25, 10, 31, 2, 8},
    {"Badlands Patrol", QK::kRepeat, role::kMedic, z::kCamp3, 28, -1, 0, 0, G::kKillRegion, 3, 0, 25, 25, 15, 56, 2, 10},
    {"Glacier Patrol", QK::kRepeat, role::kMedic, z::kCamp4, 48, -1, 0, 0, G::kKillRegion, 4, 0, 25, 25, 20, 76, 2, 12},
    {"Sluice Patrol", QK::kRepeat, role::kMedic, z::kCamp5, 70, -1, 0, 0, G::kKillRegion, 5, 0, 30, 25, 25, 89, 2, 15},
    {"Cloudspire Patrol", QK::kRepeat, role::kMedic, z::kCamp6, 88, -1, 0, 0, G::kKillRegion, 6, 0, 30, 25, 30, 97, 2, 15},
};
constexpr int kQuestCount = static_cast<int>(sizeof(kQuests) / sizeof(kQuests[0]));
constexpr int kAdvanceQuests = 12;
constexpr int kMaxActive = 4;
// The advancement quest of (class 1..4, tier 1..3).
constexpr int AdvanceQuestOf(int cls, int tier) {
    return cls >= 1 && cls < kPlayerClasses && tier >= 1 && tier < kJobTiers ? (tier - 1) * 4 + (cls - 1) : -1;
}

namespace detail {
constexpr bool RoleInZone(int role, int zone) {
    return role >= 0 && role < kNpcRoles && zone >= 0 && zone < v2::kZones && v2::kZoneDefs[zone].is_safe_zone &&
           (v2::kZoneDefs[zone].npc_roles & kNpcRoleTable[role].role) != 0;
}
constexpr bool QuestValid(int i) {
    const QuestDef& q = kQuests[i];
    if (q.title == nullptr || q.title[0] == 0 || q.count == 0) return false;
    if (!RoleInZone(q.giver, q.zone)) return false;  // the giver really stands there
    if (q.prereq >= i || q.prereq < -1) return false;  // chains only point back
    if (q.min_level < 1 || q.min_level > v2::kMaxLevel) return false;
    if (q.item_num > 100 || (q.item_num != 0 && q.item_count == 0)) return false;
    const bool adv = q.kind == QuestKind::kAdvance;
    if (adv != (i < kAdvanceQuests)) return false;
    if (adv && AdvanceQuestOf(q.cls, q.tier) != i) return false;
    if (!adv && (q.cls != 0 || q.tier != 0)) return false;
    switch (q.goal) {
        case Goal::kKillKind:
            if (q.a < 1 || q.a > v2::kRegions || q.b >= kMobsPerRegion) return false;
            break;
        case Goal::kKillRegion:
            if (q.a < 1 || q.a > v2::kRegions) return false;
            break;
        case Goal::kKillZone:
            if (q.a >= v2::kZones || !v2::CanSpawnMob(v2::kZoneDefs[q.a])) return false;  // mobs spawn there
            break;
        case Goal::kReachZone:
            if (q.a >= v2::kZones || q.count != 1) return false;
            break;
        default: break;
    }
    // Reachable: a kill goal's region is open by the quest's level + 15.
    if (q.goal == Goal::kKillKind || q.goal == Goal::kKillRegion) {
        if (v2::kRegionDefs[q.a - 1].min_lvl > q.min_level + 15) return false;
    }
    return true;
}
constexpr bool CatalogValid() {
    if (kQuestCount < 28 || kQuestCount > 48) return false;
    for (int i = 0; i < kQuestCount; i++) {
        if (!QuestValid(i)) return false;
    }
    return true;
}
}  // namespace detail
static_assert(detail::CatalogValid(), "quest catalog: real givers / zones / mobs, chains point back, 28-48 quests");

// ---------------------------------------------------------------- save block
// Lives in SaveData::reserved (80 bytes, zero in every earlier save).
struct Block {
    uint8_t done[6];                 // quest bits 0..47 (repeatables never set)
    uint8_t active_id[kMaxActive];   // quest id + 1, 0 = empty
    uint16_t active_prog[kMaxActive];
    uint8_t tracked;                 // quest id + 1, 0 = none
    uint8_t rank[kNodes];            // SP spent per node (innate nodes: effective = rank + 1)
    uint8_t skill_equip;             // node + 1, 0 = auto (the best innate active)
    uint8_t respecs;                 // AP resets used (the first is free)
    uint8_t repeats[6];              // repeatable turn-ins (cap 255)
    uint8_t pad[45];
};
static_assert(sizeof(Block) == sizeof(SaveData::reserved), "the progress block fills SaveData::reserved");
static_assert(kQuestCount <= 48, "done[] holds 48 quest bits");
static_assert(std::is_trivially_copyable_v<Block>, "raw bytes");

inline Block Get(const SaveData& s) {
    Block b;
    memcpy(&b, s.reserved, sizeof(b));
    return b;
}
inline void Put(SaveData& s, const Block& b) { memcpy(s.reserved, &b, sizeof(b)); }
constexpr bool Done(const Block& b, int q) { return q >= 0 && q < 48 && (b.done[q / 8] >> (q % 8)) & 1; }
inline void SetDone(Block& b, int q) {
    if (q >= 0 && q < 48) b.done[q / 8] = static_cast<uint8_t>(b.done[q / 8] | (1u << (q % 8)));
}
// Test / tool helper: mark quest q done in a save.
inline void MarkDone(SaveData& s, int q) {
    Block b = Get(s);
    SetDone(b, q);
    Put(s, b);
}
constexpr int ActiveSlot(const Block& b, int q) {
    for (int i = 0; i < kMaxActive; i++) {
        if (b.active_id[i] == q + 1) return i;
    }
    return -1;
}
// Clamp garbage (ids out of range, ranks over the max) without touching valid data.
inline void ClampBlock(Block& b) {
    for (int i = 0; i < kMaxActive; i++) {
        if (b.active_id[i] > kQuestCount) {
            b.active_id[i] = 0;
            b.active_prog[i] = 0;
        }
        if (b.active_id[i] == 0) b.active_prog[i] = 0;
    }
    if (b.tracked > kQuestCount) b.tracked = 0;
    for (int n = 0; n < kNodes; n++) {
        if (b.rank[n] > kMaxRank) b.rank[n] = kMaxRank;
    }
    if (b.skill_equip > kNodes) b.skill_equip = 0;
    for (int i = kQuestCount; i < 48; i++) b.done[i / 8] = static_cast<uint8_t>(b.done[i / 8] & ~(1u << (i % 8)));
}
// Anything done / accepted / learned (save_guard::IsFreshRpg).
inline bool AnyProgress(const SaveData& s) {
    const Block b = Get(s);
    for (uint8_t d : b.done) {
        if (d != 0) return true;
    }
    for (uint8_t a : b.active_id) {
        if (a != 0) return true;
    }
    for (uint8_t r : b.rank) {
        if (r != 0) return true;
    }
    return b.respecs != 0;
}

// Quest state for one character (pure: the engine passes what it knows).
enum class QState : uint8_t { kLocked = 0, kAvailable, kActive, kReady, kDone };
struct Who {
    int level = 1;
    int cls = 0;
    int tier = 0;
};
inline QState StateOf(const Block& b, const Who& w, int q) {
    if (q < 0 || q >= kQuestCount) return QState::kLocked;
    const QuestDef& d = kQuests[q];
    const int slot = ActiveSlot(b, q);
    if (slot >= 0) return b.active_prog[slot] >= d.count ? QState::kReady : QState::kActive;
    if (d.kind == QuestKind::kAdvance) {
        if (Done(b, q)) return QState::kDone;
        // A tier already reached on this path counts as done (older saves,
        // PR B advancements); another class's path stays locked.
        if (w.tier >= d.tier) return w.cls == d.cls ? QState::kDone : QState::kLocked;
        if (w.tier != d.tier - 1) return QState::kLocked;
        if (w.tier >= 1 && w.cls != d.cls) return QState::kLocked;
        if (w.tier == 0) {
            // One path only: a tier-1 class quest done or active locks the other three.
            for (int c = 1; c < kPlayerClasses; c++) {
                const int other = AdvanceQuestOf(c, 1);
                if (other != q && (Done(b, other) || ActiveSlot(b, other) >= 0)) return QState::kLocked;
            }
        }
    } else if (d.kind != QuestKind::kRepeat && Done(b, q)) {
        return QState::kDone;
    }
    if (d.prereq >= 0 && StateOf(b, w, d.prereq) != QState::kDone) return QState::kLocked;
    if (w.level < d.min_level) return QState::kLocked;
    return QState::kAvailable;
}
// Progress 0..count of quest q (active), count when done.
constexpr int ProgressOf(const Block& b, int q) {
    const int slot = ActiveSlot(b, q);
    if (slot < 0) return Done(b, q) ? kQuests[q].count : 0;
    return b.active_prog[slot] < kQuests[q].count ? b.active_prog[slot] : kQuests[q].count;
}
// Marker over an NPC: ? (turn in) beats ! (new) beats ... (in progress).
enum class Marker : uint8_t { kNone = 0, kActive, kAvailable, kReady };
inline Marker MarkerFor(const Block& b, const Who& w, int role, int zone) {
    Marker m = Marker::kNone;
    for (int q = 0; q < kQuestCount; q++) {
        if (kQuests[q].giver != role || kQuests[q].zone != zone) continue;
        const QState s = StateOf(b, w, q);
        const Marker k = s == QState::kReady ? Marker::kReady
                         : s == QState::kAvailable ? Marker::kAvailable
                         : s == QState::kActive ? Marker::kActive
                                                : Marker::kNone;
        if (k > m) m = k;
    }
    return m;
}
// Progress events from the engine.
enum class QEvent : uint8_t { kKill = 0, kZone, kSpendAp, kLearnSkill, kEquip, kPickup, kScrap };
// Adds progress to every active quest the event counts for. Returns true if
// any active quest moved (routine save) and sets *became_ready if one reached
// its count on this event.
inline bool Feed(Block& b, QEvent e, int a, int b2, int zone, int n, bool* became_ready) {
    bool moved = false;
    for (int i = 0; i < kMaxActive; i++) {
        if (b.active_id[i] == 0) continue;
        const int q = b.active_id[i] - 1;
        const QuestDef& d = kQuests[q];
        if (b.active_prog[i] >= d.count) continue;
        bool counts = false;
        switch (d.goal) {
            case Goal::kKillKind: counts = e == QEvent::kKill && a == d.a && b2 == d.b; break;
            case Goal::kKillRegion: counts = e == QEvent::kKill && a == d.a; break;
            case Goal::kKillZone: counts = e == QEvent::kKill && zone == d.a; break;
            case Goal::kReachZone: counts = e == QEvent::kZone && zone == d.a; break;
            case Goal::kSpendAp: counts = e == QEvent::kSpendAp; break;
            case Goal::kLearnSkill: counts = e == QEvent::kLearnSkill; break;
            case Goal::kEquip: counts = e == QEvent::kEquip; break;
            case Goal::kPickup: counts = e == QEvent::kPickup; break;
            case Goal::kScrap: counts = e == QEvent::kScrap; break;
        }
        if (!counts) continue;
        const int v = b.active_prog[i] + (n > 0 ? n : 1);
        b.active_prog[i] = static_cast<uint16_t>(v < d.count ? v : d.count);
        moved = true;
        if (b.active_prog[i] >= d.count && became_ready != nullptr) *became_ready = true;
    }
    return moved;
}
// "Defeat 12 Scrap Crawler" etc. (quest log / tracker / MCP).
inline const char* ObjectiveText(int q, char* out, size_t size) {
    if (out == nullptr || size == 0) return "";
    out[0] = 0;
    if (q < 0 || q >= kQuestCount) return out;
    const QuestDef& d = kQuests[q];
    switch (d.goal) {
        case Goal::kKillKind:
            snprintf(out, size, "Defeat %u %s (%s)", d.count, kMobTable[d.a - 1][d.b].name, v2::kRegionDefs[d.a - 1].name);
            break;
        case Goal::kKillZone: snprintf(out, size, "Defeat %u mobs at %s", d.count, v2::kZoneDefs[d.a].name); break;
        case Goal::kKillRegion:
            snprintf(out, size, "Defeat %u mobs in %s", d.count, v2::kRegionDefs[d.a - 1].name);
            break;
        case Goal::kReachZone: snprintf(out, size, "Reach %s", v2::kZoneDefs[d.a].name); break;
        case Goal::kSpendAp: snprintf(out, size, "Spend %u AP (STATS)", d.count); break;
        case Goal::kLearnSkill: snprintf(out, size, "Learn %u skill rank (SKILL)", d.count); break;
        case Goal::kEquip: snprintf(out, size, "Equip a weapon (GEAR)"); break;
        case Goal::kPickup: snprintf(out, size, "Pick up %u items", d.count); break;
        case Goal::kScrap: snprintf(out, size, "Gather %u scrap", d.count); break;
    }
    return out;
}
// EXP reward of quest q: exp_pct % of the EXP to level up at its min level.
inline uint32_t RewardExp(int q) {
    const QuestDef& d = kQuests[q];
    return static_cast<uint32_t>(static_cast<uint64_t>(ExpToNext(d.min_level)) * d.exp_pct / 100);
}

// Skill effective rank for node n (innate actives count rank 1 free once the
// node's tier is reached).
constexpr int EffectiveRank(const Block& b, PlayerClass c, int tier, int n) {
    const SkillNode* node = NodeOf(c, n);
    if (node == nullptr || tier < node->tier) return 0;
    const int r = b.rank[n] + (node->innate ? 1 : 0);
    return r > kMaxRank ? kMaxRank : r;
}
// Sum of passive values of kind p.
constexpr int PassiveSum(const Block& b, PlayerClass c, int tier, Passive p) {
    int sum = 0;
    for (int n = 0; n < kNodes; n++) {
        const SkillNode* node = NodeOf(c, n);
        if (node != nullptr && node->kind == NodeKind::kPassive && node->passive == p) {
            sum += EffectiveRank(b, c, tier, n) * node->per_rank;
        }
    }
    return sum;
}
enum class LearnWhy : uint8_t { kOk = 0, kNoNode, kTier, kLevel, kPrereq, kMaxRank, kNoSp };
constexpr LearnWhy CanLearn(const Block& b, PlayerClass c, int tier, int level, int sp, int n) {
    const SkillNode* node = NodeOf(c, n);
    if (node == nullptr) return LearnWhy::kNoNode;
    if (tier < node->tier) return LearnWhy::kTier;
    if (level < node->level) return LearnWhy::kLevel;
    if (node->prereq >= 0 && EffectiveRank(b, c, tier, node->prereq) < 1) return LearnWhy::kPrereq;
    if (EffectiveRank(b, c, tier, n) >= kMaxRank) return LearnWhy::kMaxRank;
    if (sp <= 0) return LearnWhy::kNoSp;
    return LearnWhy::kOk;
}
// The active node SKILL fires: the equipped one if usable, else the best innate.
constexpr int ActiveNode(const Block& b, PlayerClass c, int tier) {
    const int eq = b.skill_equip - 1;
    const SkillNode* node = NodeOf(c, eq);
    if (node != nullptr && node->kind == NodeKind::kActive && EffectiveRank(b, c, tier, eq) >= 1) return eq;
    return tier >= 1 && NodeOf(c, kInnateClassNode) != nullptr ? kInnateClassNode : 0;
}
// PR D.1: what the SKILL tab's bind button does for node n (host-tested).
// kEquipped: n already fires from SKILL (bound, or the innate default);
// kSet: a learned active node that isn't bound; kLearnFirst: an active node
// at rank 0; kNotActive: a passive (no bind button).
enum class BindState : uint8_t { kNotActive = 0, kLearnFirst, kSet, kEquipped };
constexpr BindState BindStateOf(const Block& b, PlayerClass c, int tier, int n) {
    const SkillNode* node = NodeOf(c, n);
    if (node == nullptr || node->kind != NodeKind::kActive) return BindState::kNotActive;
    if (EffectiveRank(b, c, tier, n) < 1) return BindState::kLearnFirst;
    return ActiveNode(b, c, tier) == n ? BindState::kEquipped : BindState::kSet;
}
// PR D.1: true if tapping the bind button of node n unbinds it (it is bound by
// hand and isn't the innate default the SKILL button falls back to).
constexpr bool CanUnbind(const Block& b, PlayerClass c, int tier, int n) {
    return BindStateOf(b, c, tier, n) == BindState::kEquipped && b.skill_equip != 0 &&
           n != ActiveNode(Block{}, c, tier);
}
// The bind button's label and whether it is lit (cyan) or dim.
constexpr const char* BindLabel(BindState s, bool can_unbind) {
    switch (s) {
        case BindState::kNotActive: return "PASSIVE (always on)";
        case BindState::kLearnFirst: return "LEARN FIRST";
        case BindState::kSet: return "SET ON SKILL";
        case BindState::kEquipped: return can_unbind ? "EQUIPPED (tap: unset)" : "EQUIPPED";
    }
    return "";
}
constexpr bool BindLit(BindState s) { return s == BindState::kSet || s == BindState::kEquipped; }

// The usable SkillInfo of node n at its rank (mult +15 % per rank over 1).
constexpr SkillInfo SkillAt(const Block& b, PlayerClass c, int tier, int n) {
    const SkillNode* node = NodeOf(c, n);
    if (node == nullptr || node->kind != NodeKind::kActive) return SkillInfo{"", 0, 0, 0, 0, false};
    const int r = EffectiveRank(b, c, tier, n);
    const int rank = r < 1 ? 1 : r;
    const int cd_cut = PassiveSum(b, c, tier, Passive::kSkillCdPct);
    const int cd = node->cooldown_ms * (100 - (cd_cut > 40 ? 40 : cd_cut)) / 100;
    return SkillInfo{node->name, node->mp, static_cast<uint16_t>(cd),
                     static_cast<uint16_t>(node->mult_pct * (100 + kRankMultPct * (rank - 1)) / 100), node->range,
                     node->aoe};
}
static_assert(SkillAt(Block{}, PlayerClass::kVanguard, 1, kInnateClassNode).mult_pct ==
                  kClassTable[1].skill.mult_pct,
              "the innate class skill keeps its PR B numbers at rank 1");

}  // namespace rpg::progress

#endif  // CYBERDECK_RPG_PROGRESS_H

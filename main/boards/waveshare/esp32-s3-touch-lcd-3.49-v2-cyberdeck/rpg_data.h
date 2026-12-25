#ifndef CYBERDECK_RPG_DATA_H
#define CYBERDECK_RPG_DATA_H

#include <cstdint>

#include "rpg_types.h"

// [ RPG ] data tables (Phase 4A zones, jobs, skills, foes, loot; Phase 4B
// tiers, life skills, recipes, weather, aging, chests, events, Safehouse). Pure C++,
// host-tested. Every name is original; consumables are halal (no pork, ham,
// gelatin or alcohol: scripts/tests/test_cyberdeck_rpg.py greps this file).
namespace rpg {

// ------------------------------------------------------------------ timing
constexpr int kStepMs = 20;          // fixed simulation step
constexpr int kTelegraphMs = 1200;   // every enemy attack is announced this long
constexpr int kRecoverMs = 700;      // after a strike (or a countered telegraph)
constexpr int kDashCooldownMs = 1500;
constexpr int kDashIframeMs = 450;   // a strike landing inside is dodged
constexpr int kAttackCooldownMs = 350;
constexpr int kAutoAttackMs = 900;   // auto-attack cadence while engaged
constexpr int kDeathMs = 500;        // fade-out before a slot is free
constexpr int kCounterPct = 250;     // counter-crit damage (% of ATK)

// ------------------------------------------------------------------ lane
constexpr int kLaneViewW = 430;      // the visible strip (page)
constexpr int kWalkPxPerS = 90;
constexpr int kStride = 80;          // one edge tap walks this far
constexpr int kReach = 48;           // talk / loot distance
constexpr int kMeleeGap = 44;        // enemies stop this far from the player
constexpr int kAggro = 240;          // enemies start marching inside this
constexpr int kLaneMargin = 24;      // the player never leaves [margin, len - margin]
constexpr int kMaxThings = 16;

// ------------------------------------------------------------------ zones
struct ZoneInfo {
    const char* name;
    int8_t destination;   // index into tama::kDestinationNames (same place)
    uint8_t min_level;    // Metro gate
    uint8_t max_level;    // recommended range end (foes scale inside it)
    int8_t needs_boss;    // zone whose boss must have fallen first (-1: none)
    int8_t boss;          // Foe of this zone's boss (-1: none)
    bool elites;          // every foe here is an elite (Sky-Spire)
    uint16_t length;      // lane length in px
    Foe pool[3];          // the patrol's foes (hub: unused)
    uint32_t sky, far, mid, neon_a, neon_b, ground;  // procedural parallax palette
};

inline constexpr ZoneInfo kZoneTable[kZones] = {
    {"Neon Alley", 0, 1, 50, -1, -1, false, 900,
     {Foe::kStreetPunk, Foe::kStreetPunk, Foe::kStreetPunk},
     0x0A0820, 0x1A1440, 0x241A50, 0xFF2E97, 0x00F0FF, 0x2A2238},
    {"Akiba Grid", 1, 1, 10, -1, static_cast<int8_t>(Foe::kScrapGoliath), false, 1400,
     {Foe::kStreetPunk, Foe::kRogueDrone, Foe::kStreetPunk},
     0x120A28, 0x2A1A50, 0x3A2468, 0xC040FF, 0xFFD23F, 0x30283C},
    {"Undercity Sewer", 4, 8, 18, 1, -1, false, 1400,
     {Foe::kMireCrawler, Foe::kStreetPunk, Foe::kNetSpecter},
     0x04100C, 0x0C2418, 0x123020, 0x39FF88, 0x6AFF3A, 0x1A2A20},
    {"Chrome Docks", 2, 15, 25, -1, static_cast<int8_t>(Foe::kDeadGridWarden), false, 1500,
     {Foe::kExoTrooper, Foe::kRogueDrone, Foe::kNetSpecter},
     0x060C1C, 0x10203C, 0x182C50, 0x5AA8FF, 0xFF9F1C, 0x1E2632},
    {"Sky-Spire", 3, 25, 50, 3, -1, true, 1500,
     {Foe::kOverloadRogue, Foe::kExoTrooper, Foe::kNetSpecter},
     0x1A1030, 0x302050, 0x483070, 0xFFF0C0, 0x00F0FF, 0x3A3050},
};

// ------------------------------------------------------------------ jobs
struct Skill {
    const char* name;
    uint16_t cooldown_ms;
    uint16_t mult_pct;     // damage per hit (% of ATK), 0: no direct damage
    uint8_t hits;
    bool aoe;              // every engaged enemy
    uint16_t stun_ms;      // cancels a telegraph
    uint8_t heal_pct;      // % of max HP
    uint8_t dot_pct;       // % of ATK per second ...
    uint16_t dot_ms;       // ... for this long (Techie turret: the player's)
    uint16_t crit_buff_ms; // +kSkillCritBuff % crit for this long
};
constexpr int kSkillCritBuff = 25;

struct JobInfo {
    const char* tiers[kTiers];  // Tier 1 (4A) / Tier 2 (Lv 10) / Tier 3 (Lv 25)
    int8_t hp_bonus;
    int8_t atk_bonus;
    uint8_t crit_pct;
    Skill skill[2];
};
constexpr uint8_t kTierLevel[kTiers] = {1, 10, 25};
constexpr bool kTierActive[kTiers] = {true, true, true};  // Phase 4B: promotions at Lv 10 / 25
// Per-tier growth (cumulative, never reset by a promotion or a job swap).
constexpr int16_t kTierHp[kTiers] = {0, 14, 32};
constexpr int8_t kTierAtk[kTiers] = {0, 3, 7};
constexpr int8_t kTierCrit[kTiers] = {0, 2, 5};
constexpr uint8_t kTierSkillMultPct[kTiers] = {100, 125, 150};  // SK1 / SK2 damage, heal, DoT, stun
constexpr uint8_t kTierSkillCdPct[kTiers] = {100, 90, 80};      // ... and cooldown
inline constexpr const char* kTierSkillSuffix[kTiers] = {"", "+", "++"};
constexpr int kPrestigeMax = 4;  // COLOSSEUM trophies: +1 ATK each from Tier 2 (a bonus, never a lock)

inline constexpr JobInfo kJobTable[kJobs] = {
    {{"Merc", "Chrome Solo", "Cyber-Reaper"}, 12, 3, 8,
     {{"Power Slash", 5000, 220, 1, false, 0, 0, 0, 0, 0},
      {"Reflex Surge", 12000, 90, 3, false, 0, 0, 0, 0, 4000}}},
    {{"Decker", "Grid Ghost", "Dead-Grid Architect"}, 0, 2, 10,
     {{"Short Circuit", 6000, 140, 1, false, 1500, 0, 0, 0, 0},
      {"Daemon Swarm", 14000, 120, 1, true, 0, 0, 0, 0, 0}}},
    {{"Techie", "Cyber-Smith", "Mech-Warden"}, 6, 1, 6,
     {{"Auto-Turret", 9000, 0, 0, false, 0, 0, 60, 5000, 0},
      {"EMP Mine", 14000, 60, 1, true, 2000, 0, 0, 0, 0}}},
    {{"Medtech", "Bio-Hacker", "Trauma Sovereign"}, 8, 0, 6,
     {{"Nano Patch", 8000, 0, 0, false, 0, 35, 0, 0, 0},
      {"Toxin Dart", 10000, 80, 1, false, 0, 0, 50, 6000, 0}}},
    {{"Scav", "Alley Fixer", "Night-Kingpin"}, 4, 2, 12,
     {{"Scrap Toss", 5000, 180, 1, false, 0, 0, 0, 0, 0},
      {"Lucky Find", 15000, 100, 1, false, 0, 0, 0, 0, 6000}}},
};

// ------------------------------------------------------------------ foes
struct FoeInfo {
    const char* name;
    const char* strike;      // the telegraphed attack
    uint16_t hp;             // at level 1
    uint8_t atk;             // at level 1
    uint8_t speed;           // px / s while marching
    uint16_t ready_ms;       // wait between strikes (before the telegraph)
    uint16_t exp;
    uint8_t coins;           // credits per kill (shared wallet, earn::kRpg)
    bool elite;              // counts for the Relic pity, always drops loot
    bool boss;
    uint8_t scale;           // drawn 32 x 32 at this scale
    uint32_t tint;           // telegraph / FX colour
};

inline constexpr FoeInfo kFoeTable[kFoeKinds] = {
    {"Street Punk", "Pipe Lunge", 30, 5, 40, 1800, 8, 2, false, false, 2, 0xFF3B3B},
    {"Rogue Drone", "Laser Sweep", 26, 6, 50, 2000, 9, 2, false, false, 2, 0xFF9F1C},
    {"Mire Crawler", "Acid Spit", 40, 6, 25, 2200, 10, 3, false, false, 2, 0x39FF88},
    {"Exo Trooper", "Shield Bash", 60, 8, 30, 2400, 14, 4, false, false, 2, 0x5AA8FF},
    {"Net-Specter", "Signal Burst", 34, 7, 45, 1900, 12, 3, false, false, 2, 0xC040FF},
    {"Overload Rogue", "Reflex Surge", 90, 10, 60, 1600, 30, 8, true, false, 2, 0x00F0FF},
    {"Scrapyard Goliath", "Scrap Slam", 260, 12, 20, 2600, 120, 40, true, true, 3, 0xFFD23F},
    {"Dead-Grid Warden MK-IV", "Purge Beam", 420, 18, 20, 2400, 220, 60, true, true, 3, 0xFF2E97},
};

// ------------------------------------------------------------------ loot
// Drop weights in 1/10000 (65 / 22 / 9 / 3.2 / 0.8 %).
inline constexpr uint16_t kRarityWeight[kRarities] = {6500, 2200, 900, 320, 80};
// The pet's good care (rare-drop boost): the four rare tiers x 1.1, taken
// from Salvage, so the total stays 10000.
inline constexpr uint16_t kRarityWeightBuffed[kRarities] = {6150, 2420, 990, 352, 88};
inline constexpr const char* kRarityNames[kRarities] = {"Salvage", "Mil-Spec", "Prototype", "Black-Market",
                                                       "Relic"};
inline constexpr uint32_t kRarityColor[kRarities] = {0x9AA0A8, 0x39FF14, 0x3DA5FF, 0xC040FF, 0xFFD23F};
constexpr uint32_t kRelicGlitch = 0xFF3B3B;  // Relic tiles flicker gold / glitch red
inline constexpr uint8_t kRarityPower[kRarities] = {1, 3, 6, 10, 16};
inline constexpr uint8_t kSalvageScrap[kRarities] = {1, 3, 6, 10, 16};
inline constexpr uint8_t kSalvageCoins[kRarities] = {2, 5, 0, 0, 0};  // SALVAGE ALL: grey / green only
constexpr int kRelicPity = 50;          // elite kills: the 50th without a Relic drops one
constexpr int kDropPctNormal = 35;      // elites and bosses always drop
constexpr int kCareExpBonusPct = 10;    // good pet care: +10 % EXP
constexpr int kCareCritBonus = 5;       // ... and +5 % crit
constexpr int kSnackAffection = 15;     // Anya Data-Snack
constexpr int kScrapPerSale = 10;       // Merchant: 10 scrap -> kScrapSaleCoins
constexpr int kScrapSaleCoins = 6;
constexpr int kMaxScrap = 999;

inline constexpr uint8_t kLootCatWeight[kLootCats] = {30, 20, 35, 5, 10};
inline constexpr const char* kLootCatNames[kLootCats] = {"Weapon", "Cyberware", "Material", "Blueprint",
                                                        "Data-Snack"};

constexpr int kWeaponKinds = 8;  // built-in icons; /sdcard/rpg_assets/weapons/wpn_NN.bin override
inline constexpr const char* kWeaponNames[kWeaponKinds] = {"Pistol", "Rifle", "Beam Blade", "Plasma Gun",
                                                          "Grenade", "Wrench", "Scrap Club", "Slingshot"};
constexpr int kCyberKinds = 4;
inline constexpr const char* kCyberNames[kCyberKinds] = {"Optic Lens", "Reflex Arm", "Leg Servo", "Neural OS"};
// Blueprints build [ TAMA ] FURN pieces for the Safehouse (tama_data.h
// kFurnTable ids, the everyday pieces 6..11): no second furniture catalogue.
constexpr int kBlueprintKinds = 6;
inline constexpr const char* kBlueprintNames[kBlueprintKinds] = {"Floor Lamp Plan", "Arcade Plan", "Planter Plan",
                                                                "Beanbag Plan", "Retro TV Plan", "Bookshelf Plan"};
inline constexpr uint8_t kBlueprintFurn[kBlueprintKinds] = {10, 6, 7, 8, 9, 11};
constexpr int kSnackKinds = 3;  // halal Anya treats
inline constexpr const char* kSnackNames[kSnackKinds] = {"Pandan Data-Bun", "Mango Data-Drop", "Teh Tarik Byte"};

// ------------------------------------------------------------------ npcs
struct NpcInfo {
    const char* name;
    const char* asset;   // /sdcard/rpg_assets/index.txt id (procedural art when missing)
    uint32_t coat;       // procedural palette
    uint32_t hair;
};
inline constexpr NpcInfo kNpcTable[kNpcKinds] = {
    {"Safehouse", "", 0x2A2238, 0x000000},
    {"Ramen Stall", "npc_worker", 0xFF7A1C, 0x202020},
    {"Mod-Doc K", "npc_medic", 0xE8F7FF, 0x5AA8FF},
    {"Fixer Mama-V", "npc_agent", 0xC81E3C, 0x6A3A20},
    {"Merchant", "npc_merchant", 0x3A7A3A, 0xE0C080},
    {"Hazmat Worker", "npc_hazmat", 0xFFD23F, 0x303030},
    {"Old Man Kato", "npc_elder", 0x6A5A8A, 0xD8D8D8},
    {"Citizen", "npc_citizen", 0x8A7BFF, 0x3A2A20},
    {"Guard", "npc_guard", 0x3A4A6A, 0x101010},
};

// ================================================================== Phase 4B

// ------------------------------------------------------------ life skills
enum class LifeSkill : uint8_t { kAthletics = 0, kCooking, kBioBotany, kCrafting, kTechModding, kScavenging, kCount };
constexpr int kLifeSkills = static_cast<int>(LifeSkill::kCount);
inline constexpr const char* kLifeSkillNames[kLifeSkills] = {"Athletics", "Cooking", "Bio-Botany", "Crafting",
                                                            "Tech/Modding", "Scavenging"};
constexpr int kLifeMaxLevel = 50;
// Level 1..50: level n needs 25 * (n - 1)^2 XP.
constexpr int LifeLevel(uint32_t xp) {
    int lv = 1;
    while (lv < kLifeMaxLevel && xp >= 25u * static_cast<uint32_t>(lv) * static_cast<uint32_t>(lv)) lv++;
    return lv;
}
constexpr uint32_t LifeXpFor(int level) {
    return level <= 1 ? 0u : 25u * static_cast<uint32_t>(level - 1) * static_cast<uint32_t>(level - 1);
}
constexpr int kTrainXpPer100Steps = 5;   // the training slot (any skill but Athletics)
constexpr int kDashTrimPerLevelMs = 10;  // Athletics: DASH cooldown -10 ms per level ...
constexpr int kDashTrimMaxMs = 300;      // ... at most -300 ms
constexpr int kMaxHerbs = 999, kMaxChips = 999;

// Cooking at the Ramen Stall / Safehouse (Neon Alley): the dishes are
// [ TAMA ] FEED items (tama_data.h meal / snack ids, delivered to the pet's
// stock), so the menu stays one halal list.
struct Recipe {
    uint8_t snack;     // 0: meal id, 1: snack id (tama::MealInfo / SnackInfo)
    uint8_t id;
    uint8_t herbs;
    uint8_t scrap;
    uint8_t min_level; // Cooking level
    uint8_t xp;
};
constexpr int kRecipes = 7;
inline constexpr Recipe kRecipeTable[kRecipes] = {
    {1, 3, 2, 1, 1, 10},     // Matcha-Agar (agar, plant-based)
    {0, 15, 3, 2, 1, 14},    // Veggie Pasta
    {0, 12, 2, 3, 3, 14},    // Fried Noodles
    {1, 13, 1, 2, 5, 10},    // Popcorn
    {0, 10, 3, 4, 8, 20},    // Chicken Rice
    {1, 14, 3, 3, 12, 18},   // Kuih Lapis
    {0, 17, 4, 5, 18, 26},   // Nasi Lemak
};

// ------------------------------------------------------------ weather
enum class Weather : uint8_t { kClear = 0, kNeonRain, kAcidSmog, kDataStorm, kCount };
constexpr int kWeathers = static_cast<int>(Weather::kCount);
inline constexpr const char* kWeatherNames[kWeathers] = {"Clear Night", "Neon Rain", "Acid Smog", "Data Storm"};
// Gameplay: Neon Rain +10 % drop chance; Acid Smog foes march 25 % slower and
// give +15 % EXP; Data Storm skills recharge 25 % faster, foes hit +10 %.
constexpr int kRainDropBonusPct = 10;
constexpr int kSmogExpPct = 15;
constexpr int kStormFoeAtkPct = 10;
constexpr int kWeatherBlockMin = 180;  // a weather lasts a 3 h block of the local day
// Deterministic from the local date + time (UTC+8 from the RTC / network); no
// clock (date 0) = always Clear.
constexpr Weather WeatherAt(int32_t yyyymmdd, int minute_of_day) {
    if (yyyymmdd <= 0) return Weather::kClear;
    const uint32_t block = static_cast<uint32_t>(minute_of_day < 0 ? 0 : minute_of_day % 1440) / kWeatherBlockMin;
    uint32_t h = static_cast<uint32_t>(yyyymmdd) * 2654435761u ^ (block + 1) * 0x9E3779B9u;
    h ^= h >> 15;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    const uint32_t roll = h % 100;
    return roll < 45 ? Weather::kClear : roll < 70 ? Weather::kNeonRain : roll < 85 ? Weather::kAcidSmog : Weather::kDataStorm;
}

// ------------------------------------------------------------ aging
enum class AgeStage : uint8_t { kYouth = 0, kPrime, kVeteran, kLegend, kCount };
constexpr int kAgeStages = static_cast<int>(AgeStage::kCount);
inline constexpr const char* kAgeNames[kAgeStages] = {"Youth", "Prime", "Veteran", "Chromed Legend"};
constexpr uint16_t kAgeDays[kAgeStages] = {0, 7, 30, 90};
constexpr int kAgeLifeXpPct[kAgeStages] = {25, 0, 0, 0};  // Youth learns life skills faster
constexpr int kAgeAtk[kAgeStages] = {0, 2, 2, 4};
constexpr int kAgeCrit[kAgeStages] = {0, 0, 3, 4};
constexpr int kAgeHp[kAgeStages] = {0, 0, 10, 20};
constexpr uint32_t kAgeCatchUpMaxS = 7u * 86400u;  // like TAMA CatchUpTo: at most 7 days per jump
constexpr uint32_t kMinValidEpoch = 1735689600u;   // 2025-01-01: older = clock not set
constexpr AgeStage AgeStageFor(uint32_t days) {
    return days >= kAgeDays[3] ? AgeStage::kLegend : days >= kAgeDays[2] ? AgeStage::kVeteran
                                                     : days >= kAgeDays[1] ? AgeStage::kPrime : AgeStage::kYouth;
}

// ------------------------------------------------------------ step chests
constexpr int kChests = 3;
constexpr uint32_t kChestSteps[kChests] = {1000, 3000, 5000};

// ------------------------------------------------------------ world events
enum class WorldEvent : uint8_t { kNone = 0, kMerchantSale, kSupplyDrop, kCourier, kBounty, kFestival, kCount };
inline constexpr const char* kEventNames[static_cast<int>(WorldEvent::kCount)] = {
    "none", "Roving Merchant sale", "Supply drop", "Courier bird", "Overload Rogue bounty", "Festival crossover"};
constexpr int kEventFirstMs = 90000;    // lane time (only while the RPG tab runs)
constexpr int kEventEveryMs = 150000;   // + up to kEventJitterMs
constexpr int kEventJitterMs = 60000;
constexpr int kEventLastMs = 60000;     // sale / festival bonus window
constexpr int kBountyCoins = 25;
constexpr int kFestivalExpPct = 20;

// ------------------------------------------------------------ safehouse
constexpr int kSafeSpots = 3;  // left, center-back, right
inline constexpr const char* kSafeSpotNames[kSafeSpots] = {"LEFT", "BACK", "RIGHT"};
constexpr int kRestBuffMs = 180000;  // Safehouse Rest: full HP + this long ...
constexpr int kRestAtkPerPiece = 2;  // ... +2 ATK per placed piece (max 3 pieces)

// Experience to the next level.
constexpr uint32_t ExpToNext(int level) { return 20u + static_cast<uint32_t>(level) * static_cast<uint32_t>(level) * 6u; }
constexpr int kMaxLevel = 50;

}  // namespace rpg

#endif  // CYBERDECK_RPG_DATA_H

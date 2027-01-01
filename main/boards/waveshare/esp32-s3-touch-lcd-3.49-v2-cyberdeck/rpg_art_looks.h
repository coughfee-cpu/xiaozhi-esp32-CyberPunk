#ifndef CYBERDECK_RPG_ART_LOOKS_H
#define CYBERDECK_RPG_ART_LOOKS_H

#include <cstdint>

// [ RPG ] procedural art "looks" (RPG v2 PR B). Until PR C redraws the world,
// rpg_art.* / rpg_hero_art.h keep drawing the Phase 4 pictures: five backdrop
// themes, five hero outfits, eight monster bodies, nine townsfolk. These used
// to be game enums in rpg_types.h / rpg_data.h; the v2 engine replaced them,
// so the names live on here as pure look selectors in namespace rpg::look.
// rpg_render maps the v2 world onto them (ThemeOfZone, LookOfClass, ...).
// Original names only; nothing here is game state or saved.
namespace rpg::look {

// Backdrop themes (the old Phase 4 zone list).
enum class Zone : uint8_t { kNeonAlley = 0, kAkibaGrid, kUndercitySewer, kChromeDocks, kSkySpire, kCount };
constexpr int kZones = static_cast<int>(Zone::kCount);

// Hero outfits (the old Phase 4 jobs) and their 3 drawn tiers.
enum class Job : uint8_t { kMerc = 0, kDecker, kTechie, kMedtech, kScav, kCount };
constexpr int kJobs = static_cast<int>(Job::kCount);
constexpr int kTiers = 3;

// Old 5-step rarity tint for the procedural weapon in the hero's hand.
enum class Rarity : uint8_t { kSalvage = 0, kMilSpec, kPrototype, kBlackMarket, kRelic, kCount };
constexpr int kRarities = static_cast<int>(Rarity::kCount);
inline constexpr uint32_t kRarityColor[kRarities] = {0x9AA0A8, 0x39FF14, 0x3DA5FF, 0xC040FF, 0xFFD23F};

// Icon categories of the procedural 24 x 24 loot icons.
enum class LootCat : uint8_t { kWeapon = 0, kCyberware, kMaterial, kBlueprint, kDataSnack, kCount };
constexpr int kLootCats = static_cast<int>(LootCat::kCount);

// Monster bodies.
enum class Foe : uint8_t {
    kStreetPunk = 0,
    kRogueDrone,
    kMireCrawler,
    kExoTrooper,
    kNetSpecter,
    kOverloadRogue,
    kScrapGoliath,
    kDeadGridWarden,
    kCount
};
constexpr int kFoeKinds = static_cast<int>(Foe::kCount);

struct FoeLook {
    uint8_t scale;   // drawn 32 x 32 at this scale
    uint32_t tint;   // hit / FX colour
};
inline constexpr FoeLook kFoeLooks[kFoeKinds] = {
    {2, 0xFF3B3B}, {2, 0xFF9F1C}, {2, 0x39FF88}, {2, 0x5AA8FF},
    {2, 0xC040FF}, {2, 0x00F0FF}, {3, 0xFFD23F}, {3, 0xFF2E97},
};

// Townsfolk.
enum class Npc : uint8_t {
    kSafeRoom = 0,
    kRamenStall,
    kModDoc,
    kFixer,
    kMerchant,
    kHazmat,
    kOldKato,
    kCitizen,
    kGuard,
    kCount
};
constexpr int kNpcKinds = static_cast<int>(Npc::kCount);

struct NpcInfo {
    const char* name;
    const char* asset;   // unused since PR B (kept for the art code's layout)
    uint32_t coat;
    uint32_t hair;
};
inline constexpr NpcInfo kNpcTable[kNpcKinds] = {
    {"Safehouse", "", 0x2A2238, 0x000000},
    {"Ramen Stall", "", 0xFF7A1C, 0x202020},
    {"Mod-Doc", "", 0xE8F7FF, 0x5AA8FF},
    {"Fixer", "", 0xC81E3C, 0x6A3A20},
    {"Merchant", "", 0x3A7A3A, 0xE0C080},
    {"Hazmat Worker", "", 0xFFD23F, 0x303030},
    {"Elder", "", 0x6A5A8A, 0xD8D8D8},
    {"Citizen", "", 0x8A7BFF, 0x3A2A20},
    {"Guard", "", 0x3A4A6A, 0x101010},
};

// Backdrop palettes (sky, far, mid, two neon colours, ground).
struct ZoneInfo {
    const char* name;
    uint32_t sky, far, mid, neon_a, neon_b, ground;
};
inline constexpr ZoneInfo kZoneTable[kZones] = {
    {"Neon Alley", 0x0A0820, 0x1A1440, 0x241A50, 0xFF2E97, 0x00F0FF, 0x2A2238},
    {"Akiba Grid", 0x120A28, 0x2A1A50, 0x3A2468, 0xC040FF, 0xFFD23F, 0x30283C},
    {"Undercity Sewer", 0x04100C, 0x0C2418, 0x123020, 0x39FF88, 0x6AFF3A, 0x1A2A20},
    {"Chrome Docks", 0x060C1C, 0x10203C, 0x182C50, 0x5AA8FF, 0xFF9F1C, 0x1E2632},
    {"Sky-Spire", 0x1A1030, 0x302050, 0x483070, 0xFFF0C0, 0x00F0FF, 0x3A3050},
};

// Procedural weapon / icon shapes.
constexpr int kWeaponKinds = 8;
inline constexpr const char* kWeaponNames[kWeaponKinds] = {"Pistol", "Rifle", "Beam Blade", "Plasma Gun",
                                                          "Grenade", "Wrench", "Scrap Club", "Slingshot"};
constexpr int kCyberKinds = 4;
constexpr int kBlueprintKinds = 6;
constexpr int kSnackKinds = 3;

}  // namespace rpg::look

// The art code reads the looks unqualified.
namespace rpg::art {
using namespace ::rpg::look;
}  // namespace rpg::art
namespace rpg::render {
using namespace ::rpg::look;
}  // namespace rpg::render

#endif  // CYBERDECK_RPG_ART_LOOKS_H

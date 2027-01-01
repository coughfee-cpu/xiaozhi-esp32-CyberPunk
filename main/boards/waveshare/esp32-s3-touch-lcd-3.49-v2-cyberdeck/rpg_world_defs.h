#ifndef CYBERDECK_RPG_WORLD_DEFS_H
#define CYBERDECK_RPG_WORLD_DEFS_H

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "rpg_asset_paths.h"

// RPG v2 world topology (PR A, pure constexpr, host-tested). Original names
// only. The rule: NPCs and mobs never share a map.
//   Safe zones (is_safe_zone): hub_city + camp_1..camp_6, NPCs only, no mob
//     spawns, no loot.
//   Hunting grounds: map_1_1 .. map_6_3 (23 maps), mobs and loot only, no NPCs.
// static_asserts below enforce it at compile time; CanSpawnMob / CanSpawnNpc
// are the runtime gates PR B / PR C spawn code must go through.
namespace rpg::v2 {

constexpr int kRegions = 6;
constexpr int kHuntMaps = 23;
constexpr int kCamps = kRegions;
constexpr int kZones = 1 + kCamps + kHuntMaps;
constexpr int kMaxLevel = 120;

// NPC roles a safe zone hosts (bit mask in MapZoneDef::npc_roles).
enum NpcRole : uint16_t {
    kNpcMerchant = 1u << 0,
    kNpcBlacksmith = 1u << 1,
    kNpcAlchemist = 1u << 2,
    kNpcClassTrainer = 1u << 3,
    kNpcQuestElder = 1u << 4,
    kNpcStorage = 1u << 5,
    kNpcGuard = 1u << 6,
    kNpcGateKeeper = 1u << 7,   // fast-travel gate
    kNpcFieldMedic = 1u << 8,   // inn / campfire rest
    kNpcRegionMerchant = 1u << 9,
};
constexpr uint16_t kHubRoles = kNpcMerchant | kNpcBlacksmith | kNpcAlchemist | kNpcClassTrainer | kNpcQuestElder |
                               kNpcStorage | kNpcGuard;
constexpr uint16_t kCampRoles = kNpcGateKeeper | kNpcFieldMedic | kNpcRegionMerchant;

struct RegionDef {
    uint8_t id;  // 1..6
    const char* name;
    uint8_t min_lvl;
    uint8_t max_lvl;
    uint8_t maps;  // hunting maps in the region
};

constexpr RegionDef kRegionDefs[kRegions] = {
    {1, "Starter Valley & Neon Outskirts", 1, 15, 4},
    {2, "Whispering Moss Canopy", 12, 30, 4},
    {3, "Sandport Badlands & Rust Ruins", 28, 50, 4},
    {4, "Frostgate Cyber-Glacier", 48, 72, 4},
    {5, "Sunken Sewers & Cyber-Lab", 70, 90, 4},
    {6, "Cloudspire Sky Sanctuary", 88, 120, 3},
};

struct MapZoneDef {
    const char* id;
    const char* name;
    uint8_t region_id;  // 0 = hub (no region)
    bool is_safe_zone;
    uint8_t min_lvl;
    uint8_t max_lvl;
    const char* backdrop_path;  // relative to kAssetRoot
    bool allow_mobs;
    bool allow_npcs;
    uint16_t npc_roles;  // 0 on hunting grounds
};

// Table order: hub, camps by region, then hunting maps by region / index.
constexpr MapZoneDef kZoneDefs[kZones] = {
    {"hub_city", "Neon Crossroads", 0, true, 1, 120, "maps/hub_city.bin", false, true, kHubRoles},
    {"camp_1", "Outskirts Campfire", 1, true, 1, 15, "maps/camp_1.bin", false, true, kCampRoles},
    {"camp_2", "Moss Outpost", 2, true, 12, 30, "maps/camp_2.bin", false, true, kCampRoles},
    {"camp_3", "Sandport Outpost", 3, true, 28, 50, "maps/camp_3.bin", false, true, kCampRoles},
    {"camp_4", "Frostgate Camp", 4, true, 48, 72, "maps/camp_4.bin", false, true, kCampRoles},
    {"camp_5", "Sluice Outpost", 5, true, 70, 90, "maps/camp_5.bin", false, true, kCampRoles},
    {"camp_6", "Cloudspire Rest", 6, true, 88, 120, "maps/camp_6.bin", false, true, kCampRoles},
    {"map_1_1", "Outskirts Lane", 1, false, 1, 4, "maps/map_1_1.bin", true, false, 0},
    {"map_1_2", "Pigeon Rooftops", 1, false, 4, 8, "maps/map_1_2.bin", true, false, 0},
    {"map_1_3", "Scrapyard Gate", 1, false, 8, 12, "maps/map_1_3.bin", true, false, 0},
    {"map_1_4", "Lower Drainway", 1, false, 11, 15, "maps/map_1_4.bin", true, false, 0},
    {"map_2_1", "Whispering Woods", 2, false, 12, 17, "maps/map_2_1.bin", true, false, 0},
    {"map_2_2", "Hollow Canopy", 2, false, 16, 22, "maps/map_2_2.bin", true, false, 0},
    {"map_2_3", "Deep Root Tunnels", 2, false, 21, 26, "maps/map_2_3.bin", true, false, 0},
    {"map_2_4", "Ancient Great-Tree", 2, false, 25, 30, "maps/map_2_4.bin", true, false, 0},
    {"map_3_1", "Red-Rock Canyon", 3, false, 28, 34, "maps/map_3_1.bin", true, false, 0},
    {"map_3_2", "Solar Array Wasteland", 3, false, 33, 40, "maps/map_3_2.bin", true, false, 0},
    {"map_3_3", "Buried Obelisk", 3, false, 39, 45, "maps/map_3_3.bin", true, false, 0},
    {"map_3_4", "Ancient Forge Ruins", 3, false, 44, 50, "maps/map_3_4.bin", true, false, 0},
    {"map_4_1", "Icicle Bridge", 4, false, 48, 55, "maps/map_4_1.bin", true, false, 0},
    {"map_4_2", "Frozen Spire", 4, false, 54, 61, "maps/map_4_2.bin", true, false, 0},
    {"map_4_3", "Cryo-Vault Deep", 4, false, 60, 66, "maps/map_4_3.bin", true, false, 0},
    {"map_4_4", "Glacier Summit", 4, false, 65, 72, "maps/map_4_4.bin", true, false, 0},
    {"map_5_1", "Toxic Drainage", 5, false, 70, 75, "maps/map_5_1.bin", true, false, 0},
    {"map_5_2", "Abyssal Sluice", 5, false, 74, 80, "maps/map_5_2.bin", true, false, 0},
    {"map_5_3", "Main Reactor Core", 5, false, 79, 85, "maps/map_5_3.bin", true, false, 0},
    {"map_5_4", "Void Command Center", 5, false, 84, 90, "maps/map_5_4.bin", true, false, 0},
    {"map_6_1", "Starlight Steps", 6, false, 88, 98, "maps/map_6_1.bin", true, false, 0},
    {"map_6_2", "Clockwork Hall", 6, false, 97, 109, "maps/map_6_2.bin", true, false, 0},
    {"map_6_3", "Citadel Apex", 6, false, 108, 120, "maps/map_6_3.bin", true, false, 0},
};

constexpr int kHubIndex = 0;
constexpr int kFirstCampIndex = 1;
constexpr int kFirstHuntIndex = 1 + kCamps;

// The spawn gates. Both read the flags and the zone kind, so a table edit that
// breaks the separation can't slip through even without the static_asserts.
constexpr bool CanSpawnMob(const MapZoneDef& z) { return !z.is_safe_zone && z.allow_mobs && !z.allow_npcs; }
constexpr bool CanSpawnNpc(const MapZoneDef& z) { return z.is_safe_zone && z.allow_npcs && !z.allow_mobs; }

// Loot tier 1..6 on a hunting map, 0 in a safe zone (nothing drops there).
constexpr int LootTierOf(const MapZoneDef& z) { return CanSpawnMob(z) ? z.region_id : 0; }

constexpr const RegionDef* Region(int region_id) {
    return region_id >= 1 && region_id <= kRegions ? &kRegionDefs[region_id - 1] : nullptr;
}

constexpr const MapZoneDef& Hub() { return kZoneDefs[kHubIndex]; }

constexpr const MapZoneDef* CampOf(int region_id) {
    return region_id >= 1 && region_id <= kRegions ? &kZoneDefs[kFirstCampIndex + region_id - 1] : nullptr;
}

// Hunting map n (1-based) of a region, or nullptr.
constexpr const MapZoneDef* HuntMap(int region_id, int n) {
    if (region_id < 1 || region_id > kRegions || n < 1 || n > kRegionDefs[region_id - 1].maps) return nullptr;
    int index = kFirstHuntIndex;
    for (int r = 1; r < region_id; r++) index += kRegionDefs[r - 1].maps;
    return &kZoneDefs[index + n - 1];
}

inline const MapZoneDef* ZoneById(const char* id) {
    if (id == nullptr) return nullptr;
    for (const MapZoneDef& z : kZoneDefs) {
        if (strcmp(z.id, id) == 0) return &z;
    }
    return nullptr;
}

// "/sdcard/rpg_assets/maps/<id>.bin" into buf.
inline bool BackdropPath(const MapZoneDef& z, char* buf, size_t cap) { return AssetPath(buf, cap, z.backdrop_path); }

// ---------------------------------------------------------- compile checks

namespace detail {

constexpr bool StrEq(const char* a, const char* b) {
    while (*a != 0 && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

// backdrop_path must be exactly "maps/" + id + ".bin".
constexpr bool PathMatchesId(const MapZoneDef& z) {
    const char* p = z.backdrop_path;
    const char* pre = "maps/";
    while (*pre != 0) {
        if (*p++ != *pre++) return false;
    }
    const char* id = z.id;
    while (*id != 0) {
        if (*p++ != *id++) return false;
    }
    return StrEq(p, ".bin");
}

constexpr bool WorldValid() {
    int safe = 0, hunt = 0, maps_listed = 0;
    for (const RegionDef& r : kRegionDefs) maps_listed += r.maps;
    if (maps_listed != kHuntMaps) return false;
    for (int i = 0; i < kZones; i++) {
        const MapZoneDef& z = kZoneDefs[i];
        // The separation rule: exactly one of mobs / NPCs, decided by the kind.
        if (z.is_safe_zone != z.allow_npcs || z.is_safe_zone == z.allow_mobs) return false;
        if (CanSpawnMob(z) == CanSpawnNpc(z)) return false;
        if (z.is_safe_zone ? z.npc_roles == 0 : z.npc_roles != 0) return false;
        if (z.min_lvl < 1 || z.min_lvl > z.max_lvl || z.max_lvl > kMaxLevel) return false;
        if (!PathMatchesId(z)) return false;
        for (int j = i + 1; j < kZones; j++) {
            if (StrEq(z.id, kZoneDefs[j].id)) return false;
        }
        if (z.is_safe_zone) {
            safe++;
        } else {
            hunt++;
            const RegionDef* r = Region(z.region_id);
            if (r == nullptr || z.min_lvl < r->min_lvl || z.max_lvl > r->max_lvl) return false;
        }
    }
    if (safe != 1 + kCamps || hunt != kHuntMaps) return false;
    if (Hub().region_id != 0 || Hub().npc_roles != kHubRoles) return false;
    for (int r = 1; r <= kRegions; r++) {
        const MapZoneDef* c = CampOf(r);
        if (c->region_id != r || !c->is_safe_zone || c->npc_roles != kCampRoles) return false;
        for (int n = 1; n <= kRegionDefs[r - 1].maps; n++) {
            const MapZoneDef* m = HuntMap(r, n);
            if (m == nullptr || m->region_id != r || m->is_safe_zone) return false;
        }
    }
    return true;
}

}  // namespace detail

static_assert(detail::WorldValid(), "RPG v2 world table breaks the safe-zone / hunting-ground contract");

}  // namespace rpg::v2

#endif  // CYBERDECK_RPG_WORLD_DEFS_H

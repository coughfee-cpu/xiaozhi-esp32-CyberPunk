#ifndef CYBERDECK_RPG_ASSET_PATHS_H
#define CYBERDECK_RPG_ASSET_PATHS_H

#include <cstddef>
#include <cstdio>

// RPG v2 microSD layout (PR A, pure, host-tested; docs/RPG_V2_ASSET_SPEC.md):
//
//   /sdcard/rpg_assets/
//     mobs/   RPGS v1 mob sprites
//     npcs/   RPGS v1 NPC sprites
//     items/  RPGS v1 weapons w_van_001..100, w_str_, w_cip_, w_gho_ and
//             consumables c_001..100 (+ optional loot_manifest.json)
//     maps/   640 x 150 RGB565 backdrops: map_<region>_<n>.bin (23 hunting
//             maps), hub_city.bin, camp_<region>.bin (safe zones)
//     ui/     reserved for later PRs
//
// Everything here is optional: a missing file is a normal result and the UI
// falls back to procedural art / a solid backdrop.
namespace rpg::v2 {

constexpr const char* kAssetRoot = "/sdcard/rpg_assets";
constexpr const char* kDirMobs = "mobs";
constexpr const char* kDirNpcs = "npcs";
constexpr const char* kDirItems = "items";
constexpr const char* kDirMaps = "maps";
constexpr const char* kDirUi = "ui";
constexpr const char* kLootManifest = "items/loot_manifest.json";

// Longest path the contract produces ("/sdcard/rpg_assets/items/w_van_100.bin"
// is 39 bytes); buffers of kPathMax always fit.
constexpr size_t kPathMax = 64;

// "<root>/<rel>" into buf. False (buf emptied) on null / truncation.
inline bool AssetPath(char* buf, size_t cap, const char* rel) {
    if (buf == nullptr || cap == 0) return false;
    buf[0] = 0;
    if (rel == nullptr || rel[0] == 0 || rel[0] == '/') return false;
    const int n = snprintf(buf, cap, "%s/%s", kAssetRoot, rel);
    if (n < 0 || static_cast<size_t>(n) >= cap) {
        buf[0] = 0;
        return false;
    }
    return true;
}

}  // namespace rpg::v2

#endif  // CYBERDECK_RPG_ASSET_PATHS_H

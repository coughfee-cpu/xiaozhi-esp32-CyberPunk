#ifndef CYBERDECK_RPG_INDEX_H
#define CYBERDECK_RPG_INDEX_H

#include <cstddef>
#include <cstdio>

#include "rpg_asset_paths.h"
#include "rpg_data.h"
#include "rpg_loot_types.h"

// RPG v2 SD asset names (PR B, pure, host-tested). Every file is an RPGS v1
// sprite (rpg_sprite_bin.h) under /sdcard/rpg_assets/, optional: a missing or
// corrupt one means procedural art. No index.txt since PR B: the names below
// are the whole contract (docs/RPG_V2_ASSET_SPEC.md).
//
//   hero/h_novice.bin                Novice (job_tier 0); falls back to
//                                    h_van_0 / h_str_0 / h_cip_0 / h_gho_0
//   hero/h_<van|str|cip|gho>_<1..3>.bin   the class chains' tiers
//   items/w_<cls>_<001..100>.bin, items/c_<001..100>.bin  (rpg_loot_types.h)
//   mobs/mob_<region>_<n>.bin        kMobTable[region - 1][n - 1]
//   npcs/npc_<key>.bin               kNpcRoleTable keys
// A hero sprite is one frame, or a horizontal strip of square frames (w = k x h):
// frame 0 idle, 1.. walk cycle.
namespace rpg::index {

constexpr int kMaxHeroCandidates = 5;
inline constexpr const char* kNoviceFallbacks[4] = {"h_van_0", "h_str_0", "h_cip_0", "h_gho_0"};

// The n-th file to try for a (class, tier) hero (n = 0 primary). False when
// there is no n-th candidate (buf emptied). A Novice / tier 0 always uses the
// Novice chain, whatever class byte the save holds.
inline bool HeroCandidate(PlayerClass cls, int tier, int n, char* buf, size_t cap) {
    if (buf == nullptr || cap == 0) return false;
    buf[0] = 0;
    char rel[32];
    if (tier <= 0 || cls == PlayerClass::kNovice) {
        if (n == 0) {
            snprintf(rel, sizeof(rel), "hero/h_novice.bin");
        } else if (n >= 1 && n <= 4) {
            snprintf(rel, sizeof(rel), "hero/%s.bin", kNoviceFallbacks[n - 1]);
        } else {
            return false;
        }
    } else {
        if (n != 0 || tier > 3) return false;
        snprintf(rel, sizeof(rel), "hero/h_%s_%d.bin", ClassOf(cls).key, tier);
    }
    return v2::AssetPath(buf, cap, rel);
}
inline bool HeroSpritePath(PlayerClass cls, int tier, char* buf, size_t cap) {
    return HeroCandidate(cls, tier, 0, buf, cap);
}

inline bool MobSpritePath(int region, int n, char* buf, size_t cap) {
    if (buf != nullptr && cap != 0) buf[0] = 0;
    if (region < 1 || region > v2::kRegions || n < 1 || n > kMobsPerRegion) return false;
    char rel[24];
    snprintf(rel, sizeof(rel), "mobs/mob_%d_%d.bin", region, n);
    return v2::AssetPath(buf, cap, rel);
}

inline bool NpcSpritePath(int role_index, char* buf, size_t cap) {
    if (buf != nullptr && cap != 0) buf[0] = 0;
    if (role_index < 0 || role_index >= kNpcRoles) return false;
    char rel[32];
    snprintf(rel, sizeof(rel), "npcs/npc_%s.bin", kNpcRoleTable[role_index].key);
    return v2::AssetPath(buf, cap, rel);
}

// Square frames of a strip (1 for a single frame or an odd shape).
constexpr int FramesOf(int w, int h) { return h > 0 && w >= h && w % h == 0 ? w / h : 1; }

}  // namespace rpg::index

#endif  // CYBERDECK_RPG_INDEX_H

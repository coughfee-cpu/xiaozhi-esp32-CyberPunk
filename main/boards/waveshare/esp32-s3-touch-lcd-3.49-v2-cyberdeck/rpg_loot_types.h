#ifndef CYBERDECK_RPG_LOOT_TYPES_H
#define CYBERDECK_RPG_LOOT_TYPES_H

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "rpg_asset_paths.h"

// RPG v2 loot contract (PR A, pure, host-tested; docs/RPG_V2_ASSET_SPEC.md).
// 4 weapon classes x 100 + 100 consumables, six rarities, per-tier drop weights
// (tier = hunting region 1..6), an injectable RNG, and item id -> SD path.
// Nothing here allocates: paths go into caller buffers.
namespace rpg::v2 {

enum class Rarity : uint8_t { kCommon = 0, kUncommon, kRare, kEpic, kLegendary, kMythic };
constexpr int kRarities = 6;
constexpr const char* kRarityNames[kRarities] = {"Common", "Uncommon", "Rare", "Epic", "Legendary", "Mythic"};

enum class ItemClass : uint8_t { kVanguard = 0, kStriker, kCipher, kGhost, kConsumable };
constexpr int kItemClasses = 5;
constexpr int kWeaponClasses = 4;
constexpr const char* kClassNames[kItemClasses] = {"Vanguard", "Striker", "Cipher", "Ghost", "Consumable"};
constexpr const char* kItemPrefix[kItemClasses] = {"w_van_", "w_str_", "w_cip_", "w_gho_", "c_"};

constexpr int kItemsPerClass = 100;
constexpr int kItemCount = kItemsPerClass * kItemClasses;  // 500

constexpr bool IsWeapon(ItemClass c) { return static_cast<int>(c) < kWeaponClasses; }

struct ItemId {
    ItemClass cls = ItemClass::kConsumable;
    uint8_t num = 0;  // 1..100, 0 = none
};

constexpr bool ItemValid(ItemId id) {
    return static_cast<int>(id.cls) < kItemClasses && id.num >= 1 && id.num <= kItemsPerClass;
}

// Compact save key 0..499 (class * 100 + num - 1), -1 for an invalid id.
constexpr int ItemKey(ItemId id) {
    return ItemValid(id) ? static_cast<int>(id.cls) * kItemsPerClass + id.num - 1 : -1;
}
constexpr ItemId ItemFromKey(int key) {
    return key >= 0 && key < kItemCount
               ? ItemId{static_cast<ItemClass>(key / kItemsPerClass), static_cast<uint8_t>(key % kItemsPerClass + 1)}
               : ItemId{};
}

// Item numbers are banded by rarity, the same in every class, so a file name
// alone says how rare the art is: 001-030 Common ... 097-100 Mythic.
struct NumBand {
    uint8_t first;
    uint8_t last;
};
constexpr NumBand kRarityBands[kRarities] = {{1, 30}, {31, 55}, {56, 75}, {76, 88}, {89, 96}, {97, 100}};

constexpr Rarity RarityOfNum(int num) {
    for (int r = kRarities - 1; r > 0; r--) {
        if (num >= kRarityBands[r].first) return static_cast<Rarity>(r);
    }
    return Rarity::kCommon;
}

// Drop weights per tier (hunting region 1..6), out of kWeightTotal. Higher
// tiers move weight onto the rarer columns; Mythic never drops in tier 1.
constexpr int kTiers = 6;
constexpr int kWeightTotal = 10000;
constexpr uint16_t kRarityWeights[kTiers][kRarities] = {
    {7000, 2400, 500, 90, 10, 0},        // tier 1: Lv 1-15
    {6000, 2800, 900, 250, 45, 5},       // tier 2: Lv 12-30
    {5000, 3000, 1400, 480, 105, 15},    // tier 3: Lv 28-50
    {4000, 3100, 1900, 760, 210, 30},    // tier 4: Lv 48-72
    {3000, 3100, 2400, 1100, 340, 60},   // tier 5: Lv 70-90
    {2200, 2900, 2800, 1500, 480, 120},  // tier 6: Lv 88-120
};

// Share of drops that are consumables (out of kWeightTotal), by tier.
constexpr uint16_t kConsumableShare[kTiers] = {4500, 4200, 4000, 3800, 3600, 3400};

constexpr int ClampTier(int tier) { return tier < 1 ? 1 : (tier > kTiers ? kTiers : tier); }

// roll is any uint32; only roll % kWeightTotal is used (the modulo bias over
// 2^32 is < 3e-6, irrelevant for loot).
constexpr Rarity RarityForRoll(int tier, uint32_t roll) {
    const uint16_t* w = kRarityWeights[ClampTier(tier) - 1];
    uint32_t left = roll % kWeightTotal;
    for (int r = 0; r < kRarities; r++) {
        if (left < w[r]) return static_cast<Rarity>(r);
        left -= w[r];
    }
    return Rarity::kCommon;  // unreachable while every row sums to kWeightTotal
}

// Default RNG (xorshift32); any callable returning uint32_t works.
struct LootRng {
    uint32_t state = 0x9E3779B9u;
    explicit LootRng(uint32_t seed = 0x9E3779B9u) : state(seed != 0 ? seed : 0x9E3779B9u) {}
    uint32_t operator()() {
        uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return x;
    }
};

template <typename Rng>
Rarity RollRarity(int tier, Rng& rng) {
    return RarityForRoll(tier, static_cast<uint32_t>(rng()));
}

// One drop on a tier: consumable or a weapon of weapon_class (a weapon class,
// else kVanguard), rarity from the tier table, number uniform in its band.
template <typename Rng>
ItemId RollDrop(int tier, ItemClass weapon_class, Rng& rng) {
    const int t = ClampTier(tier);
    const bool consumable = static_cast<uint32_t>(rng()) % kWeightTotal < kConsumableShare[t - 1];
    const Rarity r = RollRarity(t, rng);
    const NumBand b = kRarityBands[static_cast<int>(r)];
    const uint32_t span = static_cast<uint32_t>(b.last - b.first + 1);
    ItemId id;
    id.cls = consumable ? ItemClass::kConsumable : (IsWeapon(weapon_class) ? weapon_class : ItemClass::kVanguard);
    id.num = static_cast<uint8_t>(b.first + static_cast<uint32_t>(rng()) % span);
    return id;
}

// "items/w_van_007.bin" (relative) or "/sdcard/rpg_assets/items/..." (full).
// False and an empty buffer on an invalid id or a short buffer.
inline bool ItemRelPath(ItemId id, char* buf, size_t cap) {
    if (buf == nullptr || cap == 0) return false;
    buf[0] = 0;
    if (!ItemValid(id)) return false;
    // Built by hand (no snprintf): fixed shape "items/" + prefix + 3 digits + ".bin".
    const char* prefix = kItemPrefix[static_cast<int>(id.cls)];
    size_t need = 6 + 3 + 4 + 1;
    for (const char* c = prefix; *c != 0; c++) need++;
    if (cap < need) return false;
    size_t n = 0;
    for (const char* c = "items/"; *c != 0; c++) buf[n++] = *c;
    for (const char* c = prefix; *c != 0; c++) buf[n++] = *c;
    buf[n++] = static_cast<char>('0' + id.num / 100);
    buf[n++] = static_cast<char>('0' + id.num / 10 % 10);
    buf[n++] = static_cast<char>('0' + id.num % 10);
    for (const char* c = ".bin"; *c != 0; c++) buf[n++] = *c;
    buf[n] = 0;
    return true;
}

inline bool ItemPath(ItemId id, char* buf, size_t cap) {
    if (buf != nullptr && cap != 0) buf[0] = 0;
    char rel[32];
    return ItemRelPath(id, rel, sizeof(rel)) && AssetPath(buf, cap, rel);
}

// ---------------------------------------------------------- compile checks

namespace detail {

constexpr bool LootValid() {
    // Bands tile 1..100 in rarity order.
    if (kRarityBands[0].first != 1 || kRarityBands[kRarities - 1].last != kItemsPerClass) return false;
    for (int r = 0; r < kRarities; r++) {
        if (kRarityBands[r].first > kRarityBands[r].last) return false;
        if (r > 0 && kRarityBands[r].first != kRarityBands[r - 1].last + 1) return false;
    }
    // Every row sums to kWeightTotal; the Rare-or-better share never falls as
    // the tier rises, and Common never rises.
    int prev_rare = -1, prev_common = kWeightTotal + 1;
    for (int t = 0; t < kTiers; t++) {
        int sum = 0, rare = 0;
        for (int r = 0; r < kRarities; r++) {
            sum += kRarityWeights[t][r];
            if (r >= static_cast<int>(Rarity::kRare)) rare += kRarityWeights[t][r];
        }
        if (sum != kWeightTotal || rare < prev_rare || kRarityWeights[t][0] > prev_common) return false;
        if (kConsumableShare[t] > kWeightTotal) return false;
        prev_rare = rare;
        prev_common = kRarityWeights[t][0];
    }
    return true;
}

}  // namespace detail

static_assert(detail::LootValid(), "RPG v2 loot tables break the rarity contract");
static_assert(kItemCount == 500, "400 weapons + 100 consumables");

}  // namespace rpg::v2

#endif  // CYBERDECK_RPG_LOOT_TYPES_H

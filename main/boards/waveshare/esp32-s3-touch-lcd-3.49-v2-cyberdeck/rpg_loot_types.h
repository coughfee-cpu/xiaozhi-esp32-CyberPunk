#ifndef CYBERDECK_RPG_LOOT_TYPES_H
#define CYBERDECK_RPG_LOOT_TYPES_H

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "rpg_asset_paths.h"

// RPG v2 loot contract (PR A, pure, host-tested; docs/RPG_V2_ASSET_SPEC.md).
// 4 weapon classes x 100 + 100 consumables, six rarities, per-tier drop weights
// (audit balance: separate weapon / consumable tables + a drop-kind split)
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

// Audit balance (post PR B). A kill drops with kDropPct (rpg_data.h); a drop
// is a consumable, scrap or a weapon by kDropSplit; weapons and consumables
// then roll a rarity from their own per-tier table (tier = hunting region
// 1..6), out of kWeightTotal. Legendary weapons start at tier 3 and Mythic at
// tier 4; consumables stop at Epic below tier 4.
constexpr int kTiers = 6;
constexpr int kWeightTotal = 10000;
constexpr uint16_t kWeaponWeights[kTiers][kRarities] = {
    {8400, 1450, 140, 10, 0, 0},         // tier 1: Lv 1-15
    {7600, 2000, 350, 50, 0, 0},         // tier 2: Lv 12-30
    {6800, 2400, 650, 140, 10, 0},       // tier 3: Lv 28-50
    {6000, 2700, 1000, 270, 28, 2},      // tier 4: Lv 48-72
    {5200, 3000, 1350, 380, 60, 10},     // tier 5: Lv 70-90
    {4500, 3100, 1700, 560, 115, 25},    // tier 6: Lv 88-120
};
constexpr uint16_t kConsumableWeights[kTiers][kRarities] = {
    {6000, 3000, 800, 200, 0, 0},
    {6000, 3000, 800, 200, 0, 0},
    {6000, 3000, 800, 200, 0, 0},
    {5000, 3200, 1300, 400, 90, 10},
    {4500, 3300, 1500, 530, 150, 20},
    {4000, 3300, 1800, 650, 220, 30},
};

enum class DropKind : uint8_t { kConsumable = 0, kScrap, kWeapon };
constexpr int kDropKinds = 3;
constexpr uint16_t kDropSplit[kDropKinds] = {5500, 2000, 2500};  // of the drops, out of kWeightTotal

constexpr int ClampTier(int tier) { return tier < 1 ? 1 : (tier > kTiers ? kTiers : tier); }

// roll is any uint32; only roll % kWeightTotal is used (the modulo bias over
// 2^32 is < 3e-6, irrelevant for loot).
constexpr Rarity RarityFromRow(const uint16_t* w, uint32_t roll) {
    uint32_t left = roll % kWeightTotal;
    for (int r = 0; r < kRarities; r++) {
        if (left < w[r]) return static_cast<Rarity>(r);
        left -= w[r];
    }
    return Rarity::kCommon;  // unreachable while every row sums to kWeightTotal
}
constexpr Rarity WeaponRarityForRoll(int tier, uint32_t roll) {
    return RarityFromRow(kWeaponWeights[ClampTier(tier) - 1], roll);
}
constexpr Rarity ConsumableRarityForRoll(int tier, uint32_t roll) {
    return RarityFromRow(kConsumableWeights[ClampTier(tier) - 1], roll);
}
constexpr DropKind DropKindForRoll(uint32_t roll) {
    uint32_t left = roll % kWeightTotal;
    for (int k = 0; k < kDropKinds; k++) {
        if (left < kDropSplit[k]) return static_cast<DropKind>(k);
        left -= kDropSplit[k];
    }
    return DropKind::kConsumable;
}

// Consumables stack: one canonical number per rarity and HP / MP type (the
// first number of the band that restores HP, resp. MP: numbers divisible by
// 3 restore MP). Any consumable key maps onto it, so c_002 and c_004 are the
// same Common HP item. 12 items in all.
constexpr int ConsumableNum(Rarity r, bool mp) {
    const NumBand b = kRarityBands[static_cast<int>(r)];
    for (int n = b.first; n <= b.last; n++) {
        if ((n % 3 == 0) == mp) return n;
    }
    return b.first;
}
constexpr ItemId CanonicalItem(ItemId id) {
    if (id.cls != ItemClass::kConsumable || !ItemValid(id)) return id;
    ItemId c = id;
    c.num = static_cast<uint8_t>(ConsumableNum(RarityOfNum(id.num), id.num % 3 == 0));
    return c;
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

// A weapon of weapon_class (a weapon class, else kVanguard): rarity from the
// tier's weapon table, number uniform inside its band.
template <typename Rng>
ItemId RollWeapon(int tier, ItemClass weapon_class, Rng& rng) {
    const Rarity r = WeaponRarityForRoll(tier, static_cast<uint32_t>(rng()));
    const NumBand b = kRarityBands[static_cast<int>(r)];
    const uint32_t span = static_cast<uint32_t>(b.last - b.first + 1);
    ItemId id;
    id.cls = IsWeapon(weapon_class) ? weapon_class : ItemClass::kVanguard;
    id.num = static_cast<uint8_t>(b.first + static_cast<uint32_t>(rng()) % span);
    return id;
}
// A canonical consumable: rarity from the tier's consumable table, MP 1 in 3.
template <typename Rng>
ItemId RollConsumable(int tier, Rng& rng) {
    const Rarity r = ConsumableRarityForRoll(tier, static_cast<uint32_t>(rng()));
    ItemId id;
    id.cls = ItemClass::kConsumable;
    id.num = static_cast<uint8_t>(ConsumableNum(r, static_cast<uint32_t>(rng()) % 3 == 0));
    return id;
}
// What a drop is (the kill already passed kDropPct); `id` only for items.
struct KillDrop {
    DropKind kind = DropKind::kConsumable;
    ItemId id;
};
template <typename Rng>
KillDrop RollKillDrop(int tier, ItemClass weapon_class, Rng& rng) {
    KillDrop d;
    d.kind = DropKindForRoll(static_cast<uint32_t>(rng()));
    if (d.kind == DropKind::kWeapon) {
        d.id = RollWeapon(tier, weapon_class, rng);
    } else if (d.kind == DropKind::kConsumable) {
        d.id = RollConsumable(tier, rng);
    }
    return d;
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

constexpr bool TableValid(const uint16_t (&table)[kTiers][kRarities]) {
    int prev_rare = -1, prev_common = kWeightTotal + 1;
    for (int t = 0; t < kTiers; t++) {
        int sum = 0, rare = 0;
        for (int r = 0; r < kRarities; r++) {
            sum += table[t][r];
            if (r >= static_cast<int>(Rarity::kRare)) rare += table[t][r];
        }
        if (sum != kWeightTotal || rare < prev_rare || table[t][0] > prev_common) return false;
        prev_rare = rare;
        prev_common = table[t][0];
    }
    return true;
}

constexpr bool LootValid() {
    // Bands tile 1..100 in rarity order.
    if (kRarityBands[0].first != 1 || kRarityBands[kRarities - 1].last != kItemsPerClass) return false;
    for (int r = 0; r < kRarities; r++) {
        if (kRarityBands[r].first > kRarityBands[r].last) return false;
        if (r > 0 && kRarityBands[r].first != kRarityBands[r - 1].last + 1) return false;
    }
    // Every row sums to kWeightTotal; the Rare-or-better share never falls as
    // the tier rises, and Common never rises (weapons and consumables).
    if (!TableValid(kWeaponWeights) || !TableValid(kConsumableWeights)) return false;
    // Gates: Legendary weapons from tier 3, Mythic from tier 4; consumables
    // stop at Epic below tier 4.
    for (int t = 0; t < kTiers; t++) {
        if (t < 2 && kWeaponWeights[t][static_cast<int>(Rarity::kLegendary)] != 0) return false;
        if (t < 3 && kWeaponWeights[t][static_cast<int>(Rarity::kMythic)] != 0) return false;
        if (t < 3 && (kConsumableWeights[t][static_cast<int>(Rarity::kLegendary)] != 0 ||
                      kConsumableWeights[t][static_cast<int>(Rarity::kMythic)] != 0)) {
            return false;
        }
    }
    int split = 0;
    for (int k = 0; k < kDropKinds; k++) split += kDropSplit[k];
    if (split != kWeightTotal) return false;
    // Canonical consumables: inside their band, the right HP / MP type.
    for (int r = 0; r < kRarities; r++) {
        for (int mp = 0; mp < 2; mp++) {
            const int n = ConsumableNum(static_cast<Rarity>(r), mp != 0);
            if (RarityOfNum(n) != static_cast<Rarity>(r) || (n % 3 == 0) != (mp != 0)) return false;
        }
    }
    return true;
}

}  // namespace detail

static_assert(detail::LootValid(), "RPG v2 loot tables break the rarity contract");
static_assert(kItemCount == 500, "400 weapons + 100 consumables");

}  // namespace rpg::v2

#endif  // CYBERDECK_RPG_LOOT_TYPES_H

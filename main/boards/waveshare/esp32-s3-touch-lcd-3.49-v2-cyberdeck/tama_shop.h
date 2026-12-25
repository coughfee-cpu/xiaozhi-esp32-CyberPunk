#ifndef CYBERDECK_TAMA_SHOP_H
#define CYBERDECK_TAMA_SHOP_H

#include <cstddef>
#include <cstdint>

#include "tama_data.h"
#include "tama_season.h"

// Grouped SHOP with a daily rotation (PR #37). Pure, host-tested.
//   - 5 categories: BG (rooms), FOOD (meals), SNACK, SUPP (supplements),
//     ACC (wearables + accessories)
//   - at most kShelfSize items per category per day, picked by a seeded
//     shuffle of the day number: the stock changes daily with no NVS write.
//     Without a clock the seed is the pet's age in days (still daily, still
//     deterministic).
//   - rooms and wearables are permanent: owned ones leave the shelf (they stay
//     in the OWNED view). Festival rooms / accessories are seasonal: they are
//     only sold during their festival, always in slot 0 (featured, SEASON
//     badge), shown even when already owned.
namespace tama::shop {

enum class Category : uint8_t { kBg = 0, kFood, kSnack, kSupp, kAcc, kCount };
constexpr int kCategories = static_cast<int>(Category::kCount);
constexpr int kShelfSize = 5;

const char* CategoryName(Category c);  // "BG", "FOOD", "SNACK", "SUPP", "ACC"

struct Owned {
    uint16_t bg = 1;    // bit per room id (0..kRooms-1)
    uint32_t wear = 0;  // bit per original wearable (0..kWearables-1)
    uint16_t acc = 0;   // bit per accessory (item - kWearables)
};

struct Shelf {
    int count = 0;
    int item[kShelfSize] = {};  // ids in the category's own numbering
    int featured = -1;          // the seasonal item (always item[0]), -1 none
};

// Seed day: the local date's day number when the clock is known, else the
// pet's age in days offset into another range.
int32_t SeedDay(int32_t yyyymmdd, uint32_t age_min);

// Today's shelf for `c`.
Shelf ShelfFor(Category c, int32_t seed_day, season::Festival fest, const Owned& owned);

// Whether a room / ACC item is owned.
bool OwnsRoom(const Owned& o, int room);
bool OwnsAcc(const Owned& o, int item);

// "Neon Visor", "Santa Hat", ...
void AccItemName(int item, char* out, size_t size);

// ---- icon shop (PR #38): every item is shown as its own art, no name.
// Grid rows hold kGridCols slots (the shelf is one row; OWNED wraps).
constexpr int kGridCols = kShelfSize;
enum class IconKind : uint8_t { kNone = 0, kFood, kWear, kAcc, kRoom };
struct ItemIcon {
    IconKind kind = IconKind::kNone;
    int index = -1;  // kFood: food icon 0..kFoodIcons-1; kWear: 0..kWearables-1;
                     // kAcc: accessory 0..kAccessories-1; kRoom: room 0..kRooms-1
};
// The art for item `id` of `c` (foods / supplements reuse the 20 x 20 food
// icons, ACC the wearable / accessory art, BG a room thumbnail). kNone for an
// id out of range.
ItemIcon ItemIconOf(Category c, int id);
// Number of ids in `c` (rooms, meals, snacks, supplements, ACC items).
int ItemCount(Category c);
// The action button's verb: shop BUY; owned SET / EAT / EAT / USE / EQUIP.
const char* ActionVerb(Category c, bool shop);

}  // namespace tama::shop

#endif  // CYBERDECK_TAMA_SHOP_H

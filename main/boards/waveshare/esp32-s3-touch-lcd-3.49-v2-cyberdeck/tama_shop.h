#ifndef CYBERDECK_TAMA_SHOP_H
#define CYBERDECK_TAMA_SHOP_H

#include <cstddef>
#include <cstdint>

#include "tama_data.h"
#include "tama_season.h"

// Grouped SHOP with a daily rotation (PR #37). Pure, host-tested.
//   - 5 categories: BG (rooms), FOOD (meals), SNACK, SUPP (supplements),
//     FURN (house furniture, PR #42; was ACC: wearables + head accessories)
//   - at most kShelfSize items per category per day, picked by a seeded
//     shuffle of the day number: the stock changes daily with no NVS write.
//     Without a clock the seed is the pet's age in days (still daily, still
//     deterministic).
//   - rooms and furniture are permanent: owned ones never appear in the SHOP
//     (PR #40: they live under HOME > BG / FURN), so a purchase frees its slot
//     for another unowned item. Festival rooms / furniture are seasonal:
//     they are only sold during their festival, in slot 0 (featured, SEASON
//     badge), until bought. A category with everything owned is empty.
//   - consumables (FOOD / SNACK / SUPP) always restock: FEED (PR #40) lists
//     the free basics and every stocked item (count > 0) by category.
namespace tama::shop {

enum class Category : uint8_t { kBg = 0, kFood, kSnack, kSupp, kFurn, kCount };
constexpr int kCategories = static_cast<int>(Category::kCount);
constexpr int kShelfSize = 5;

const char* CategoryName(Category c);  // "BG", "FOOD", "SNACK", "SUPP", "FURN"

struct Owned {
    uint16_t bg = 1;    // bit per room id (0..kRooms-1)
    uint16_t furn = 0;  // bit per furniture piece (0..kFurniture-1; the save's acc_owned)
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

// Whether a room / furniture piece is owned.
bool OwnsRoom(const Owned& o, int room);
bool OwnsFurn(const Owned& o, int piece);

// ---- icon shop (PR #38): every item is shown as its own art, no name.
// Grid rows hold kGridCols slots (the shelf is one row; FEED / HOME wrap).
constexpr int kGridCols = kShelfSize;
enum class IconKind : uint8_t { kNone = 0, kFood, kFurn, kRoom };
struct ItemIcon {
    IconKind kind = IconKind::kNone;
    int index = -1;  // kFood: food icon 0..kFoodIcons-1; kFurn: piece 0..kFurniture-1;
                     // kRoom: room 0..kRooms-1
};
// The art for item `id` of `c` (foods / supplements reuse the 20 x 20 food
// icons, FURN the furniture art (never a head), BG a room thumbnail). kNone
// for an id out of range.
ItemIcon ItemIconOf(Category c, int id);
// Number of ids in `c` (rooms, meals, snacks, supplements, furniture pieces).
int ItemCount(Category c);
// The action button's verb: shop BUY; owned SET / EAT / EAT / USE / PLACE.
const char* ActionVerb(Category c, bool shop);

// ---- FEED and HOME (PR #40): what the player owns, never what is for sale.
// FEED: 3 tabs FOOD / SNACK / SUPP (the SHOP's consumable categories, same
// icons). HOME: BG / FURN (owned permanent gear) + the ANYA CARE tab.
constexpr int kFeedTabs = 3;
constexpr Category kFeedTab[kFeedTabs] = {Category::kFood, Category::kSnack, Category::kSupp};
enum class HomeTab : uint8_t { kBg = 0, kFurn, kCare, kCount };
constexpr int kHomeTabs = static_cast<int>(HomeTab::kCount);
constexpr int kHomeAuto = -2;  // HOME > BG: the AUTO (seasonal) tile
constexpr int kHomeNone = -1;  // HOME > FURN: the NONE (empty room) tile
// Stock per consumable id (meal / snack / supplement counts from the save).
struct Stock {
    int meal[kMeals] = {};
    int snack[kAllSnacks] = {};
    int supp[kSupps] = {};
};
bool IsConsumable(Category c);
// A free basic (price 0): unlimited, always fed, never sold.
bool FreeItem(Category c, int id);
// FEED tiles for `c` (FOOD / SNACK / SUPP; others give 0): the free basics,
// then every item with a count > 0, in id order. Returns the count written.
int FeedItems(Category c, const Stock& stock, int* out, int max);
// HOME tiles: BG = kHomeAuto + every owned room; FURN = kHomeNone + every
// owned piece; anything else 0.
int HomeItems(HomeTab t, const Owned& owned, int* out, int max);
// The grid category of a HOME tab (kCare has none: kCount).
Category HomeCategory(HomeTab t);

}  // namespace tama::shop

#endif  // CYBERDECK_TAMA_SHOP_H

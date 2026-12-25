#include "tama_shop.h"

#include <cstdio>

namespace tama::shop {

namespace {

constexpr int kMaxCandidates = kAccItems;  // the largest category

uint32_t Mix(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

}  // namespace

const char* CategoryName(Category c) {
    switch (c) {
        case Category::kBg: return "BG";
        case Category::kFood: return "FOOD";
        case Category::kSnack: return "SNACK";
        case Category::kSupp: return "SUPP";
        case Category::kAcc: return "ACC";
        default: return "?";
    }
}

int32_t SeedDay(int32_t yyyymmdd, uint32_t age_min) {
    int32_t day = 0;
    if (season::DayNumber(yyyymmdd, day)) {
        return day;
    }
    return 1000000 + static_cast<int32_t>(age_min / 1440);
}

bool OwnsRoom(const Owned& o, int room) { return room >= 0 && room < kRooms && ((o.bg >> room) & 1u); }

bool OwnsAcc(const Owned& o, int item) {
    if (item >= 0 && item < kWearables) return (o.wear >> item) & 1u;
    if (IsAccessory(item)) return (o.acc >> (item - kWearables)) & 1u;
    return false;
}

void AccItemName(int item, char* out, size_t size) {
    if (IsAccessory(item)) {
        snprintf(out, size, "%s", kAccTable[item - kWearables].name);
    } else if (item >= 0 && item < kWearables) {
        snprintf(out, size, "%s %s", kWearColorNames[item % 3], kWearKindNames[item / 3]);
    } else {
        snprintf(out, size, "?");
    }
}

Shelf ShelfFor(Category c, int32_t seed_day, season::Festival fest, const Owned& owned) {
    Shelf shelf;
    const int f = static_cast<int>(fest);
    int cand[kMaxCandidates];
    int n = 0;
    switch (c) {
        case Category::kBg:
            shelf.featured = FestivalRoom(f);
            for (int r = 1; r < kBackgrounds; r++) {  // room 0 is free; festival rooms only in season
                if (!OwnsRoom(owned, r)) cand[n++] = r;
            }
            break;
        case Category::kFood:
            for (int m = 1; m < kMeals; m++) cand[n++] = m;  // Cyber-Ration is free
            break;
        case Category::kSnack:
            for (int s = 0; s < kAllSnacks; s++) cand[n++] = s;
            break;
        case Category::kSupp:
            for (int s = 0; s < kSupps; s++) cand[n++] = s;
            break;
        case Category::kAcc:
            shelf.featured = FestivalAccessory(f);
            for (int i = 0; i < kAccItems; i++) {
                if (IsAccessory(i) && kAccTable[i - kWearables].festival != 0) continue;  // seasonal only
                if (!OwnsAcc(owned, i)) cand[n++] = i;
            }
            break;
        default:
            return shelf;
    }
    if (shelf.featured >= 0 &&
        (c == Category::kBg ? OwnsRoom(owned, shelf.featured) : OwnsAcc(owned, shelf.featured))) {
        shelf.featured = -1;  // bought: it lives under HOME now (PR #40)
    }
    if (shelf.featured >= 0) {
        shelf.item[shelf.count++] = shelf.featured;
    }
    // Partial Fisher-Yates, seeded by (day, category): the first picks.
    uint32_t x = Mix(static_cast<uint32_t>(seed_day) * 2654435761u ^ (static_cast<uint32_t>(c) + 1) * 0x9E3779B9u);
    for (int i = 0; i < n && shelf.count < kShelfSize; i++) {
        x = Mix(x + 0x6D2B79F5u);
        const int j = i + static_cast<int>(x % static_cast<uint32_t>(n - i));
        const int t = cand[i];
        cand[i] = cand[j];
        cand[j] = t;
        shelf.item[shelf.count++] = cand[i];
    }
    return shelf;
}

ItemIcon ItemIconOf(Category c, int id) {
    ItemIcon ic;
    if (id < 0 || id >= ItemCount(c)) {
        return ic;
    }
    switch (c) {
        case Category::kBg: ic = {IconKind::kRoom, id}; break;
        case Category::kFood: ic = {IconKind::kFood, MealIcon(id)}; break;
        case Category::kSnack: ic = {IconKind::kFood, SnackIcon(id)}; break;
        case Category::kSupp: ic = {IconKind::kFood, kSuppTable[id].icon}; break;
        case Category::kAcc:
            ic = IsAccessory(id) ? ItemIcon{IconKind::kAcc, id - kWearables} : ItemIcon{IconKind::kWear, id};
            break;
        case Category::kCount: break;
    }
    return ic;
}

int ItemCount(Category c) {
    switch (c) {
        case Category::kBg: return kRooms;
        case Category::kFood: return kMeals;
        case Category::kSnack: return kAllSnacks;
        case Category::kSupp: return kSupps;
        case Category::kAcc: return kAccItems;
        case Category::kCount: break;
    }
    return 0;
}

const char* ActionVerb(Category c, bool shop) {
    if (shop) return "BUY";
    switch (c) {
        case Category::kBg: return "SET";
        case Category::kFood:
        case Category::kSnack: return "EAT";
        case Category::kSupp: return "USE";
        default: return "EQUIP";
    }
}

bool IsConsumable(Category c) { return c == Category::kFood || c == Category::kSnack || c == Category::kSupp; }

bool FreeItem(Category c, int id) {
    switch (c) {
        case Category::kFood: return id >= 0 && id < kMeals && MealInfo(id).price == 0;
        case Category::kSnack: return id >= 0 && id < kAllSnacks && SnackInfo(id).price == 0;
        case Category::kSupp: return id >= 0 && id < kSupps && kSuppTable[id].price == 0;
        default: return false;
    }
}

int FeedItems(Category c, const Stock& stock, int* out, int max) {
    if (!IsConsumable(c) || out == nullptr) return 0;
    const int count = ItemCount(c);
    const int* have = c == Category::kFood ? stock.meal : c == Category::kSnack ? stock.snack : stock.supp;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {  // free basics first, then the stocked items
        for (int id = 0; id < count && n < max; id++) {
            const bool free = FreeItem(c, id);
            if (pass == 0 ? free : (!free && have[id] > 0)) out[n++] = id;
        }
    }
    return n;
}

Category HomeCategory(HomeTab t) {
    switch (t) {
        case HomeTab::kBg: return Category::kBg;
        case HomeTab::kAcc: return Category::kAcc;
        default: return Category::kCount;
    }
}

int HomeItems(HomeTab t, const Owned& owned, int* out, int max) {
    if (out == nullptr || max <= 0) return 0;
    int n = 0;
    if (t == HomeTab::kBg) {
        out[n++] = kHomeAuto;
        for (int r = 0; r < kRooms && n < max; r++) {
            if (OwnsRoom(owned, r)) out[n++] = r;
        }
    } else if (t == HomeTab::kAcc) {
        out[n++] = kHomeNone;
        for (int i = 0; i < kAccItems && n < max; i++) {
            if (OwnsAcc(owned, i)) out[n++] = i;
        }
    }
    return n;
}

}  // namespace tama::shop

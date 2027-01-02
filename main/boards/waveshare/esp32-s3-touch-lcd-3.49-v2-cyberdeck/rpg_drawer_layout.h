// PR D.1: fixed geometry of the RPG drawer (640 x 150 view), pure and
// compile-time checked: the GEAR 4 x 3 grid + pager + detail card, the SKILL
// 2 x 2 node page + pager, the tab row and the bottom bar. No ESP-IDF / LVGL.
#ifndef CYBERDECK_RPG_DRAWER_LAYOUT_H
#define CYBERDECK_RPG_DRAWER_LAYOUT_H

#include <cstddef>
#include <cstdint>

#include "rpg_controls.h"
#include "rpg_loot_types.h"
#include "rpg_save.h"

namespace rpg::drawer {

using controls::Rect;

constexpr int kViewW = controls::kViewW, kViewH = controls::kViewH;
// Rows: tabs (y 2, 30 tall), content (y 34..115), bottom bar (y 118, 30 tall).
constexpr int kTabY = 2, kTabH = 30;
constexpr int kListY = 34, kListH = 82;
constexpr int kBarY = 118, kBarH = 30;

// ---- GEAR: a 4 x 3 grid of 36 px slots on a page; pager; detail card --------
constexpr int kGearCols = 4, kGearRows = 3, kGearPerPage = kGearCols * kGearRows;
constexpr int kSlot = 36, kSlotGap = 2;
constexpr int kGridPad = 2;
constexpr Rect kGridFrame{4, kListY, int16_t(kGridPad * 2 + kGearCols * kSlot + (kGearCols - 1) * kSlotGap),
                          int16_t(kGridPad * 2 + kGearRows * kSlot + (kGearRows - 1) * kSlotGap)};
constexpr Rect GearSlot(int i) {
    const int c = i % kGearCols, r = i / kGearCols;
    return Rect{int16_t(kGridFrame.x + kGridPad + c * (kSlot + kSlotGap)),
                int16_t(kGridFrame.y + kGridPad + r * (kSlot + kSlotGap)), kSlot, kSlot};
}
constexpr Rect kGearPager{int16_t(kGridFrame.x + kGridFrame.w + 2), kListY, 44, kGridFrame.h};
constexpr int kCardX = kGearPager.x + kGearPager.w + 4;
constexpr Rect kGearCard{int16_t(kCardX), kListY, int16_t(kViewW - 4 - kCardX), kListH};
constexpr Rect kGearBig{int16_t(kGearCard.x + 12), int16_t(kGearCard.y + (kListH - 48) / 2), 48, 48};  // 2x sprite
// Bottom bar under the card: primary (EQUIP / USE / UNEQUIP), GIVE ANYA, SALVAGE.
constexpr Rect kGearGo{int16_t(kCardX), kBarY, 200, kBarH};
constexpr Rect kGearGive{int16_t(kCardX + 202), kBarY, 110, kBarH};
constexpr Rect kGearSalvage{int16_t(kCardX + 314), kBarY, int16_t(kViewW - 4 - (kCardX + 314)), kBarH};

constexpr int GearPages(int items) { return items <= kGearPerPage ? 1 : (items + kGearPerPage - 1) / kGearPerPage; }
constexpr int ClampPage(int page, int pages) { return pages <= 0 ? 0 : page < 0 ? 0 : page >= pages ? pages - 1 : page; }
constexpr int NextPage(int page, int pages) { return pages <= 1 ? 0 : (ClampPage(page, pages) + 1) % pages; }

// The bag in display order: rarity descending, then slot order (the save's
// bag itself stays unsorted). Returns the item count; out[0..count) = slots.
inline int SortBag(const SaveData& s, int* out) {
    int n = 0;
    for (int r = v2::kRarities - 1; r >= 0; r--) {
        for (int i = 0; i < kInvSlots; i++) {
            const uint16_t key = s.inv[i].key;
            if (key == kNoItem) continue;
            if (static_cast<int>(v2::RarityOfNum(v2::ItemFromKey(key).num)) == r) out[n++] = i;
        }
    }
    return n;
}

// ---- SKILL: 4 node cells (2 x 2) per page + a tall pager --------------------
constexpr int kSkillPerPage = 4;
constexpr Rect kSkillPager{int16_t(kViewW - 4 - 48), kListY, 48, kListH};
constexpr int kSkillCellW = (kSkillPager.x - 2 - 4 - 2) / 2, kSkillCellH = (kListH - 2) / 2;
constexpr Rect SkillCell(int i) {
    const int c = i % 2, r = i / 2;
    return Rect{int16_t(4 + c * (kSkillCellW + 2)), int16_t(kListY + r * (kSkillCellH + 2)), int16_t(kSkillCellW),
                int16_t(kSkillCellH)};
}
constexpr int SkillPages(int nodes) { return nodes <= 0 ? 1 : (nodes + kSkillPerPage - 1) / kSkillPerPage; }
constexpr int kSkillFrame = 34;  // fr_* kit frame drawn at the cell's left
constexpr Rect kSkillLearn{4, kBarY, 252, kBarH};
constexpr Rect kSkillBind{260, kBarY, 200, kBarH};
constexpr Rect kSkillReset{464, kBarY, int16_t(kViewW - 4 - 464), kBarH};

// ---- QUEST: the selected quest's fixed detail strip (reward icons) -----------
constexpr Rect kQuestDetail{4, int16_t(kListY + 54), int16_t(kViewW - 8), int16_t(kListH - 54)};

namespace detail {
constexpr bool Inside(const Rect& r) { return r.x >= 0 && r.y >= 0 && r.x + r.w <= kViewW && r.y + r.h <= kViewH; }
constexpr bool Apart(const Rect& a, const Rect& b) {
    return a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y;
}
constexpr bool LayoutValid() {
    for (int i = 0; i < kGearPerPage; i++) {
        const Rect s = GearSlot(i);
        if (!Inside(s) || s.x + s.w > kGridFrame.x + kGridFrame.w || s.y + s.h > kGridFrame.y + kGridFrame.h) return false;
        for (int j = i + 1; j < kGearPerPage; j++)
            if (!Apart(s, GearSlot(j))) return false;
    }
    if (!Inside(kGridFrame) || !Inside(kGearPager) || !Inside(kGearCard) || !Inside(kGearGo) || !Inside(kGearGive) ||
        !Inside(kGearSalvage))
        return false;
    if (!Apart(kGridFrame, kGearPager) || !Apart(kGearPager, kGearCard) || !Apart(kGearGo, kGearGive) ||
        !Apart(kGearGive, kGearSalvage) || !Apart(kGearCard, kGearGo))
        return false;
    for (int i = 0; i < kSkillPerPage; i++) {
        const Rect c = SkillCell(i);
        if (!Inside(c) || c.y + c.h > kListY + kListH || !Apart(c, kSkillPager)) return false;
        if (c.w < 200 || c.h < 40) return false;  // two text lines + the 34 px kit frame
        for (int j = i + 1; j < kSkillPerPage; j++)
            if (!Apart(c, SkillCell(j))) return false;
    }
    return Inside(kSkillPager) && Apart(kSkillLearn, kSkillBind) && Apart(kSkillBind, kSkillReset) &&
           Inside(kSkillReset) && kSkillPager.w >= 44 && kGearPager.w >= 44 && Inside(kQuestDetail);
}
}  // namespace detail
static_assert(detail::LayoutValid(), "drawer layout: inside the view, no overlaps, no clipped rows");
static_assert(kSkillCellH >= kSkillFrame + 6, "a skill cell holds its kit frame");

// D.2: what the drawer shows, as one number. Tick rebuilds the widgets only
// when it changes: a tap that changes nothing (the open tab again, a refused
// action, a one-page pager) no longer clears and recreates ~50 objects.
// view = the page's own state (tab, pages, selections); live = engine values
// the drawer prints that aren't in the save (HP, MP, wallet, level ...);
// save = the rpg::SaveData bytes (bag, stats, quests, skills, zone).
struct DrawerView {
    int tab = 0, gear_page = 0, sel = -1, skill_page = 0, skill_sel = -1;
    int class_sel = 0, quest_sel = -1, quest_role = -1;
};
constexpr uint32_t kSigSeed = 2166136261u;
constexpr uint32_t SigMix(uint32_t h, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        h ^= (v >> (8 * i)) & 0xFFu;
        h *= 16777619u;
    }
    return h;
}
inline uint32_t DrawerSignature(const DrawerView& v, const int* live, int live_n, const uint8_t* save, size_t save_n) {
    uint32_t h = kSigSeed;
    const int view[] = {v.tab, v.gear_page, v.sel, v.skill_page, v.skill_sel, v.class_sel, v.quest_sel, v.quest_role};
    for (int x : view) h = SigMix(h, static_cast<uint32_t>(x));
    for (int i = 0; i < live_n; i++) h = SigMix(h, static_cast<uint32_t>(live[i]));
    for (size_t i = 0; i < save_n; i++) {
        h ^= save[i];
        h *= 16777619u;
    }
    return h == 0 ? 1u : h;  // 0 = "nothing built yet": always rebuilds
}

}  // namespace rpg::drawer

#endif  // CYBERDECK_RPG_DRAWER_LAYOUT_H

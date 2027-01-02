#ifndef CYBERDECK_RPG_UI_KIT_H
#define CYBERDECK_RPG_UI_KIT_H

#include <cstdint>
#include <cstring>

// [ RPG ] v2 PR D: the optional UI kit on the card (/sdcard/rpg_assets/ui/*.bin,
// RPGS v1, cut from the user's own panel-kit sheet by scripts/slice_rpg_sheets.py
// --only ui; never committed). Pure C++ manifest: RpgCache loads every entry
// once after Tier 1 into its own PSRAM buffers (never evicted), the renderer
// and the drawer use an entry when it loaded and fall back to the built-in
// drawing when it didn't. scripts/slice_rpg_sheets.py (UI_KIT) and
// scripts/rpg_v2_format.py (UI_KIT_CAPS) carry the same names and caps; a host
// test checks all three agree.
namespace rpg::uikit {

enum Id : uint8_t {
    kWindow = 0,     // ornate slate window: the drawer / modal 9-slice frame
    kGridPanel,      // 4 x 3 inventory panel: the GEAR grid (PR D.1)
    kSteelPanel,     // riveted steel panel: drawer buttons, cards (PR D.1)
    kMarkAvail,      // gold "!" quest available
    kMarkReady,      // cyan "?" quest ready to turn in
    kStar,           // gold star: milestone / reward
    kCoin,           // gold coin: coin reward
    kPouch,          // loot pouch: item reward
    kFrameLock,      // chained padlock frame: skill locked
    kFrameCircuit,   // cyan circuit frame: skill equipped on SKILL
    kFrameGold,      // gold ornate frame: skill unlocked / learned
    kTileAnvil,      // reserved for a later crafting PR (stored, never wired)
    kTileCauldron,   // reserved (stored)
    kTileSprout,     // reserved (stored)
    kTileDock,       // reserved (stored)
    kBarHp,          // HUD bars (PR D.1: pre-scaled to 92 x 10)
    kBarMp,
    kBarXp,
    kBanner,         // red ribbon banner: drawer titles
    kBtnSword,       // ATTACK icon
    kBtnJump,        // winged boot: JUMP icon
    kBtnEvade,       // speed boot: EVADE icon
    kBtnShield,      // shield: CLASS tab
    kBtnBag,         // backpack: MENU icon
    kBtnScroll,      // scroll: quest tracker / QUEST tab
    kBtnHeart,       // heart: STATS tab
    kBtnPotion,      // potion: HP slot icon
    kBtnGears,       // gears: SKILL slot icon / SKILL tab
    kCount
};

struct Entry {
    const char* file;   // relative to /sdcard/rpg_assets/
    uint16_t max_w, max_h;
    bool wired;         // drawn by this firmware and loaded (false: sliced for later PRs, never loaded)
};
inline constexpr Entry kEntries[kCount] = {
    {"ui/win_frame.bin", 160, 96, true},   {"ui/grid_panel.bin", 86, 68, true},
    {"ui/steel_panel.bin", 62, 57, true}, {"ui/mk_avail.bin", 12, 20, true},
    {"ui/mk_ready.bin", 14, 20, true},     {"ui/ic_star.bin", 16, 16, true},
    {"ui/ic_coin.bin", 16, 16, true},      {"ui/ic_pouch.bin", 16, 16, true},
    {"ui/fr_lock.bin", 34, 34, true},      {"ui/fr_circuit.bin", 34, 34, true},
    {"ui/fr_gold.bin", 34, 34, true},      {"ui/pf_anvil.bin", 34, 34, false},
    {"ui/pf_cauldron.bin", 34, 34, false}, {"ui/pf_sprout.bin", 16, 16, false},
    {"ui/pf_dock.bin", 16, 16, false},     {"ui/bar_hp.bin", 92, 20, true},
    {"ui/bar_mp.bin", 92, 20, true},      {"ui/bar_xp.bin", 92, 20, true},
    {"ui/banner.bin", 58, 18, true},       {"ui/btn_sword.bin", 24, 24, true},
    {"ui/btn_jump.bin", 24, 24, true},     {"ui/btn_evade.bin", 24, 24, true},
    {"ui/btn_shield.bin", 24, 24, true},   {"ui/btn_bag.bin", 24, 24, true},
    {"ui/btn_scroll.bin", 24, 24, true},   {"ui/btn_heart.bin", 24, 24, true},
    {"ui/btn_potion.bin", 24, 24, true},   {"ui/btn_gears.bin", 24, 24, true},
};
// The window's 9-slice corner (px in the 160 x 96 frame, 3x down from the sheet).
constexpr int kWindowCorner = 16;
// Half-width of the window's top-centre crest, drawn once (px in the frame).
constexpr int kWindowCrestHalf = 18;

constexpr int IdOfFile(const char* rel) {
    for (int i = 0; i < kCount; i++) {
        const char* a = kEntries[i].file;
        const char* b = rel;
        while (*a != 0 && *a == *b) {
            a++;
            b++;
        }
        if (*a == 0 && *b == 0) return i;
    }
    return -1;
}
constexpr bool FitsCap(int id, int w, int h) {
    return id >= 0 && id < kCount && w >= 1 && h >= 1 && w <= kEntries[id].max_w && h <= kEntries[id].max_h;
}
// PSRAM the whole kit could take (pixels + masks), worst case, wired or not.
constexpr int kBudgetBytes = [] {
    int n = 0;
    for (const Entry& e : kEntries) n += e.max_w * e.max_h * 2 + (e.max_w * e.max_h + 7) / 8;
    return n;
}();
// PR D.1: every piece but the 4 reserved pf_* tiles is drawn (24 in use).
constexpr int kWiredCount = [] {
    int n = 0;
    for (const Entry& e : kEntries) n += e.wired ? 1 : 0;
    return n;
}();
static_assert(kWiredCount == 24, "24 kit pieces in use; the pf_* tiles stay for a later PR");
static_assert(kBudgetBytes <= 96 * 1024, "the UI kit stays under 96 KB of PSRAM (loaded once)");
static_assert(IdOfFile("ui/btn_gears.bin") == kBtnGears && IdOfFile("ui/nope.bin") < 0, "manifest lookup");

}  // namespace rpg::uikit

#endif  // CYBERDECK_RPG_UI_KIT_H

// CITY HUB layout (pure C++, host-tested by test_cyberdeck_hub.py).
//
// The tab strip left the 22 px top bar: its 58 x 20 buttons had a 14 px ext
// click area on every side, so neighbours overlapped by 26 px (the right one
// won) and the top 14 px of every page went to a tab. Now:
//   - the hub: five 124 x 142 building hitboxes (4 px gaps, no ext area, no
//     overlap) in the 640 x 150 viewport, in Tab order ANYA, TAMA, RPG, MP3, SET
//   - every tab view: a "< HUB" sign drawn only inside the top bar (x 2-70)
//     whose invisible hitbox reaches kBackHitW px wide and BackDepth() px into
//     the page; in a live TAMA fight / RPG combat it stays inside the bar, so a
//     meter tap or a lane tap never leaves the game.
#pragma once

namespace hub {

constexpr int kViewW = 640;  // viewport (page) size
constexpr int kViewH = 150;
constexpr int kBarH = 22;    // top status bar
constexpr int kBuildings = 5;
constexpr int kColW = 128;   // one art column per building
constexpr int kHitX0 = 2;
constexpr int kHitY = 4;     // page coordinates
constexpr int kHitW = 124;
constexpr int kHitH = 142;
constexpr int kMinTouch = 44;

struct Rect {
    int x, y, w, h;
    constexpr bool Contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

// Building i (0..4, Tab order) in page coordinates.
constexpr Rect BuildingRect(int i) { return Rect{kHitX0 + i * kColW, kHitY, kHitW, kHitH}; }

// Page point -> building index, or -1 (gaps and the 4 px top / bottom margins).
constexpr int HitBuilding(int x, int y) {
    for (int i = 0; i < kBuildings; i++) {
        if (BuildingRect(i).Contains(x, y)) {
            return i;
        }
    }
    return -1;
}

// "< HUB" sign (inside the top bar) and its hitbox, screen coordinates.
constexpr int kBackSignX = 2;
constexpr int kBackSignY = 1;
constexpr int kBackSignW = 68;
constexpr int kBackSignH = 20;
constexpr int kBackHitW = 76;
constexpr int kTitleX = kBackHitW + 2;  // view title next to the sign

// How far the back hitbox reaches into the page below the bar. Each corner
// (x 0-75, y 0-depth) holds no tappable control: ANYA the top of the portrait's
// head, TAMA the habitat log text, RPG the lane sky above the walk edge, MP3
// the cover-art frame, SET the brightness label.
constexpr int BackDepth(int tab, bool game_live) {
    switch (tab) {
        case 1:  // TAMA: 0 while a fight is on the VS screen (meter taps)
            return game_live ? 0 : 28;
        case 2:  // RPG: lane combat keeps the whole lane; walking keeps 138 / 150 rows
            return game_live ? 0 : 12;
        case 0:  // ANYA
        case 3:  // MP3
        case 4:  // SET
            return 28;
        default:
            return 0;  // the hub itself has no back button
    }
}
constexpr Rect BackHit(int tab, bool game_live) { return Rect{0, 0, kBackHitW, kBarH + BackDepth(tab, game_live)}; }

static_assert(kHitX0 + (kBuildings - 1) * kColW + kHitW <= kViewW, "buildings fit the viewport");
static_assert(kHitY + kHitH <= kViewH, "buildings fit the viewport height");
static_assert(kColW - kHitW >= 4, "gaps between buildings");
static_assert(kHitW >= kMinTouch && kHitH >= kMinTouch, "hub targets are big");
static_assert(kBackSignX + kBackSignW <= kBackHitW && kBackSignY + kBackSignH <= kBarH, "sign inside the bar");
static_assert(BackHit(0, false).h >= kMinTouch && BackHit(0, false).w >= kMinTouch, "back hitbox >= 44 px");

}  // namespace hub

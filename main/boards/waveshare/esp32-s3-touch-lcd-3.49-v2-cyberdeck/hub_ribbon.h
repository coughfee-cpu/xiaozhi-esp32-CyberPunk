// Pixel-art ribbon banner for the top bar (PR #65): a red bowtie / swallowtail
// ribbon behind the "HUB" label on the hub and the "< HUB" back sign in the
// views. Pure C++ (no ESP-IDF / LVGL), host-tested by test_cyberdeck_hub.py.
//
// The whole picture is computed at compile time into a const RGB565 table
// (kRibbonPx, 2,720 bytes of flash .rodata): no SRAM / PSRAM, no work at boot,
// and LVGL blits it like any RGB565 image. It is drawn on the bar colour
// (kBarColor), so no alpha is needed.
//
//      ___________________________
//   |\/|  highlight row           |\/|   tails hang 4 px lower than the body,
//   |  |  body (red)              |  |   swallowtail notch cut into their
//   |/\|__shade row_______________|/\|   outer ends; a dark fold pixel pair
//      fold                    fold      where each tail tucks behind
#pragma once

#include <array>
#include <cstdint>

namespace hub {

constexpr int kRibbonW = 68;  // = kBackSignW (hub_layout.h): the sign keeps its size
constexpr int kRibbonH = 20;  // = kBackSignH
constexpr int kRibbonTailW = 8;
constexpr int kRibbonTailTop = 5;      // tails start below the body's top
constexpr int kRibbonBodyTop = 1;
constexpr int kRibbonBodyBottom = 15;  // inclusive; tails run to the last row
constexpr int kRibbonNotch = 3;        // swallowtail depth
constexpr int kRibbonBodyX0 = 6;       // body overlaps the tails by 2 px (the fold)

constexpr uint16_t Rgb565(uint32_t rgb) {
    return static_cast<uint16_t>(((rgb >> 19) & 0x1F) << 11 | ((rgb >> 10) & 0x3F) << 5 | ((rgb >> 3) & 0x1F));
}

constexpr uint32_t kBarColor = 0x1D1B2C;  // dark slate-purple top bar
enum RibbonCell : uint8_t { kCellBg, kCellOutline, kCellTail, kCellFold, kCellBody, kCellLight, kCellShade };
constexpr uint32_t kRibbonColors[] = {kBarColor, 0x2A0810, 0xA8242E, 0x5A0C16, 0xD2343E, 0xF2666C, 0x8C1A24};

// Fill (before the outline pass) of pixel (x, y).
constexpr RibbonCell RibbonFill(int x, int y) {
    const int xx = x < kRibbonW / 2 ? x : kRibbonW - 1 - x;  // mirror: both ends alike
    const bool body = xx >= kRibbonBodyX0 && y >= kRibbonBodyTop && y <= kRibbonBodyBottom;
    if (body) {
        if (xx == kRibbonBodyX0 && y >= kRibbonTailTop) return kCellFold;  // fold edge over the tail
        if (y == kRibbonBodyTop + 1) return kCellLight;
        if (y == kRibbonBodyBottom - 1) return kCellShade;
        return kCellBody;
    }
    if (xx < kRibbonTailW && y >= kRibbonTailTop && y < kRibbonH) {
        const int mid = (kRibbonTailTop + kRibbonH - 1) / 2;
        const int d = kRibbonNotch - (y > mid ? y - mid : mid - y);
        if (xx < d) return kCellBg;  // the swallowtail notch
        if (xx >= kRibbonBodyX0 && y > kRibbonBodyBottom) return kCellFold;
        return kCellTail;
    }
    return kCellBg;
}

// Fill, then a 1 px dark outline on every filled pixel next to the background.
constexpr RibbonCell RibbonCellAt(int x, int y) {
    const RibbonCell c = RibbonFill(x, y);
    if (c == kCellBg) return c;
    constexpr int dx[4] = {1, -1, 0, 0}, dy[4] = {0, 0, 1, -1};
    for (int k = 0; k < 4; k++) {
        const int nx = x + dx[k], ny = y + dy[k];
        if (nx < 0 || ny < 0 || nx >= kRibbonW || ny >= kRibbonH || RibbonFill(nx, ny) == kCellBg) {
            return kCellOutline;
        }
    }
    return c;
}

constexpr std::array<uint16_t, kRibbonW * kRibbonH> MakeRibbon() {
    std::array<uint16_t, kRibbonW * kRibbonH> px{};
    for (int y = 0; y < kRibbonH; y++) {
        for (int x = 0; x < kRibbonW; x++) {
            px[y * kRibbonW + x] = Rgb565(kRibbonColors[RibbonCellAt(x, y)]);
        }
    }
    return px;
}

inline constexpr std::array<uint16_t, kRibbonW * kRibbonH> kRibbonPx = MakeRibbon();

// Label placement: centred on the body (the tails hang lower than the body).
constexpr int kRibbonLabelDy = (kRibbonBodyTop + kRibbonBodyBottom) / 2 - (kRibbonH - 1) / 2;

}  // namespace hub

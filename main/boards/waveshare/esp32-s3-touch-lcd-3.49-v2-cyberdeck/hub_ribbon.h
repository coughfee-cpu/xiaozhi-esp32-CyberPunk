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

// D.2: the label is baked into the ribbon as 3 x 5 pixel glyphs at 2x (10 px
// tall) with a 1 px dark drop shadow. Before, an LVGL label in the board font
// (taller than the 15 px body, wider than its 56 px) overflowed onto the tails:
// "< HUB" sat over the ribbon's edges on every view.
constexpr int kGlyphW = 3, kGlyphH = 5, kGlyphScale = 2, kGlyphGap = 2;
constexpr uint32_t kRibbonTextShadow = 0x2A0810;

// Row bits of a glyph (bit 2 = left column); unknown characters are blank.
constexpr uint8_t GlyphRow(char c, int row) {
    constexpr uint8_t kLt[5] = {0b001, 0b010, 0b100, 0b010, 0b001};
    constexpr uint8_t kH[5] = {0b101, 0b101, 0b111, 0b101, 0b101};
    constexpr uint8_t kU[5] = {0b101, 0b101, 0b101, 0b101, 0b111};
    constexpr uint8_t kB[5] = {0b110, 0b101, 0b110, 0b101, 0b110};
    switch (c) {
        case '<': return kLt[row];
        case 'H': return kH[row];
        case 'U': return kU[row];
        case 'B': return kB[row];
        default: return 0;
    }
}

constexpr int RibbonTextLen(const char* t) {
    int n = 0;
    while (t[n] != 0) n++;
    return n;
}
constexpr int RibbonTextWidth(const char* t) {
    const int n = RibbonTextLen(t);
    return n <= 0 ? 0 : n * kGlyphW * kGlyphScale + (n - 1) * kGlyphGap;
}
constexpr int RibbonTextX0(const char* t) { return (kRibbonW - RibbonTextWidth(t)) / 2; }
// Inside the body, between its highlight row and its shade row.
constexpr int kRibbonTextY0 = kRibbonBodyTop + 2;
constexpr int kRibbonTextH = kGlyphH * kGlyphScale;

// True when (x, y) is a lit pixel of text t laid out on the ribbon.
constexpr bool RibbonTextAt(const char* t, int x, int y) {
    const int lx = x - RibbonTextX0(t), ly = y - kRibbonTextY0;
    if (lx < 0 || ly < 0 || ly >= kRibbonTextH || lx >= RibbonTextWidth(t)) return false;
    const int cell = kGlyphW * kGlyphScale + kGlyphGap;
    const int ci = lx / cell, cx = lx % cell;
    if (cx >= kGlyphW * kGlyphScale) return false;
    const int col = cx / kGlyphScale, row = ly / kGlyphScale;
    return (GlyphRow(t[ci], row) >> (kGlyphW - 1 - col)) & 1;
}

constexpr std::array<uint16_t, kRibbonW * kRibbonH> MakeLabeledRibbon(const char* t, uint32_t fg) {
    std::array<uint16_t, kRibbonW * kRibbonH> px = MakeRibbon();
    for (int y = 0; y < kRibbonH; y++) {
        for (int x = 0; x < kRibbonW; x++) {
            if (RibbonTextAt(t, x, y)) {
                px[y * kRibbonW + x] = Rgb565(fg);
            } else if (RibbonTextAt(t, x - 1, y - 1)) {
                px[y * kRibbonW + x] = Rgb565(kRibbonTextShadow);
            }
        }
    }
    return px;
}

constexpr uint32_t kRibbonTextColor = 0xE8F7FF;   // = the display's kColorText
constexpr uint32_t kRibbonAlertColor = 0xFFD23F;  // = kColorYellow (TAMA needs care)
inline constexpr char kRibbonHubText[] = "HUB";
inline constexpr char kRibbonBackText[] = "< HUB";
inline constexpr std::array<uint16_t, kRibbonW * kRibbonH> kRibbonHubPx =
    MakeLabeledRibbon(kRibbonHubText, kRibbonTextColor);
inline constexpr std::array<uint16_t, kRibbonW * kRibbonH> kRibbonBackPx =
    MakeLabeledRibbon(kRibbonBackText, kRibbonTextColor);
inline constexpr std::array<uint16_t, kRibbonW * kRibbonH> kRibbonBackAlertPx =
    MakeLabeledRibbon(kRibbonBackText, kRibbonAlertColor);

// The text (with its shadow) stays inside the red body: never on the tails,
// the notch or the outline, on either label.
constexpr bool RibbonTextInsideBody(const char* t) {
    const int x0 = RibbonTextX0(t), x1 = x0 + RibbonTextWidth(t);  // shadow column = x1
    return x0 > kRibbonBodyX0 && x1 < kRibbonW - 1 - kRibbonBodyX0 && kRibbonTextY0 > kRibbonBodyTop + 1 &&
           kRibbonTextY0 + kRibbonTextH < kRibbonBodyBottom - 1 + 1;
}
static_assert(RibbonTextInsideBody(kRibbonHubText), "HUB fits the ribbon body");
static_assert(RibbonTextInsideBody(kRibbonBackText), "< HUB fits the ribbon body");

}  // namespace hub

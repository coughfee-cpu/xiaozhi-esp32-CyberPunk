#include "tama_art.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace tama::art {

namespace {

constexpr uint16_t kOutline = Rgb(0x0A0A1A);
constexpr uint16_t kMarker = 0x0021;  // temporary outline marker, never a drawn colour
constexpr uint16_t kWhite = Rgb(0xFFFFFF);

uint32_t Scale(uint32_t c, int pct) {
    int r = std::min(255, static_cast<int>((c >> 16) & 0xFF) * pct / 100);
    int g = std::min(255, static_cast<int>((c >> 8) & 0xFF) * pct / 100);
    int b = std::min(255, static_cast<int>(c & 0xFF) * pct / 100);
    return static_cast<uint32_t>((r << 16) | (g << 8) | b);
}

uint32_t Lerp(uint32_t a, uint32_t b, int t256) {
    auto ch = [&](int sh) {
        int x = static_cast<int>((a >> sh) & 0xFF), y = static_cast<int>((b >> sh) & 0xFF);
        return static_cast<uint32_t>(x + (y - x) * t256 / 256) << sh;
    };
    return ch(16) | ch(8) | ch(0);
}

// Tiny deterministic RNG for scenery.
struct Lcg {
    uint32_t s;
    uint32_t Next(uint32_t n) {
        s = s * 1664525u + 1013904223u;
        return n == 0 ? 0 : (s >> 8) % n;
    }
};

// Drawing surface over a caller-owned buffer.
struct Canvas {
    uint16_t* px;
    int w, h;

    void Clear(uint16_t c) { std::fill(px, px + w * h, c); }
    void Px(int x, int y, uint16_t c) {
        if (x >= 0 && y >= 0 && x < w && y < h) {
            px[y * w + x] = c;
        }
    }
    uint16_t Get(int x, int y) const { return (x >= 0 && y >= 0 && x < w && y < h) ? px[y * w + x] : kKey; }
    void Rect(int x0, int y0, int x1, int y1, uint16_t c) {  // inclusive
        for (int y = std::max(0, y0); y <= std::min(h - 1, y1); y++) {
            for (int x = std::max(0, x0); x <= std::min(w - 1, x1); x++) {
                px[y * w + x] = c;
            }
        }
    }
    // Filled ellipse with simple volume shading (light top-left, dark bottom-right).
    void Ellipse(float cx, float cy, float rx, float ry, uint32_t color, bool shade = true) {
        uint16_t base = Rgb(color), dark = Rgb(Scale(color, 62)), light = Rgb(Scale(color, 135));
        for (int y = static_cast<int>(cy - ry - 1); y <= static_cast<int>(cy + ry + 1); y++) {
            for (int x = static_cast<int>(cx - rx - 1); x <= static_cast<int>(cx + rx + 1); x++) {
                float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
                float d = dx * dx + dy * dy;
                if (d > 1.0f) {
                    continue;
                }
                uint16_t c = base;
                if (shade) {
                    if (dx * 0.55f + dy * 0.85f > 0.5f) {
                        c = dark;
                    } else if (dx < -0.15f && dy < -0.25f && d < 0.45f && d > 0.08f) {
                        c = light;
                    }
                }
                Px(x, y, c);
            }
        }
    }
    void Ring(float cx, float cy, float rx, float ry, uint16_t c) {
        for (int i = 0; i < 64; i++) {
            float a = static_cast<float>(i) * 6.2831853f / 64.0f;
            Px(static_cast<int>(lroundf(cx + rx * cosf(a))), static_cast<int>(lroundf(cy + ry * sinf(a))), c);
        }
    }
    // Upward triangle: apex (ax, ay), base half-width `hw` at y = by.
    void Tri(int ax, int ay, int hw, int by, uint16_t c) {
        int hgt = std::max(1, by - ay);
        for (int y = ay; y <= by; y++) {
            int half = hw * (y - ay) / hgt;
            for (int x = ax - half; x <= ax + half; x++) {
                Px(x, y, c);
            }
        }
    }
    void Line(int x0, int y0, int x1, int y1, uint16_t c) {
        int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0);
        int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
        for (;;) {
            Px(x0, y0, c);
            if (x0 == x1 && y0 == y1) {
                break;
            }
            int e2 = 2 * err;
            if (e2 >= dy) {
                err += dy;
                x0 += sx;
            }
            if (e2 <= dx) {
                err += dx;
                y0 += sy;
            }
        }
    }
    // 1 px dark outline around every opaque pixel (classic sprite look).
    void Outline() {
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (px[y * w + x] != kKey) {
                    continue;
                }
                auto solid = [&](int xx, int yy) {
                    uint16_t v = Get(xx, yy);
                    return v != kKey && v != kMarker;
                };
                if (solid(x - 1, y) || solid(x + 1, y) || solid(x, y - 1) || solid(x, y + 1)) {
                    px[y * w + x] = kMarker;
                }
            }
        }
        for (int i = 0; i < w * h; i++) {
            if (px[i] == kMarker) {
                px[i] = kOutline;
            }
        }
    }
};

// Pixel-string icon: '.' transparent, other chars index a palette.
void Icon(Canvas& c, const char* const* rows, int n, int x0, int y0, const uint16_t* pal) {
    for (int y = 0; y < n; y++) {
        for (int x = 0; rows[y][x] != 0; x++) {
            char ch = rows[y][x];
            if (ch >= '1' && ch <= '9') {
                c.Px(x0 + x, y0 + y, pal[ch - '1']);
            }
        }
    }
}

void Eyes(Canvas& c, const Anchor& a, uint32_t eye, bool visor, bool sick, int dx_face) {
    int ey = a.hy - 1;
    int ex0 = a.hx - a.hr / 2 + dx_face, ex1 = a.hx + a.hr / 2 + dx_face;
    if (visor) {
        c.Rect(a.hx - a.hr + 1 + dx_face, ey, a.hx + a.hr - 1 + dx_face, ey + 1, Rgb(eye));
        c.Px(a.hx - a.hr + 2 + dx_face, ey, kWhite);
        return;
    }
    if (sick) {  // x x
        uint16_t k = Rgb(0x101020);
        for (int ex : {ex0, ex1}) {
            c.Px(ex - 1, ey - 1, k);
            c.Px(ex + 1, ey - 1, k);
            c.Px(ex, ey, k);
            c.Px(ex - 1, ey + 1, k);
            c.Px(ex + 1, ey + 1, k);
        }
        return;
    }
    for (int ex : {ex0, ex1}) {
        c.Rect(ex - 1, ey - 1, ex, ey + 1, Rgb(eye));
        c.Px(ex - 1, ey - 1, kWhite);
    }
}

}  // namespace

// ============================================================== anchors

Anchor PetAnchor(int egg, int local) {
    const SpeciesInfo& sp = Species(egg, local);
    switch (sp.shape) {
        case Shape::kEgg: return {16, 15, 7};
        case Shape::kBlob: return {16, 20, 8};
        case Shape::kBot: return {16, 14, 8};
        case Shape::kQuad: return {21, 14, 6};
        case Shape::kBird: return {16, 12, 7};
        case Shape::kCube: return {16, 15, 7};
        case Shape::kKnight: return {16, 8, 5};
        case Shape::kSerpent: return {22, 11, 5};
        case Shape::kSphere: return {16, 14, 8};
        case Shape::kApe: return {16, 9, 6};
        case Shape::kMantis: return {18, 9, 4};
    }
    return {16, 14, 7};
}

// ============================================================== pets

void DrawPet(uint16_t* out, int egg, int local, int frame, bool sick, bool has_accent, uint32_t accent_in) {
    Canvas c{out, kSprite, kSprite};
    c.Clear(kKey);
    const SpeciesInfo& sp = Species(egg, local);
    uint32_t body = sp.body;
    uint32_t accent = has_accent ? accent_in : sp.accent;
    if (sick) {
        body = Lerp(body, 0x88A060, 110);  // greenish, washed out
    }
    uint16_t acc = Rgb(accent), acc_dark = Rgb(Scale(accent, 65)), dark = Rgb(Scale(body, 55));
    const uint16_t f = sp.features;
    const int bob = frame & 1;  // 1 px squash / step
    Anchor a = PetAnchor(egg, local);
    a.hy += bob;
    bool face = true;
    int face_dx = 0;

    // Things that sit behind the body.
    if (f & kFeatWings) {
        int wy = sp.shape == Shape::kKnight ? 15 : a.hy + 4;
        c.Ellipse(7, static_cast<float>(wy - bob * 2), 6, 4, accent, true);
        c.Ellipse(25, static_cast<float>(wy - bob * 2), 6, 4, Scale(accent, 80), true);
    }
    if (f & kFeatTail) {
        int tx = sp.shape == Shape::kQuad ? 4 : 6;
        c.Ellipse(static_cast<float>(tx), static_cast<float>(18 - bob), 3, 5, (f & kFeatFoxEars) ? accent : body);
    }
    if (f & kFeatMane) {
        c.Ellipse(static_cast<float>(a.hx - 2), static_cast<float>(a.hy), static_cast<float>(a.hr + 3),
                  static_cast<float>(a.hr + 2), accent);
    }

    switch (sp.shape) {
        case Shape::kEgg: {
            int wob = frame ? 1 : 0;
            c.Ellipse(16.0f + wob, 18, 10, 12.5f, body);
            if (f & kFeatPattern) {
                if (egg == 0) {
                    for (auto [x, y] : {std::pair{11, 12}, {19, 10}, {14, 22}, {21, 19}, {9, 19}}) {
                        c.Ellipse(static_cast<float>(x + wob), static_cast<float>(y), 2, 2, accent, false);
                    }
                } else {
                    c.Rect(7 + wob, 16, 25 + wob, 17, acc);
                    c.Rect(8 + wob, 22, 24 + wob, 22, acc_dark);
                    c.Px(12 + wob, 16, kWhite);
                }
            }
            face = false;
            break;
        }
        case Shape::kBlob: {
            float rx = bob ? 12.5f : 11.0f, ry = bob ? 8.0f : 9.5f;
            c.Ellipse(16, 31.5f - ry, rx, ry, body);
            if (f & kFeatDrip) {
                c.Rect(8, 27, 9, 30, acc);
                c.Rect(22, 26, 23, 30, acc);
            }
            a.hy = static_cast<int>(31.5f - ry) - 1;
            break;
        }
        case Shape::kBot: {
            c.Rect(10, 22 + bob, 22, 28, dark);                      // torso
            c.Rect(12, 23 + bob, 20, 27, Rgb(Scale(body, 85)));
            c.Px(16, 25 + bob, acc);
            c.Rect(11, 29, 13, 31 - bob, dark);                       // legs
            c.Rect(19, 29, 21, 30 + bob, dark);
            c.Ellipse(16, static_cast<float>(a.hy), 9, 8, body);      // head
            break;
        }
        case Shape::kQuad: {
            c.Ellipse(13, static_cast<float>(21 + bob), 9, 6, body);  // body
            int l0 = bob ? 1 : 0, l1 = 1 - l0;
            c.Rect(6, 25, 7, 30 + l0, dark);                          // legs
            c.Rect(10, 25, 11, 30 + l1, dark);
            c.Rect(16, 25, 17, 30 + l0, dark);
            c.Rect(19, 25, 20, 30 + l1, dark);
            c.Ellipse(static_cast<float>(a.hx), static_cast<float>(a.hy), 7, 6, body);  // head
            c.Ellipse(static_cast<float>(a.hx + 5), static_cast<float>(a.hy + 3), 3, 2, Scale(body, 115), false);
            c.Px(a.hx + 7, a.hy + 2, Rgb(0x101020));                  // nose
            face_dx = 1;
            break;
        }
        case Shape::kBird: {
            c.Ellipse(16, static_cast<float>(20 + bob), 8, 9, body);
            c.Ellipse(16, static_cast<float>(23 + bob), 5, 5, Scale(body, 140), false);  // belly
            c.Rect(12, 29, 13, 31, acc);
            c.Rect(19, 29, 20, 31, acc);
            c.Ellipse(16, static_cast<float>(a.hy), 7, 6, body);
            break;
        }
        case Shape::kCube: {
            c.Rect(7, 9 + bob, 25, 28, Rgb(Scale(body, 80)));
            c.Rect(8, 10 + bob, 24, 27, Rgb(body));
            c.Rect(8, 10 + bob, 24, 11 + bob, Rgb(Scale(body, 130)));
            c.Rect(22, 12 + bob, 24, 27, dark);
            c.Rect(10, 29, 13, 31, dark);
            c.Rect(19, 29, 22, 31, dark);
            c.Rect(11, 21 + bob, 21, 22 + bob, Rgb(0x101020));        // grille mouth
            break;
        }
        case Shape::kKnight: {
            c.Rect(10, 14 + bob, 22, 24, Rgb(body));                  // torso
            c.Rect(19, 14 + bob, 22, 24, dark);
            c.Rect(12, 16 + bob, 20, 18 + bob, acc);                  // chest plate
            c.Rect(7, 15 + bob, 9, 23, dark);                         // arms
            c.Rect(23, 15 + bob, 25, 23, dark);
            c.Rect(11, 25, 14, 31 - bob, dark);                       // legs
            c.Rect(18, 25, 21, 30 + bob, dark);
            c.Ellipse(16, static_cast<float>(a.hy), 6, 6, body);
            break;
        }
        case Shape::kSerpent: {
            for (int i = 0; i < 9; i++) {
                float t = static_cast<float>(i) / 8.0f;
                float x = 5 + t * 15;
                float y = 26 - t * 10 + sinf(t * 7.0f + bob * 1.2f) * 3;
                c.Ellipse(x, y, 4, 3.5f, i % 2 ? body : Scale(body, 85));
            }
            c.Ellipse(static_cast<float>(a.hx), static_cast<float>(a.hy), 6, 5, body);
            c.Px(a.hx + 6, a.hy + 2, Rgb(0xFF2E97));                  // tongue
            c.Px(a.hx + 7, a.hy + 3, Rgb(0xFF2E97));
            face_dx = 1;
            break;
        }
        case Shape::kSphere: {
            int fy = bob ? -1 : 0;
            a.hy = 14 + fy;
            c.Ellipse(16, static_cast<float>(a.hy), 9, 9, body);
            c.Ring(16, static_cast<float>(a.hy + 2), 14, 3.5f, acc);  // orbit ring
            c.Ellipse(16, 30, 5, 1.5f, 0x202030, false);              // hover shadow
            break;
        }
        case Shape::kApe: {
            c.Ellipse(16, static_cast<float>(20 + bob), 12, 9, body);
            c.Rect(3, 17 + bob, 7, 30, dark);                         // long arms
            c.Rect(25, 17 + bob, 29, 30, dark);
            c.Rect(10, 27, 14, 31, dark);
            c.Rect(18, 27, 22, 31, dark);
            c.Ellipse(16, 21 + bob, 6, 5, Scale(body, 150), false);   // chest
            c.Ellipse(16, static_cast<float>(a.hy), 7, 6, body);
            break;
        }
        case Shape::kMantis: {
            c.Ellipse(13, static_cast<float>(21 + bob), 8, 4, body);  // abdomen
            c.Ellipse(18, static_cast<float>(16 + bob), 3, 5, body);  // thorax
            c.Line(20, 15 + bob, 26, 12 - bob, acc);                  // scythes
            c.Line(26, 12 - bob, 25, 18, acc);
            c.Line(19, 17 + bob, 24, 16, acc_dark);
            for (int lx : {9, 13, 17}) {
                c.Line(lx, 24 + bob, lx - 2 + bob, 31, dark);
            }
            c.Ellipse(static_cast<float>(a.hx), static_cast<float>(a.hy), 5, 4, body);
            break;
        }
    }

    // Head features.
    if (f & kFeatCatEars) {
        c.Tri(a.hx - a.hr + 2, a.hy - a.hr - 3, 2, a.hy - a.hr + 2, Rgb(body));
        c.Tri(a.hx + a.hr - 2, a.hy - a.hr - 3, 2, a.hy - a.hr + 2, Rgb(body));
        c.Px(a.hx - a.hr + 2, a.hy - a.hr, acc);
        c.Px(a.hx + a.hr - 2, a.hy - a.hr, acc);
    }
    if (f & kFeatFoxEars) {
        c.Tri(a.hx - a.hr + 2, a.hy - a.hr - 5, 2, a.hy - a.hr + 2, Rgb(body));
        c.Tri(a.hx + a.hr - 2, a.hy - a.hr - 5, 2, a.hy - a.hr + 2, Rgb(body));
        c.Tri(a.hx - a.hr + 2, a.hy - a.hr - 5, 1, a.hy - a.hr - 3, acc);
        c.Tri(a.hx + a.hr - 2, a.hy - a.hr - 5, 1, a.hy - a.hr - 3, acc);
    }
    if (f & kFeatHorns) {
        c.Tri(a.hx - a.hr + 1, a.hy - a.hr - 4, 1, a.hy - a.hr + 1, acc);
        c.Tri(a.hx + a.hr - 1, a.hy - a.hr - 4, 1, a.hy - a.hr + 1, acc);
    }
    if (f & kFeatAntenna) {
        c.Line(a.hx, a.hy - a.hr, a.hx + 2, a.hy - a.hr - 5, dark);
        c.Rect(a.hx + 2, a.hy - a.hr - 7 + bob, a.hx + 3, a.hy - a.hr - 6 + bob, acc);
    }
    if (f & kFeatSpikes) {
        for (int i = -1; i <= 1; i++) {
            c.Tri(a.hx + i * 3 - 1, a.hy - a.hr - 3, 1, a.hy - a.hr, acc);
        }
    }
    if (f & kFeatBeak) {
        int bx = a.hx + (sp.shape == Shape::kBird ? 0 : 3);
        c.Rect(bx - 1, a.hy + 2, bx + 1, a.hy + 3, acc);
        c.Px(bx, a.hy + 4, acc_dark);
    }
    if (f & kFeatBolt) {
        int bx = sp.shape == Shape::kQuad ? 11 : 15, by = 18 + bob;
        c.Line(bx, by, bx + 2, by + 2, acc);
        c.Line(bx + 2, by + 2, bx, by + 3, acc);
        c.Line(bx, by + 3, bx + 2, by + 5, acc);
    }
    if (f & kFeatRust) {
        uint16_t rust = Rgb(0x8A4A20);
        for (auto [x, y] : {std::pair{10, 14}, {20, 24}, {12, 26}, {23, 17}}) {
            c.Px(x, y + bob, rust);
            c.Px(x + 1, y + bob, rust);
        }
    }
    if (face) {
        Eyes(c, a, sp.eye, (f & kFeatVisor) != 0, sick, face_dx);
        if (!(f & kFeatBeak) && sp.shape != Shape::kCube) {
            c.Px(a.hx + face_dx, a.hy + a.hr / 2 + 1, Rgb(Scale(body, 40)));  // mouth
        }
    }
    c.Outline();
}

// ============================================================== wearables

void DrawWear(uint16_t* out, int index, Anchor a) {
    Canvas c{out, kSprite, kSprite};
    c.Clear(kKey);
    if (index < 0 || index >= kWearables) {
        return;
    }
    uint32_t col = WearColorOf(index);
    uint16_t k = Rgb(col), kd = Rgb(Scale(col, 60)), kl = Rgb(Scale(col, 150));
    int top = a.hy - a.hr;
    switch (WearKindOf(index)) {
        case WearKind::kVisor:
            c.Rect(a.hx - a.hr, a.hy - 2, a.hx + a.hr, a.hy, k);
            c.Rect(a.hx - a.hr + 1, a.hy - 2, a.hx - a.hr + 3, a.hy - 2, kWhite);
            break;
        case WearKind::kCyberEars:
            c.Tri(a.hx - a.hr + 1, top - 6, 2, top + 1, kd);
            c.Tri(a.hx + a.hr - 1, top - 6, 2, top + 1, kd);
            c.Tri(a.hx - a.hr + 1, top - 4, 1, top, k);
            c.Tri(a.hx + a.hr - 1, top - 4, 1, top, k);
            break;
        case WearKind::kHalo:
            c.Ring(static_cast<float>(a.hx), static_cast<float>(top - 4), static_cast<float>(a.hr), 1.6f, k);
            c.Ring(static_cast<float>(a.hx), static_cast<float>(top - 4), static_cast<float>(a.hr - 1), 1.0f, kl);
            break;
        case WearKind::kScarf:
            c.Rect(a.hx - a.hr + 1, a.hy + a.hr - 1, a.hx + a.hr - 1, a.hy + a.hr + 1, k);
            c.Rect(a.hx - a.hr + 1, a.hy + a.hr + 2, a.hx - a.hr + 3, a.hy + a.hr + 6, kd);
            break;
        case WearKind::kWings:
            c.Tri(a.hx - a.hr - 3, a.hy + 1, 3, a.hy + 7, k);
            c.Tri(a.hx + a.hr + 3, a.hy + 1, 3, a.hy + 7, k);
            c.Px(a.hx - a.hr - 3, a.hy + 4, kl);
            c.Px(a.hx + a.hr + 3, a.hy + 4, kl);
            break;
        case WearKind::kHoloBadge: {
            int bx = a.hx - 3, by = std::min(28, a.hy + a.hr + 4);
            c.Tri(bx, by - 2, 2, by, k);
            c.Rect(bx - 1, by + 1, bx + 1, by + 1, kd);
            c.Px(bx, by - 1, kWhite);
            break;
        }
        case WearKind::kCrown:
            c.Rect(a.hx - 4, top - 2, a.hx + 4, top, k);
            for (int x : {a.hx - 4, a.hx, a.hx + 4}) {
                c.Tri(x, top - 5, 1, top - 2, k);
            }
            c.Px(a.hx, top - 1, Rgb(0xFF2E97));
            break;
        case WearKind::kHeadphones:
            for (int x = a.hx - a.hr; x <= a.hx + a.hr; x++) {
                int dx = x - a.hx;
                c.Px(x, top - 1 + dx * dx / (a.hr + 3) - a.hr / 3, kd);
            }
            c.Rect(a.hx - a.hr - 2, a.hy - 2, a.hx - a.hr, a.hy + 2, k);
            c.Rect(a.hx + a.hr, a.hy - 2, a.hx + a.hr + 2, a.hy + 2, k);
            break;
        case WearKind::kMask:
            c.Rect(a.hx - a.hr + 1, a.hy + 1, a.hx + a.hr - 1, a.hy + a.hr - 1, kd);
            c.Rect(a.hx - 2, a.hy + 2, a.hx + 2, a.hy + 2, k);
            break;
        case WearKind::kAntenna:
            c.Line(a.hx - 3, top, a.hx - 5, top - 6, kd);
            c.Line(a.hx + 3, top, a.hx + 5, top - 6, kd);
            c.Rect(a.hx - 6, top - 8, a.hx - 5, top - 7, k);
            c.Rect(a.hx + 5, top - 8, a.hx + 6, top - 7, k);
            break;
    }
    c.Outline();
}

// ============================================================== icons

void DrawPoop(uint16_t* out, int frame) {
    Canvas c{out, kPoopSize, kPoopSize};
    c.Clear(kKey);
    static const char* const rows[] = {
        "............", "......1.....", ".....121....", "....12221...", "....12221...", "...1222221..",
        "..122332221.", "..123222321.", ".12222222221", ".11111111111",
    };
    const uint16_t pal[] = {Rgb(0x2A1A0A), Rgb(0x8A5A2A), Rgb(0xC08850)};
    Icon(c, rows, 10, 0, 2, pal);
    uint16_t stink = Rgb(0x39FF88);
    int s = frame & 1;
    c.Px(2 + s, 1, stink);
    c.Px(3 - s, 0, stink);
    c.Px(9 - s, 1, stink);
    c.Px(10 + s, 0, stink);
}

void DrawSickIcon(uint16_t* out) {
    Canvas c{out, kIconSize, kIconSize};
    c.Clear(kKey);
    static const char* const rows[] = {
        "..11111...", ".1222221..", "122222221.", "121121121.", "122212221.",
        ".1222221..", "..12121...", "..11111...",
    };
    const uint16_t pal[] = {Rgb(0x0A0A1A), Rgb(0xB0FFB0)};
    Icon(c, rows, 8, 0, 1, pal);
}

void DrawHeartIcon(uint16_t* out) {
    Canvas c{out, kIconSize, kIconSize};
    c.Clear(kKey);
    static const char* const rows[] = {
        ".11...11..", "1221.1221.", "1232122221", "1222222221", ".12222221.",
        "..122221..", "...1221...", "....11....",
    };
    const uint16_t pal[] = {Rgb(0x3A0A1A), Rgb(0xFF2E97), Rgb(0xFFC0E0)};
    Icon(c, rows, 8, 0, 1, pal);
}

// ============================================================== backgrounds

namespace {

void VGradient(Canvas& c, int y0, int y1, uint32_t top, uint32_t bottom) {
    for (int y = y0; y <= y1; y++) {
        int t = y1 > y0 ? (y - y0) * 256 / (y1 - y0) : 0;
        c.Rect(0, y, c.w - 1, y, Rgb(Lerp(top, bottom, t)));
    }
}

void Stars(Canvas& c, Lcg& r, int count, int ymax, uint32_t col) {
    for (int i = 0; i < count; i++) {
        c.Px(static_cast<int>(r.Next(c.w)), static_cast<int>(r.Next(ymax)), Rgb(r.Next(3) ? Scale(col, 60) : col));
    }
}

// Building silhouettes with lit windows.
void Skyline(Canvas& c, Lcg& r, int base, int min_h, int max_h, uint32_t body, uint32_t win, int density) {
    int x = -static_cast<int>(r.Next(10));
    while (x < c.w) {
        int bw = 14 + static_cast<int>(r.Next(26));
        int bh = min_h + static_cast<int>(r.Next(max_h - min_h + 1));
        c.Rect(x, base - bh, x + bw - 1, base, Rgb(body));
        if (r.Next(3) == 0) {  // antenna
            c.Rect(x + bw / 2, base - bh - 6, x + bw / 2, base - bh, Rgb(body));
            c.Px(x + bw / 2, base - bh - 7, Rgb(0xFF3B3B));
        }
        for (int wy = base - bh + 3; wy < base - 3; wy += 4) {
            for (int wx = x + 2; wx < x + bw - 2; wx += 4) {
                if (static_cast<int>(r.Next(100)) < density) {
                    c.Rect(wx, wy, wx + 1, wy + 1, Rgb(r.Next(4) ? win : 0xFF2E97));
                }
            }
        }
        x += bw + static_cast<int>(r.Next(4));
    }
}

void NeonSign(Canvas& c, int x, int y, int w, int h, uint32_t col) {
    c.Rect(x - 1, y - 1, x + w, y + h, Rgb(Scale(col, 35)));
    c.Rect(x, y, x + w - 1, y + h - 1, Rgb(Scale(col, 15)));
    c.Rect(x, y, x + w - 1, y, Rgb(col));
    c.Rect(x, y + h - 1, x + w - 1, y + h - 1, Rgb(col));
    c.Rect(x, y, x, y + h - 1, Rgb(col));
    c.Rect(x + w - 1, y, x + w - 1, y + h - 1, Rgb(col));
    for (int i = x + 3; i < x + w - 3; i += 3) {
        c.Rect(i, y + 3, i + 1, y + h - 4, Rgb(Scale(col, 130)));
    }
}

void Floor(Canvas& c, uint32_t col, uint32_t line, bool grid) {
    VGradient(c, kFloorY, c.h - 1, col, Scale(col, 50));
    c.Rect(0, kFloorY, c.w - 1, kFloorY, Rgb(line));
    if (grid) {
        int cx = c.w / 2;
        for (int i = -12; i <= 12; i++) {
            c.Line(cx + i * 8, kFloorY, cx + i * 40, c.h - 1, Rgb(Scale(line, 55)));
        }
        for (int y = kFloorY + 3, step = 2; y < c.h; y += step, step++) {
            c.Rect(0, y, c.w - 1, y, Rgb(Scale(line, 45)));
        }
    }
}

}  // namespace

void DrawBackground(uint16_t* out, int w, int h, int index) {
    Canvas c{out, w, h};
    Lcg r{0xC0FFEEu + static_cast<uint32_t>(index) * 7919u};
    switch (index) {
        default:
        case 0: {  // Neon Loft: room with a city window and a neon sign
            VGradient(c, 0, kFloorY, 0x10082A, 0x40184A);  // night outside
            Skyline(c, r, 80, 12, 50, 0x0A0A1E, 0x00F0FF, 25);
            constexpr uint16_t kWall = Rgb(0x22123A);       // walls around a 20..150 x 14..80 window
            c.Rect(0, 0, 19, kFloorY, kWall);
            c.Rect(151, 0, w - 1, kFloorY, kWall);
            c.Rect(0, 0, w - 1, 13, kWall);
            c.Rect(0, 81, w - 1, kFloorY, kWall);
            c.Rect(84, 14, 85, 80, Rgb(0x3A2A5A));
            c.Rect(20, 47, 150, 47, Rgb(0x3A2A5A));
            NeonSign(c, 200, 20, 90, 22, 0xFF2E97);
            NeonSign(c, 300, 52, 60, 16, 0x00F0FF);
            c.Rect(320, 80, 380, kFloorY - 1, Rgb(0x2E1E4A));  // couch
            c.Rect(320, 76, 330, kFloorY - 1, Rgb(0x3A2A5A));
            Floor(c, 0x2A1A3A, 0xFF2E97, false);
            for (int x = 0; x < w; x += 24) {
                c.Rect(x, kFloorY + 1, x, h - 1, Rgb(0x1A1028));
            }
            break;
        }
        case 1: {  // Rain Alley
            VGradient(c, 0, kFloorY, 0x060A18, 0x101A30);
            Skyline(c, r, kFloorY, 40, 95, 0x0C1222, 0xFFD23F, 18);
            NeonSign(c, 40, 30, 30, 50, 0xFF2E97);
            NeonSign(c, 310, 20, 26, 44, 0x39FF88);
            Floor(c, 0x0C1426, 0x00F0FF, false);
            for (int i = 0; i < 140; i++) {
                int x = static_cast<int>(r.Next(w)), y = static_cast<int>(r.Next(h));
                c.Line(x, y, x - 1, y + 4, Rgb(0x5A7AAA));
            }
            for (int i = 0; i < 6; i++) {  // puddles
                int x = static_cast<int>(r.Next(w - 40));
                c.Rect(x, kFloorY + 4 + static_cast<int>(r.Next(5)), x + 30, kFloorY + 5 + static_cast<int>(r.Next(5)),
                       Rgb(0x2A4A7A));
            }
            break;
        }
        case 2: {  // Synth Grid: sunset, striped sun, perspective grid
            VGradient(c, 0, kFloorY, 0x14002A, 0xFF4A7A);
            Stars(c, r, 50, 50, 0xFFFFFF);
            for (int y = -26; y <= 26; y++) {
                int half = static_cast<int>(sqrtf(static_cast<float>(26 * 26 - y * y)));
                int yy = 70 + y;
                if (yy > kFloorY || (y > 0 && (y % 6) < 2)) {
                    continue;
                }
                c.Rect(w / 2 - half, yy, w / 2 + half, yy, Rgb(Lerp(0xFFD23F, 0xFF2E97, (y + 26) * 256 / 52)));
            }
            Floor(c, 0x1A0030, 0xFF2E97, true);
            break;
        }
        case 3: {  // Akiba Night: dense signs
            VGradient(c, 0, kFloorY, 0x0A0418, 0x1A0A2A);
            Skyline(c, r, kFloorY, 50, 100, 0x14102A, 0xFFF0C0, 30);
            const uint32_t cols[] = {0xFF2E97, 0x00F0FF, 0xFFD23F, 0x39FF88, 0xC040FF};
            for (int i = 0; i < 9; i++) {
                NeonSign(c, 8 + i * 44, 10 + static_cast<int>(r.Next(50)), 10 + static_cast<int>(r.Next(14)),
                         20 + static_cast<int>(r.Next(26)), cols[i % 5]);
            }
            Floor(c, 0x1A1028, 0xFFD23F, false);
            break;
        }
        case 4: {  // Chrome Lab
            VGradient(c, 0, kFloorY, 0x1A2630, 0x2A3A44);
            for (int x = 0; x < w; x += 50) {
                c.Rect(x, 0, x + 1, kFloorY, Rgb(0x0E161C));
                c.Rect(x + 8, 12, x + 40, 36, Rgb(0x0A1A22));
                c.Rect(x + 10, 14 + static_cast<int>(r.Next(16)), x + 38, 15 + static_cast<int>(r.Next(16)) + 2,
                       Rgb(0x39FF88));
            }
            for (int i = 0; i < 3; i++) {  // tubes
                int x = 60 + i * 120;
                c.Rect(x, 44, x + 18, 96, Rgb(0x0A2A3A));
                c.Rect(x + 2, 60, x + 16, 96, Rgb(0x00A0C0));
                c.Rect(x + 4, 62, x + 5, 94, Rgb(0x80F8FF));
            }
            Floor(c, 0x3A4A54, 0x00F0FF, true);
            break;
        }
        case 5: {  // Sky-Spire: above the clouds
            VGradient(c, 0, kFloorY, 0x2A5AAA, 0xF0A0C0);
            for (int i = 0; i < 7; i++) {
                int x = static_cast<int>(r.Next(w)), y = 20 + static_cast<int>(r.Next(50));
                c.Ellipse(static_cast<float>(x), static_cast<float>(y), 22, 5, 0xFFF0F8, false);
                c.Ellipse(static_cast<float>(x + 10), static_cast<float>(y - 3), 12, 5, 0xFFFFFF, false);
            }
            for (int i = 0; i < 5; i++) {
                int x = 30 + i * 80;
                c.Tri(x, 50 + static_cast<int>(r.Next(20)), 6, kFloorY, Rgb(0x5A6A9A));
            }
            Floor(c, 0xE0E8F8, 0xFFD23F, false);
            break;
        }
        case 6: {  // Sewer Glow: brick tunnel + toxic water
            VGradient(c, 0, kFloorY, 0x101810, 0x182418);
            for (int y = 0; y < kFloorY; y += 8) {
                for (int x = (y / 8 % 2) * 10; x < w; x += 20) {
                    c.Rect(x, y, x + 18, y + 6, Rgb(r.Next(4) ? 0x1E2A1E : 0x263426));
                }
            }
            for (int x = 30; x < w; x += 110) {  // pipes
                c.Rect(x, 0, x + 10, 70, Rgb(0x3A4A3A));
                c.Rect(x + 3, 70, x + 6, 70 + static_cast<int>(r.Next(20)), Rgb(0x39FF88));
            }
            Floor(c, 0x1A3A1A, 0x39FF88, false);
            c.Rect(0, h - 5, w - 1, h - 1, Rgb(0x2AC060));
            break;
        }
        case 7: {  // Arcade
            VGradient(c, 0, kFloorY, 0x0A0614, 0x140A24);
            const uint32_t cols[] = {0xFF2E97, 0x00F0FF, 0xFFD23F, 0x39FF88};
            for (int i = 0; i < 6; i++) {
                int x = 10 + i * 66;
                c.Rect(x, 30, x + 44, kFloorY - 1, Rgb(0x1A1430));
                c.Rect(x + 6, 38, x + 38, 64, Rgb(Scale(cols[i % 4], 45)));
                for (int k = 0; k < 6; k++) {
                    c.Px(x + 8 + static_cast<int>(r.Next(28)), 40 + static_cast<int>(r.Next(22)), Rgb(cols[i % 4]));
                }
                c.Rect(x, 24, x + 44, 29, Rgb(cols[i % 4]));
                c.Rect(x + 10, 72, x + 14, 76, Rgb(0xFF3B3B));
                c.Rect(x + 26, 72, x + 34, 74, Rgb(0xE8F7FF));
            }
            Floor(c, 0x1A0A2A, 0xC040FF, true);
            break;
        }
        case 8: {  // Server Garden: racks + plants
            VGradient(c, 0, kFloorY, 0x061410, 0x0C201A);
            for (int x = 8; x < w; x += 56) {
                c.Rect(x, 8, x + 30, kFloorY - 1, Rgb(0x10201C));
                for (int y = 12; y < kFloorY - 4; y += 6) {
                    c.Rect(x + 3, y, x + 27, y + 3, Rgb(0x0A1612));
                    c.Px(x + 5, y + 1, Rgb(r.Next(3) ? 0x39FF88 : 0xFFD23F));
                    c.Px(x + 8, y + 1, Rgb(r.Next(2) ? 0x00F0FF : 0x0A1612));
                }
                for (int k = 0; k < 4; k++) {  // vines
                    c.Line(x + 31 + k, 10, x + 33 + k * 3, 90 - k * 10, Rgb(0x2A8A3A));
                }
            }
            Floor(c, 0x1A2A1A, 0x39FF88, false);
            break;
        }
        case 9: {  // Blackwall: red glitch void
            VGradient(c, 0, kFloorY, 0x000000, 0x2A0008);
            for (int i = 0; i < 40; i++) {
                int y = static_cast<int>(r.Next(kFloorY)), x = static_cast<int>(r.Next(w));
                c.Rect(x, y, x + 10 + static_cast<int>(r.Next(60)), y + static_cast<int>(r.Next(2)),
                       Rgb(r.Next(3) ? 0xFF1A2A : 0x00F0FF));
            }
            for (int i = 0; i < 300; i++) {
                c.Px(static_cast<int>(r.Next(w)), static_cast<int>(r.Next(kFloorY)), Rgb(0x5A0010));
            }
            Floor(c, 0x1A0006, 0xFF1A2A, true);
            break;
        }
    }
}

// ============================================================== blit

void Blit(uint16_t* dst, int dw, int dh, const uint16_t* src, int sw, int sh, int x, int y, int scale,
          bool flip) {
    if (dst == nullptr || src == nullptr || scale < 1) {
        return;
    }
    for (int sy = 0; sy < sh; sy++) {
        for (int sx = 0; sx < sw; sx++) {
            uint16_t v = src[sy * sw + (flip ? sw - 1 - sx : sx)];
            if (v == kKey) {
                continue;
            }
            for (int oy = 0; oy < scale; oy++) {
                int yy = y + sy * scale + oy;
                if (yy < 0 || yy >= dh) {
                    continue;
                }
                uint16_t* row = dst + yy * dw;
                for (int ox = 0; ox < scale; ox++) {
                    int xx = x + sx * scale + ox;
                    if (xx >= 0 && xx < dw) {
                        row[xx] = v;
                    }
                }
            }
        }
    }
}

}  // namespace tama::art

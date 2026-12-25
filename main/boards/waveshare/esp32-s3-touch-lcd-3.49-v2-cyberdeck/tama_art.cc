#include "tama_art.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace tama::art {

namespace {

constexpr uint16_t kOutline = Rgb(0x0D0A1A);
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

// ---------------------------------------------------------------- chibi kit
//
// Every hatched pet is a chibi: a big round head (~60 % of the figure), a
// small body, stubby paws and feet, glossy 2 x 3 eyes with a white catchlight
// (or glowing LED / visor eyes for the machines), rosy cheeks, 2-tone cell
// shading and a 1 px #0D0A1A outline. tools/tama_assets.py mirrors this code
// line by line; keep the two in step.

constexpr uint32_t kInk = 0x0D0A1A;
constexpr uint32_t kCheek = 0xFF7AB0;
constexpr uint32_t kShadeTo = 0x2A1050;  // cell shadows lean purple
constexpr uint32_t kScreen = 0x14122A;    // bot / CRT face screens

uint32_t Shadow(uint32_t c) { return Lerp(c, kShadeTo, 80); }
uint32_t Light(uint32_t c) { return Lerp(c, 0xFFFFFF, 120); }

// 2-tone cell-shaded ellipse: base + a shadow crescent along the bottom /
// right (belly, chin), and a small highlight spot at the top-left.
void Toon(Canvas& c, float cx, float cy, float rx, float ry, uint32_t col) {
    uint16_t base = Rgb(col), dark = Rgb(Shadow(col)), light = Rgb(Light(col));
    for (int y = static_cast<int>(cy - ry - 1); y <= static_cast<int>(cy + ry + 1); y++) {
        for (int x = static_cast<int>(cx - rx - 1); x <= static_cast<int>(cx + rx + 1); x++) {
            float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
            if (dx * dx + dy * dy > 1.0f) {
                continue;
            }
            uint16_t p = base;
            float hx = dx + 0.42f, hy = dy + 0.48f;
            if (dy + dx * 0.3f > 0.52f) {
                p = dark;
            } else if (hx * hx + hy * hy < 0.06f) {
                p = light;
            }
            c.Px(x, y, p);
        }
    }
}

// Flat ellipse (no shading): muzzles, bellies, cheeks.
void Flat(Canvas& c, float cx, float cy, float rx, float ry, uint32_t col) {
    c.Ellipse(cx, cy, rx, ry, col, false);
}

struct Face {
    int hx, hy;       // head centre (column hx is the right half of the middle)
    uint32_t eye, acc, body;
    bool visor = false, led = false, sick = false, muzzle = false, beak = false, fangs = false;
    bool cheeks = true, mouth = true;
};

// Eyes at columns hx-4..hx-3 and hx+2..hx+3, rows hy-1..hy+1.
void DrawFace(Canvas& c, const Face& f) {
    const int hx = f.hx, hy = f.hy;
    const uint16_t ink = Rgb(kInk), white = kWhite;
    if (f.muzzle) {
        Flat(c, static_cast<float>(hx), hy + 3.0f, 3.5f, 2.2f, Light(f.body));
    }
    if (f.sick) {
        for (int ex : {hx - 4, hx + 2}) {  // >< eyes
            c.Px(ex, hy - 1, ink);
            c.Px(ex + 1, hy, ink);
            c.Px(ex, hy + 1, ink);
        }
    } else if (f.visor) {
        c.Rect(hx - 8, hy - 1, hx + 7, hy + 1, Rgb(kScreen));
        for (int ex : {hx - 4, hx + 2}) {
            c.Rect(ex, hy - 1, ex + 1, hy, Rgb(f.eye));
            c.Px(ex, hy + 1, Rgb(Shadow(f.eye)));
            c.Px(ex + 1, hy + 1, Rgb(Shadow(f.eye)));
        }
        c.Px(hx - 7, hy - 1, white);
    } else {
        for (int ex : {hx - 4, hx + 2}) {
            c.Rect(ex, hy - 1, ex + 1, hy + 1, Rgb(f.eye));
            if (f.led) {
                c.Px(ex + 1, hy - 1, Rgb(Light(f.eye)));
            } else {
                c.Px(ex + 1, hy + 1, Rgb(Lerp(f.eye, f.acc, 150)));  // neon glint
            }
            c.Px(ex, hy - 1, white);  // catchlight
        }
    }
    if (f.cheeks && !f.sick) {
        c.Rect(hx - 7, hy + 2, hx - 6, hy + 2, Rgb(kCheek));
        c.Rect(hx + 5, hy + 2, hx + 6, hy + 2, Rgb(kCheek));
    }
    uint16_t m = f.led ? Rgb(f.eye) : ink;
    if (f.beak) {
        c.Rect(hx - 1, hy + 2, hx, hy + 3, Rgb(f.acc));
        c.Px(hx - 1, hy + 4, Rgb(Shadow(f.acc)));
        c.Px(hx, hy + 4, Rgb(Shadow(f.acc)));
        return;
    }
    if (f.muzzle) {
        c.Rect(hx - 1, hy + 2, hx, hy + 2, ink);  // nose
    }
    if (!f.mouth) {
        return;
    }
    if (f.sick) {
        c.Px(hx - 2, hy + 4, m);
        c.Px(hx - 1, hy + 3, m);
        c.Px(hx, hy + 4, m);
        c.Px(hx + 1, hy + 3, m);
        return;
    }
    c.Px(hx - 2, hy + 3, m);  // happy "w" smile
    c.Px(hx - 1, hy + 4, m);
    c.Px(hx, hy + 4, m);
    c.Px(hx + 1, hy + 3, m);
    if (f.fangs) {
        c.Px(hx - 2, hy + 4, white);
        c.Px(hx + 1, hy + 4, white);
    }
}

// Small body + stubby paws + feet under a head at (hx, hy). Frame 1 lifts the
// left foot (walk) while the head bobs down a pixel.
void ChibiBody(Canvas& c, int hx, uint32_t body, uint32_t belly, int frame, float rx = 7.0f) {
    float cx = static_cast<float>(hx);
    Toon(c, cx - 7.0f, 29.5f - frame, 2.5f, 2.0f, Shadow(body));  // feet
    Toon(c, cx + 7.0f - 1.0f, 29.5f, 2.5f, 2.0f, Shadow(body));
    Toon(c, cx, 25.0f, rx, 4.6f, body);
    Flat(c, cx, 26.0f, rx - 3.0f, 2.6f, belly);
    Toon(c, cx - rx - 1.0f, 24.5f, 2.0f, 2.0f, body);  // paws
    Toon(c, cx + rx, 24.5f, 2.0f, 2.0f, body);
}

void Bolt(Canvas& c, int x, int y, uint16_t col) {  // 5-row lightning mark
    c.Px(x + 1, y, col);
    c.Px(x, y + 1, col);
    c.Rect(x, y + 2, x + 2, y + 2, col);
    c.Px(x + 1, y + 3, col);
    c.Px(x, y + 4, col);
}

}  // namespace

// ============================================================== anchors

Anchor PetAnchor(int egg, int local) {
    const SpeciesInfo& sp = Species(egg, local);
    switch (sp.shape) {
        case Shape::kEgg: return {16, 15, 7};
        case Shape::kBlob: return {16, 21, 9};
        case Shape::kCube: return {16, 15, 8};
        case Shape::kSerpent: return {16, 13, 8};
        case Shape::kWorm: return {19, 14, 8};
        default: return {16, 14, 8};  // the standard chibi head
    }
}

// ============================================================== pets

void DrawPet(uint16_t* out, int egg, int local, int frame, bool sick, bool has_accent, uint32_t accent_in) {
    Canvas c{out, kSprite, kSprite};
    c.Clear(kKey);
    const SpeciesInfo& sp = Species(egg, local);
    uint32_t body = sp.body;
    uint32_t acc = has_accent ? accent_in : sp.accent;
    if (sick) {
        body = Lerp(body, 0x88A060, 110);  // greenish, washed out
    }
    const uint32_t f = sp.features;
    const int bob = frame & 1;
    const Anchor anchor = PetAnchor(egg, local);
    const int hx = anchor.hx;
    const int hy = anchor.hy + bob;  // head bobs down on frame 1
    const uint32_t belly = Light(body);
    Face face{hx, hy, sp.eye, acc, body};
    face.visor = (f & kFeatVisor) != 0;
    face.sick = sick;
    bool has_face = true;
    float head_rx = 10.0f, head_ry = 8.0f;
    bool draw_head = true;

    // ---- behind everything: wings, tails, manes, top-of-head ears
    if (f & kFeatWings) {
        uint32_t wc = sp.shape == Shape::kMantis ? Lerp(acc, 0xFFFFFF, 90) : acc;
        float wy = (sp.shape == Shape::kKnight ? 20.0f : 22.0f) - static_cast<float>(bob * 2);
        Toon(c, 5.5f, wy, 5.0f, 3.5f, wc);
        Toon(c, 26.5f, wy, 5.0f, 3.5f, wc);
        for (int i = 0; i < 3; i++) {  // feather tips
            c.Px(2 + i * 2, static_cast<int>(wy) + 2, Rgb(Shadow(wc)));
            c.Px(29 - i * 2, static_cast<int>(wy) + 2, Rgb(Shadow(wc)));
        }
    }
    if (f & kFeatTail) {
        if (f & kFeatFoxEars) {  // big fluffy tail with an accent tip
            Toon(c, 5.5f, 21.0f - bob, 4.0f, 5.5f, body);
            Toon(c, 4.5f, 16.5f - bob, 2.5f, 2.0f, acc);
        } else if (f & kFeatCatEars) {  // thin curled cat tail
            c.Line(9, 26, 4, 21 - bob, Rgb(body));
            c.Line(10, 26, 5, 21 - bob, Rgb(body));
            c.Rect(4, 18 - bob, 5, 20 - bob, Rgb(acc));
        } else {  // short curly tail / robo antenna-tail
            Toon(c, 7.5f, 24.0f - bob, 2.5f, 2.5f, sp.shape == Shape::kBot ? acc : body);
        }
    }
    if (f & kFeatMane) {
        Toon(c, static_cast<float>(hx), hy + 4.0f, 12.0f, 6.0f, acc);
    }
    if (f & kFeatCatEars) {
        c.Tri(hx - 7, hy - 12, 3, hy - 5, Rgb(body));
        c.Tri(hx + 6, hy - 12, 3, hy - 5, Rgb(body));
        c.Tri(hx - 7, hy - 10, 1, hy - 6, Rgb(acc));
        c.Tri(hx + 6, hy - 10, 1, hy - 6, Rgb(acc));
    }
    if (f & kFeatFoxEars) {
        c.Tri(hx - 7, hy - 14, 3, hy - 5, Rgb(body));
        c.Tri(hx + 6, hy - 14, 3, hy - 5, Rgb(body));
        c.Tri(hx - 7, hy - 14, 1, hy - 12, Rgb(acc));  // tips
        c.Tri(hx + 6, hy - 14, 1, hy - 12, Rgb(acc));
        c.Tri(hx - 7, hy - 10, 1, hy - 7, Rgb(belly));
        c.Tri(hx + 6, hy - 10, 1, hy - 7, Rgb(belly));
    }
    if (f & kFeatBearEars) {
        Toon(c, hx - 7.0f, hy - 6.5f, 3.0f, 3.0f, body);
        Toon(c, hx + 7.0f, hy - 6.5f, 3.0f, 3.0f, body);
        Flat(c, hx - 7.0f, hy - 6.5f, 1.5f, 1.5f, acc);
        Flat(c, hx + 7.0f, hy - 6.5f, 1.5f, 1.5f, acc);
    }
    if (f & kFeatHorns) {
        c.Tri(hx - 6, hy - 13, 1, hy - 6, Rgb(acc));
        c.Tri(hx + 5, hy - 13, 1, hy - 6, Rgb(acc));
    }

    // ---- body plan
    switch (sp.shape) {
        case Shape::kEgg: {
            int wob = frame ? 1 : 0;
            float ex = 16.0f + wob;
            Toon(c, ex, 18.0f, 10.0f, 12.5f, body);
            if (egg == 0) {  // neon bio: zigzag band + spots
                for (int x = 7; x <= 24; x++) {
                    int y = 17 + ((x / 2) & 1);
                    c.Px(x + wob, y, Rgb(acc));
                    c.Px(x + wob, y + 1, Rgb(acc));
                }
                for (auto [x, y] : {std::pair{11, 11}, {20, 9}, {13, 24}, {21, 23}}) {
                    Flat(c, static_cast<float>(x + wob), static_cast<float>(y), 1.6f, 1.6f, 0x39FF14);
                }
            } else {  // chrome core: bands + rivets
                c.Rect(7 + wob, 14, 24 + wob, 15, Rgb(acc));
                c.Rect(7 + wob, 21, 24 + wob, 21, Rgb(Shadow(acc)));
                for (int x : {9, 13, 18, 22}) {
                    c.Px(x + wob, 18, Rgb(0xFFD600));
                }
            }
            if (frame) {  // glowing cracks
                uint16_t glow = Rgb(Light(acc));
                const int pts[][2] = {{8, 11}, {11, 8}, {14, 12}, {17, 7}, {20, 11}, {23, 9}};
                for (int i = 0; i < 5; i++) {
                    c.Line(pts[i][0] + wob, pts[i][1], pts[i + 1][0] + wob, pts[i + 1][1], glow);
                }
                for (int i = 0; i < 6; i++) {
                    c.Px(pts[i][0] + wob, pts[i][1] - 1, Rgb(acc));
                }
            }
            has_face = false;
            draw_head = false;
            break;
        }
        case Shape::kBlob: {  // squishy mochi: the whole pet is one head
            float rx = bob ? 13.0f : 12.0f, ry = bob ? 9.0f : 9.5f;
            Toon(c, 16.0f, 31.5f - ry, rx, ry, body);
            if (f & kFeatDrip) {
                c.Rect(7, 26, 8, 30 + bob, Rgb(body));
                c.Rect(23, 27, 24, 31 - bob, Rgb(body));
                c.Px(7, 31 - bob, Rgb(acc));
                c.Px(24, 30 + bob, Rgb(acc));
            } else {  // floating data bit
                c.Rect(15, 8 - bob, 16, 9 - bob, Rgb(acc));
                c.Px(15, 8 - bob, kWhite);
            }
            c.Rect(9, 16 + bob, 10, 16 + bob, kWhite);  // mochi shine
            face.hy = 22 + bob;
            draw_head = false;
            break;
        }
        case Shape::kQuad: {
            bool pug = (f & kFeatFloppyEars) != 0;
            ChibiBody(c, hx, body, belly, bob, pug ? 8.0f : 7.0f);
            face.muzzle = true;
            if (pug) {
                face.body = Shadow(Shadow(body));  // dark pug mask (Light() of it)
            }
            break;
        }
        case Shape::kBot: {
            Toon(c, 10.0f, 29.5f, 2.5f, 2.0f, 0x404858);  // wheels / feet
            Toon(c, 22.0f, 29.5f, 2.5f, 2.0f, 0x404858);
            Toon(c, 16.0f, 25.0f, 6.5f, 4.5f, Shadow(body));
            c.Rect(15, 24, 16, 25, Rgb(bob ? Light(acc) : acc));  // chest light
            Toon(c, 8.5f, 24.5f, 2.0f, 2.0f, body);
            Toon(c, 23.5f, 24.5f, 2.0f, 2.0f, body);
            head_ry = 8.5f;
            break;
        }
        case Shape::kBird: {
            Toon(c, 16.0f, 25.0f, 7.0f, 5.0f, body);
            Flat(c, 16.0f, 26.0f, 4.0f, 3.0f, belly);
            c.Rect(12, 29, 13, 31, Rgb(acc));  // talons
            c.Rect(18, 29, 19, 31, Rgb(acc));
            Toon(c, 8.0f, 24.0f - bob, 2.5f, 4.0f, Shadow(body));  // little wings
            Toon(c, 24.0f, 24.0f - bob, 2.5f, 4.0f, Shadow(body));
            if (!face.visor) {  // owl ear tufts
                c.Tri(hx - 7, hy - 11, 2, hy - 5, Rgb(body));
                c.Tri(hx + 6, hy - 11, 2, hy - 5, Rgb(body));
            }
            face.beak = (f & kFeatBeak) != 0;
            break;
        }
        case Shape::kKnight: {
            uint32_t armor = Shadow(body);
            Toon(c, 12.5f, 29.5f, 2.5f, 2.0f, 0x404858);
            Toon(c, 19.5f, 29.5f - bob, 2.5f, 2.0f, 0x404858);
            Toon(c, 16.0f, 25.0f, 7.0f, 4.6f, body);
            c.Rect(14, 23, 17, 26, Rgb(armor));
            c.Rect(15, 24, 16, 25, Rgb(acc));  // core gem
            Toon(c, 8.0f, 24.5f, 2.2f, 2.2f, armor);
            Toon(c, 24.0f, 24.5f, 2.2f, 2.2f, armor);
            if ((f & kFeatHorns) && face.visor) {  // aegis shield
                c.Rect(23, 21, 27, 27, Rgb(acc));
                c.Rect(24, 22, 26, 26, Rgb(Shadow(acc)));
                c.Rect(25, 23, 25, 25, kWhite);
            }
            if (f & kFeatWings) {  // valkyrie crest
                c.Rect(15, hy - 11, 16, hy - 7, Rgb(acc));
            }
            face.fangs = (f & kFeatHorns) && !face.visor;
            break;
        }
        case Shape::kSerpent: {  // coiled chibi snake
            Toon(c, 16.0f, 27.5f, 10.0f, 3.5f, body);
            Toon(c, 16.0f, 23.0f + bob * 0.5f, 7.5f, 3.0f, Shadow(body));
            for (int x = 11; x <= 20; x += 3) {
                c.Px(x, 28, Rgb(acc));  // belly scales
            }
            c.Tri(27, 24, 1, 27, Rgb(body));  // tail tip
            head_rx = 10.5f;
            head_ry = 7.5f;
            break;
        }
        case Shape::kSphere: {  // floating orb with a sphinx headdress
            Flat(c, 16.0f, 30.5f, 5.0f, 1.3f, 0x202030);  // hover shadow
            for (int i = 0; i < 64; i++) {  // back half of the orbit ring
                float a = static_cast<float>(i) * 6.2831853f / 64.0f;
                if (sinf(a) < 0) {
                    c.Px(static_cast<int>(lroundf(16 + 14.0f * cosf(a))),
                         static_cast<int>(lroundf(hy + 4.0f + 3.5f * sinf(a))), Rgb(Shadow(acc)));
                }
            }
            for (int y = hy - 2; y <= hy + 9; y++) {  // striped side flaps
                uint16_t s = Rgb(((y - hy) & 2) ? acc : 0xFFD600);
                c.Rect(5, y, 7, y, s);
                c.Rect(24, y, 26, y, s);
            }
            break;
        }
        case Shape::kApe: {
            ChibiBody(c, hx, body, belly, bob, 9.0f);
            Toon(c, 5.0f, 26.0f, 3.2f, 3.0f, Shadow(body));  // big fists
            Toon(c, 27.0f, 26.0f, 3.2f, 3.0f, Shadow(body));
            c.Rect(15, 24, 16, 25, Rgb(acc));  // reactor
            face.muzzle = !face.visor;
            head_rx = 9.5f;
            break;
        }
        case Shape::kMantis: {
            Toon(c, 16.0f, 25.0f, 5.0f, 4.5f, body);
            for (int lx : {12, 19}) {
                c.Line(lx, 28, lx - 2 + (lx > 16 ? 4 : 0), 31, Rgb(Shadow(body)));
            }
            c.Line(11, 24, 6, 18 - bob, Rgb(acc));  // raised scythes
            c.Line(6, 18 - bob, 7, 24, Rgb(acc));
            c.Line(20, 24, 25, 18 - bob, Rgb(acc));
            c.Line(25, 18 - bob, 24, 24, Rgb(acc));
            head_rx = 9.5f;
            head_ry = 7.5f;
            break;
        }
        case Shape::kWorm: {  // segmented caterpillar trailing left
            for (int i = 0; i < 3; i++) {
                float sx = 4.5f + i * 4.5f, sy = 26.5f - (((i + frame) & 1) ? 1.0f : 0.0f);
                Toon(c, sx, sy, 3.5f, 3.5f, i % 2 ? acc : body);
                c.Px(static_cast<int>(sx), 30, Rgb(Shadow(body)));  // nub feet
            }
            Toon(c, 19.0f, 26.5f, 5.0f, 4.0f, body);
            head_rx = 9.0f;
            break;
        }
        case Shape::kCrt: {  // retro CRT buddy
            Toon(c, 12.5f, 29.5f, 2.5f, 2.0f, Shadow(body));
            Toon(c, 19.5f, 29.5f - bob, 2.5f, 2.0f, Shadow(body));
            c.Rect(13, 22, 18, 24, Rgb(0x404858));  // neck stand
            Toon(c, 16.0f, 26.0f, 6.0f, 3.2f, body);
            int top = hy - 8;
            c.Rect(6, top, 25, top + 15, Rgb(body));
            c.Rect(6, top, 25, top, Rgb(Light(body)));
            c.Rect(23, top + 1, 25, top + 15, Rgb(Shadow(body)));
            c.Rect(8, top + 2, 21, top + 13, Rgb(kScreen));
            for (int y = top + 3; y <= top + 12; y += 2) {  // scanlines
                c.Rect(8, y, 21, y, Rgb(0x1C2A30));
            }
            c.Px(24, top + 4, Rgb(acc));  // knobs
            c.Px(24, top + 7, Rgb(0xFF2E97));
            c.Px(6, top, kKey);
            c.Px(25, top, kKey);
            c.Px(6, top + 15, kKey);
            c.Px(25, top + 15, kKey);
            face.hx = 15;
            face.led = true;
            draw_head = false;
            break;
        }
        case Shape::kCube: {  // Scrap-Can: a chibi trash can peeking out
            c.Rect(10, 30, 12, 31, Rgb(Shadow(body)));
            c.Rect(19, 30 - bob, 21, 31 - bob, Rgb(Shadow(body)));
            c.Rect(8, 11, 23, 29, Rgb(body));
            for (int x = 10; x <= 21; x += 4) {
                c.Rect(x, 12, x, 28, Rgb(Shadow(body)));  // ridges
            }
            c.Rect(21, 11, 23, 29, Rgb(Shadow(body)));
            int lid = 8 - bob;  // lid lifts on frame 1
            c.Rect(6, lid, 25, lid + 2, Rgb(Light(body)));
            c.Rect(14, lid - 2, 17, lid - 1, Rgb(Shadow(body)));
            c.Rect(8, 13, 20, 19, Rgb(body));  // face plate
            face.hy = 16;
            draw_head = false;
            break;
        }
    }

    if (draw_head) {
        uint32_t head_col = body;
        Toon(c, static_cast<float>(hx), static_cast<float>(hy), head_rx, head_ry, head_col);
        if (sp.shape == Shape::kBot) {  // face screen with LED eyes
            c.Rect(hx - 8, hy - 3, hx + 7, hy + 5, Rgb(kScreen));
            c.Px(hx - 8, hy - 3, Rgb(body));
            c.Px(hx + 7, hy - 3, Rgb(body));
            c.Px(hx - 8, hy + 5, Rgb(body));
            c.Px(hx + 7, hy + 5, Rgb(body));
            face.led = true;
        }
        if (sp.shape == Shape::kApe && !sick) {  // brow ridge
            c.Rect(hx - 6, hy - 3, hx + 5, hy - 3, Rgb(Shadow(body)));
        }
        if (sp.shape == Shape::kSerpent) {  // forked tongue
            c.Rect(hx - 1, hy + 5, hx, hy + 5, Rgb(0xFF2E97));
            c.Px(hx - 2, hy + 6, Rgb(0xFF2E97));
            c.Px(hx + 1, hy + 6, Rgb(0xFF2E97));
        }
    }

    // ---- features drawn over the head
    if (f & kFeatFloppyEars) {
        uint32_t ec = sp.shape == Shape::kBot ? acc : Shadow(Shadow(body));
        Toon(c, hx - 10.0f, hy + 0.5f, 2.6f, 5.0f, ec);
        Toon(c, hx + 10.0f, hy + 0.5f, 2.6f, 5.0f, ec);
    }
    if (f & kFeatHeadset) {
        uint16_t band = Rgb(0x404858);
        for (int x = hx - 9; x <= hx + 8; x++) {
            float t = (x + 0.5f - hx) / 10.5f;
            int y = hy - static_cast<int>(lroundf(9.0f * sqrtf(std::max(0.0f, 1.0f - t * t))));
            c.Px(x, y, band);
        }
        c.Rect(hx - 11, hy - 2, hx - 9, hy + 2, Rgb(acc));
        c.Rect(hx + 8, hy - 2, hx + 10, hy + 2, Rgb(acc));
        c.Line(hx - 10, hy + 3, hx - 6, hy + 6, band);  // mic boom
        c.Px(hx - 5, hy + 6, Rgb(0x39FF14));
    }
    if (f & kFeatAntenna) {
        bool twin = sp.shape == Shape::kWorm || sp.shape == Shape::kMantis || sp.shape == Shape::kCrt;
        uint16_t tip = Rgb(bob ? Light(acc) : acc);
        int base = sp.shape == Shape::kCrt ? hy - 8 : hy - 7;
        if (twin) {
            c.Line(hx - 3, base, hx - 6, base - 5, Rgb(0x404858));
            c.Line(hx + 2, base, hx + 5, base - 5, Rgb(0x404858));
            c.Rect(hx - 7, base - 7, hx - 6, base - 6, tip);
            c.Rect(hx + 5, base - 7, hx + 6, base - 6, tip);
        } else {
            c.Line(hx, base, hx + 3, base - 5, Rgb(0x404858));
            c.Rect(hx + 3, base - 7, hx + 4, base - 6, tip);
        }
    }
    if (f & kFeatSpikes) {
        int top = sp.shape == Shape::kBlob ? 13 : sp.shape == Shape::kCube ? 8 - bob : hy - 7;
        for (int x : {hx - 5, hx - 1, hx, hx + 4}) {
            c.Tri(x, top - 5, 1, top, Rgb(acc));
        }
    }
    if (f & kFeatBolt) {
        Bolt(c, hx - 1, hy - 7, Rgb(acc));  // forehead mark
    }
    if (has_face) {
        DrawFace(c, face);
    }
    if (f & kFeatRust) {
        uint16_t rust = Rgb(0x8A4A20);
        for (auto [x, y] : {std::pair{9, 22}, {20, 25}, {12, 27}, {22, 14}, {7, 9}}) {
            if (c.Get(x, y) != kKey) {
                c.Px(x, y, rust);
            }
            if (c.Get(x + 1, y) != kKey) {
                c.Px(x + 1, y, rust);
            }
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

// ============================================================== food icons
//
// 20 x 20 icons from a tiny op list. tools/tama_assets.py parses this table
// from the source (keep one op per line), so the SD art matches exactly.
// Ellipse args are in half pixels (cx*2, cy*2, rx*2, ry*2); the others are
// whole pixels: rect x0 y0 x1 y1 / line x0 y0 x1 y1 / px x y / tri apex-x
// apex-y half-width base-y (base-y < apex-y points down) / hole = clear.

namespace {

enum FoodOp : uint8_t { kOpEnd, kOpToon, kOpFlat, kOpHole, kOpRect, kOpLine, kOpPx, kOpTri };
struct FoodStep {
    FoodOp op;
    uint32_t color;
    int8_t a, b, c, d;
};

// clang-format off
constexpr FoodStep kFoodArt[] = {
    // meal 0 Cyber-Ration
    {kOpRect, 0x5A6A8A, 2, 7, 17, 13},
    {kOpRect, 0xC8D4E8, 3, 7, 16, 13},
    {kOpRect, 0xFFFFFF, 3, 7, 16, 7},
    {kOpRect, 0x00F5FF, 6, 9, 13, 11},
    {kOpPx, 0x0D0A1A, 8, 10, 0, 0},
    {kOpPx, 0x0D0A1A, 11, 10, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 1 Synth-Noodles
    {kOpToon, 0xFF2E97, 20, 24, 16, 12},
    {kOpFlat, 0xFFD08A, 20, 18, 15, 5},
    {kOpLine, 0xFFF0A0, 5, 9, 9, 10},
    {kOpLine, 0xFFF0A0, 9, 9, 14, 10},
    {kOpPx, 0x39FF14, 12, 9, 0, 0},
    {kOpLine, 0xC08850, 12, 1, 16, 9},
    {kOpLine, 0xC08850, 14, 1, 17, 8},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 2 Byte-Burger
    {kOpToon, 0xE0A050, 20, 15, 16, 9},
    {kOpPx, 0xFFFFFF, 7, 5, 0, 0},
    {kOpPx, 0xFFFFFF, 11, 4, 0, 0},
    {kOpPx, 0xFFFFFF, 13, 6, 0, 0},
    {kOpRect, 0x39FF14, 2, 11, 17, 11},
    {kOpRect, 0xFFD600, 3, 12, 16, 12},
    {kOpRect, 0x6A3A20, 3, 13, 16, 14},
    {kOpToon, 0xD09040, 20, 32, 15, 4},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 3 Nano-Bento
    {kOpRect, 0x2A2A40, 2, 5, 17, 15},
    {kOpRect, 0xF0F0F0, 3, 6, 8, 14},
    {kOpRect, 0xFF7A5C, 10, 6, 16, 9},
    {kOpRect, 0x39FF14, 10, 11, 16, 14},
    {kOpPx, 0xFF2E97, 5, 9, 0, 0},
    {kOpRect, 0x00F5FF, 2, 5, 17, 5},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 4 Tempura-Chips
    {kOpToon, 0xFFC860, 14, 18, 7, 5},
    {kOpToon, 0xFFB040, 24, 16, 7, 5},
    {kOpToon, 0xFFD890, 20, 22, 8, 4},
    {kOpRect, 0xFF2E97, 3, 12, 16, 16},
    {kOpRect, 0xFFFFFF, 3, 12, 16, 12},
    {kOpRect, 0x00F5FF, 6, 14, 13, 14},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 5 Katsu-Don (chicken)
    {kOpToon, 0x5AA8FF, 20, 26, 16, 11},
    {kOpFlat, 0xF8F8F0, 20, 19, 15, 5},
    {kOpRect, 0xD08A30, 5, 7, 14, 10},
    {kOpRect, 0xF0B050, 5, 7, 14, 7},
    {kOpPx, 0x6A3A20, 8, 8, 0, 0},
    {kOpPx, 0x6A3A20, 11, 8, 0, 0},
    {kOpRect, 0xFFE040, 12, 10, 15, 11},
    {kOpPx, 0x39FF14, 6, 11, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 6 Plasma-Curry
    {kOpToon, 0xD8D8E8, 20, 24, 18, 9},
    {kOpToon, 0xF8F8F0, 14, 21, 8, 5},
    {kOpToon, 0xFF7A1C, 25, 24, 10, 6},
    {kOpPx, 0xC060FF, 11, 11, 0, 0},
    {kOpPx, 0xC060FF, 14, 12, 0, 0},
    {kOpPx, 0x00F5FF, 13, 10, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 7 Data-Dumplings
    {kOpToon, 0xF0E8D8, 11, 25, 8, 6},
    {kOpToon, 0xF0E8D8, 29, 25, 8, 6},
    {kOpToon, 0xF8F0E0, 20, 19, 8, 6},
    {kOpLine, 0xC8B8A0, 9, 7, 11, 9},
    {kOpPx, 0x00F5FF, 4, 3, 0, 0},
    {kOpPx, 0x00F5FF, 15, 2, 0, 0},
    {kOpPx, 0x00F5FF, 10, 1, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 8 Grid-Wrap
    {kOpToon, 0xE8C890, 18, 22, 15, 9},
    {kOpToon, 0x39FF14, 32, 18, 5, 6},
    {kOpPx, 0xFF3B3B, 16, 8, 0, 0},
    {kOpLine, 0x00F5FF, 4, 9, 13, 9},
    {kOpLine, 0x00F5FF, 6, 7, 6, 14},
    {kOpLine, 0x00F5FF, 10, 7, 10, 14},
    {kOpEnd, 0, 0, 0, 0, 0},
    // meal 9 Wagyu-Skewer
    {kOpLine, 0xC08850, 2, 17, 17, 2},
    {kOpToon, 0xB04A30, 12, 26, 6, 6},
    {kOpToon, 0xB04A30, 20, 18, 6, 6},
    {kOpToon, 0xB04A30, 28, 10, 6, 6},
    {kOpPx, 0x39FF14, 8, 10, 0, 0},
    {kOpPx, 0x39FF14, 12, 6, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 0 Neon-Boba
    {kOpRect, 0xFFB0D8, 6, 5, 13, 16},
    {kOpRect, 0xFFD0E8, 6, 5, 7, 16},
    {kOpRect, 0x00F5FF, 5, 4, 14, 5},
    {kOpRect, 0xFFD600, 11, 0, 12, 3},
    {kOpPx, 0x3A1A2A, 8, 14, 0, 0},
    {kOpPx, 0x3A1A2A, 10, 15, 0, 0},
    {kOpPx, 0x3A1A2A, 12, 14, 0, 0},
    {kOpPx, 0x3A1A2A, 9, 13, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 1 Plasma-Donut
    {kOpToon, 0xE0A060, 20, 20, 16, 14},
    {kOpFlat, 0xFF2E97, 20, 18, 14, 10},
    {kOpHole, 0, 20, 19, 5, 4},
    {kOpPx, 0x00F5FF, 6, 7, 0, 0},
    {kOpPx, 0xFFD600, 13, 6, 0, 0},
    {kOpPx, 0x39FF14, 14, 11, 0, 0},
    {kOpPx, 0xFFFFFF, 5, 11, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 2 Volt-Candy
    {kOpTri, 0xFFE880, 3, 10, 3, 3},
    {kOpRect, 0xFFE880, 2, 7, 4, 13},
    {kOpRect, 0xFFE880, 15, 7, 17, 13},
    {kOpToon, 0xFFD600, 20, 20, 11, 9},
    {kOpLine, 0x0D0A1A, 10, 7, 8, 10},
    {kOpLine, 0x0D0A1A, 8, 10, 11, 10},
    {kOpLine, 0x0D0A1A, 11, 10, 9, 13},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 3 Matcha-Agar
    {kOpToon, 0xFFFFFF, 20, 31, 17, 3},
    {kOpToon, 0x7AD050, 20, 22, 13, 13},
    {kOpRect, 0x5AB040, 4, 14, 15, 14},
    {kOpPx, 0xFFFFFF, 7, 7, 0, 0},
    {kOpPx, 0xFFFFFF, 8, 6, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 4 Holo-Mochi (dango)
    {kOpLine, 0xC08850, 10, 0, 10, 19},
    {kOpToon, 0xFFB0D0, 21, 9, 7, 6},
    {kOpToon, 0xF8F8FF, 21, 20, 7, 6},
    {kOpToon, 0x90F0C0, 21, 31, 7, 6},
    {kOpPx, 0x00F5FF, 8, 9, 0, 0},
    {kOpPx, 0xFF2E97, 12, 10, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 5 Byte-Pudding
    {kOpToon, 0xFFFFFF, 20, 31, 17, 3},
    {kOpRect, 0xFFD890, 5, 7, 14, 14},
    {kOpRect, 0xFFE8B0, 5, 7, 6, 14},
    {kOpRect, 0x8A4A20, 6, 5, 13, 7},
    {kOpRect, 0xC07030, 7, 5, 12, 5},
    {kOpPx, 0xFF2E97, 9, 4, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 6 Cyber-Taiyaki
    {kOpTri, 0xC88840, 16, 10, 4, 15},
    {kOpTri, 0xC88840, 16, 10, 4, 5},
    {kOpToon, 0xD8A050, 18, 20, 13, 9},
    {kOpPx, 0x0D0A1A, 5, 8, 0, 0},
    {kOpPx, 0x00F5FF, 5, 7, 0, 0},
    {kOpLine, 0xA06830, 9, 8, 11, 10},
    {kOpLine, 0xA06830, 11, 8, 13, 10},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 7 Pixel-Ice
    {kOpTri, 0xE0A060, 10, 18, 4, 10},
    {kOpToon, 0x7AF0FF, 20, 14, 11, 9},
    {kOpRect, 0xFF2E97, 7, 4, 8, 5},
    {kOpRect, 0xFFD600, 12, 6, 13, 7},
    {kOpPx, 0xFFFFFF, 8, 7, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 8 Spark-Cookie
    {kOpToon, 0xC88850, 20, 20, 15, 14},
    {kOpPx, 0x4A2A10, 7, 7, 0, 0},
    {kOpPx, 0x4A2A10, 12, 9, 0, 0},
    {kOpPx, 0x4A2A10, 8, 12, 0, 0},
    {kOpPx, 0x4A2A10, 13, 13, 0, 0},
    {kOpPx, 0xFFD600, 16, 2, 0, 0},
    {kOpPx, 0xFFD600, 17, 3, 0, 0},
    {kOpPx, 0xFFD600, 3, 15, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
    // snack 9 Yuzu-Fizz (soda)
    {kOpRect, 0xFFE040, 6, 4, 13, 17},
    {kOpRect, 0xFFF0A0, 6, 4, 7, 17},
    {kOpRect, 0x39FF14, 6, 9, 13, 12},
    {kOpRect, 0xC8D4E8, 7, 3, 12, 3},
    {kOpPx, 0xFFFFFF, 3, 5, 0, 0},
    {kOpPx, 0xFFFFFF, 16, 8, 0, 0},
    {kOpPx, 0xFFFFFF, 15, 3, 0, 0},
    {kOpEnd, 0, 0, 0, 0, 0},
};
// clang-format on

}  // namespace

void DrawFood(uint16_t* out, int icon) {
    Canvas c{out, kFoodSize, kFoodSize};
    c.Clear(kKey);
    int n = 0;
    size_t i = 0;
    while (i < sizeof(kFoodArt) / sizeof(kFoodArt[0]) && n < icon) {  // skip to this icon
        if (kFoodArt[i++].op == kOpEnd) {
            n++;
        }
    }
    for (; i < sizeof(kFoodArt) / sizeof(kFoodArt[0]) && kFoodArt[i].op != kOpEnd; i++) {
        const FoodStep& s = kFoodArt[i];
        uint16_t col = Rgb(s.color);
        switch (s.op) {
            case kOpToon: Toon(c, s.a / 2.0f, s.b / 2.0f, s.c / 2.0f, s.d / 2.0f, s.color); break;
            case kOpFlat: Flat(c, s.a / 2.0f, s.b / 2.0f, s.c / 2.0f, s.d / 2.0f, s.color); break;
            case kOpHole: {
                float cx = s.a / 2.0f, cy = s.b / 2.0f, rx = s.c / 2.0f, ry = s.d / 2.0f;
                for (int y = 0; y < kFoodSize; y++) {
                    for (int x = 0; x < kFoodSize; x++) {
                        float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
                        if (dx * dx + dy * dy <= 1.0f) {
                            c.Px(x, y, kKey);
                        }
                    }
                }
                break;
            }
            case kOpRect: c.Rect(s.a, s.b, s.c, s.d, col); break;
            case kOpLine: c.Line(s.a, s.b, s.c, s.d, col); break;
            case kOpPx: c.Px(s.a, s.b, col); break;
            case kOpTri:
                if (s.d >= s.b) {
                    c.Tri(s.a, s.b, s.c, s.d, col);
                } else {  // pointing down: apex at the bottom
                    int hgt = std::max(1, s.b - s.d);
                    for (int y = s.d; y <= s.b; y++) {
                        int half = s.c * (s.b - y) / hgt;
                        c.Rect(s.a - half, y, s.a + half, y, col);
                    }
                }
                break;
            case kOpEnd: break;
        }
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

void DrawZzzIcon(uint16_t* out) {
    Canvas c{out, kIconSize, kIconSize};
    c.Clear(kKey);
    static const char* const rows[] = {
        "11111111..", "12222221..", "1111221...", "...1221...", "..1221....",
        ".1221111..", "12222221..", "11111111..",
    };
    const uint16_t pal[] = {Rgb(0x0D0A1A), Rgb(0x9FF6FF)};
    Icon(c, rows, 8, 1, 1, pal);
}

// ============================================================== sleep

void CloseEyes(uint16_t* sprite, Anchor a) {
    Canvas c{sprite, kSprite, kSprite};
    // Skin between the eyes (the visor screen for visor faces).
    uint16_t skin = c.Get(a.hx - 1, a.hy - 1);
    if (skin == kKey) {
        return;
    }
    const uint16_t ink = Rgb(kInk);
    for (int ex : {a.hx - 4, a.hx + 2}) {
        c.Rect(ex, a.hy - 1, ex + 1, a.hy + 1, skin);
        // A sleepy "u": lid line with the outer corner dipping down.
        c.Px(ex, a.hy, ink);
        c.Px(ex + 1, a.hy, ink);
        c.Px(ex == a.hx - 4 ? ex - 1 : ex + 2, a.hy - 1, ink);
    }
}

void DrawBed(uint16_t* out) {
    Canvas c{out, kBedW, kBedH};
    c.Clear(kKey);
    const uint16_t frame = Rgb(0x3A2A5A), frame_hi = Rgb(0x6A4AA0), leg = Rgb(0x1A1030);
    const uint16_t blanket = Rgb(0xFF2E97), blanket_dk = Rgb(0xA0185E), stripe = Rgb(0x00F0FF);
    const uint16_t pillow = Rgb(0xE8F7FF), outline = Rgb(kInk);
    // Headboard (left, behind the head) and footboard.
    c.Rect(0, 0, 2, kBedH - 1, frame);
    c.Rect(1, 0, 1, kBedH - 3, frame_hi);
    c.Rect(kBedW - 3, 5, kBedW - 1, kBedH - 1, frame);
    // Pillow peeking out at the head end.
    c.Rect(3, 0, 12, kBedBlanketY - 1, pillow);
    c.Rect(3, 0, 12, 0, outline);
    // Blanket: top hem, neon stripes, darker fold along the bottom.
    c.Rect(3, kBedBlanketY, kBedW - 4, kBedH - 4, blanket);
    c.Rect(3, kBedBlanketY, kBedW - 4, kBedBlanketY, outline);
    c.Rect(3, kBedBlanketY + 1, kBedW - 4, kBedBlanketY + 1, Rgb(0xFFC0E0));
    for (int x = 8; x < kBedW - 4; x += 7) {
        c.Rect(x, kBedBlanketY + 2, x + 1, kBedH - 5, stripe);
    }
    c.Rect(3, kBedH - 5, kBedW - 4, kBedH - 4, blanket_dk);
    // Mattress base + legs.
    c.Rect(0, kBedH - 3, kBedW - 1, kBedH - 3, frame_hi);
    c.Rect(2, kBedH - 2, 3, kBedH - 1, leg);
    c.Rect(kBedW - 4, kBedH - 2, kBedW - 3, kBedH - 1, leg);
}

void NightTint(uint16_t* px, int n) {
    for (int i = 0; i < n; i++) {
        uint16_t v = px[i];
        if (v == kKey) {
            continue;
        }
        int r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
        r = r * 3 / 10;
        g = g * 7 / 20;
        b = std::min(0x1F, b * 11 / 20 + 3);  // a little moonlight blue
        px[i] = static_cast<uint16_t>((r << 11) | (g << 5) | b);
    }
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


// ============================================================== PR #37

namespace {

void Disc(Canvas& c, int cx, int cy, int r, uint16_t col) {
    for (int y = -r; y <= r; y++) {
        for (int x = -r; x <= r; x++) {
            if (x * x + y * y <= r * r + r / 2) c.Px(cx + x, cy + y, col);
        }
    }
}

// Shared festival layout (static scene + animated layer use the same spots).
// Christmas tree centre (PR #39: moved in from 310 so the wallet text at the
// top right, x >= ~300, never covers its star; the light button is x >= 362).
constexpr int kTreeX = 250;
constexpr int kLanternX[5] = {40, 120, 200, 280, 360};         // Lunar New Year
constexpr int kPelitaX[6] = {24, 84, 144, 264, 324, 384};      // Hari Raya
constexpr int kDiyaX[7] = {18, 74, 130, 186, 242, 298, 354};   // Deepavali
constexpr int kPumpkinX[3] = {24, 300, 360};                   // Halloween

void Flame(Canvas& c, int x, int y, bool tall) {
    c.Px(x, y - 3, Rgb(0xFFF0A0));
    c.Rect(x, y - 2, x, y, Rgb(0xFFD23F));
    c.Px(x - 1, y, Rgb(0xFF7A1C));
    c.Px(x + 1, y, Rgb(0xFF7A1C));
    if (tall) c.Px(x, y - 4, Rgb(0xFFD23F));
}

void Lantern(Canvas& c, int x, int y) {
    c.Line(x, 0, x, y - 6, Rgb(0x6A4A2A));
    c.Rect(x - 4, y - 6, x + 4, y - 5, Rgb(0xFFD23F));
    c.Ellipse(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, 7.0f, 5.5f, 0xE8283C);
    for (int dx : {-3, 0, 3}) c.Rect(x + dx, y - 4, x + dx, y + 4, Rgb(0xB01828));
    c.Rect(x - 4, y + 5, x + 4, y + 6, Rgb(0xFFD23F));
    c.Line(x, y + 7, x, y + 12, Rgb(0xFFD23F));
}

void Pumpkin(Canvas& c, int x, int y) {
    c.Ellipse(static_cast<float>(x), static_cast<float>(y), 11.0f, 8.0f, 0xFF7A1C);
    c.Rect(x - 1, y - 11, x + 1, y - 8, Rgb(0x3A7A20));
    c.Tri(x - 5, y - 4, 2, y - 1, Rgb(0x2A1004));
    c.Tri(x + 5, y - 4, 2, y - 1, Rgb(0x2A1004));
    c.Rect(x - 5, y + 2, x + 5, y + 3, Rgb(0x2A1004));
}

}  // namespace

void DrawFestival(uint16_t* out, int w, int h, int festival) {
    Canvas c{out, w, h};
    Lcg r{0xFE57u + static_cast<uint32_t>(festival) * 104729u};
    switch (festival) {
        case 1: {  // Christmas: warm loft, snowy window, glowing tree with ornaments + gifts
            VGradient(c, 0, kFloorY, 0x1A0E12, 0x3A1A1A);
            c.Rect(30, 14, 150, 74, Rgb(0x0A1430));  // window
            Skyline(c, r, 74, 8, 30, 0x081020, 0xFFD23F, 20);
            c.Rect(30, 70, 150, 74, Rgb(0xE8F4FF));  // snow on the sill
            for (int x : {30, 90, 150}) c.Rect(x, 14, x + 1, 74, Rgb(0x5A2A1A));
            c.Rect(30, 14, 151, 15, Rgb(0x5A2A1A));
            c.Rect(30, 44, 151, 44, Rgb(0x5A2A1A));
            for (int i = 0; i < 60; i += 6) c.Rect(170 + i, 10, 172 + i, 12, Rgb(i % 12 ? 0x39FF88 : 0xE8283C));  // garland
            c.Rect(kTreeX - 3, kFloorY - 12, kTreeX + 3, kFloorY - 1, Rgb(0x5A3A1A));
            c.Tri(kTreeX, kFloorY - 44, 18, kFloorY - 26, Rgb(0x1E7A3A));
            c.Tri(kTreeX, kFloorY - 58, 24, kFloorY - 30, Rgb(0x228A40));
            c.Tri(kTreeX, kFloorY - 70, 30, kFloorY - 12, Rgb(0x1A6A32));
            c.Tri(kTreeX, kFloorY - 84, 22, kFloorY - 44, Rgb(0x228A40));
            c.Tri(kTreeX, kFloorY - 92, 14, kFloorY - 66, Rgb(0x2A9A48));
            for (int y = kFloorY - 72; y < kFloorY - 16; y += 14) {  // tinsel
                c.Line(kTreeX - (kFloorY - y) / 4, y, kTreeX + (kFloorY - y) / 4, y + 6, Rgb(0xFFD23F));
            }
            c.Rect(kTreeX - 30, kFloorY - 10, kTreeX - 16, kFloorY - 1, Rgb(0xE8283C));  // gifts
            c.Rect(kTreeX - 24, kFloorY - 10, kTreeX - 22, kFloorY - 1, Rgb(0xFFD23F));
            c.Rect(kTreeX + 18, kFloorY - 8, kTreeX + 32, kFloorY - 1, Rgb(0x00A0E8));
            c.Rect(kTreeX + 18, kFloorY - 5, kTreeX + 32, kFloorY - 4, Rgb(0xE8F4FF));
            Floor(c, 0x3A2018, 0xFFD23F, false);
            break;
        }
        case 2: {  // New Year: night skyline, the fireworks are the animated layer
            VGradient(c, 0, kFloorY, 0x02020C, 0x14123A);
            Stars(c, r, 50, 60, 0xE8F7FF);
            Skyline(c, r, kFloorY, 20, 60, 0x0A0A1C, 0xFFD23F, 30);
            Floor(c, 0x12122A, 0xFFD23F, true);
            break;
        }
        case 3: {  // Lunar New Year: dusk street, red lanterns, plum blossoms
            VGradient(c, 0, kFloorY, 0x3A0A10, 0x8A2A1A);
            Skyline(c, r, kFloorY, 20, 50, 0x2A0808, 0xFFD23F, 22);
            c.Line(0, 6, w - 1, 10, Rgb(0x6A4A2A));
            for (int x : kLanternX) Lantern(c, x, 28 + (x / 40) % 2 * 6);
            c.Line(0, 70, 40, 50, Rgb(0x4A2A1A));  // plum branch
            c.Line(20, 60, 50, 64, Rgb(0x4A2A1A));
            c.Line(40, 50, 70, 40, Rgb(0x4A2A1A));
            for (int i = 0; i < 14; i++) {
                const int bx = 6 + static_cast<int>(r.Next(64)), by = 40 + static_cast<int>(r.Next(30));
                c.Rect(bx, by, bx + 1, by + 1, Rgb(r.Next(2) ? 0xFF8AC0 : 0xFFD0E4));
            }
            Floor(c, 0x4A1410, 0xFFD23F, false);
            break;
        }
        case 4: {  // Hari Raya: crescent moon, kampung house, pelita lamps, ketupat
            VGradient(c, 0, kFloorY, 0x041420, 0x0A3A3A);
            Stars(c, r, 40, 50, 0xFFF0C0);
            Disc(c, 60, 24, 12, Rgb(0xFFF0A0));
            Disc(c, 66, 20, 11, Rgb(0x061A26));  // crescent
            c.Rect(220, 52, 330, kFloorY - 1, Rgb(0x3A2410));  // house on stilts
            c.Tri(275, 28, 64, 52, Rgb(0x5A3418));
            c.Rect(250, 64, 266, 80, Rgb(0xFFC860));
            c.Rect(284, 64, 300, 80, Rgb(0xFFC860));
            for (int x = 216; x < 336; x += 12) c.Rect(x, kFloorY - 10, x + 1, kFloorY - 1, Rgb(0x2A1808));
            for (int x : {140, 180, 360}) {  // ketupat
                c.Line(x, 0, x, 14, Rgb(0x6A4A2A));
                c.Tri(x, 14, 6, 20, Rgb(0x8AC040));
                for (int y = 20; y <= 26; y++) c.Rect(x - (26 - y), y, x + (26 - y), y, Rgb(0x6AA030));
                c.Line(x - 4, 18, x + 4, 24, Rgb(0xFFE080));
            }
            for (int x : kPelitaX) c.Rect(x, kFloorY - 14, x + 1, kFloorY - 1, Rgb(0x6A4A2A));  // bamboo stakes
            Floor(c, 0x10302A, 0xFFC860, false);
            break;
        }
        case 5: {  // Halloween: purple night, full moon, jack-o'-lanterns
            VGradient(c, 0, kFloorY, 0x0A0418, 0x2A0E3A);
            Stars(c, r, 30, 50, 0xC8B8FF);
            Disc(c, 330, 26, 16, Rgb(0xFFF0C0));
            Disc(c, 336, 22, 3, Rgb(0xE0D0A0));
            Skyline(c, r, kFloorY, 15, 40, 0x10061C, 0xFF7A1C, 12);
            c.Line(110, kFloorY - 1, 130, 40, Rgb(0x1A0A0A));  // bare tree
            c.Line(122, 56, 150, 44, Rgb(0x1A0A0A));
            c.Line(126, 50, 104, 34, Rgb(0x1A0A0A));
            Floor(c, 0x1A0A24, 0xFF7A1C, false);
            for (int x : kPumpkinX) Pumpkin(c, x, kFloorY - 8);
            break;
        }
        case 6: {  // Deepavali: warm courtyard, rangoli floor, diya lamps
            VGradient(c, 0, kFloorY, 0x2A0A2A, 0x8A3A1A);
            c.Rect(0, 30, w - 1, kFloorY - 1, Rgb(0x6A2A20));  // courtyard wall
            for (int x = 10; x < w; x += 40) {  // arches
                c.Rect(x, 44, x + 22, kFloorY - 1, Rgb(0x3A1010));
                Disc(c, x + 11, 44, 11, Rgb(0x3A1010));
            }
            for (int x = 0; x < w; x += 8) c.Rect(x, 30, x + 3, 32, Rgb(x % 16 ? 0xFF9A1C : 0xFFD23F));  // marigold string
            Floor(c, 0x3A1A12, 0xFFD23F, false);
            const int cx = w / 2, cy = kFloorY + 5;  // rangoli
            const uint32_t ring[4] = {0xFF2E97, 0xFFD23F, 0x39FF88, 0x00C8FF};
            for (int k = 4; k >= 1; k--) {
                for (int y = -k * 2; y <= k * 2; y++) {
                    const int half = k * 9 - std::abs(y) * 4;
                    if (half > 0) c.Rect(cx - half, cy + y, cx + half, cy + y, Rgb(ring[k - 1]));
                }
            }
            for (int x : kDiyaX) {
                c.Ellipse(static_cast<float>(x) + 4.5f, static_cast<float>(kFloorY) - 2.0f, 5.0f, 2.5f, 0xB0502A);
            }
            break;
        }
        default:
            DrawBackground(out, w, h, 0);
            break;
    }
}

void FestivalOverlay(uint16_t* frame, int w, int h, int festival, uint32_t tick) {
    Canvas c{frame, w, h};
    switch (festival) {
        case 1: {  // falling snow + twinkling ornaments and star
            for (int i = 0; i < 24; i++) {
                const int x = static_cast<int>((static_cast<uint32_t>(i) * 53u + tick * (i % 3 == 0 ? 2u : 1u)) % static_cast<uint32_t>(w));
                const int y = static_cast<int>((static_cast<uint32_t>(i) * 37u + tick * 2u) % static_cast<uint32_t>(kFloorY));
                c.Px(x, y, Rgb(0xF0F8FF));
                if (i % 4 == 0) c.Px(x + 1, y, Rgb(0xC8DCF0));
            }
            static constexpr int kBall[8][2] = {{-12, -20}, {10, -26}, {-6, -40}, {14, -46},
                                                {-16, -56}, {4, -62}, {-4, -76}, {8, -32}};
            static constexpr uint32_t kBallCol[3] = {0xE8283C, 0xFFD23F, 0x00C8FF};
            for (int i = 0; i < 8; i++) {
                const bool lit = ((tick / 3 + static_cast<uint32_t>(i)) % 4) != 0;
                const uint16_t col = lit ? Rgb(kBallCol[i % 3]) : Rgb(0xFFFFFF);
                c.Rect(kTreeX + kBall[i][0], kFloorY + kBall[i][1], kTreeX + kBall[i][0] + 2,
                       kFloorY + kBall[i][1] + 2, col);
            }
            const uint16_t star = (tick & 4) ? Rgb(0xFFFFFF) : Rgb(0xFFD23F);
            c.Rect(kTreeX - 1, kFloorY - 97, kTreeX + 1, kFloorY - 91, star);
            c.Rect(kTreeX - 3, kFloorY - 95, kTreeX + 3, kFloorY - 93, star);
            break;
        }
        case 2: {  // fireworks: 3 bursts on staggered 24-tick cycles
            static constexpr int kBurst[3][2] = {{80, 28}, {210, 18}, {330, 34}};
            static constexpr uint32_t kCol[3] = {0xFF2E97, 0xFFD23F, 0x39FF88};
            for (int b = 0; b < 3; b++) {
                const int t = static_cast<int>((tick + static_cast<uint32_t>(b) * 8u) % 24u);
                if (t < 6) {  // the rocket climbing
                    c.Rect(kBurst[b][0], kFloorY - 20 - t * 10, kBurst[b][0], kFloorY - 16 - t * 10, Rgb(0xFFF0C0));
                    continue;
                }
                const int rad = (t - 6) * 2;
                if (rad > 22) continue;
                for (int k = 0; k < 12; k++) {
                    static constexpr int kDx[12] = {10, 9, 5, 0, -5, -9, -10, -9, -5, 0, 5, 9};
                    static constexpr int kDy[12] = {0, 5, 9, 10, 9, 5, 0, -5, -9, -10, -9, -5};
                    c.Px(kBurst[b][0] + kDx[k] * rad / 10, kBurst[b][1] + kDy[k] * rad / 10 + rad / 6,
                         rad > 16 ? Rgb(0xFFFFFF) : Rgb(kCol[b]));
                }
            }
            break;
        }
        case 3: {  // lantern glow flicker + drifting petals
            for (int i = 0; i < 5; i++) {
                const int y = 28 + (kLanternX[i] / 40) % 2 * 6;
                if ((tick / 2 + static_cast<uint32_t>(i)) % 3 == 0) {
                    c.Rect(kLanternX[i] - 1, y - 2, kLanternX[i] + 1, y + 2, Rgb(0xFFE080));
                }
            }
            for (int i = 0; i < 6; i++) {
                const int x = static_cast<int>((static_cast<uint32_t>(i) * 67u + tick * 2u) % static_cast<uint32_t>(w));
                const int y = 40 + static_cast<int>((static_cast<uint32_t>(i) * 13u + tick) % 60u);
                c.Px(x, y, Rgb(0xFFB0D0));
            }
            break;
        }
        case 4:  // pelita flames flicker
            for (int i = 0; i < 6; i++) Flame(c, kPelitaX[i], kFloorY - 15, ((tick + static_cast<uint32_t>(i)) & 2) != 0);
            if (tick & 8) c.Px(84, 12, Rgb(0xFFFFFF));  // a star glint
            break;
        case 5: {  // bats flapping across the moon
            for (int b = 0; b < 3; b++) {
                const int x = static_cast<int>((tick * 3u + static_cast<uint32_t>(b) * 140u) % static_cast<uint32_t>(w + 40)) - 20;
                const int y = 18 + b * 14 + static_cast<int>((tick / 2 + static_cast<uint32_t>(b)) % 4);
                const bool up = ((tick + static_cast<uint32_t>(b)) & 2) != 0;
                const uint16_t k = Rgb(0x05020A);
                c.Rect(x - 1, y, x + 1, y + 1, k);
                c.Line(x - 5, up ? y - 3 : y + 2, x - 1, y, k);
                c.Line(x + 5, up ? y - 3 : y + 2, x + 1, y, k);
            }
            for (int i = 0; i < 3; i++) {  // candle flicker in the pumpkins
                if ((tick + static_cast<uint32_t>(i)) & 2) c.Rect(kPumpkinX[i] - 1, kFloorY - 9, kPumpkinX[i] + 1, kFloorY - 8, Rgb(0xFFE080));
            }
            break;
        }
        case 6:  // diya flames + sparkles
            for (int i = 0; i < 7; i++) Flame(c, kDiyaX[i] + 4, kFloorY - 5, ((tick + static_cast<uint32_t>(i)) & 2) != 0);
            for (int i = 0; i < 4; i++) {
                const int x = static_cast<int>((static_cast<uint32_t>(i) * 97u + tick * 5u) % static_cast<uint32_t>(w));
                c.Px(x, 34 + i * 3, (tick + static_cast<uint32_t>(i)) & 1 ? Rgb(0xFFFFFF) : Rgb(0xFFD23F));
            }
            break;
        default:
            break;
    }
}

void UnderlayHead(uint16_t* out, Anchor a) {
    constexpr uint16_t kHead = Rgb(0x222C4A), kEdge = Rgb(0x3A4670), kEyes = Rgb(0x8A9AC0);
    for (int y = 0; y < kSprite; y++) {
        for (int x = 0; x < kSprite; x++) {
            uint16_t& p = out[y * kSprite + x];
            if (p != kKey) continue;
            const int dx = x - a.hx, dy = y - a.hy;
            const int d2 = dx * dx + dy * dy, r2 = a.hr * a.hr;
            if (d2 <= r2) {
                p = d2 > (a.hr - 1) * (a.hr - 1) ? kEdge : kHead;
                if (dy == 0 && (dx == -3 || dx == 2)) p = kEyes;
            }
        }
    }
}

void DrawAccessory(uint16_t* out, int acc_kind, Anchor a) {
    Canvas c{out, kSprite, kSprite};
    c.Clear(kKey);
    const int top = a.hy - a.hr;
    const uint32_t col = acc_kind >= 0 && acc_kind < kAccessories ? kAccTable[acc_kind].color : 0xFFFFFF;
    const uint16_t k = Rgb(col), kd = Rgb(Scale(col, 65)), white = Rgb(0xF4F8FF), gold = Rgb(0xFFD23F);
    switch (static_cast<AccKind>(acc_kind)) {
        case AccKind::kSantaHat:
            c.Tri(a.hx, top - 7, a.hr - 1, top, k);
            c.Line(a.hx, top - 7, a.hx + 4, top - 9, k);  // floppy tip
            c.Rect(a.hx + 4, top - 11, a.hx + 6, top - 9, white);  // pompom
            c.Rect(a.hx - a.hr, top, a.hx + a.hr, top + 1, white);  // brim
            break;
        case AccKind::kPartyHat:
            c.Tri(a.hx, top - 9, 4, top, k);
            c.Line(a.hx - 2, top - 3, a.hx + 2, top - 5, gold);
            c.Line(a.hx - 3, top - 1, a.hx + 3, top - 3, gold);
            c.Rect(a.hx - 1, top - 11, a.hx + 1, top - 10, gold);
            break;
        case AccKind::kLanternPin: {
            const int x = a.hx + a.hr - 1, y = top + 2;
            c.Rect(x - 1, y - 3, x + 1, y - 3, gold);
            c.Rect(x - 2, y - 2, x + 2, y + 2, k);
            c.Rect(x - 1, y - 2, x - 1, y + 2, kd);
            c.Rect(x - 1, y + 3, x + 1, y + 3, gold);
            c.Px(x, y + 4, gold);
            break;
        }
        case AccKind::kSongkok:
            c.Rect(a.hx - a.hr + 1, top - 4, a.hx + a.hr - 1, top, k);
            c.Rect(a.hx - a.hr + 1, top - 4, a.hx + a.hr - 1, top - 4, Rgb(0x3A3A50));
            c.Rect(a.hx - a.hr + 1, top - 1, a.hx + a.hr - 1, top - 1, gold);
            break;
        case AccKind::kWitchHat:
            c.Rect(a.hx - a.hr - 3, top - 1, a.hx + a.hr + 3, top, k);
            c.Tri(a.hx + 1, top - 12, a.hr - 2, top - 1, k);
            c.Line(a.hx + 1, top - 12, a.hx + 4, top - 13, k);
            c.Rect(a.hx - a.hr + 3, top - 3, a.hx + a.hr - 1, top - 2, gold);
            break;
        case AccKind::kMarigold:
            for (int i = -a.hr; i <= a.hr; i += 2) {
                const int y = a.hy + a.hr - 1 + (a.hr * a.hr - i * i) / (3 * a.hr + 1);
                c.Rect(a.hx + i, y, a.hx + i + 1, y + 1, (i / 2) % 2 ? gold : k);
            }
            break;
        case AccKind::kSunglasses:
            c.Rect(a.hx - a.hr + 1, a.hy - 2, a.hx - 1, a.hy, k);
            c.Rect(a.hx + 1, a.hy - 2, a.hx + a.hr - 1, a.hy, k);
            c.Rect(a.hx - 1, a.hy - 2, a.hx + 1, a.hy - 2, k);
            c.Px(a.hx - a.hr + 2, a.hy - 2, white);
            c.Px(a.hx + 2, a.hy - 2, white);
            break;
        case AccKind::kMiniCrown:
            c.Rect(a.hx - 3, top - 2, a.hx + 3, top, k);
            for (int x : {a.hx - 3, a.hx, a.hx + 3}) c.Rect(x, top - 4, x, top - 3, k);
            c.Px(a.hx, top - 1, Rgb(0x00F0FF));
            break;
        case AccKind::kBow: {
            const int x = a.hx + a.hr - 3, y = top;
            c.Tri(x - 3, y - 2, 2, y + 2, k);
            c.Tri(x + 3, y - 2, 2, y + 2, k);
            c.Rect(x - 1, y - 1, x + 1, y + 1, kd);
            break;
        }
    }
}

Anchor HeadAnchorOf(const uint16_t* sprite, Anchor fallback) {
    if (sprite == nullptr) {
        return fallback;
    }
    int top = -1, x0 = kSprite, x1 = -1;
    for (int y = 0; y < kSprite && (top < 0 || y < top + 6); y++) {
        for (int x = 0; x < kSprite; x++) {
            if (sprite[y * kSprite + x] == kKey) continue;
            if (top < 0) top = y;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x);
        }
    }
    if (top < 0 || x1 < x0) {
        return fallback;
    }
    const int hr = std::clamp((x1 - x0 + 1) / 2, 4, 10);
    return {(x0 + x1 + 1) / 2, top + hr, hr};
}

void SickTint(uint16_t* dst, const uint16_t* src, int n) {
    for (int i = 0; i < n; i++) {
        const uint16_t v = src[i];
        if (v == kKey) {
            dst[i] = v;
            continue;
        }
        const uint32_t rgb = ((v >> 11) & 0x1F) << 19 | ((v >> 5) & 0x3F) << 10 | (v & 0x1F) << 3;
        dst[i] = Rgb(Lerp(rgb, 0x8AD07A, 80));  // ~30 % toward a pale sickly green
    }
}

}  // namespace tama::art

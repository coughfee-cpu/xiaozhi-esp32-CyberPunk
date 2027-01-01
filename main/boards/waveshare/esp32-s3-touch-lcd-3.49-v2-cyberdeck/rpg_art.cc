#include "rpg_art.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "rpg_art_looks.h"
#include "rpg_hero_art.h"

namespace rpg::art {

namespace {

constexpr uint32_t kInk = kHeroOutline;  // 1 px outline (#0E101A), heroes and foes alike
constexpr int kMaxOutlinePx = 4096;

uint32_t Scale(uint32_t c, int pct) {
    auto ch = [&](int s) { return static_cast<uint32_t>(std::min(255, static_cast<int>((c >> s) & 0xFF) * pct / 100)); };
    return ch(16) << 16 | ch(8) << 8 | ch(0);
}

struct P {
    uint16_t* px;
    int w, h;
    void Clear() { std::fill(px, px + w * h, kKey); }
    void Dot(int x, int y, uint32_t c) {
        if (x >= 0 && y >= 0 && x < w && y < h) px[y * w + x] = Rgb(c);
    }
    void Raw(int x, int y, uint16_t c) {
        if (x >= 0 && y >= 0 && x < w && y < h) px[y * w + x] = c;
    }
    uint16_t Get(int x, int y) const { return (x >= 0 && y >= 0 && x < w && y < h) ? px[y * w + x] : kKey; }
    void Box(int x0, int y0, int x1, int y1, uint32_t c) {  // inclusive
        for (int y = std::max(0, y0); y <= std::min(h - 1, y1); y++)
            for (int x = std::max(0, x0); x <= std::min(w - 1, x1); x++) px[y * w + x] = Rgb(c);
    }
    void Disc(float cx, float cy, float r, uint32_t c) {
        for (int y = static_cast<int>(cy - r - 1); y <= static_cast<int>(cy + r + 1); y++)
            for (int x = static_cast<int>(cx - r - 1); x <= static_cast<int>(cx + r + 1); x++) {
                const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
                if (dx * dx + dy * dy <= r * r) Dot(x, y, c);
            }
    }
    void Ring(float cx, float cy, float r0, float r1, uint32_t c) {
        for (int y = static_cast<int>(cy - r1 - 1); y <= static_cast<int>(cy + r1 + 1); y++)
            for (int x = static_cast<int>(cx - r1 - 1); x <= static_cast<int>(cx + r1 + 1); x++) {
                const float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = dx * dx + dy * dy;
                if (d <= r1 * r1 && d >= r0 * r0) Dot(x, y, c);
            }
    }
    // 1 px dark outline around every opaque pixel (4-neighbourhood).
    void Outline() {
        // Bit mask first (a 512-byte frame: the largest prop is 56 x 44).
        const uint16_t ink = Rgb(kInk);
        uint8_t mark[kMaxOutlinePx / 8] = {};
        if (w * h > kMaxOutlinePx) return;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (px[y * w + x] != kKey) continue;
                if (Get(x - 1, y) != kKey || Get(x + 1, y) != kKey || Get(x, y - 1) != kKey || Get(x, y + 1) != kKey)
                    mark[(y * w + x) >> 3] |= static_cast<uint8_t>(1u << ((y * w + x) & 7));
            }
        for (int i = 0; i < w * h; i++)
            if (mark[i >> 3] & (1u << (i & 7))) px[i] = ink;
    }
};

// ---------------------------------------------------------------- humanoids

enum : uint16_t {
    kHood = 1, kVisor = 2, kMohawk = 4, kHelmet = 8, kBulky = 16, kCane = 32, kMask = 64,
    kHat = 128, kGoggles = 256, kCoatLong = 512, kCross = 1024, kGlow = 2048, kApron = 4096,
};
enum class Held : uint8_t { kNone, kBlade, kPistol, kWrench, kPipe, kDeck, kSling, kShield, kTray };

struct Look {
    uint32_t skin, hair, coat, pants, boots, accent;
    uint16_t opts;
    Held held;
};

void DrawHeld(P& p, Held held, int hx, int hy, uint32_t accent, bool attacking) {
    switch (held) {
        case Held::kBlade:
            if (attacking) {
                p.Box(hx, hy - 1, hx + 8, hy, 0xC8F8FF);
                p.Box(hx + 1, hy - 2, hx + 7, hy - 2, accent);
            } else {
                p.Box(hx, hy - 8, hx + 1, hy, 0xC8F8FF);
                p.Box(hx, hy - 9, hx, hy - 9, accent);
            }
            break;
        case Held::kPistol:
            p.Box(hx, hy - 1, hx + 4, hy, 0x404858);
            p.Box(hx, hy + 1, hx + 1, hy + 2, 0x303040);
            if (attacking) p.Box(hx + 5, hy - 1, hx + 6, hy, accent);
            break;
        case Held::kWrench:
            p.Box(hx, hy - 6, hx + 1, hy, 0x9AA0A8);
            p.Box(hx - 1, hy - 8, hx + 2, hy - 7, 0x9AA0A8);
            p.Dot(hx, hy - 8, 0x303040);
            break;
        case Held::kPipe:
            if (attacking) {
                p.Box(hx, hy - 1, hx + 7, hy, 0x7A7068);
            } else {
                p.Box(hx, hy - 7, hx + 1, hy, 0x7A7068);
            }
            break;
        case Held::kDeck:
            p.Box(hx - 1, hy - 2, hx + 3, hy + 1, 0x202838);
            p.Box(hx, hy - 1, hx + 2, hy, accent);
            break;
        case Held::kSling:
            p.Box(hx, hy - 4, hx, hy, 0x8A5A30);
            p.Box(hx + 2, hy - 4, hx + 2, hy, 0x8A5A30);
            p.Box(hx, hy - 1, hx + 2, hy - 1, 0x8A5A30);
            if (attacking) p.Dot(hx + 4, hy - 3, 0x9AA0A8);
            break;
        case Held::kShield:
            p.Box(hx, hy - 7, hx + 3, hy + 4, 0x5A6A80);
            p.Box(hx + 1, hy - 5, hx + 2, hy + 2, accent);
            break;
        case Held::kTray:
            p.Box(hx - 2, hy - 1, hx + 4, hy - 1, 0xC0C0C0);
            p.Box(hx - 1, hy - 3, hx + 3, hy - 2, 0xFFF0C0);
            break;
        case Held::kNone:
            break;
    }
}

void DrawHumanoid(uint16_t* out, const Look& L, int frame, bool attacking) {
    P p{out, kCell, kCell};
    p.Clear();
    const bool bulky = L.opts & kBulky;
    const int bob = (frame == 1) ? 1 : 0;
    const int t0 = bulky ? 9 : 11, t1 = bulky ? 22 : 20;  // torso columns
    // Legs + boots.
    const int legs_y0 = 23, legs_y1 = 29;
    if (frame == 1) {
        p.Box(11, legs_y0, 13, legs_y1, L.pants);
        p.Box(18, legs_y0, 20, legs_y1 - 1, L.pants);
        p.Box(10, 30, 13, 31, L.boots);
        p.Box(18, 29, 21, 30, L.boots);
    } else {
        p.Box(12, legs_y0, 14, legs_y1, L.pants);
        p.Box(17, legs_y0, 19, legs_y1, L.pants);
        p.Box(11, 30, 14, 31, L.boots);
        p.Box(17, 30, 20, 31, L.boots);
    }
    // Back arm.
    p.Box(t0 - 2, 15 + bob, t0 - 1, 21 + bob, Scale(L.coat, 70));
    p.Box(t0 - 2, 22 + bob, t0 - 1, 22 + bob, L.skin);
    // Torso.
    p.Box(t0, 14 + bob, t1, 22 + bob, L.coat);
    p.Box(t0, 14 + bob, t1, 14 + bob, Scale(L.coat, 125));
    if (L.opts & kCoatLong) {
        p.Box(t0, 23, t0 + 1, 26, L.coat);
        p.Box(t1 - 1, 23, t1, 26, L.coat);
    }
    if (L.opts & kApron) p.Box(t0 + 2, 17 + bob, t1 - 2, 24, L.accent);
    p.Box(t0, 22 + bob, t1, 22 + bob, L.opts & kApron ? Scale(L.accent, 70) : L.accent);  // belt
    if (L.opts & kCross) {
        p.Box(15, 16 + bob, 15, 20 + bob, 0x39FF88);
        p.Box(13, 18 + bob, 17, 18 + bob, 0x39FF88);
    }
    if (L.opts & kGlow) {
        p.Box(t0 + 1, 16 + bob, t0 + 1, 21 + bob, 0x00F0FF);
        p.Box(t1 - 1, 16 + bob, t1 - 1, 21 + bob, 0x00F0FF);
    }
    // Head.
    const int hy = 6 + bob;
    p.Box(12, hy, 19, hy + 7, L.skin);
    p.Box(15, hy + 8, 16, hy + 8, Scale(L.skin, 80));  // neck
    if (L.opts & kHelmet) {
        p.Box(11, hy - 1, 20, hy + 3, L.hair);
        p.Box(14, hy + 2, 20, hy + 3, L.accent);  // visor slit
    } else if (L.opts & kHood) {
        p.Box(11, hy - 1, 20, hy + 1, L.hair);
        p.Box(11, hy + 2, 12, hy + 8, L.hair);
    } else if (L.opts & kHat) {
        p.Box(10, hy, 21, hy, L.hair);
        p.Box(12, hy - 3, 19, hy - 1, L.hair);
    } else {
        p.Box(12, hy - 1, 19, hy + 1, L.hair);
        p.Box(12, hy + 2, 13, hy + 4, L.hair);
    }
    if (L.opts & kMohawk) p.Box(14, hy - 4, 17, hy - 1, L.accent);
    if (L.opts & kMask) {
        p.Box(12, hy, 19, hy + 7, L.coat);
        p.Box(14, hy + 2, 19, hy + 4, 0x203040);
        p.Box(15, hy + 3, 18, hy + 3, L.accent);
    } else if (L.opts & kVisor) {
        p.Box(14, hy + 3, 20, hy + 4, L.accent);
    } else if (L.opts & kGoggles) {
        p.Box(14, hy + 3, 16, hy + 4, L.accent);
        p.Box(18, hy + 3, 20, hy + 4, L.accent);
    } else {
        p.Dot(17, hy + 3, 0x101018);  // eye (facing right)
        p.Dot(17, hy + 4, 0x101018);
        p.Dot(18, hy + 6, Scale(L.skin, 70));
    }
    if (L.opts & kCane) {
        p.Box(24, 16 + bob, 24, 31, 0x8A5A30);
        p.Box(22, 16 + bob, 24, 16 + bob, 0x8A5A30);
    }
    // Front arm (+ held item).
    if (attacking) {
        p.Box(t1 + 1, 16 + bob, t1 + 6, 17 + bob, L.coat);
        p.Box(t1 + 7, 16 + bob, t1 + 7, 17 + bob, L.skin);
        DrawHeld(p, L.held, t1 + 8, 17 + bob, L.accent, true);
    } else {
        p.Box(t1 + 1, 15 + bob, t1 + 2, 21 + bob, L.coat);
        p.Box(t1 + 1, 22 + bob, t1 + 2, 22 + bob, L.skin);
        DrawHeld(p, L.held, t1 + 2, 22 + bob, L.accent, false);
    }
    p.Outline();
}

}  // namespace

// ---------------------------------------------------------------- heroes (4B)

namespace {

// 2 px thick line (Bresenham, each point a 2 x 2 dab) in one colour.
void ThickLine(P& p, int x0, int y0, int x1, int y1, uint32_t c, int thick) {
    const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        p.Box(x0, y0, x0 + thick - 1, y0 + thick - 1, c);
        if (x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// Weapon length (px) per kind and whether it fires (muzzle flash) or swings (smear).
constexpr uint8_t kHeldLen[kWeaponKinds] = {4, 8, 9, 6, 0, 6, 7, 3};
constexpr bool kHeldGun[kWeaponKinds] = {true, true, false, true, false, false, false, true};

void DrawHeroWeapon(P& p, int kind, HeldAngle angle, int hx, int hy, uint32_t rarity, bool rare) {
    kind = ((kind % kWeaponKinds) + kWeaponKinds) % kWeaponKinds;
    int vx = 1, vy = 1;
    switch (angle) {
        case HeldAngle::kDown: vx = 1; vy = 1; break;
        case HeldAngle::kUp: vx = 0; vy = -1; break;
        case HeldAngle::kForward: vx = 1; vy = 0; break;
        case HeldAngle::kBack: vx = -1; vy = 0; break;
    }
    if (kind == 4) {  // grenade: a ball in the fist, thrown ahead on the strike
        const int bx = angle == HeldAngle::kForward ? hx + 6 : hx + 1, by = angle == HeldAngle::kForward ? hy - 2 : hy + 1;
        p.Box(bx, by, bx + 2, by + 2, 0x3A6A3A);
        p.Dot(bx, by, 0x7AB07A);
        p.Dot(bx + 1, by - 1, rarity);
        return;
    }
    const int len = kHeldLen[kind];
    const uint32_t body = kind == 2 ? 0xC8F8FF : kind == 5 ? 0x9AA0A8 : kind == 6 ? 0x8A5A30 : 0x4A5468;
    const uint32_t body_lo = kind == 2 ? 0x6AC8E8 : kind == 6 ? 0x5A3A1C : 0x2A3040;
    // Grip.
    p.Dot(hx + vx, hy + vy, 0x2A2018);
    for (int i = 1; i <= len; i++) {
        const int x = hx + vx * (i + 1), y = hy + vy * (i + 1);
        p.Dot(x, y, i == len && kind == 2 ? 0xFFFFFF : body);
        // Shadow side and a rarity edge / stripe.
        if (vy == 0) {
            p.Dot(x, y + 1, body_lo);
            if (kind == 2 || i == len / 2 || (kind == 6 && i >= len - 2)) p.Dot(x, y - 1, rarity);
        } else {
            p.Dot(x + 1, y, body_lo);
            if (kind == 2 || i == len / 2 || (kind == 6 && i >= len - 2)) p.Dot(x - 1, y, rarity);
        }
    }
    if (kind == 5) {  // wrench jaw
        const int x = hx + vx * (len + 1), y = hy + vy * (len + 1);
        p.Box(x - 1, y - 1, x + 1, y + 1, body);
        p.Dot(x + vx, y + vy, 0x101018);
    }
    if (kind == 6) {  // club head
        const int x = hx + vx * len, y = hy + vy * len;
        p.Box(x - 1, y - 1, x + 2, y + 2, 0x7A7068);
        p.Dot(x, y, rarity);
    }
    if (kind == 3) {  // plasma coil
        const int x = hx + vx * 3, y = hy + vy * 3;
        p.Box(x - 1, y - 1, x + 1, y + 1, 0x5A3AA0);
        p.Dot(x, y, rarity);
    }
    if (rare) p.Dot(hx + vx * (len + 2), hy + vy * (len + 2) - 1, 0xFFFFFF);  // Relic / Black-Market glint
}

}  // namespace

void DrawHeroPose(uint16_t* out, Job job, int tier, HeroPose pose, int weapon_kind, int rarity) {
    P p{out, kCell, kCell};
    p.Clear();
    const int j = static_cast<int>(job) % kJobs;
    const int pi_idx = std::clamp(static_cast<int>(pose), 0, kHeroPoses - 1);
    const PoseInfo& pi = kPoseInfo[pi_idx];
    const bool hurt = static_cast<HeroPose>(pi_idx) == HeroPose::kHurt;
    tier = std::clamp(tier, 0, kTiers - 1);
    const HeroPalette& pal = kHeroPalette[j];
    auto color = [&](uint8_t idx) -> uint32_t {
        if (hurt && (idx == kPxGlow || idx == kPxGlowLo)) return idx == kPxGlow ? 0xFF3B3B : 0xA01818;
        return pal.c[idx];
    };
    auto blit = [&](const char* const* rows, int h, int ox, int oy) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < kHeroArtW; x++) {
                const uint8_t idx = HeroIndex(rows[y][x]);
                if (idx != kPxClear) p.Dot(ox + x, oy + y, color(idx));
            }
    };
    const int ux = kHeroArtX + pi.dx, uy = pi.dy;
    const ShoulderInfo& sh = kHeroShoulder[j];
    // Tier 3: a cape behind the shoulders, swaying with the pose.
    if (tier >= 2) {
        const int sway = pi_idx == static_cast<int>(HeroPose::kDash0) || pi_idx == static_cast<int>(HeroPose::kDash1)
                             ? -4
                             : (pi_idx >= static_cast<int>(HeroPose::kWalk0) && pi_idx <= static_cast<int>(HeroPose::kWalk3))
                                   ? -1 - (pi_idx & 1)
                                   : 0;
        for (int y = 11; y <= 29; y++) {
            const int t = y - 11;
            const int x1 = ux + 9 - t / 6;
            const int x0 = x1 - 3 - t / 3 + (t * sway) / 18;
            for (int x = x0; x <= x1; x++) {
                uint32_t c = x == x0 ? pal.c[kPxPriLo] : (x - x0) % 3 == 1 ? pal.c[kPxPri] : pal.c[kPxPriLo];
                if (y == 29 || (y == 28 && (x & 1))) c = pal.c[kPxGlowLo];  // emissive hem
                p.Dot(x, y + uy, c);
            }
        }
    }
    // Legs (and their hip row under the torso, so a bob never opens a gap).
    const char* const* legs = kHeroLegArt[static_cast<int>(pi.legs)];
    blit(legs, 1, kHeroArtX, kCell - kHeroLegsH - 1);
    blit(legs, kHeroLegsH, kHeroArtX, kCell - kHeroLegsH);
    blit(kHeroUpper[j], kHeroUpperH, ux, uy);
    // Tier 2+: emissive trim on the shoulder line and the belt.
    if (tier >= 1) {
        constexpr int kTrimRow[kJobs] = {18, 16, 17, 16, 12};
        const int ty = kTrimRow[j] + uy;
        for (int x = 0; x < kCell; x++) {
            if (p.Get(x, ty) == kKey) continue;
            p.Dot(x, ty, (x & 1) ? pal.c[kPxGlow] : pal.c[kPxMetHi]);
        }
        const int py = sh.y + uy - 1;
        for (int x = ux + sh.x - 4; x <= ux + sh.x; x++)
            if (p.Get(x, py) != kKey) p.Dot(x, py, pal.c[kPxGlow]);
    }
    if (tier >= 2) {  // Tier 3: a glowing chest core
        const int cx = ux + sh.x - 6, cy = sh.y + uy + 3;
        p.Box(cx, cy, cx + 1, cy + 1, pal.c[kPxGlow]);
        p.Dot(cx, cy, 0xFFFFFF);
        p.Dot(cx - 1, cy + 1, pal.c[kPxGlowLo]);
        p.Dot(cx + 2, cy, pal.c[kPxGlowLo]);
    }
    // Front arm + hand + weapon on the pose anchor.
    const int sx = ux + sh.x, sy = uy + sh.y;
    const int hx = sx + pi.hand_dx, hy = sy + pi.hand_dy;
    ThickLine(p, sx, sy, hx, hy, pal.c[sh.sleeve], 2);
    ThickLine(p, sx, sy, hx, hy, pal.c[sh.sleeve_hi], 1);
    p.Dot(sx + 1, sy + 1, pal.c[sh.sleeve_lo]);
    const int kind = weapon_kind >= 0 ? weapon_kind % kWeaponKinds : kHeroDefaultWeapon[j];
    const uint32_t rcol = kRarityColor[std::clamp(rarity, 0, kRarities - 1)];
    const bool armed = weapon_kind != kNoWeapon;  // PR C: the renderer overlays the weapon itself
    if (armed) DrawHeroWeapon(p, kind, pi.held, hx, hy, rcol, rarity >= static_cast<int>(Rarity::kBlackMarket));
    p.Box(hx, hy, hx + 1, hy + 1, pal.c[kPxSkin]);
    p.Dot(hx, hy, pal.c[kPxSkinHi]);
    p.Outline();
    // Strike FX outside the outline: a swing smear or a muzzle flash.
    if (armed && static_cast<HeroPose>(pi_idx) == HeroPose::kAttack1) {
        if (kHeldGun[kind]) {
            const int mx = std::min(kCell - 3, hx + kHeldLen[kind] + 3), my = hy;
            p.Dot(mx, my, 0xFFFFFF);
            p.Dot(mx + 1, my, 0xFFF0A0);
            p.Dot(mx + 2, my, rcol);
            p.Dot(mx, my - 1, 0xFFD23F);
            p.Dot(mx, my + 1, 0xFFD23F);
            p.Dot(mx + 1, my - 2, rcol);
            p.Dot(mx + 1, my + 2, rcol);
        } else {
            for (int a = 0; a < 9; a++) {  // quarter arc in front of the hand
                const float t = -1.2f + a * 0.3f;
                const float r = 8.f;
                const int x = hx + static_cast<int>(std::cos(t) * r), y = hy + static_cast<int>(std::sin(t) * r);
                if (p.Get(x, y) == kKey) p.Dot(x, y, a % 3 == 0 ? rcol : 0xFFFFFF);
                if (p.Get(x - 1, y) == kKey) p.Dot(x - 1, y, rcol);
            }
        }
    }
}

void DrawHero(uint16_t* out, Job job, int frame, bool attacking) {
    DrawHeroPose(out, job, 0, attacking ? HeroPose::kAttack1 : frame ? HeroPose::kWalk0 : HeroPose::kIdle0, -1, 0);
}

void DrawNpc(uint16_t* out, Npc npc, int frame) {
    const int n = static_cast<int>(npc) % kNpcKinds;
    const NpcInfo& info = kNpcTable[n];
    Look L{0xE8C098, info.hair, info.coat, 0x2A2A3A, 0x151520, 0xFFD23F, 0, Held::kNone};
    switch (npc) {
        case Npc::kRamenStall: L.opts = kApron | kHat; L.accent = 0xF0F0F0; L.hair = 0xF0F0F0; L.held = Held::kTray; break;
        case Npc::kModDoc: L.opts = kCoatLong | kCross | kGoggles; L.accent = 0x00F0FF; break;
        case Npc::kFixer: L.opts = kCoatLong; L.accent = 0xFFD23F; L.skin = 0xC89878; break;
        case Npc::kMerchant: L.opts = kApron | kHat; L.accent = 0xE0C080; L.hair = 0x3A5A3A; break;
        case Npc::kHazmat: L.opts = kMask | kBulky; L.accent = 0x39FF88; L.pants = info.coat; L.boots = 0x303030; break;
        case Npc::kOldKato: L.opts = kCane; L.skin = 0xD8B090; break;
        case Npc::kCitizen: L.opts = 0; break;
        case Npc::kGuard: L.opts = kHelmet | kBulky; L.accent = 0x00F0FF; L.hair = 0x2A3A5A; L.held = Held::kShield; break;
        default: break;
    }
    DrawHumanoid(out, L, frame & 1, false);
}

void DrawFoe(uint16_t* out, Foe foe, int frame, bool telegraph) {
    P p{out, kCell, kCell};
    const uint32_t warn = telegraph ? 0xFF3B3B : 0;
    switch (foe) {
        case Foe::kStreetPunk: {
            Look L{0xD8A880, 0x101010, 0x202028, 0x3A2A4A, 0x101010, 0xFF2E97, kMohawk, Held::kPipe};
            if (telegraph) L.accent = 0xFF3B3B;
            DrawHumanoid(out, L, frame & 1, telegraph);
            return;
        }
        case Foe::kExoTrooper: {
            Look L{0xB0B8C8, 0x5A6A80, 0x7A8698, 0x4A5668, 0x2A3040, 0xFF9F1C, kHelmet | kBulky, Held::kShield};
            if (telegraph) L.accent = 0xFF3B3B;
            DrawHumanoid(out, L, frame & 1, false);
            return;
        }
        case Foe::kOverloadRogue: {
            Look L{0xE0B890, 0x101828, 0x141C2C, 0x101420, 0x080810, 0x00F0FF, kVisor | kGlow, Held::kBlade};
            if (telegraph) L.accent = 0xFF3B3B;
            DrawHumanoid(out, L, frame & 1, telegraph);
            if (frame & 1) {  // after-image streaks
                for (int y = 12; y < 28; y += 3) p.Dot(4, y, 0x00F0FF);
            }
            return;
        }
        default:
            break;
    }
    p.Clear();
    switch (foe) {
        case Foe::kRogueDrone: {
            const int b = frame & 1;
            p.Box(9, 7 + b, 22, 8 + b, 0x5A6A80);  // rotor arms
            p.Box(6, 6 + b, 11, 6 + b, 0xC0C8D8);
            p.Box(20, 6 + b, 25, 6 + b, 0xC0C8D8);
            p.Disc(16, 15 + b, 7, 0x3A4A60);
            p.Disc(16, 14 + b, 5, 0x5A6A80);
            p.Disc(17, 15 + b, 2.5f, telegraph ? 0xFF3B3B : 0xFF9F1C);
            p.Dot(17, 14 + b, 0xFFFFFF);
            p.Box(13, 22 + b, 19, 23 + b, 0x2A3040);
            if (telegraph) p.Box(19, 15 + b, 31, 15 + b, 0xFF3B3B);  // laser charging
            break;
        }
        case Foe::kMireCrawler: {
            const int s = frame & 1;
            p.Disc(14, 25, 9 + s, 0x2A8A3A);
            p.Disc(19, 26, 7, 0x39C850);
            p.Box(6, 28, 27, 31, 0x2A8A3A);
            p.Box(20, 14, 21, 21, 0x39C850);  // eye stalks
            p.Box(24, 15 - s, 25, 21, 0x39C850);
            p.Disc(21, 13, 2, 0xFFFFFF);
            p.Disc(25, 14 - s, 2, 0xFFFFFF);
            p.Dot(22, 13, 0x101010);
            p.Dot(26, 14 - s, 0x101010);
            for (int x = 8; x < 26; x += 4) p.Dot(x, 23 + (x % 3), 0x9AFF9A);
            if (telegraph) p.Disc(27, 24, 2.5f, 0x9AFF3A);
            break;
        }
        case Foe::kNetSpecter: {
            const int w = frame & 1;
            p.Disc(16, 12, 8, 0x7A3AC0);
            p.Box(8, 12, 24, 24, 0x7A3AC0);
            for (int x = 8; x <= 24; x += 4) p.Box(x, 25 + ((x / 4 + w) & 1), x + 2, 26 + ((x / 4 + w) & 1), 0x7A3AC0);
            p.Box(11, 10, 13, 12, telegraph ? 0xFF3B3B : 0x00F0FF);
            p.Box(18, 10, 20, 12, telegraph ? 0xFF3B3B : 0x00F0FF);
            for (int y = 15; y < 24; y += 3) p.Box(9 + (y + w * 2) % 7, y, 13 + (y + w * 2) % 7, y, 0xC040FF);
            break;
        }
        case Foe::kScrapGoliath: {
            const int b = frame & 1;
            p.Box(7, 8 + b, 24, 22 + b, 0x8A6A3A);    // body
            p.Box(9, 10 + b, 14, 14 + b, 0x6A5A4A);
            p.Box(17, 12 + b, 22, 18 + b, 0x7A8698);
            p.Box(11, 3 + b, 20, 8 + b, 0x6A6058);    // head
            p.Box(13, 5 + b, 18, 6 + b, telegraph ? 0xFF3B3B : 0xFFD23F);
            p.Box(2, 9 + b, 6, 20 + b, 0x5A4A3A);     // arms
            p.Box(25, 9 + b, 29, 20 + b, 0x5A4A3A);
            p.Box(1, 20 + b, 7, 23 + b, 0x7A7068);
            p.Box(24, 20 + b, 30, 23 + b, 0x7A7068);
            p.Box(9, 23, 13, 31, 0x4A4038);           // legs
            p.Box(18, 23, 22, 31, 0x4A4038);
            p.Dot(10, 16 + b, 0xFF9F1C);
            p.Dot(20, 9 + b, 0x39FF14);
            break;
        }
        case Foe::kDeadGridWarden: {
            const int b = frame & 1;
            p.Box(9, 9 + b, 22, 24 + b, 0x2A3040);
            p.Box(10, 10 + b, 21, 11 + b, 0x5A6A80);
            p.Disc(16, 17 + b, 3.5f, telegraph ? 0xFF3B3B : 0xFF2E97);  // core
            p.Dot(16, 16 + b, 0xFFFFFF);
            p.Box(12, 2 + b, 19, 8 + b, 0x3A4458);
            p.Box(13, 4 + b, 18, 5 + b, 0xFF3B3B);
            p.Box(4, 10 + b, 8, 22 + b, 0x3A4458);
            p.Box(23, 10 + b, 27, 22 + b, 0x3A4458);
            p.Box(27, 15 + b, 31, 16 + b, telegraph ? 0xFF3B3B : 0x5A6A80);  // cannon
            p.Box(10, 25, 14, 31, 0x2A3040);
            p.Box(17, 25, 21, 31, 0x2A3040);
            break;
        }
        default:
            break;
    }
    (void)warn;
    p.Outline();
}

// ---------------------------------------------------------------- items

void DrawWeapon(uint16_t* out, int kind) {
    P p{out, kWeaponIcon, kWeaponIcon};
    p.Clear();
    switch (((kind % kWeaponKinds) + kWeaponKinds) % kWeaponKinds) {
        case 0:  // pistol
            p.Box(5, 8, 18, 11, 0x5A6478);
            p.Box(5, 8, 18, 8, 0x8A94A8);
            p.Box(6, 12, 9, 17, 0x3A3030);
            p.Box(10, 12, 11, 13, 0x5A6478);
            p.Box(17, 9, 18, 10, 0x00F0FF);
            break;
        case 1:  // rifle
            p.Box(2, 10, 21, 12, 0x4A5468);
            p.Box(2, 10, 21, 10, 0x7A8498);
            p.Box(2, 13, 6, 15, 0x6A4A30);
            p.Box(10, 13, 12, 17, 0x3A3A44);
            p.Box(13, 8, 17, 9, 0x2A2A34);
            p.Box(20, 11, 22, 11, 0xFF2E97);
            break;
        case 2:  // beam blade
            p.Box(3, 18, 7, 20, 0x5A5A6A);
            for (int i = 0; i < 13; i++) {
                p.Box(7 + i, 17 - i, 8 + i, 18 - i, 0x9AF0FF);
                p.Dot(8 + i, 16 - i, 0xFFFFFF);
            }
            break;
        case 3:  // plasma gun
            p.Box(4, 9, 17, 13, 0x3A4A6A);
            p.Disc(15, 11, 3.5f, 0x5A3AA0);
            p.Disc(15, 11, 2, 0xC040FF);
            p.Box(17, 10, 21, 12, 0x5A6A80);
            p.Box(6, 14, 9, 18, 0x2A2A34);
            break;
        case 4:  // grenade
            p.Disc(12, 14, 6, 0x3A6A3A);
            p.Box(7, 13, 17, 13, 0x2A4A2A);
            p.Box(10, 6, 14, 8, 0x7A8698);
            p.Box(15, 5, 17, 6, 0xFFD23F);
            break;
        case 5:  // wrench
            for (int i = 0; i < 12; i++) p.Box(5 + i, 18 - i, 6 + i, 19 - i, 0x9AA0A8);
            p.Disc(18, 6, 4, 0x9AA0A8);
            p.Box(18, 3, 21, 6, kInk);
            break;
        case 6:  // scrap club
            for (int i = 0; i < 13; i++) p.Box(4 + i, 19 - i, 5 + i, 20 - i, 0x8A5A30);
            p.Disc(17, 7, 4.5f, 0x7A7068);
            p.Dot(15, 5, 0x9AA0A8);
            p.Dot(19, 8, 0x9AA0A8);
            p.Dot(18, 4, 0xFF9F1C);
            break;
        default:  // slingshot
            p.Box(11, 12, 12, 20, 0x8A5A30);
            for (int i = 0; i < 6; i++) {
                p.Dot(10 - i / 2, 11 - i, 0x8A5A30);
                p.Dot(13 + i / 2, 11 - i, 0x8A5A30);
            }
            p.Box(7, 5, 16, 5, 0xC0C0C0);
            p.Disc(12, 7, 1.5f, 0x9AA0A8);
            break;
    }
    p.Outline();
}

void DrawProjectile(uint16_t* out, int kind) {
    P p{out, kProjectile, kProjectile};
    p.Clear();
    const uint32_t c[] = {0x00F0FF, 0xFF2E97, 0xFFD23F, 0x39FF14};
    const uint32_t col = c[((kind % 4) + 4) % 4];
    p.Box(2, 7, 11, 8, Scale(col, 60));
    p.Disc(12, 7.5f, 3, col);
    p.Disc(12, 7.5f, 1.5f, 0xFFFFFF);
}

void DrawExplosion(uint16_t* out, bool blue, int frame) {
    P p{out, kFxCell, kFxCell};
    p.Clear();
    frame = std::clamp(frame, 0, kFxFrames - 1);
    const uint32_t outer = blue ? 0x1A4AFF : 0xFF3B1C, mid = blue ? 0x00F0FF : 0xFF9F1C, core = blue ? 0xE0FFFF : 0xFFF0A0;
    const float r = 5.0f + frame * 3.5f;
    if (frame < 3) {
        p.Disc(16, 16, r, outer);
        p.Disc(16, 16, r * 0.72f, mid);
        p.Disc(16, 16, r * 0.4f, core);
    } else {
        p.Ring(16, 16, r - 2.5f, r, mid);
    }
    for (int i = 0; i < 8; i++) {
        const float a = i * 0.785f + frame * 0.3f;
        const float d = r + 2 + frame;
        p.Dot(16 + static_cast<int>(std::cos(a) * d), 16 + static_cast<int>(std::sin(a) * d), core);
    }
}

void DrawLootIcon(uint16_t* out, int cat, int kind) {
    if (cat == static_cast<int>(LootCat::kWeapon)) {
        DrawWeapon(out, kind);
        return;
    }
    P p{out, kWeaponIcon, kWeaponIcon};
    p.Clear();
    switch (static_cast<LootCat>(cat)) {
        case LootCat::kCyberware:
            switch (kind % kCyberKinds) {
                case 0: p.Disc(12, 12, 7, 0x3A4A6A); p.Disc(12, 12, 4, 0xFF2E97); p.Dot(11, 11, 0xFFFFFF); break;
                case 1: p.Box(5, 9, 18, 14, 0x7A8698); p.Box(17, 7, 20, 16, 0x5A6A80); p.Box(6, 11, 16, 11, 0x00F0FF); break;
                case 2: p.Box(9, 3, 14, 13, 0x7A8698); p.Box(10, 14, 13, 19, 0x5A6A80); p.Box(8, 19, 16, 21, 0x3A4458);
                        p.Dot(11, 8, 0x39FF14); break;
                default: p.Box(5, 5, 18, 18, 0x203048); p.Box(7, 7, 16, 16, 0x39FF88);
                         for (int i = 4; i < 20; i += 3) { p.Dot(i, 3, 0xFFD23F); p.Dot(i, 20, 0xFFD23F); } break;
            }
            break;
        case LootCat::kBlueprint:
            p.Box(4, 5, 19, 18, 0x1A4AA0);
            for (int x = 6; x < 18; x += 3) p.Box(x, 7, x, 16, 0x5AA8FF);
            p.Box(6, 12, 17, 12, 0xE8F7FF);
            break;
        case LootCat::kDataSnack:
            p.Disc(12, 13, 7, kind % 3 == 0 ? 0x39C850 : kind % 3 == 1 ? 0xFFB020 : 0xC08050);
            p.Box(7, 8, 16, 9, 0xFFF0C0);
            p.Dot(10, 12, 0x00F0FF);
            p.Dot(14, 14, 0x00F0FF);
            break;
        default:  // scrap
            p.Box(5, 13, 18, 18, 0x7A7068);
            p.Box(8, 9, 14, 13, 0x9AA0A8);
            p.Dot(15, 11, 0xFF9F1C);
            break;
    }
    p.Outline();
}

// ---------------------------------------------------------------- props

void DrawKiosk(uint16_t* out) {
    P p{out, kKioskW, kKioskH};
    p.Clear();
    p.Box(8, 16, 15, 47, 0x2A3448);
    p.Box(3, 2, 20, 17, 0x1A2234);
    p.Box(5, 4, 18, 15, 0x00F0FF);
    p.Box(7, 6, 16, 7, 0x0A3040);   // "M" line
    p.Box(7, 10, 9, 13, 0x0A3040);
    p.Box(14, 10, 16, 13, 0x0A3040);
    p.Box(11, 9, 12, 11, 0x0A3040);
    p.Box(4, 46, 19, 47, 0x3A4458);
    p.Outline();
}

void DrawCrate(uint16_t* out, bool opened) {
    P p{out, kCrateW, kCrateH};
    p.Clear();
    p.Box(1, opened ? 6 : 3, 18, 15, 0x6A4A2A);
    p.Box(1, opened ? 6 : 3, 18, opened ? 6 : 4, 0x8A6A3A);
    p.Box(9, opened ? 6 : 3, 10, 15, 0xFFD23F);
    if (opened) p.Box(0, 2, 19, 3, 0x5A3A20);
    p.Outline();
}

void DrawNode(uint16_t* out, bool used) {
    P p{out, kNodeW, kNodeH};
    p.Clear();
    p.Box(2, 8, 21, 13, 0x5A5048);
    p.Box(5, 4, 16, 8, 0x7A7068);
    p.Box(9, 1, 13, 4, 0x9AA0A8);
    if (!used) {
        p.Dot(7, 6, 0x39FF14);
        p.Dot(15, 9, 0x00F0FF);
        p.Dot(11, 2, 0xFFD23F);
    }
    p.Outline();
}

void DrawHerbNode(uint16_t* out, bool used) {
    P p{out, kNodeW, kNodeH};
    p.Clear();
    p.Box(3, 9, 20, 13, 0x4A3A2A);   // planter box
    p.Box(3, 9, 20, 9, 0x6A5440);
    p.Box(4, 12, 19, 12, 0x2E2418);
    p.Box(5, 8, 18, 8, 0x2A1E14);    // soil
    if (!used) {
        const uint32_t leaf[3] = {0x7AFF6A, 0x39C850, 0x1E7A30};
        for (int s = 0; s < 4; s++) {
            const int x = 6 + s * 4;
            p.Box(x, 3 + (s & 1), x, 7, leaf[1]);
            p.Dot(x - 1, 4 + (s & 1), leaf[0]);
            p.Dot(x + 1, 5 + (s & 1), leaf[2]);
            p.Dot(x, 2 + (s & 1), s == 2 ? 0xFF2E97 : leaf[0]);  // a neon bud
        }
    } else {
        for (int x = 6; x <= 18; x += 4) p.Dot(x, 7, 0x39C850);  // cut stems
    }
    p.Outline();
}

void DrawBird(uint16_t* out, int frame) {
    P p{out, kBirdW, kBirdH};
    p.Clear();
    const bool fly = frame >= 2;
    p.Box(3, 4, 8, 7, 0x8A8A9A);
    p.Box(7, 2, 9, 4, 0x6A6A7A);
    p.Dot(9, 3, 0xFF9F1C);
    p.Dot(8, 2, 0x101010);
    if (fly) {
        p.Box(2, (frame & 1) ? 0 : 1, 6, (frame & 1) ? 2 : 3, 0xA0A0B0);
    } else {
        p.Box(4, 8, 4, 9, 0xFF9F1C);
        p.Box(6, 8, 6, 9, 0xFF9F1C);
        if (frame & 1) p.Box(7, 3, 9, 5, 0x6A6A7A);  // pecking
    }
    p.Outline();
}

void DrawDoor(uint16_t* out) {
    P p{out, kDoorW, kDoorH};
    p.Clear();
    p.Box(2, 4, 25, 45, 0x3A3048);
    p.Box(5, 8, 22, 45, 0x1A1426);
    p.Box(5, 8, 22, 9, 0xFF2E97);
    p.Box(19, 26, 20, 28, 0xFFD23F);
    p.Box(0, 0, 27, 3, 0x2A2238);
    p.Box(7, 1, 20, 2, 0x39FF88);  // "SAFE" light
    p.Outline();
}

void DrawStall(uint16_t* out) {
    P p{out, kStallW, kStallH};
    p.Clear();
    p.Box(2, 26, 53, 43, 0x5A3A2A);
    p.Box(2, 26, 53, 28, 0x8A5A3A);
    p.Box(5, 8, 7, 26, 0x3A2A20);
    p.Box(48, 8, 50, 26, 0x3A2A20);
    for (int x = 0; x < 56; x += 8) p.Box(x, 2, x + 3, 9, 0xC81E3C);  // awning
    for (int x = 4; x < 56; x += 8) p.Box(x, 2, x + 3, 9, 0xF0F0F0);
    p.Disc(14, 15, 3.5f, 0xFF7A1C);  // lanterns
    p.Disc(42, 15, 3.5f, 0xFF7A1C);
    p.Dot(14, 15, 0xFFF0A0);
    p.Dot(42, 15, 0xFFF0A0);
    p.Disc(28, 23, 4, 0xE8E8E8);     // bowl
    p.Box(24, 23, 32, 25, 0xE8E8E8);
    p.Box(26, 21, 30, 22, 0xFFD23F); // noodles
    p.Outline();
}

void DrawExitSign(uint16_t* out) {
    P p{out, kExitW, kExitH};
    p.Clear();
    p.Box(9, 12, 10, 33, 0x3A4458);
    p.Box(1, 1, 18, 12, 0x101820);
    for (int i = 0; i < 5; i++) p.Box(5 + i, 4 + i / 2, 5 + i, 9 - i / 2, 0x39FF14);  // arrow
    p.Box(10, 6, 15, 7, 0x39FF14);
    p.Outline();
}

// ---------------------------------------------------------------- parallax

void DrawSky(uint16_t* out, int w, int h, Zone zone) {
    const ZoneInfo& z = kZoneTable[static_cast<int>(zone)];
    P p{out, w, h};
    for (int y = 0; y < h; y++) {
        const int pct = 60 + y * 80 / std::max(1, h);
        const uint16_t c = Rgb(Scale(z.sky, pct));
        for (int x = 0; x < w; x++) out[y * w + x] = c;
    }
    uint32_t seed = 1234567u + static_cast<uint32_t>(zone) * 77u;
    for (int i = 0; i < w * h / 260; i++) {  // stars
        seed = seed * 1103515245u + 12345u;
        const int x = static_cast<int>((seed >> 8) % static_cast<uint32_t>(w));
        seed = seed * 1103515245u + 12345u;
        const int y = static_cast<int>((seed >> 8) % static_cast<uint32_t>(std::max(1, h / 2)));
        p.Dot(x, y, (seed >> 20) & 1 ? 0xE8F7FF : 0x5A6A8A);
    }
    if (zone == Zone::kSkySpire) {
        p.Disc(w - 60.0f, 22, 12, 0xFFF0C0);  // moon
        p.Disc(w - 55.0f, 19, 10, z.sky);
    } else if (zone == Zone::kUndercitySewer) {
        for (int x = 0; x < w; x += 23) p.Box(x, 0, x + 2, 10 + (x % 7), 0x0A1A10);  // pipes overhead
    } else {
        p.Disc(70, 24, 9, Scale(z.neon_a, 45));
    }
}

void DrawFar(uint16_t* out, Zone zone) {
    const ZoneInfo& z = kZoneTable[static_cast<int>(zone)];
    P p{out, kFarW, kFarH};
    p.Clear();
    uint32_t seed = 99u + static_cast<uint32_t>(zone) * 131u;
    int x = 0;
    while (x < kFarW) {
        seed = seed * 1103515245u + 12345u;
        const int bw = 18 + static_cast<int>((seed >> 10) % 26);
        const int bh = 24 + static_cast<int>((seed >> 16) % 52);
        const int x1 = std::min(kFarW - 1, x + bw - 1);
        p.Box(x, kFarH - bh, x1, kFarH - 1, z.far);
        if ((seed >> 5) & 1) p.Box(x + bw / 2, kFarH - bh - 6, x + bw / 2, kFarH - bh - 1, z.far);  // antenna
        for (int wy = kFarH - bh + 4; wy < kFarH - 2; wy += 5)
            for (int wx = x + 3; wx < x1 - 1; wx += 4) {
                seed = seed * 1103515245u + 12345u;
                if (((seed >> 12) & 7) == 0) p.Dot(wx, wy, Scale(z.neon_b, 55));
            }
        x += bw + static_cast<int>((seed >> 22) % 4);
    }
}

void DrawMid(uint16_t* out, Zone zone) {
    const ZoneInfo& z = kZoneTable[static_cast<int>(zone)];
    P p{out, kMidW, kMidH};
    p.Clear();
    uint32_t seed = 4242u + static_cast<uint32_t>(zone) * 977u;
    int x = 0, n = 0;
    while (x < kMidW) {
        seed = seed * 1103515245u + 12345u;
        const int bw = 40 + static_cast<int>((seed >> 9) % 40);
        const int bh = 46 + static_cast<int>((seed >> 17) % 46);
        const int x1 = std::min(kMidW - 1, x + bw - 1);
        const uint32_t wall = Scale(z.mid, 90 + static_cast<int>((seed >> 3) % 25));
        p.Box(x, kMidH - bh, x1, kMidH - 1, wall);
        p.Box(x, kMidH - bh, x1, kMidH - bh, Scale(wall, 140));
        for (int wy = kMidH - bh + 6; wy < kMidH - 8; wy += 7)
            for (int wx = x + 4; wx < x1 - 4; wx += 6) {
                seed = seed * 1103515245u + 12345u;
                const int r = (seed >> 13) & 7;
                p.Box(wx, wy, wx + 2, wy + 2, r == 0 ? 0xFFE08A : r == 1 ? Scale(z.neon_b, 70) : Scale(wall, 60));
            }
        // A neon sign on every other building, alternating colours.
        if (n % 2 == 0 && bw > 44) {
            const uint32_t neon = (n / 2) % 2 ? z.neon_a : z.neon_b;
            const int sx = x + 8, sy = kMidH - bh + 10;
            p.Box(sx, sy, sx + 22, sy + 9, 0x101018);
            p.Box(sx + 1, sy + 1, sx + 21, sy + 1, neon);
            p.Box(sx + 1, sy + 8, sx + 21, sy + 8, neon);
            for (int gx = sx + 4; gx < sx + 19; gx += 5) p.Box(gx, sy + 3, gx + 2, sy + 6, neon);
        } else if (bw > 50) {
            const uint32_t neon = z.neon_a;  // vertical sign
            p.Box(x1 - 9, kMidH - bh + 8, x1 - 3, kMidH - bh + 34, 0x101018);
            for (int gy = kMidH - bh + 10; gy < kMidH - bh + 32; gy += 6) p.Box(x1 - 8, gy, x1 - 4, gy + 3, neon);
        }
        x += bw + 2;
        n++;
    }
}

void DrawStreet(uint16_t* frame, int w, int h, Zone zone, int cam_x, uint32_t tick) {
    const ZoneInfo& z = kZoneTable[static_cast<int>(zone)];
    const uint16_t curb = Rgb(Scale(z.ground, 160));
    const uint16_t road = Rgb(z.ground);
    const uint16_t road_d = Rgb(Scale(z.ground, 75));
    const uint16_t line = Rgb(Scale(z.neon_b, 70));
    const uint16_t glow = Rgb(Scale(z.neon_a, 45));
    for (int y = kStreetY; y < h; y++) {
        uint16_t* row = frame + y * w;
        for (int x = 0; x < w; x++) {
            const int wx = x + cam_x;
            uint16_t c = road;
            if (y < kStreetY + 3) {
                c = curb;
            } else if (y == kStreetY + 3) {
                c = road_d;
            } else if (y == kFeetY + 6 && ((wx >> 4) & 3) != 0) {
                c = line;  // dashed lane line
            } else if (((wx * 7 + y * 13) % 97) == 0) {
                c = road_d;
            }
            // Neon reflections in puddles every 120 px, shimmering.
            const int m = ((wx % 120) + 120) % 120;
            if (y > kFeetY + 1 && m > 30 && m < 56 && ((y + (static_cast<int>(tick) >> 2)) & 1) == 0 &&
                ((m + y) & 3) == 0) {
                c = glow;
            }
            row[x] = c;
        }
    }
    (void)zone;
}

// ------------------------------------------------------------------ PR C UI icons

namespace {

// 16 x 16, one char per pixel ('.' transparent). The right arrow is rotated
// for the other three D-pad keys; 'L' is the potion's liquid colour.
constexpr const char* kIconArrow[kUiIcon] = {
    "................", "................", "................", "....WW..........",
    "....WWW.........", ".....WWW........", "......WWW.......", ".......WWW......",
    ".......WWW......", "......WWW.......", ".....WWW........", "....WWW.........",
    "....WW..........", "................", "................", "................",
};
constexpr const char* kIconJump[kUiIcon] = {
    "................", ".......WW.......", "......WWWW......", ".....WWWWWW.....",
    "....WWWWWWWW....", "...WWWWWWWWWW...", "......WWWW......", "......WWWW......",
    "......WWWW......", "......WWWW......", "......WWWW......", "......WWWW......",
    "................", "....cccccccc....", "................", "................",
};
constexpr const char* kIconEvade[kUiIcon] = {
    "................", "..........WW....", "..........WW....", "........WWW.....",
    "..cc...WWWWW.W..", ".......W.WWWW...", ".cccc.....WW....", "..........WW....",
    "..cc.....WW.W...", "........WW..W...", ".......WW...WW..", ".......W.....W..",
    "................", "................", "................", "................",
};
constexpr const char* kIconSword[kUiIcon] = {
    "................", ".............ww.", "............wWw.", "...........wWw..",
    "..........wWw...", ".........wWw....", "........wWw.....", "...y...wWw......",
    "...yy.wWw.......", "....yyWw........", ".....yy.........", "....kyyy........",
    "...kk..yy.......", "..kk............", "..k.............", "................",
};
constexpr const char* kIconSkill[kUiIcon] = {
    "................", ".........yyyy...", "........yyyy....", ".......yyyy.....",
    "......yyyy......", ".....yyyyyyyy...", "....yyyyyyyy....", ".........yyy....",
    "........yyy.....", ".......yyy......", "......yy........", ".....yy.........",
    "....y...........", "................", "................", "................",
};
constexpr const char* kIconPotion[kUiIcon] = {
    "................", "......gggg......", ".......ww.......", ".......ww.......",
    "......wwww......", ".....w....w.....", "....w......w....", "...w.LLLLLL.w...",
    "...wLLLLLLLLw...", "...wLLWLLLLLw...", "...wLLLLLLLLw...", "....wLLLLLLw....",
    ".....wwwwww.....", "................", "................", "................",
};
constexpr const char* kIconMenu[kUiIcon] = {
    "................", ".......gg.......", "...gg.gggg.gg...", "...gggggggggg...",
    "....gggwwggg....", "..ggggw..wgggg..", "..gggw....wggg..", "...ggw....wgg...",
    "..gggw....wggg..", "..ggggw..wgggg..", "....gggwwggg....", "...gggggggggg...",
    "...gg.gggg.gg...", ".......gg.......", "................", "................",
};

uint16_t IconColor(char c, uint32_t liquid) {
    switch (c) {
        case 'W': return Rgb(0xFFFFFF);
        case 'w': return Rgb(0xC8D4E8);
        case 'g': return Rgb(0xB8C0D0);
        case 'c': return Rgb(0x7FE8FF);
        case 'y': return Rgb(0xFFD23F);
        case 'k': return Rgb(0x8D5A2B);
        case 'L': return Rgb(liquid);
        default: return kKey;
    }
}

}  // namespace

const char* const* UiIconRows(UiIcon icon) {
    switch (icon) {
        case UiIcon::kArrowLeft:
        case UiIcon::kArrowRight:
        case UiIcon::kArrowUp:
        case UiIcon::kArrowDown: return kIconArrow;
        case UiIcon::kJump: return kIconJump;
        case UiIcon::kEvade: return kIconEvade;
        case UiIcon::kSword: return kIconSword;
        case UiIcon::kSkill: return kIconSkill;
        case UiIcon::kPotionHp:
        case UiIcon::kPotionMp: return kIconPotion;
        case UiIcon::kMenu:
        default: return kIconMenu;
    }
}

void DrawUiIcon(uint16_t* out, UiIcon icon) {
    const char* const* rows = UiIconRows(icon);
    const uint32_t liquid = icon == UiIcon::kPotionMp ? 0x3FA9FF : 0xFF4A4A;
    for (int y = 0; y < kUiIcon; y++) {
        for (int x = 0; x < kUiIcon; x++) {
            // Source pixel of the right-pointing arrow for the rotated keys.
            int sx = x, sy = y;
            if (icon == UiIcon::kArrowLeft) {
                sx = kUiIcon - 1 - x;
            } else if (icon == UiIcon::kArrowDown) {
                sx = y;
                sy = x;
            } else if (icon == UiIcon::kArrowUp) {
                sx = kUiIcon - 1 - y;
                sy = x;
            }
            out[y * kUiIcon + x] = IconColor(rows[sy][sx], liquid);
        }
    }
}

}  // namespace rpg::art

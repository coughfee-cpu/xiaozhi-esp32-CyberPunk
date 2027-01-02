#include "rpg_render.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sprite_facing.h"
#include "rpg_index.h"

static_assert(rpg::art::kCell * rpg::art::kCell == 1024, "pool cells are 32 x 32");

namespace rpg::render {

namespace {

using art::kFeetY;
using art::kLaneH;
using art::kLaneW;

constexpr int kCharScale = 2;
constexpr uint16_t kWhite = 0xFFFF;
constexpr uint16_t kRed = art::Rgb(0xFF3B3B);
constexpr uint16_t kCyan = art::Rgb(0x00F0FF);
constexpr uint16_t kYellow = art::Rgb(0xFFD23F);
constexpr uint16_t kGreen = art::Rgb(0x39FF14);
constexpr uint16_t kMagenta = art::Rgb(0xFF2E97);
constexpr uint16_t kDark = art::Rgb(0x101018);

// 3 x 5 glyphs: 5 rows of 3 bits (bit 2 = left column).
struct Glyph {
    char c;
    uint8_t rows[5];
};
constexpr Glyph kFont[] = {
    {'0', {7, 5, 5, 5, 7}}, {'1', {2, 6, 2, 2, 7}}, {'2', {7, 1, 7, 4, 7}}, {'3', {7, 1, 3, 1, 7}},
    {'4', {5, 5, 7, 1, 1}}, {'5', {7, 4, 7, 1, 7}}, {'6', {7, 4, 7, 5, 7}}, {'7', {7, 1, 2, 2, 2}},
    {'8', {7, 5, 7, 5, 7}}, {'9', {7, 5, 7, 1, 7}}, {'A', {2, 5, 7, 5, 5}}, {'B', {6, 5, 6, 5, 6}},
    {'C', {3, 4, 4, 4, 3}}, {'D', {6, 5, 5, 5, 6}}, {'E', {7, 4, 6, 4, 7}}, {'F', {7, 4, 6, 4, 4}},
    {'G', {3, 4, 5, 5, 3}}, {'H', {5, 5, 7, 5, 5}}, {'I', {7, 2, 2, 2, 7}}, {'J', {1, 1, 1, 5, 2}},
    {'K', {5, 5, 6, 5, 5}}, {'L', {4, 4, 4, 4, 7}}, {'M', {5, 7, 7, 5, 5}}, {'N', {6, 5, 5, 5, 5}},
    {'O', {2, 5, 5, 5, 2}}, {'P', {6, 5, 6, 4, 4}}, {'Q', {2, 5, 5, 6, 3}}, {'R', {6, 5, 6, 5, 5}},
    {'S', {3, 4, 2, 1, 6}}, {'T', {7, 2, 2, 2, 2}}, {'U', {5, 5, 5, 5, 7}}, {'V', {5, 5, 5, 5, 2}},
    {'W', {5, 5, 7, 7, 5}}, {'X', {5, 5, 2, 5, 5}}, {'Y', {5, 5, 2, 2, 2}}, {'Z', {7, 1, 2, 4, 7}},
    {'+', {0, 2, 7, 2, 0}}, {'!', {2, 2, 2, 0, 2}}, {'/', {1, 1, 2, 4, 4}}, {':', {0, 2, 0, 2, 0}},
    {'-', {0, 0, 7, 0, 0}}, {'.', {0, 0, 0, 0, 2}}, {'<', {1, 2, 4, 2, 1}}, {'>', {4, 2, 1, 2, 4}},
    {'?', {7, 1, 2, 0, 2}}, {'\'', {2, 2, 0, 0, 0}},
};

const Glyph* Find(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    for (const Glyph& g : kFont)
        if (g.c == c) return &g;
    return nullptr;
}

void Fill(uint16_t* frame, int x0, int y0, int x1, int y1, uint16_t c) {  // inclusive, clipped
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(kLaneW - 1, x1);
    y1 = std::min(kLaneH - 1, y1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) frame[y * kLaneW + x] = c;
}

// Horizontally tiled layer at parallax offset `off`.
void Layer(uint16_t* frame, const Img& img, int off, int y0) {
    if (!img.ok()) return;
    const int stride = img.stride > 0 ? img.stride : img.w;
    off = ((off % img.w) + img.w) % img.w;
    for (int y = 0; y < img.h; y++) {
        const int fy = y0 + y;
        if (fy < 0 || fy >= kLaneH) continue;
        const uint16_t* src = img.px + y * stride;
        uint16_t* dst = frame + fy * kLaneW;
        int sx = off;
        for (int x = 0; x < kLaneW; x++) {
            const uint16_t c = src[sx];
            if (c != art::kKey) dst[x] = c;
            if (++sx == img.w) sx = 0;
        }
    }
}

// An opaque backdrop (the 640 x 150 SD map) at parallax offset `off`: two
// memcpy runs per row, no colour key, so no lane clear is needed first.
void LayerOpaque(uint16_t* frame, const Img& img, int off) {
    if (!img.ok()) return;
    const int stride = img.stride > 0 ? img.stride : img.w;
    off = ((off % img.w) + img.w) % img.w;
    const int rows = std::min(img.h, kLaneH);
    for (int y = 0; y < rows; y++) {
        const uint16_t* src = img.px + y * stride;
        uint16_t* dst = frame + y * kLaneW;
        int x = 0, sx = off;
        while (x < kLaneW) {
            const int run = std::min(kLaneW - x, img.w - sx);
            memcpy(dst + x, src + sx, sizeof(uint16_t) * run);
            x += run;
            sx = 0;
        }
    }
    for (int y = rows; y < kLaneH; y++) memset(frame + y * kLaneW, 0, sizeof(uint16_t) * kLaneW);
}

// Darken a rect: level 1 = half, 2 = quarter brightness.
void Darken(uint16_t* frame, int x0, int y0, int x1, int y1, int level) {
    x0 = std::max(0, x0);
    y0 = std::max(0, y0);
    x1 = std::min(kLaneW - 1, x1);
    y1 = std::min(kLaneH - 1, y1);
    for (int y = y0; y <= y1; y++) {
        uint16_t* row = frame + y * kLaneW;
        for (int x = x0; x <= x1; x++) {
            row[x] = level >= 2 ? static_cast<uint16_t>((row[x] >> 2) & 0x39E7) : static_cast<uint16_t>((row[x] >> 1) & 0x7BEF);
        }
    }
}

void Bar(uint16_t* frame, int x, int y, int w, int value, int max, uint16_t color) {
    Fill(frame, x - 1, y - 1, x + w, y + 2, kDark);
    const int fill = max > 0 ? std::clamp(value * w / max, 0, w) : 0;
    if (fill > 0) Fill(frame, x, y, x + fill - 1, y + 1, color);
}

}  // namespace
// ------------------------------------------------------------------ assets

namespace {

struct Pool {
    uint16_t* base;
    int used = 0;
    uint16_t* Take(int n) {
        uint16_t* p = base + used;
        used += n;
        return p;
    }
};

Img Make(uint16_t* px, int w, int h) {
    Img i;
    i.px = px;
    i.w = w;
    i.h = h;
    i.stride = w;
    return i;
}

constexpr int kSkyOff = 0;
constexpr int kFarOff = kSkyOff + art::kLaneW * art::kLaneH;
constexpr int kMidOff = kFarOff + art::kFarW * art::kFarH;
constexpr int kHeroOff = kMidOff + art::kMidW * art::kMidH;
constexpr int kRestOff = kHeroOff + art::kHeroPoses * 1024;

// Phase 4 theme per region (hub = index 0): Neon Alley, then by climate.
constexpr Zone kRegionTheme[v2::kRegions + 1] = {Zone::kNeonAlley,      Zone::kAkibaGrid,   Zone::kUndercitySewer,
                                                 Zone::kChromeDocks,    Zone::kChromeDocks, Zone::kUndercitySewer,
                                                 Zone::kSkySpire};
// A v2 weapon class held by the procedural hero: blade, rifle, plasma staff, club.
constexpr int kWeaponArt[v2::kWeaponClasses] = {2, 1, 3, 6};
constexpr int kUiOff = kProceduralPixels - art::kUiIcons * art::kUiIcon * art::kUiIcon -
                       art::kWeaponIcon * art::kWeaponIcon;
constexpr int kWeaponOff = kProceduralPixels - art::kWeaponIcon * art::kWeaponIcon;

}  // namespace

Img FrameOf(const Img& strip, int n) {
    if (!strip.ok()) return strip;
    const int frames = index::FramesOf(strip.w, strip.h);
    if (frames <= 1) return strip;
    Img f = strip;
    f.stride = strip.stride > 0 ? strip.stride : strip.w;
    f.w = strip.h;
    f.px = strip.px + (((n % frames) + frames) % frames) * strip.h;
    return f;
}

Zone ThemeOf(int zone) {
    if (zone < 0 || zone >= v2::kZones) return Zone::kNeonAlley;
    return kRegionTheme[std::min<int>(v2::kZoneDefs[zone].region_id, v2::kRegions)];
}

void RebuildZone(uint16_t* pool, int zone, LaneAssets& out) {
    const Zone theme = ThemeOf(zone);
    art::DrawSky(pool + kSkyOff, art::kLaneW, art::kLaneH, theme);
    art::DrawFar(pool + kFarOff, theme);
    art::DrawMid(pool + kMidOff, theme);
    out.sky = Make(pool + kSkyOff, art::kLaneW, art::kLaneH);
    out.far = Make(pool + kFarOff, art::kFarW, art::kFarH);
    out.mid = Make(pool + kMidOff, art::kMidW, art::kMidH);
}

void RebuildHero(uint16_t* pool, PlayerClass cls, int job_tier, LaneAssets& out) {
    const ClassInfo& ci = ClassOf(cls);
    const Job look = static_cast<Job>(ci.look % kJobs);
    const int tier = std::clamp(job_tier - 1, 0, kTiers - 1);  // Novice and tier 1 share the plain outfit
    for (int f = 0; f < art::kHeroPoses; f++) {
        uint16_t* px = pool + kHeroOff + f * 1024;
        art::DrawHeroPose(px, look, tier, static_cast<art::HeroPose>(f), art::kNoWeapon, 0);
        out.hero[f] = Make(px, art::kCell, art::kCell);
    }
}

void RebuildWeapon(uint16_t* pool, uint16_t weapon, LaneAssets& out) {
    const v2::ItemId w = v2::ItemFromKey(weapon);
    if (weapon == kNoItem || !v2::ItemValid(w) || !v2::IsWeapon(w.cls)) {
        out.proc_weapon = Img{};
        return;
    }
    art::DrawWeapon(pool + kWeaponOff, kWeaponArt[static_cast<int>(w.cls)]);
    out.proc_weapon = Make(pool + kWeaponOff, art::kWeaponIcon, art::kWeaponIcon);
}

// ------------------------------------------------------------------ weapon swing

namespace {
// cos / sin x 1024 of kSwingDeg (clockwise on screen, y down).
constexpr int kSwingCos[kSwingFrames] = {724, 1024, 724, 0};
constexpr int kSwingSin[kSwingFrames] = {-724, 0, 724, 1024};
int DivRound(int a, int b) { return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b); }
}  // namespace

void WeaponSwing::Build(const Img& src, const SwingKey& k) {
    key_ = k;
    builds_++;
    if (buf_ == nullptr) {
        key_ = SwingKey{};
        return;
    }
    const int stride = src.stride > 0 ? src.stride : src.w;
    const int sw = std::min(src.w, kSwingCell), sh = std::min(src.h, kSwingCell);
    const int ox = (src.w - sw) / 2, oy = (src.h - sh) / 2;  // centre crop of a bigger source
    for (int f = 0; f < kSwingFrames; f++) {
        uint16_t* out = buf_ + f * kSwingCell * kSwingCell;
        for (int y = 0; y < kSwingCell; y++) {
            for (int x = 0; x < kSwingCell; x++) {
                // Destination pixel centre relative to the cell centre, doubled.
                const int dx2 = 2 * x - (kSwingCell - 1), dy2 = 2 * y - (kSwingCell - 1);
                const int sx2 = DivRound(kSwingCos[f] * dx2 + kSwingSin[f] * dy2, 1024);
                const int sy2 = DivRound(-kSwingSin[f] * dx2 + kSwingCos[f] * dy2, 1024);
                const int sx = (sx2 + sw - 1) >> 1, sy = (sy2 + sh - 1) >> 1;
                uint16_t c = art::kKey;
                if (src.ok() && sx >= 0 && sy >= 0 && sx < sw && sy < sh) {
                    const int rx = src.faces_left ? sw - 1 - sx : sx;  // frames always point right
                    c = src.px[(oy + sy) * stride + ox + rx];
                }
                out[y * kSwingCell + x] = c;
            }
        }
    }
}

Img WeaponSwing::Frame(int i) const {
    if (buf_ == nullptr || key_.item == kNoItem || key_.source == kSwingNone) return Img{};
    i = std::clamp(i, 0, kSwingFrames - 1);
    return Make(buf_ + i * kSwingCell * kSwingCell, kSwingCell, kSwingCell);
}

HeroNudge HeroNudgeFor(int frames, const HeroRenderDesc& d) {
    HeroNudge n;
    const bool attack = d.hero_act == index::HeroAct::kAttackWindup || d.hero_act == index::HeroAct::kAttackStrike;
    if (!attack || frames > index::kHeroAttack0) return n;  // the strip has real attack frames
    // No attack frames: a lean back on the wind-up, a 3 px step in on the
    // strike, so a one-frame hero still moves with its swing.
    const int dir = d.facing_left ? -1 : 1;
    n.dx = d.hero_act == index::HeroAct::kAttackWindup ? -dir : 3 * dir;
    n.dy = d.hero_act == index::HeroAct::kAttackStrike ? -1 : 0;
    return n;
}

art::HeroPose PickHeroPose(const Engine& e, uint32_t tick) {
    using art::HeroPose;
    if (e.hurt_iframes() > kHurtIframeMs - 250) return HeroPose::kHurt;
    if (e.evade_ms() > 0) return e.evade_ms() > kEvadeIframeMs / 2 ? HeroPose::kDash0 : HeroPose::kDash1;
    if (e.attack_anim_ms() > 0) return e.attack_anim_ms() > kAttackAnimMs / 2 ? HeroPose::kAttack0 : HeroPose::kAttack1;
    if (e.walking()) return static_cast<HeroPose>(static_cast<int>(HeroPose::kWalk0) + (tick / 3) % 4);
    if (!e.on_ground() && !e.climbing()) return e.vy() < 0 ? HeroPose::kWalk1 : HeroPose::kWalk3;
    if (e.climbing()) return (e.player_y() / 6) & 1 ? HeroPose::kWalk0 : HeroPose::kWalk2;
    return (tick / 12) & 1 ? HeroPose::kIdle1 : HeroPose::kIdle0;
}

void BuildProcedural(uint16_t* pool, int zone, LaneAssets& out) {
    RebuildZone(pool, zone, out);
    RebuildHero(pool, PlayerClass::kNovice, 0, out);
    RebuildWeapon(pool, kNoItem, out);
    for (int i = 0; i < art::kUiIcons; i++) {
        uint16_t* ui = pool + kUiOff + i * art::kUiIcon * art::kUiIcon;
        art::DrawUiIcon(ui, static_cast<art::UiIcon>(i));
        out.ui[i] = Make(ui, art::kUiIcon, art::kUiIcon);
    }
    Pool p{pool, kRestOff};
    for (int n = 0; n < kNpcKinds; n++)
        for (int f = 0; f < 2; f++) {
            uint16_t* px = p.Take(1024);
            art::DrawNpc(px, static_cast<Npc>(n), f);
            out.npc[n][f] = Make(px, art::kCell, art::kCell);
        }
    for (int k = 0; k < kFoeKinds; k++)
        for (int f = 0; f < 3; f++) {
            uint16_t* px = p.Take(1024);
            art::DrawFoe(px, static_cast<Foe>(k), f == 1 ? 1 : 0, f == 2);
            out.foe[k][f] = Make(px, art::kCell, art::kCell);
        }
    uint16_t* px = p.Take(art::kKioskW * art::kKioskH);
    art::DrawKiosk(px);
    out.kiosk = Make(px, art::kKioskW, art::kKioskH);
    for (int f = 0; f < art::kFxFrames; f++) {
        px = p.Take(1024);
        art::DrawExplosion(px, true, f);
        out.fx_blue[f] = Make(px, art::kFxCell, art::kFxCell);
        px = p.Take(1024);
        art::DrawExplosion(px, false, f);
        out.fx_org[f] = Make(px, art::kFxCell, art::kFxCell);
    }
    for (int k = 0; k < 4; k++) {
        px = p.Take(art::kProjectile * art::kProjectile);
        art::DrawProjectile(px, k);
        out.proj[k] = Make(px, art::kProjectile, art::kProjectile);
    }
    // The UI icons and the weapon scratch sit at the pool's end (kUiOff).
    static_assert(kRestOff + kNpcKinds * 2 * 1024 + kFoeKinds * 3 * 1024 + art::kKioskW * art::kKioskH +
                      2 * art::kFxFrames * 1024 + 4 * art::kProjectile * art::kProjectile ==
                  kUiOff,
                  "pool layout: characters, props and FX end where the UI icons start");
}

// ------------------------------------------------------------------ text

int TextWidth(const char* text, int scale) {
    const int n = static_cast<int>(strlen(text));
    return n > 0 ? (n * 4 - 1) * scale : 0;
}

void DrawText(uint16_t* frame, int w, int h, int x, int y, const char* text, uint16_t color, int scale) {
    for (const char* p = text; *p; p++, x += 4 * scale) {
        const Glyph* g = Find(*p);
        if (g == nullptr) continue;
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 3; c++) {
                if (!(g->rows[r] & (4 >> c))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++) {
                        const int px = x + c * scale + sx, py = y + r * scale + sy;
                        if (px >= 0 && py >= 0 && px < w && py < h) frame[py * w + px] = color;
                    }
            }
    }
}

void Blit(uint16_t* frame, int fw, int fh, const Img& img, int x, int y, int scale, bool mirror, uint16_t flash) {
    if (!img.ok()) return;
    const int stride = img.stride > 0 ? img.stride : img.w;
    if (scale == 1) {
        // PR #73: the common case (every sprite on the view) clips once per
        // blit instead of testing every pixel; same output as the loop below.
        const int sy0 = std::max(0, -y), sy1 = std::min(img.h, fh - y);
        const int sx0 = std::max(0, -x), sx1 = std::min(img.w, fw - x);
        for (int sy = sy0; sy < sy1; sy++) {
            const uint16_t* src = img.px + sy * stride;
            uint16_t* row = frame + (y + sy) * fw + x;
            if (mirror) {
                for (int sx = sx0; sx < sx1; sx++) {
                    const uint16_t c = src[img.w - 1 - sx];
                    if (c != art::kKey) row[sx] = flash != 0 ? flash : c;
                }
            } else {
                for (int sx = sx0; sx < sx1; sx++) {
                    const uint16_t c = src[sx];
                    if (c != art::kKey) row[sx] = flash != 0 ? flash : c;
                }
            }
        }
        return;
    }
    for (int sy = 0; sy < img.h; sy++) {
        for (int sx = 0; sx < img.w; sx++) {
            uint16_t c = img.px[sy * stride + (mirror ? img.w - 1 - sx : sx)];
            if (c == art::kKey) continue;
            if (flash != 0) c = flash;
            for (int dy = 0; dy < scale; dy++) {
                const int py = y + sy * scale + dy;
                if (py < 0 || py >= fh) continue;
                uint16_t* row = frame + py * fw;
                for (int dx = 0; dx < scale; dx++) {
                    const int px = x + sx * scale + dx;
                    if (px >= 0 && px < fw) row[px] = c;
                }
            }
        }
    }
}

// ------------------------------------------------------------------ particles

int ParticleList::Rand(int lo, int hi) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return hi <= lo ? lo : lo + static_cast<int>(seed % static_cast<uint32_t>(hi - lo + 1));
}

void ParticleList::Emit(int x, int y, int vx, int vy, int life, uint16_t color, int size) {
    int slot = -1, oldest = -1;
    for (int i = 0; i < kMax; i++) {
        if (!p[i].on) {
            slot = i;
            break;
        }
        if (oldest < 0 || p[i].serial < p[oldest].serial) oldest = i;
    }
    if (slot < 0) slot = oldest;  // full: the oldest goes
    Particle& q = p[slot];
    q.on = true;
    q.serial = next_serial++;
    q.x = x * 16;
    q.y = y * 16;
    q.vx = static_cast<int16_t>(std::clamp(vx, -2000, 2000));
    q.vy = static_cast<int16_t>(std::clamp(vy, -2000, 2000));
    q.age = 0;
    q.life = static_cast<int16_t>(std::clamp(life, 1, 4000));
    q.color = color;
    q.size = static_cast<uint8_t>(std::clamp(size, 1, 3));
}

void ParticleList::Burst(int x, int y, int n, uint16_t color, int speed, int life) {
    for (int i = 0; i < n; i++) {
        Emit(x, y, Rand(-speed, speed), Rand(-speed * 3 / 2, -speed / 3), life + Rand(-life / 4, life / 4), color,
             Rand(1, 2));
    }
}

void ParticleList::Tick(int ms) {
    if (ms <= 0) return;
    const int steps = std::min(ms / 10 + (ms % 10 != 0 ? 1 : 0), 25);
    for (Particle& q : p) {
        if (!q.on) continue;
        q.age = static_cast<int16_t>(q.age + ms);
        if (q.age >= q.life) {
            q.on = false;
            continue;
        }
        for (int s = 0; s < steps; s++) {
            q.x += q.vx;
            q.y += q.vy;
            q.vy = static_cast<int16_t>(std::min(q.vy + kGravity, 2000));
        }
    }
}

void ParticleList::Clear() {
    for (Particle& q : p) q = Particle{};
}

int ParticleList::Live() const {
    int n = 0;
    for (const Particle& q : p) n += q.on ? 1 : 0;
    return n;
}

void FxList::Tick(int ms) {
    for (Fx& f : fx) {
        if (f.kind == 0) continue;
        f.age = static_cast<int16_t>(f.age + ms);
        if (f.age >= f.life) f.kind = 0;
    }
    parts.Tick(ms);
    shake_ms = std::max(0, shake_ms - ms);
}
void FxList::Clear() {
    for (Fx& f : fx) f = Fx{};
    parts.Clear();
    shake_ms = 0;
}
int FxList::Live() const {
    int n = 0;
    for (const Fx& f : fx) n += f.kind != 0 ? 1 : 0;
    return n;
}

void FxList::Add(const Fx& f) {
    int slot = 0, oldest = -1;
    for (int i = 0; i < kMax; i++) {
        if (fx[i].kind == 0) {
            slot = i;
            oldest = -2;
            break;
        }
        if (oldest < 0 || fx[i].age > fx[oldest].age) oldest = i;
    }
    if (oldest >= 0) slot = oldest;  // full: the oldest goes
    fx[slot] = f;
}

void FxList::OnEvent(const Event& ev, const Engine& e) {
    const int hx = e.player_x(), hy = e.player_y() - kHeroH - 4;
    auto mob_top = [&](int i) {
        const Mob& m = e.mob(std::clamp(i & ~kEvShotBit, 0, kMaxMobs - 1));
        return std::pair<int, int>(m.x / 1000, m.y - art::kCell - 2);
    };
    Fx f;
    switch (ev.type) {
        case EventType::kHit:
        case EventType::kCrit: {
            const auto [mx, my] = mob_top(ev.b);
            const bool crit = ev.type == EventType::kCrit;
            // A hitscan skill of a ranged class still draws its shot; PR #73
            // weapon shots are real projectiles (drawn from the engine).
            if (RangedClass(e.cls()) && (ev.b & kEvShotBit) == 0) {
                Fx s;
                s.kind = 5;
                s.x = static_cast<int16_t>(hx);
                s.y = static_cast<int16_t>(e.player_y() - 16);
                s.value = static_cast<int16_t>(mx);
                s.life = 160;
                s.color = static_cast<uint16_t>(static_cast<int>(e.cls()) % 4);
                Add(s);
            }
            f.kind = 1;
            f.x = static_cast<int16_t>(mx);
            f.y = static_cast<int16_t>(my);
            f.value = ev.a;
            f.life = 700;
            f.color = crit ? kYellow : kWhite;
            Add(f);
            parts.Burst(mx, my + 14, crit ? 5 : 3, crit ? kYellow : kWhite, 14, 260);
            if (crit) {
                Fx b = f;
                b.kind = 3;
                b.y = static_cast<int16_t>(my + 12);
                b.life = 320;
                Add(b);
                shake_ms = std::max(shake_ms, 160);
            }
            break;
        }
        case EventType::kKill: {
            const auto [mx, my] = mob_top(ev.b);
            f.kind = 2;
            f.x = static_cast<int16_t>(mx);
            f.y = static_cast<int16_t>(my + 12);
            f.life = 320;
            Add(f);
            parts.Burst(mx, my + 16, 6, kCyan, 18, 420);
            Fx n;
            n.kind = 4;
            n.x = static_cast<int16_t>(mx);
            n.y = static_cast<int16_t>(my - 10);
            n.life = 800;
            n.color = kCyan;
            n.value = ev.a;
            n.word = "EXP";
            Add(n);
            break;
        }
        case EventType::kHurt:
            f.kind = 1;
            f.x = static_cast<int16_t>(hx);
            f.y = static_cast<int16_t>(hy);
            f.value = ev.a;
            f.life = 700;
            f.color = kRed;
            Add(f);
            shake_ms = std::max(shake_ms, 120);
            break;
        case EventType::kHeal:
            if (ev.a <= 0) break;
            f.kind = 1;
            f.x = static_cast<int16_t>(hx);
            f.y = static_cast<int16_t>(hy);
            f.value = ev.a;
            f.life = 700;
            f.color = kGreen;
            Add(f);
            break;
        case EventType::kDodge:
        case EventType::kLoot:
        case EventType::kLevelUp:
        case EventType::kAdvance:
        case EventType::kBagFull:
            f.kind = 4;
            f.x = static_cast<int16_t>(hx);
            f.y = static_cast<int16_t>(hy - 6);
            f.life = ev.type == EventType::kAdvance || ev.type == EventType::kLevelUp ? 1400 : 800;
            f.word = ev.type == EventType::kDodge     ? "DODGE"
                     : ev.type == EventType::kLoot    ? "+ITEM"
                     : ev.type == EventType::kLevelUp ? "LEVEL UP"
                     : ev.type == EventType::kAdvance ? "ADVANCE!"
                                                      : "BAG FULL";
            f.color = ev.type == EventType::kLoot ? art::Rgb(::rpg::kRarityColor[std::clamp<int>(ev.b, 0, v2::kRarities - 1)])
                      : ev.type == EventType::kBagFull ? kRed
                                                       : kYellow;
            Add(f);
            if (ev.type == EventType::kLoot || ev.type == EventType::kLevelUp) parts.Burst(hx, hy + 6, 4, f.color, 12, 380);
            if (ev.type == EventType::kAdvance) shake_ms = std::max(shake_ms, 300);
            break;
        case EventType::kMiss: {
            // A swish arc in front of the hero: a tap is never silent.
            const int dir = e.facing() == Facing::kLeft ? -1 : 1;
            for (int k = 0; k < 4; k++) {
                parts.Emit(hx + dir * (10 + k * 3), e.player_y() - 22 + k * 5, dir * (40 - k * 6), 10 + k * 6, 180,
                           k % 2 ? kCyan : kWhite, 1);
            }
            break;
        }
        case EventType::kShot: {
            // PR #73: muzzle flash + sparks at the hand, in the firing direction.
            const int dir = ev.b < 0 ? -1 : 1;
            const int mx = hx + dir * kShotMuzzleX, my = e.player_y() - kShotHandY;
            Fx m;
            m.kind = 6;
            m.x = static_cast<int16_t>(mx);
            m.y = static_cast<int16_t>(my);
            m.value = static_cast<int16_t>(dir);
            m.life = 90;
            m.color = kYellow;
            Add(m);
            for (int k = 0; k < 3; k++) {
                parts.Emit(mx + dir * 2, my - 1 + k, dir * (50 + k * 15), (k - 1) * 10, 140, k == 1 ? kWhite : kYellow, 1);
            }
            break;
        }
        case EventType::kJump: {
            const int fy = e.player_y();
            for (int k = 0; k < 3; k++) parts.Emit(hx - 4 + k * 4, fy - 1, (k - 1) * 12, -8, 220, art::Rgb(0xB8C0D0), 1);
            if (ev.a == 2) parts.Burst(hx, fy - 8, 3, kCyan, 12, 240);
            break;
        }
        case EventType::kScrap:
            parts.Burst(hx, e.player_y() - 20, 3, art::Rgb(0xC8A060), 10, 300);
            break;
        case EventType::kSkill: {
            // D.2: a SKILL tap always answers on the lane: a cast is an energy
            // burst in front of the hero (wider for an AoE skill) plus a ring of
            // sparks, whether or not it hits; a refused tap floats WAIT / NO MP.
            const int dir = e.facing() == Facing::kLeft ? -1 : 1;
            if (ev.a == kSkillEvCast) {
                f.kind = 2;
                f.x = static_cast<int16_t>(hx + dir * 18);
                f.y = static_cast<int16_t>(e.player_y() - 20);
                f.life = 360;
                Add(f);
                const int n = ev.b ? 10 : 7;
                parts.Burst(hx + dir * 14, e.player_y() - 20, n, kMagenta, ev.b ? 30 : 22, 420);
                parts.Burst(hx, e.player_y() - 18, 4, kCyan, 14, 300);
            } else {
                f.kind = 4;
                f.x = static_cast<int16_t>(hx);
                f.y = static_cast<int16_t>(hy - 6);
                f.life = 600;
                f.word = ev.a == kSkillEvNoMp ? "NO MP" : "WAIT";
                f.color = ev.a == kSkillEvNoMp ? art::Rgb(0x82B1FF) : art::Rgb(0xB8C0D0);
                Add(f);
            }
            break;
        }
        default:
            break;
    }
}


// ------------------------------------------------------------------ view

int CameraX(const Engine& e) {
    // PR #72: the engine eases the camera (Engine::StepCamera); a facing
    // change no longer jumps the view 128 px.
    return std::clamp(e.camera_x(), 0, std::max(0, e.layout().width - kLaneW));
}

namespace {

void Platforms(uint16_t* frame, const MapLayout& m, int cam, Zone theme) {
    const uint16_t top = art::Rgb(kZoneTable[static_cast<int>(theme)].neon_a);
    const uint16_t body = art::Rgb(kZoneTable[static_cast<int>(theme)].mid);
    for (int i = 1; i < m.n_plat; i++) {
        const Platform& p = m.plat[i];
        const int x0 = p.x0 - cam, x1 = p.x1 - cam;
        if (x1 < 0 || x0 >= kLaneW) continue;
        Fill(frame, x0, p.y, x1, p.y + 4, body);
        Fill(frame, x0, p.y, x1, p.y, top);
        for (int x = x0 + 6; x < x1; x += 12) Fill(frame, x, p.y + 5, x, p.y + 7, body);  // struts
    }
    for (int i = 0; i < m.n_ladder; i++) {
        const Ladder& l = m.ladder[i];
        const int x = l.x - cam;
        if (x < -8 || x > kLaneW + 8) continue;
        if (l.rope) {
            for (int y = l.top; y < l.bottom; y += 2) Fill(frame, x, y, x, y, art::Rgb(0xC8A060));
        } else {
            Fill(frame, x - 4, l.top, x - 4, l.bottom, art::Rgb(0x9AA0A8));
            Fill(frame, x + 4, l.top, x + 4, l.bottom, art::Rgb(0x9AA0A8));
            for (int y = l.top + 4; y < l.bottom; y += 6) Fill(frame, x - 4, y, x + 4, y, art::Rgb(0x6A7078));
        }
    }
}

void Gem(uint16_t* frame, int x, int y, uint16_t color, bool glint) {
    // A 7 x 7 diamond, white rim, feet at y.
    for (int r = 0; r < 7; r++) {
        const int half = r < 4 ? r : 6 - r;
        for (int c = -half; c <= half; c++) {
            const bool rim = c == -half || c == half || r == 0 || r == 6;
            const int px = x + c, py = y - 7 + r;
            if (px < 0 || py < 0 || px >= kLaneW || py >= kLaneH) continue;
            frame[py * kLaneW + px] = rim ? kWhite : color;
        }
    }
    if (glint && x >= 0 && x < kLaneW && y - 5 >= 0) frame[(y - 5) * kLaneW + x] = kWhite;
}

}  // namespace

void GripOf(int f, int* gx, int* gy) {
    f = std::clamp(f, 0, kSwingFrames - 1);
    // Forward rotation (screen y down, + = clockwise), the inverse of Build's map.
    *gx = DivRound(kSwingCos[f] * kGripX - kSwingSin[f] * kGripY, 1024);
    *gy = DivRound(kSwingSin[f] * kGripX + kSwingCos[f] * kGripY, 1024);
}

WeaponPlacement PlaceWeaponAtHand(const HeroRenderDesc& d, int feet_x, int feet_y, int hand_x, int hand_y) {
    WeaponPlacement p;
    p.visible = d.armed && d.weapon_sprite_path[0] != 0;
    p.frame = SwingFrameOf(d.weapon_swing_deg);
    p.mirror = tama::MirrorFor(d.facing_left, false);  // swing frames always point right
    p.behind = d.weapon_layer_behind;
    // PR #72: the frame's GRIP (mirrored with the frame) lands on the hand;
    // recoil / bob are whole-pixel offsets.
    int gx = 0, gy = 0;
    GripOf(p.frame, &gx, &gy);
    if (p.mirror) gx = -gx;
    p.x = feet_x + hand_x + d.weapon_offset_x - kSwingCell / 2 - gx;
    p.y = feet_y + hand_y + d.weapon_offset_y - kSwingCell / 2 - gy;
    return p;
}

WeaponPlacement PlaceWeapon(const HeroRenderDesc& d, int feet_x, int feet_y, int hero_h) {
    // weapon_anchor_* is the hand relative to the hero's bottom-centre (x
    // already mirrored for facing left, y negative = up), authored for the
    // 32 px hero and scaled to the drawn one.
    const int h = std::clamp(hero_h, 16, 64);
    return PlaceWeaponAtHand(d, feet_x, feet_y, DivRound(d.weapon_anchor_x * h, art::kCell),
                             DivRound(d.weapon_anchor_y * h, art::kCell));
}

void StripHand(const HeroRenderDesc& d, int f, int hero_h, int* hx, int* hy) {
    f = std::clamp(f, 0, kStripHandFrames - 1);
    const int h = std::clamp(hero_h, 16, 64);
    const int x = DivRound(kStripHand[f][0] * h, 48), y = DivRound(kStripHand[f][1] * h, 48);
    *hx = d.facing_left ? -x : x;
    *hy = y;
}

void ComposeLane(uint16_t* frame, const Engine& e, const LaneAssets& a, const FxList& fx, uint32_t tick) {
    const MapLayout& map = e.layout();
    const Zone theme = ThemeOf(e.zone());
    int cam = CameraX(e);
    if (fx.shake_ms > 0) cam += (tick & 1) ? 2 : -2;
    // ---- backdrop
    const bool sd = a.backdrop == Backdrop::kSd && a.sd_map.ok();
    if (a.backdrop == Backdrop::kDark) {
        // The zone's SD map is still streaming in (<= MapFade::kHoldMaxMs):
        // a dark view, never the procedural backdrop for a moment.
        Fill(frame, 0, 0, kLaneW - 1, kLaneH - 1, kDark);
        return;
    }
    if (sd) {
        LayerOpaque(frame, a.sd_map, cam / 2);  // covers every pixel: no lane clear first
    } else {
        if (a.sky.ok()) {
            memcpy(frame, a.sky.px, sizeof(uint16_t) * kLaneW * kLaneH);
        } else {
            Fill(frame, 0, 0, kLaneW - 1, kLaneH - 1, kDark);
        }
        Layer(frame, a.far, cam / 4, art::kFarY);
        Layer(frame, a.mid, cam / 2, art::kMidY);
        art::DrawStreet(frame, kLaneW, kLaneH, theme, cam, tick);  // an SD map paints its own ground
    }
    Platforms(frame, map, cam, theme);
    // ---- portals
    for (int i = 0; i < kMaxPortals; i++) {
        const Portal& p = map.portal[i];
        if (p.dest < 0) continue;
        const int x = p.x - cam - art::kKioskW / 2;
        if (x < -art::kKioskW || x > kLaneW) continue;
        Blit(frame, kLaneW, kLaneH, a.kiosk, x, kFeetY - art::kKioskH, 1, false);
        DrawText(frame, kLaneW, kLaneH, x + (i == 0 ? 2 : 14), kFeetY - art::kKioskH - 8, i == 0 ? "<" : ">",
                 kCyan, 1);
    }
    // ---- NPCs
    const int near = e.near_npc();
    for (int i = 0; i < kMaxNpcSpots; i++) {
        const NpcActor& n = e.npc(i);
        if (!n.active) continue;
        const int x = n.x - cam - art::kCell / 2;
        if (x < -art::kCell || x > kLaneW) continue;
        Img img = FrameOf(a.sd_npc[n.role], (tick / 10) & 1);
        bool mirror = false;
        if (!img.ok() && a.npc_wait[n.role]) continue;  // PR #74: still loading
        if (!img.ok()) {
            img = a.npc[kNpcRoleTable[n.role].look % kNpcKinds][(tick / 10 + i) & 1];
        } else {
            mirror = tama::MirrorFor(n.x > e.player_x(), img.faces_left);
        }
        Blit(frame, kLaneW, kLaneH, img, x, n.y - img.h + n.anim.bob_y, 1, mirror);
        // PR D: quest marker over the head: ? ready to turn in (cyan), ! new
        // (gold), ... in progress (grey). UI kit art when on the card.
        const progress::Marker mk = e.NpcMarker(n.role);
        if (mk != progress::Marker::kNone) {
            const int cx = x + art::kCell / 2;
            const int top = n.y - img.h - (i == near ? 27 : 4) + ((tick / 8) & 1);
            const Img& kit = a.kit[mk == progress::Marker::kReady ? uikit::kMarkReady : uikit::kMarkAvail];
            if (mk != progress::Marker::kActive && kit.ok()) {
                Blit(frame, kLaneW, kLaneH, kit, cx - kit.w / 2, top - kit.h, 1, false);
            } else if (mk == progress::Marker::kActive) {
                DrawText(frame, kLaneW, kLaneH, cx - 5, top - 5, "...", art::Rgb(0x9AA0A8), 1);
            } else {
                DrawText(frame, kLaneW, kLaneH, cx - 3, top - 11, mk == progress::Marker::kReady ? "?" : "!",
                         mk == progress::Marker::kReady ? kCyan : kYellow, 2);
            }
        }
        if (i == near) {
            DrawText(frame, kLaneW, kLaneH, x + art::kCell / 2 - 1, n.y - img.h - 9 + n.npc_prompt_bob, "!", kYellow,
                     1);
            const char* name = kNpcRoleTable[n.role].name;
            DrawText(frame, kLaneW, kLaneH, x + art::kCell / 2 - TextWidth(name, 1) / 2, n.y - img.h - 17, name,
                     kWhite, 1);
        }
    }
    // ---- mobs
    const int region = e.zone_def().region_id;
    for (int i = 0; i < kMaxMobs; i++) {
        const Mob& m = e.mob(i);
        if (!m.active || (!m.alive && m.anim.fade_alpha == 0)) continue;
        if (!m.alive && m.anim.fade_alpha < 160 && (tick & 1)) continue;  // death fade flicker
        const int x = m.x / 1000 - cam - art::kCell / 2 + m.anim.lunge_x + m.anim.shake_x;
        if (x < -art::kCell || x > kLaneW) continue;
        const int frame_i = m.anim.lunge_x != 0 ? 2 : ((tick / 6) + i) & 1;
        Img img = region >= 1 ? FrameOf(a.sd_mob[m.kind % kMobsPerRegion], frame_i) : Img{};
        bool mirror;
        if (img.ok()) {
            mirror = tama::MirrorFor(m.facing == Facing::kLeft, img.faces_left);
        } else {
            const int look = region >= 1 ? kMobTable[region - 1][m.kind % kMobsPerRegion].look % kFoeKinds : 0;
            img = a.foe[look][frame_i];
            mirror = m.facing == Facing::kLeft;  // procedural art faces right
        }
        const uint16_t flash = m.anim.hit_flash_ms > 0 ? kWhite : 0;
        const int y = m.y - img.h + m.anim.bob_y + m.anim.hop_y;
        Blit(frame, kLaneW, kLaneH, img, x, y, 1, mirror, flash);
        if (m.alive && m.hp < m.max_hp) Bar(frame, x + 6, y - 4, art::kCell - 12, m.hp, m.max_hp, kRed);
    }
    // ---- drops
    for (int i = 0; i < kMaxDrops; i++) {
        const Drop& d = e.drop(i);
        if (!d.active) continue;
        const int r = static_cast<int>(v2::RarityOfNum(v2::ItemFromKey(d.key).num));
        const int bob = d.state == kDropRest && ((tick / 8 + i) & 1) ? -1 : 0;
        Gem(frame, d.x / 1000 - cam, d.y / 1000 + bob, art::Rgb(::rpg::kRarityColor[r]), ((tick / 4 + i) % 6) == 0);
    }
    // ---- hero + the equipped weapon overlay (both hero kinds)
    {
        const HeroRenderDesc desc = GetHeroRenderDesc(e.player_state());
        const Anim& an = e.hero_anim();
        const bool blink = an.fade_alpha < 200 && (tick & 1);
        if (!blink) {
            const int feet_x = e.player_x() - cam + an.lunge_x + an.shake_x;
            const int feet_y = e.player_y() + an.bob_y + an.hop_y;
            const uint16_t flash = an.hit_flash_ms > 0 ? kRed : 0;
            const int hero_h = a.sd_hero.ok() ? a.sd_hero.h : art::kCell;
            const int strip_frames = a.sd_hero.ok() ? index::FramesOf(a.sd_hero.w, a.sd_hero.h) : 1;
            const int strip_frame = index::HeroFrameFor(strip_frames, desc.hero_act, desc.walk_step);
            WeaponPlacement wp;
            if (strip_frames >= kStripHandFrames) {  // PR #72: the hand of this very frame
                int hx = 0, hy = 0;
                StripHand(desc, strip_frame, hero_h, &hx, &hy);
                wp = PlaceWeaponAtHand(desc, feet_x, feet_y, hx, hy);
            } else {
                wp = PlaceWeapon(desc, feet_x, feet_y, hero_h);
            }
            auto weapon = [&]() {
                if (!wp.visible) return;
                const Img& w = a.swing[wp.frame];
                if (!w.ok()) return;  // unarmed / not built: hidden at once
                Blit(frame, kLaneW, kLaneH, w, wp.x, wp.y, 1, wp.mirror);
            };
            if (wp.behind) weapon();
            if (a.sd_hero.ok()) {
                // Audit fix: the strip's own attack / hurt frames play with the
                // weapon swing (index::HeroFrameFor), and the body flips exactly
                // like the weapon: MirrorFor(facing left, art faces left).
                const int frames = strip_frames;
                const Img img = FrameOf(a.sd_hero, strip_frame);
                const bool mirror = tama::MirrorFor(desc.facing_left, img.faces_left);
                const HeroNudge nudge = HeroNudgeFor(frames, desc);
                Blit(frame, kLaneW, kLaneH, img, feet_x - img.w / 2 + nudge.dx, feet_y - img.h + nudge.dy, 1, mirror,
                     flash);
            } else {
                const art::HeroPose pose = PickHeroPose(e, tick);
                const Img& img = a.hero[static_cast<int>(pose)];
                Blit(frame, kLaneW, kLaneH, img, feet_x - art::kCell / 2, feet_y - art::kCell + 1, 1, desc.facing_left,
                     flash);
            }
            if (!wp.behind) weapon();
        }
    }
    // ---- effects
    // ---- PR #73: ranged weapon projectiles (engine state, never FX), tip
    // ahead in the travel direction; a 2 px trail so a 10 px-per-step shot reads.
    for (int i = 0; i < kMaxShots; i++) {
        const Shot& s = e.shot(i);
        if (!s.on) continue;
        const int sx = s.x / 1000 - cam, sy = s.y - kShotHandY;
        if (sx < -art::kProjectile || sx > kLaneW + art::kProjectile) continue;
        const Img& img = a.proj[(s.wcls + 1) % 4];  // same art index as the class shots
        Fill(frame, sx - s.dir * 9, sy, sx - s.dir * 5, sy, art::Rgb(0x7A8CA8));
        Blit(frame, kLaneW, kLaneH, img, sx - art::kProjectile / 2, sy - art::kProjectile / 2, 1,
             tama::ProjectileFlip(img.faces_left, s.dir));
    }
    for (const Fx& f : fx.fx) {
        if (f.kind == 0) continue;
        const int x = f.x - cam;
        switch (f.kind) {
            case 1: {
                char num[8];
                snprintf(num, sizeof(num), "%d", std::clamp<int>(f.value, 0, 99999));
                const int rise = f.age * 14 / std::max<int>(1, f.life);
                DrawText(frame, kLaneW, kLaneH, x - TextWidth(num, 1) / 2, f.y - rise, num, f.color, 1);
                break;
            }
            case 2:
            case 3: {
                const int n = std::min(art::kFxFrames - 1, f.age * art::kFxFrames / std::max<int>(1, f.life));
                const Img& img = f.kind == 2 ? a.fx_blue[n] : a.fx_org[n];
                Blit(frame, kLaneW, kLaneH, img, x - art::kFxCell / 2, f.y - art::kFxCell / 2, 1, false);
                break;
            }
            case 4: {
                char text[20];
                if (f.value > 0) {
                    snprintf(text, sizeof(text), "+%d %s", std::min<int>(f.value, 9999), f.word ? f.word : "");
                } else {
                    snprintf(text, sizeof(text), "%s", f.word ? f.word : "");
                }
                const int rise = f.age * 10 / std::max<int>(1, f.life);
                DrawText(frame, kLaneW, kLaneH, x - TextWidth(text, 1) / 2, f.y - rise, text, f.color, 1);
                break;
            }
            case 6: {  // PR #73: muzzle flash, a 5 px star shrinking to a dot
                const int r = f.age * 3 < f.life ? 2 : 1;
                Fill(frame, x - r, f.y, x + r, f.y, f.color);
                Fill(frame, x, f.y - r, x, f.y + r, f.color);
                Fill(frame, x + f.value * (r + 1), f.y, x + f.value * (r + 2), f.y, kWhite);
                break;
            }
            case 5: {
                const Img& img = a.proj[f.color % 4];
                const int sx = x + (f.value - f.x) * f.age / std::max<int>(1, f.life);
                Blit(frame, kLaneW, kLaneH, img, sx - art::kProjectile / 2, f.y - art::kProjectile / 2, 1,
                     tama::ProjectileFlip(img.faces_left, f.value - f.x));
                break;
            }
            default:
                break;
        }
    }
    // ---- particles (1-3 px squares)
    for (const Particle& q : fx.parts.p) {
        if (!q.on) continue;
        const int px = q.x / 16 - cam, py = q.y / 16;
        Fill(frame, px, py, px + q.size - 1, py + q.size - 1, q.color);
    }
    // ---- a map arriving after the dark hold fades in
    if (a.dim > 0) Darken(frame, 0, 0, kLaneW - 1, kLaneH - 1, a.dim);
}

// ------------------------------------------------------------------ HUD / controls

namespace {

using controls::Control;
using controls::Rect;

// Panel-kit palette: slate skins, grey rings, gold corners, coloured glows.
constexpr uint16_t kSkinFill = art::Rgb(0x262938);
constexpr uint16_t kSkinFillOn = art::Rgb(0x3A4260);
constexpr uint16_t kSkinRing = art::Rgb(0x565C74);
constexpr uint16_t kSkinRingDark = art::Rgb(0x14151F);
constexpr uint16_t kSkinDim = art::Rgb(0x15161F);
constexpr uint16_t kGold = art::Rgb(0xD8A93B);
constexpr uint16_t kGlowJump = art::Rgb(0x3FA9FF);
constexpr uint16_t kGlowEvade = art::Rgb(0xA35CFF);
constexpr uint16_t kGlowAttack = art::Rgb(0xFF4040);
constexpr uint16_t kBarBack = art::Rgb(0x272A3A);

// An icon inside `inner` via controls::FitIcon (integer scale or centred
// clip); `dim` darkens it (empty potion), `dy` nudges a pressed skin down.
void BlitFit(uint16_t* frame, const Img& icon, const Rect& inner, int dy, bool dim) {
    if (!icon.ok()) return;
    const controls::IconFit f = controls::FitIcon(icon.w, icon.h, inner);
    const int stride = icon.stride > 0 ? icon.stride : icon.w;
    const int sw = f.w / f.scale, sh = f.h / f.scale;
    for (int sy = 0; sy < sh; sy++) {
        for (int sx = 0; sx < sw; sx++) {
            uint16_t c = icon.px[(f.src_y + sy) * stride + f.src_x + sx];
            if (c == art::kKey) continue;
            if (dim) c = static_cast<uint16_t>((c >> 2) & 0x39E7);
            for (int ky = 0; ky < f.scale; ky++) {
                const int py = f.y + dy + sy * f.scale + ky;
                if (py < 0 || py >= kLaneH) continue;
                for (int kx = 0; kx < f.scale; kx++) {
                    const int px = f.x + sx * f.scale + kx;
                    if (px >= 0 && px < kLaneW) frame[py * kLaneW + px] = c;
                }
            }
        }
    }
}

// Square skin: dark outline, 2 px ring (white when pressed), gold corner
// ticks, fill; rows above the cooldown line drawn dim.
void SquareSkin(uint16_t* frame, const Rect& r, bool pressed, int cd_permille) {
    const int x1 = r.x + r.w - 1, y1 = r.y + r.h - 1;
    const int cd_rows = r.h * std::clamp(cd_permille, 0, 1000) / 1000;
    for (int y = r.y; y <= y1; y++) {
        const uint16_t fill = y - r.y < cd_rows ? kSkinDim : pressed ? kSkinFillOn : kSkinFill;
        Fill(frame, r.x, y, x1, y, fill);
    }
    const uint16_t ring = pressed ? kWhite : kSkinRing;
    Fill(frame, r.x, r.y, x1, r.y + 1, ring);
    Fill(frame, r.x, y1 - 1, x1, y1, ring);
    Fill(frame, r.x, r.y, r.x + 1, y1, ring);
    Fill(frame, x1 - 1, r.y, x1, y1, ring);
    // Rounded corners (1 px cut) + gold ticks just inside.
    for (const int cx : {static_cast<int>(r.x), x1}) {
        for (const int cy : {static_cast<int>(r.y), y1}) {
            Fill(frame, cx, cy, cx, cy, kSkinRingDark);
            const int ix = cx == r.x ? cx + 2 : cx - 3, iy = cy == r.y ? cy + 2 : cy - 3;
            Fill(frame, ix, iy, ix + 1, iy, kGold);
            Fill(frame, ix, iy, ix, iy + 1, kGold);
        }
    }
}

// Round skin: dark rim, grey ring, coloured glow ring, fill; cooldown rows dim.
void RoundSkin(uint16_t* frame, const Rect& r, uint16_t glow, bool pressed, int cd_permille, bool bright) {
    const int d = std::min(r.w, r.h);
    const int cx2 = 2 * r.x + d - 1, cy2 = 2 * r.y + d - 1;  // doubled centre
    const int r2 = d * d;                                     // (2r)^2
    const int ring_in = (d - 4) * (d - 4), glow_in = (d - 7) * (d - 7);
    const int cd_rows = d * std::clamp(cd_permille, 0, 1000) / 1000;
    for (int y = 0; y < d; y++) {
        const int py = r.y + y;
        if (py < 0 || py >= kLaneH) continue;
        for (int x = 0; x < d; x++) {
            const int dx = 2 * (r.x + x) + 1 - cx2 - 1, dy = 2 * py + 1 - cy2 - 1;
            const int q = dx * dx + dy * dy;
            if (q > r2) continue;
            uint16_t c;
            if (q > (d - 2) * (d - 2)) {
                c = kSkinRingDark;
            } else if (q > ring_in) {
                c = pressed ? kWhite : kSkinRing;
            } else if (q > glow_in) {
                c = y < cd_rows ? kSkinRing : glow;
            } else {
                c = y < cd_rows ? kSkinDim : pressed || bright ? kSkinFillOn : kSkinFill;
            }
            const int px = r.x + x;
            if (px >= 0 && px < kLaneW) frame[py * kLaneW + px] = c;
        }
    }
}

void HudBar(uint16_t* frame, int x, int y, int w, int value, int max, uint16_t color, uint16_t hi) {
    Fill(frame, x - 1, y - 1, x + w, y + 4, kSkinRingDark);
    Fill(frame, x, y, x + w - 1, y + 3, kBarBack);
    const int fill = max > 0 ? std::clamp(static_cast<int>(static_cast<int64_t>(value) * w / max), 0, w) : 0;
    if (fill > 0) {
        Fill(frame, x, y, x + fill - 1, y + 3, color);
        Fill(frame, x, y, x + fill - 1, y, hi);
    }
}

void CenterText(uint16_t* frame, const Rect& r, const char* text, uint16_t color) {
    DrawText(frame, kLaneW, kLaneH, r.x + (r.w - TextWidth(text, 1)) / 2, r.y + (r.h - 5) / 2, text, color, 1);
}

}  // namespace

// ============================================================ PR D.1 UI kit
// Drawn once into the drawer canvas (frame_) per rebuild, or pre-scaled once
// for the HUD: nothing here runs per pixel per frame except DrawKitBar's
// column copies (92 x 10 px x 3 bars).

void FitSize(int sw, int sh, int max_w, int max_h, int* dw, int* dh) {
    if (sw <= 0 || sh <= 0 || max_w <= 0 || max_h <= 0) {
        *dw = *dh = 0;
        return;
    }
    if (sw * max_h <= sh * max_w) {  // height-bound
        *dh = max_h;
        *dw = std::max(1, sw * max_h / sh);
    } else {
        *dw = max_w;
        *dh = std::max(1, sh * max_w / sw);
    }
}

Img ScaleBox(const Img& src, uint16_t* dst, int dw, int dh) {
    Img out;
    if (!src.ok() || dst == nullptr || dw <= 0 || dh <= 0) return out;
    const int stride = src.stride > 0 ? src.stride : src.w;
    for (int y = 0; y < dh; y++) {
        // Source span [sy0, sy1) in 1/256 px.
        const int sy0 = y * src.h * 256 / dh, sy1 = (y + 1) * src.h * 256 / dh;
        for (int x = 0; x < dw; x++) {
            const int sx0 = x * src.w * 256 / dw, sx1 = (x + 1) * src.w * 256 / dw;
            uint32_t r = 0, g = 0, b = 0, opaque = 0, total = 0;
            for (int yy = sy0 >> 8; yy < src.h && (yy << 8) < sy1; yy++) {
                const int wy = std::min(sy1, (yy + 1) << 8) - std::max(sy0, yy << 8);
                for (int xx = sx0 >> 8; xx < src.w && (xx << 8) < sx1; xx++) {
                    const int wx = std::min(sx1, (xx + 1) << 8) - std::max(sx0, xx << 8);
                    const uint32_t wgt = static_cast<uint32_t>(wx * wy);
                    total += wgt;
                    const uint16_t c = src.px[yy * stride + xx];
                    if (c == art::kKey) continue;
                    opaque += wgt;
                    r += (c >> 11) * wgt;
                    g += ((c >> 5) & 63) * wgt;
                    b += (c & 31) * wgt;
                }
            }
            uint16_t v = art::kKey;
            if (total > 0 && opaque * 2 >= total) {
                v = static_cast<uint16_t>(((r / opaque) << 11) | ((g / opaque) << 5) | (b / opaque));
                if (v == art::kKey) v ^= 1;
            }
            dst[y * dw + x] = v;
        }
    }
    out.px = dst;
    out.w = dw;
    out.h = dh;
    out.stride = dw;
    return out;
}

void SwapRedBlue(uint16_t* px, int count) {
    for (int i = 0; i < count; i++) {
        const uint16_t c = px[i];
        if (c == art::kKey) continue;
        uint16_t v = static_cast<uint16_t>(((c & 31) << 11) | (c & 0x07E0) | (c >> 11));
        if (v == art::kKey) v ^= 1;
        px[i] = v;
    }
}

void BlitCentered(uint16_t* frame, const Img& img, const controls::Rect& r) {
    if (!img.ok()) return;
    Blit(frame, kLaneW, kLaneH, img, r.x + (r.w - img.w) / 2, r.y + (r.h - img.h) / 2, 1, false);
}

void FillRect(uint16_t* frame, int x, int y, int w, int h, uint16_t c) { Fill(frame, x, y, x + w - 1, y + h - 1, c); }
void DarkenRect(uint16_t* frame, int x, int y, int w, int h, int level) {
    Darken(frame, x, y, x + w - 1, y + h - 1, level);
}
void OutlineRect(uint16_t* frame, int x, int y, int w, int h, int t, uint16_t c) {
    for (int i = 0; i < t; i++) {
        Fill(frame, x + i, y + i, x + w - 1 - i, y + i, c);
        Fill(frame, x + i, y + h - 1 - i, x + w - 1 - i, y + h - 1 - i, c);
        Fill(frame, x + i, y + i, x + i, y + h - 1 - i, c);
        Fill(frame, x + w - 1 - i, y + i, x + w - 1 - i, y + h - 1 - i, c);
    }
}

void DrawSteel(uint16_t* frame, const Img& steel, int x, int y, int w, int h, Chrome state, uint16_t edge) {
    if (steel.ok() && w >= 2 * kSteelCorner + 2 && h >= 2 * kSteelCorner + 2) {
        DrawNineSlice(frame, kLaneW, kLaneH, steel, kSteelCorner, x, y, w, h);
    } else if (steel.ok() && h >= 12 && w >= 12) {
        // Too small for the rivets: the steel's plain middle + its dark rim.
        const int stride = steel.stride > 0 ? steel.stride : steel.w;
        const uint16_t mid = steel.px[(steel.h / 2) * stride + steel.w / 2];
        const uint16_t rim = steel.px[(steel.h / 2) * stride + 1];
        FillRect(frame, x, y, w, h, mid != art::kKey ? mid : art::Rgb(0x2A3142));
        OutlineRect(frame, x, y, w, h, 1, rim != art::kKey ? rim : art::Rgb(0x0B0F1E));
    } else {
        FillRect(frame, x, y, w, h, art::Rgb(0x141A2E));
        OutlineRect(frame, x, y, w, h, 1, art::Rgb(0x3A4666));
    }
    // Buttons / tabs: a dark face inside the riveted rim (text stays readable);
    // kPlate keeps the steel face (cards, portrait boxes).
    if (state != Chrome::kPlate) {
        const uint32_t face = state == Chrome::kActive ? 0x1A2238 : state == Chrome::kEquipped ? 0x0D3A44 : 0x10162A;
        FillRect(frame, x + 4, y + 4, w - 8, h - 8, art::Rgb(face));
    }
    if (state == Chrome::kDisabled) DarkenRect(frame, x + 2, y + 2, w - 4, h - 4, 1);
    if (edge != 0) OutlineRect(frame, x + 3, y + 3, w - 6, h - 6, state == Chrome::kSelected ? 2 : 1, edge);
}

void DrawGridFrame(uint16_t* frame, const Img& grid, int x, int y, int w, int h) {
    if (!grid.ok()) {
        FillRect(frame, x, y, w, h, art::Rgb(0x0B0F1E));
        OutlineRect(frame, x, y, w, h, 2, art::Rgb(0x6B5A2A));
        return;
    }
    const int stride = grid.stride > 0 ? grid.stride : grid.w;
    // Fill the inside with the colour between the slots, then the ornate rim.
    const uint16_t gap = grid.px[(kSlotSrc.y + kSlotSrc.h / 2) * stride + kSlotSrc.x + kSlotSrc.w];
    FillRect(frame, x, y, w, h, gap != art::kKey ? gap : art::Rgb(0x0B0F1E));
    const int c = kGridCorner;
    for (int dy = 0; dy < h; dy++) {
        const int py = y + dy;
        if (py < 0 || py >= kLaneH) continue;
        const bool top = dy < c, bottom = dy >= h - c;
        for (int dx = 0; dx < w; dx++) {
            const bool left = dx < c, right = dx >= w - c;
            if (!top && !bottom && !left && !right) {
                dx = w - c - 1;  // skip the inside
                continue;
            }
            const int px = x + dx;
            if (px < 0 || px >= kLaneW) continue;
            const int sx = left ? dx : right ? grid.w - (w - dx) : c + 2;
            const int sy = top ? dy : bottom ? grid.h - (h - dy) : c + 2;
            const uint16_t v = grid.px[sy * stride + sx];
            if (v != art::kKey) frame[py * kLaneW + px] = v;
        }
    }
}

void DrawSlot(uint16_t* frame, const Img& grid, int x, int y, Chrome state, uint16_t rarity) {
    if (grid.ok() && grid.w >= kSlotSrc.x + kSlotSrc.w && grid.h >= kSlotSrc.y + kSlotSrc.h) {
        Img tile;
        const int stride = grid.stride > 0 ? grid.stride : grid.w;
        tile.px = grid.px + kSlotSrc.y * stride + kSlotSrc.x;
        tile.w = kSlotSrc.w;
        tile.h = kSlotSrc.h;
        tile.stride = stride;
        Blit(frame, kLaneW, kLaneH, tile, x, y, 2, false);
    } else {
        FillRect(frame, x, y, kSlotPx, kSlotPx, art::Rgb(0x141A2E));
        OutlineRect(frame, x, y, kSlotPx, kSlotPx, 1, art::Rgb(0x3A4666));
    }
    if (rarity != 0) FillRect(frame, x + 8, y + kSlotPx - 5, kSlotPx - 16, 2, rarity);  // rarity beam
    if (state == Chrome::kSelected) OutlineRect(frame, x, y, kSlotPx, kSlotPx, 2, kWhite);
    if (state == Chrome::kEquipped) OutlineRect(frame, x + 1, y + 1, kSlotPx - 2, kSlotPx - 2, 1, kCyan);
    if (state == Chrome::kDisabled) DarkenRect(frame, x + 3, y + 3, kSlotPx - 6, kSlotPx - 6, 1);
}

void DrawBanner(uint16_t* frame, const Img& banner, int x, int y, int w) {
    if (!banner.ok() || w < 2 * kBannerEnd + 2) {
        FillRect(frame, x, y + 2, w, 14, art::Rgb(0x8E1B22));
        OutlineRect(frame, x, y + 2, w, 14, 1, art::Rgb(0x3A0A0E));
        return;
    }
    const int stride = banner.stride > 0 ? banner.stride : banner.w;
    const int mid0 = kBannerEnd, mid_w = banner.w - 2 * kBannerEnd;
    for (int dy = 0; dy < banner.h; dy++) {
        const int py = y + dy;
        if (py < 0 || py >= kLaneH) continue;
        for (int dx = 0; dx < w; dx++) {
            const int px = x + dx;
            if (px < 0 || px >= kLaneW) continue;
            const int sx = dx < kBannerEnd ? dx : dx >= w - kBannerEnd ? banner.w - (w - dx) : mid0 + (dx - kBannerEnd) % mid_w;
            const uint16_t v = banner.px[dy * stride + sx];
            if (v != art::kKey) frame[py * kLaneW + px] = v;
        }
    }
}

void BuildBar(const Img& src, uint16_t* full_px, uint16_t* empty_px, int w, int h, Img* full, Img* empty) {
    *full = ScaleBox(src, full_px, w, h);
    *empty = Img{};
    if (!full->ok() || empty_px == nullptr) return;
    memcpy(empty_px, full_px, sizeof(uint16_t) * w * h);
    // The tube's inside: between the end caps, the middle 60 % of the height.
    const int y0 = h / 5, y1 = h - h / 5;
    for (int y = y0; y < y1; y++) {
        for (int x = BarFillX0(w); x < BarFillX1(w); x++) {
            uint16_t& c = empty_px[y * w + x];
            if (c != art::kKey) c = static_cast<uint16_t>((c >> 2) & 0x39E7);
        }
    }
    empty->px = empty_px;
    empty->w = w;
    empty->h = h;
    empty->stride = w;
}

void DrawKitBar(uint16_t* frame, const Img& full, const Img& empty, int x, int y, int value, int max) {
    if (!full.ok() || !empty.ok()) return;
    const int fill = BarFillColumn(full.w, value, max);
    for (int dy = 0; dy < full.h; dy++) {
        const int py = y + dy;
        if (py < 0 || py >= kLaneH) continue;
        for (int dx = 0; dx < full.w; dx++) {
            const int px = x + dx;
            if (px < 0 || px >= kLaneW) continue;
            const uint16_t v = (dx < fill ? full : empty).px[dy * full.w + dx];
            if (v != art::kKey) frame[py * kLaneW + px] = v;
        }
    }
}

bool IconFits(const Img& icon, const controls::Rect& area) {
    return icon.ok() && icon.w <= area.w && icon.h <= area.h;
}

void DrawNineSlice(uint16_t* frame, int fw, int fh, const Img& img, int corner, int x, int y, int w, int h,
                   int crest_half) {
    if (!img.ok() || frame == nullptr || w <= 0 || h <= 0) return;
    const int c = std::clamp(corner, 1, std::min(img.w, img.h) / 2 - 1);
    const int iw = img.w - 2 * c, ih = img.h - 2 * c;  // the source's middle
    if (iw <= 0 || ih <= 0) return;
    const int stride = img.stride > 0 ? img.stride : img.w;
    // Edges repeat one plain column / row just past the corner (an ornament in
    // the middle of an edge would otherwise repeat along 640 px); the centre
    // tiles the source's middle; the crest (top-centre ornament) is drawn once.
    const int ex = c + std::min(2, iw - 1), ey = c + std::min(2, ih - 1);
    for (int dy = 0; dy < h; dy++) {
        const int py = y + dy;
        if (py < 0 || py >= fh) continue;
        const bool top = dy < c, bottom = dy >= h - c;
        const int sy_mid = c + (dy - c) % ih;
        uint16_t* out = frame + py * fw;
        for (int dx = 0; dx < w; dx++) {
            const int px = x + dx;
            if (px < 0 || px >= fw) continue;
            const bool left = dx < c, right = dx >= w - c;
            const int sx = left ? dx : right ? img.w - (w - dx) : (top || bottom) ? ex : c + (dx - c) % iw;
            const int sy = top ? dy : bottom ? img.h - (h - dy) : (left || right) ? ey : sy_mid;
            const uint16_t v = img.px[sy * stride + sx];
            if (v != art::kKey) out[px] = v;
        }
    }
    if (crest_half > 0 && crest_half * 2 < img.w && w > 2 * c + crest_half * 2) {
        const int sx0 = img.w / 2 - crest_half, dx0 = x + w / 2 - crest_half;
        for (int dy = 0; dy < c && y + dy < fh; dy++) {
            if (y + dy < 0) continue;
            for (int i = 0; i < crest_half * 2; i++) {
                const int px = dx0 + i;
                if (px < 0 || px >= fw) continue;
                const uint16_t v = img.px[dy * stride + sx0 + i];
                if (v != art::kKey) frame[(y + dy) * fw + px] = v;
            }
        }
    }
}

void ComposeHud(uint16_t* frame, const HudState& h, const LaneAssets& a) {
    auto pressed = [&](Control c) { return (h.pressed & PressedBit(c)) != 0; };
    auto icon = [&](art::UiIcon i) -> const Img& { return a.ui[static_cast<int>(i)]; };
    // PR D: a UI kit icon when it fits its area unscaled-or-larger, else the drawn one.
    auto kit_or = [&](uikit::Id id, art::UiIcon i, const controls::Rect& area) -> const Img& {
        return IconFits(a.kit[id], area) ? a.kit[id] : icon(i);
    };
    char text[24];
    // ---- top corners: zone (left, under the back sign's 12 px), level + wallet (right)
    DrawText(frame, kLaneW, kLaneH, 4, 4, h.zone_name, kWhite, 1);
    snprintf(text, sizeof(text), "LV%d", std::clamp(h.level, 1, 999));
    const int level_w = TextWidth(text, 2);
    snprintf(text, sizeof(text), "%lu CR", static_cast<unsigned long>(std::min<uint32_t>(h.wallet, 9999999u)));
    const int cr_w = TextWidth(text, 1);
    DrawText(frame, kLaneW, kLaneH, kLaneW - 4 - cr_w, 7, text, kGreen, 1);
    if (a.wallet_coin.ok()) Blit(frame, kLaneW, kLaneH, a.wallet_coin, kLaneW - 6 - cr_w - a.wallet_coin.w, 6, 1, false);
    snprintf(text, sizeof(text), "LV%d", std::clamp(h.level, 1, 999));
    DrawText(frame, kLaneW, kLaneH, kLaneW - 10 - cr_w - level_w, 3, text, kYellow, 2);
    if (h.buff) Fill(frame, kLaneW - 16 - cr_w - level_w, 6, kLaneW - 13 - cr_w - level_w, 9, kGreen);
    // ---- PR D quest tracker pill (top centre, thin; its hit box is 44 px tall)
    {
        const Rect& q = controls::kQuestSkin;
        const bool on = pressed(Control::kQuest);
        Darken(frame, q.x, q.y, q.x + q.w - 1, q.y + q.h - 1, 2);
        const uint16_t edge = on ? kWhite : h.quest_ready ? kCyan : art::Rgb(0xB8902A);
        Fill(frame, q.x, q.y, q.x + q.w - 1, q.y, edge);
        Fill(frame, q.x, q.y + q.h - 1, q.x + q.w - 1, q.y + q.h - 1, edge);
        Fill(frame, q.x, q.y, q.x, q.y + q.h - 1, edge);
        Fill(frame, q.x + q.w - 1, q.y, q.x + q.w - 1, q.y + q.h - 1, edge);
        if (h.quest_title != nullptr) {
            DrawText(frame, kLaneW, kLaneH, q.x + 4, q.y + 5, h.quest_ready ? "?" : "!", h.quest_ready ? kCyan : kYellow, 1);
            if (h.quest_ready) {
                snprintf(text, sizeof(text), "TURN IN");
            } else {
                snprintf(text, sizeof(text), "%d/%d", std::clamp(h.quest_prog, 0, 9999), std::clamp(h.quest_count, 0, 9999));
            }
            const int tw = TextWidth(text, 1);
            DrawText(frame, kLaneW, kLaneH, q.x + q.w - 4 - tw, q.y + 5, text, h.quest_ready ? kCyan : kWhite, 1);
            // Progress bar along the bottom edge (gold).
            if (!h.quest_ready && h.quest_count > 0) {
                const int bw = (q.w - 4) * std::clamp(h.quest_prog, 0, h.quest_count) / h.quest_count;
                if (bw > 0) Fill(frame, q.x + 2, q.y + q.h - 3, q.x + 1 + bw, q.y + q.h - 3, art::Rgb(0xF9A825));
            }
            char title[28];
            const int room = (q.w - 16 - tw) / 4;  // 4 px per glyph
            snprintf(title, sizeof(title), "%.*s", std::clamp(room, 0, 27), h.quest_title);
            DrawText(frame, kLaneW, kLaneH, q.x + 10, q.y + 5, title, kWhite, 1);
        } else {
            if (h.quests_new > 0) {
                snprintf(text, sizeof(text), "QUESTS  ! %d NEW", std::clamp(h.quests_new, 0, 99));
            } else {
                snprintf(text, sizeof(text), "QUESTS");
            }
            DrawText(frame, kLaneW, kLaneH, q.x + q.w / 2 - TextWidth(text, 1) / 2, q.y + 5, text,
                     h.quests_new > 0 ? kYellow : art::Rgb(0x9AA0A8), 1);
        }
    }
    // ---- D-pad
    for (int d = 1; d <= 4; d++) {
        const controls::Dir dir = static_cast<controls::Dir>(d);
        const Rect key = controls::DpadKey(dir);
        const bool on = pressed(Control::kDpad) && h.dir == dir;
        SquareSkin(frame, key, on, 0);
        static constexpr art::UiIcon kArrow[5] = {art::UiIcon::kArrowRight, art::UiIcon::kArrowLeft,
                                                  art::UiIcon::kArrowRight, art::UiIcon::kArrowUp,
                                                  art::UiIcon::kArrowDown};
        BlitFit(frame, icon(kArrow[d]), controls::InnerOf(key, false), on ? 1 : 0, false);
    }
    Fill(frame, controls::kDpadCx - 3, controls::kDpadCy - 3, controls::kDpadCx + 2, controls::kDpadCy + 2, kSkinRing);
    // ---- bars (a darkened plate keeps them readable on a bright map)
    const Rect& b = controls::kBars;
    Darken(frame, b.x - 2, b.y - 2, b.x + b.w + 1, b.y + b.h + 1, 1);
    if (a.bar_full[0].ok() && a.bar_full[1].ok() && a.bar_full[2].ok()) {
        // PR D.1: the kit's ornate HP / MP / XP tubes (pre-scaled to 92 x 10 once):
        // full columns up to the value, the darkened copy after it.
        DrawKitBar(frame, a.bar_full[0], a.bar_empty[0], b.x, b.y, h.hp, std::max(1, h.max_hp));
        DrawKitBar(frame, a.bar_full[1], a.bar_empty[1], b.x, b.y + 10, h.mp, std::max(1, h.max_mp));
        DrawKitBar(frame, a.bar_full[2], a.bar_empty[2], b.x, b.y + 20,
                   static_cast<int>(std::min<uint32_t>(h.exp, 1u << 30)),
                   static_cast<int>(std::min<uint32_t>(std::max<uint32_t>(1, h.exp_next), 1u << 30)));
    } else {
        DrawText(frame, kLaneW, kLaneH, b.x, b.y + 1, "HP", kRed, 1);
        DrawText(frame, kLaneW, kLaneH, b.x, b.y + 11, "MP", art::Rgb(0x3FA9FF), 1);
        DrawText(frame, kLaneW, kLaneH, b.x, b.y + 21, "XP", kYellow, 1);
        const int bx = b.x + 14, bw = b.w - 14;
        HudBar(frame, bx, b.y + 1, bw, h.hp, std::max(1, h.max_hp), h.hp * 4 <= h.max_hp ? art::Rgb(0xFF9F1C) : art::Rgb(0xE53935),
               art::Rgb(0xFF8A80));
        HudBar(frame, bx, b.y + 11, bw, h.mp, std::max(1, h.max_mp), art::Rgb(0x1E88E5), art::Rgb(0x82B1FF));
        HudBar(frame, bx, b.y + 21, bw, static_cast<int>(std::min<uint32_t>(h.exp, 1u << 30)),
               static_cast<int>(std::min<uint32_t>(std::max<uint32_t>(1, h.exp_next), 1u << 30)), art::Rgb(0xF9A825),
               art::Rgb(0xFFE082));
    }
    // ---- quick bar: SKILL, HP, MP, MENU (icon above, micro text below: never overlapping)
    for (int i = 0; i < controls::kSlots; i++) {
        const Control c = controls::kSlotControl[i];
        const Rect skin = controls::SlotSkin(i);
        const bool on = pressed(c);
        int cd = 0;
        bool dim = false;
        uint16_t tc = kWhite;
        art::UiIcon ic = art::UiIcon::kMenu;
        if (c == Control::kSkill) {
            cd = h.skill_cd > 0 ? h.skill_cd * 1000 / std::max(1, h.skill_cd_max) : 0;
            ic = art::UiIcon::kSkill;
            dim = h.mp < h.skill_mp;
            // D.2: recharging shows the seconds left (0.1 s), else the MP cost.
            if (h.skill_cd > 0) {
                snprintf(text, sizeof(text), "%d.%dS", std::min(h.skill_cd / 1000, 9), (h.skill_cd % 1000) / 100);
            } else {
                snprintf(text, sizeof(text), "%dMP", std::clamp(h.skill_mp, 0, 99));
            }
            tc = dim ? art::Rgb(0x5A6A8A) : art::Rgb(0x82B1FF);
        } else if (c == Control::kHpPotion || c == Control::kMpPotion) {
            const int n = c == Control::kHpPotion ? h.hp_pots : h.mp_pots;
            ic = c == Control::kHpPotion ? art::UiIcon::kPotionHp : art::UiIcon::kPotionMp;
            dim = n <= 0;
            snprintf(text, sizeof(text), "X%d", std::clamp(n, 0, 999));
            tc = dim ? art::Rgb(0x5A6A8A) : kWhite;
        } else {
            snprintf(text, sizeof(text), "MENU");
            tc = kMagenta;
        }
        SquareSkin(frame, skin, on, cd);
        const uikit::Id kid = c == Control::kHpPotion ? uikit::kBtnPotion : c == Control::kMenu ? uikit::kBtnBag : uikit::kCount;
        const Rect area = controls::SlotIconArea(skin);
        // PR D.1: the kit icon pre-scaled to this area (gears, potion, blue potion,
        // bag); PR D only used a kit icon that fit unscaled, which none did.
        const Img& kit_slot = a.hud_slot[i];
        BlitFit(frame, kit_slot.ok() ? kit_slot : kid != uikit::kCount ? kit_or(kid, ic, area) : icon(ic), area,
                on ? 1 : 0, dim);
        CenterText(frame, controls::SlotTextArea(skin), text, tc);
        if (c == Control::kMenu && h.badge) Fill(frame, skin.x + skin.w - 7, skin.y + 3, skin.x + skin.w - 4, skin.y + 6, kYellow);
    }
    // ---- action buttons (round, icon only)
    const int evade_cd = h.evade_cd > 0 ? h.evade_cd * 1000 / std::max(1, h.evade_cd_max) : 0;
    RoundSkin(frame, controls::kJumpSkin, kGlowJump, pressed(Control::kJump), 0, h.airborne && h.double_jump);
    BlitFit(frame, a.hud_act[0].ok() ? a.hud_act[0] : kit_or(uikit::kBtnJump, art::UiIcon::kJump, controls::InnerOf(controls::kJumpSkin, true)),
            controls::InnerOf(controls::kJumpSkin, true), pressed(Control::kJump) ? 1 : 0, false);
    RoundSkin(frame, controls::kEvadeSkin, kGlowEvade, pressed(Control::kEvade), evade_cd, false);
    BlitFit(frame, a.hud_act[1].ok() ? a.hud_act[1] : kit_or(uikit::kBtnEvade, art::UiIcon::kEvade, controls::InnerOf(controls::kEvadeSkin, true)),
            controls::InnerOf(controls::kEvadeSkin, true), pressed(Control::kEvade) ? 1 : 0, evade_cd > 0);
    RoundSkin(frame, controls::kAttackSkin, kGlowAttack, pressed(Control::kAttack), 0, false);
    BlitFit(frame, a.hud_act[2].ok() ? a.hud_act[2] : kit_or(uikit::kBtnSword, art::UiIcon::kSword, controls::InnerOf(controls::kAttackSkin, true)),
            controls::InnerOf(controls::kAttackSkin, true), pressed(Control::kAttack) ? 1 : 0, false);
    // PR D.1: the kit's red ribbon with a big moment (LEVEL UP, CLASS ADVANCED,
    // QUEST COMPLETE) under the quest pill for ~1.8 s.
    if (h.banner != nullptr && h.banner[0] != 0) {
        const int tw = TextWidth(h.banner, 2);
        const int bw = std::max(120, tw + 2 * kBannerEnd + 8);
        const int bx = (kLaneW - bw) / 2, by = 48;
        DrawBanner(frame, a.kit[uikit::kBanner], bx, by, bw);
        DrawText(frame, kLaneW, kLaneH, (kLaneW - tw) / 2 + 1, by + 5, h.banner, art::Rgb(0x3A0A0E), 2);
        DrawText(frame, kLaneW, kLaneH, (kLaneW - tw) / 2, by + 4, h.banner, kWhite, 2);
    }
}

}  // namespace rpg::render


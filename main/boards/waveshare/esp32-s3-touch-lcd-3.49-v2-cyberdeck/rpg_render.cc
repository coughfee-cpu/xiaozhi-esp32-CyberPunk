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

void RebuildHero(uint16_t* pool, PlayerClass cls, int job_tier, uint16_t weapon, LaneAssets& out) {
    const ClassInfo& ci = ClassOf(cls);
    const Job look = static_cast<Job>(ci.look % kJobs);
    const int tier = std::clamp(job_tier - 1, 0, kTiers - 1);  // Novice and tier 1 share the plain outfit
    int kind = -1, rarity = 0;
    const v2::ItemId w = v2::ItemFromKey(weapon);
    if (weapon != kNoItem && v2::ItemValid(w) && v2::IsWeapon(w.cls)) {
        kind = kWeaponArt[static_cast<int>(w.cls)];
        rarity = std::min(static_cast<int>(v2::RarityOfNum(w.num)), kRarities - 1);
    }
    for (int f = 0; f < art::kHeroPoses; f++) {
        uint16_t* px = pool + kHeroOff + f * 1024;
        art::DrawHeroPose(px, look, tier, static_cast<art::HeroPose>(f), kind, rarity);
        out.hero[f] = Make(px, art::kCell, art::kCell);
    }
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
    RebuildHero(pool, PlayerClass::kNovice, 0, kNoItem, out);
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

void FxList::Tick(int ms) {
    for (Fx& f : fx) {
        if (f.kind == 0) continue;
        f.age = static_cast<int16_t>(f.age + ms);
        if (f.age >= f.life) f.kind = 0;
    }
    shake_ms = std::max(0, shake_ms - ms);
}
void FxList::Clear() {
    for (Fx& f : fx) f = Fx{};
    shake_ms = 0;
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
        const Mob& m = e.mob(std::clamp(i, 0, kMaxMobs - 1));
        return std::pair<int, int>(m.x / 1000, m.y - art::kCell - 2);
    };
    Fx f;
    switch (ev.type) {
        case EventType::kHit:
        case EventType::kCrit: {
            const auto [mx, my] = mob_top(ev.b);
            const bool crit = ev.type == EventType::kCrit;
            if (RangedClass(e.cls())) {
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
            if (ev.type == EventType::kAdvance) shake_ms = std::max(shake_ms, 300);
            break;
        default:
            break;
    }
}


// ------------------------------------------------------------------ view

int CameraX(const Engine& e) {
    const int w = e.layout().width;
    const int ahead = e.facing() == Facing::kLeft ? kLaneW * 3 / 5 : kLaneW * 2 / 5;
    return std::clamp(e.player_x() - ahead, 0, std::max(0, w - kLaneW));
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

void ComposeLane(uint16_t* frame, const Engine& e, const LaneAssets& a, const FxList& fx, uint32_t tick) {
    const MapLayout& map = e.layout();
    const Zone theme = ThemeOf(e.zone());
    int cam = CameraX(e);
    if (fx.shake_ms > 0) cam += (tick & 1) ? 2 : -2;
    // ---- backdrop
    if (a.sd_map.ok()) {
        Fill(frame, 0, 0, kLaneW - 1, kLaneH - 1, kDark);
        Layer(frame, a.sd_map, cam / 2, 0);
    } else {
        if (a.sky.ok()) {
            memcpy(frame, a.sky.px, sizeof(uint16_t) * kLaneW * kLaneH);
        } else {
            Fill(frame, 0, 0, kLaneW - 1, kLaneH - 1, kDark);
        }
        Layer(frame, a.far, cam / 4, art::kFarY);
        Layer(frame, a.mid, cam / 2, art::kMidY);
    }
    art::DrawStreet(frame, kLaneW, kLaneH, theme, cam, tick);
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
        if (!img.ok()) {
            img = a.npc[kNpcRoleTable[n.role].look % kNpcKinds][(tick / 10 + i) & 1];
        } else {
            mirror = tama::MirrorFor(n.x > e.player_x(), img.faces_left);
        }
        Blit(frame, kLaneW, kLaneH, img, x, n.y - img.h + n.anim.bob_y, 1, mirror);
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
    // ---- hero
    {
        const HeroRenderDesc desc = GetHeroRenderDesc(e.player_state());
        const Anim& an = e.hero_anim();
        const bool blink = an.fade_alpha < 200 && (tick & 1);
        if (!blink) {
            const int feet_x = e.player_x() - cam + an.lunge_x + an.shake_x;
            const int feet_y = e.player_y() + an.bob_y;
            const uint16_t flash = an.hit_flash_ms > 0 ? kRed : 0;
            if (a.sd_hero.ok()) {
                const int frames = index::FramesOf(a.sd_hero.w, a.sd_hero.h);
                const Img img = FrameOf(a.sd_hero, frames > 1 ? desc.walk_frame % frames : 0);
                const bool mirror = tama::MirrorFor(desc.facing_left, img.faces_left);
                auto weapon = [&]() {
                    if (!desc.armed || !a.sd_weapon.ok()) return;
                    const int wx = feet_x + desc.weapon_anchor_x + desc.weapon_offset_x - a.sd_weapon.w / 2;
                    const int wy = feet_y - desc.weapon_anchor_y + desc.weapon_offset_y - a.sd_weapon.h / 2;
                    Blit(frame, kLaneW, kLaneH, a.sd_weapon, wx, wy, 1,
                         tama::MirrorFor(desc.facing_left, a.sd_weapon.faces_left));
                };
                if (desc.weapon_layer_behind) weapon();
                Blit(frame, kLaneW, kLaneH, img, feet_x - img.w / 2, feet_y - img.h, 1, mirror, flash);
                if (!desc.weapon_layer_behind) weapon();
            } else {
                const art::HeroPose pose = PickHeroPose(e, tick);
                const Img& img = a.hero[static_cast<int>(pose)];
                Blit(frame, kLaneW, kLaneH, img, feet_x - art::kCell / 2, feet_y - art::kCell + 1, 1, desc.facing_left,
                     flash);
            }
        }
    }
    // ---- effects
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
    // ---- zone name (top-left), the bag-full hint lives in the HUD
    DrawText(frame, kLaneW, kLaneH, 4, 4, e.zone_def().name, kWhite, 1);
}

}  // namespace rpg::render

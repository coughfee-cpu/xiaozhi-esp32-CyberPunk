#include "rpg_render.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sprite_facing.h"
#include "tama_art.h"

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

// Fixed offsets inside the pool (same order as kProceduralPixels).
constexpr int kSkyOff = 0;
constexpr int kFarOff = kSkyOff + art::kLaneW * art::kLaneH;
constexpr int kMidOff = kFarOff + art::kFarW * art::kFarH;
constexpr int kHeroOff = kMidOff + art::kMidW * art::kMidH;
constexpr int kFurnPx = tama::art::kFurnW * tama::art::kFurnH;
constexpr int kFurnOff = kHeroOff + art::kHeroPoses * 1024;
constexpr int kRestOff = kFurnOff + 4 * kFurnPx;
static_assert(tama::art::kFurnW == 32 && tama::art::kFurnH == 26, "pool size uses 32 x 26 furniture");

}  // namespace

void RebuildZone(uint16_t* pool, Zone zone, LaneAssets& out) {
    art::DrawSky(pool + kSkyOff, art::kLaneW, art::kLaneH, zone);
    art::DrawFar(pool + kFarOff, zone);
    art::DrawMid(pool + kMidOff, zone);
    out.sky = Make(pool + kSkyOff, art::kLaneW, art::kLaneH);
    out.far = Make(pool + kFarOff, art::kFarW, art::kFarH);
    out.mid = Make(pool + kMidOff, art::kMidW, art::kMidH);
}

void RebuildHero(uint16_t* pool, Job job, int tier, int weapon_kind, int rarity, LaneAssets& out) {
    for (int f = 0; f < art::kHeroPoses; f++) {
        uint16_t* px = pool + kHeroOff + f * 1024;
        art::DrawHeroPose(px, job, tier, static_cast<art::HeroPose>(f), weapon_kind, rarity);
        out.hero[f] = Make(px, art::kCell, art::kCell);
    }
}

void RebuildSafehouse(uint16_t* pool, const int8_t pieces[3], LaneAssets& out) {
    uint16_t* glow = pool + kFurnOff + 3 * kFurnPx;
    for (int s = 0; s < 3; s++) {
        out.furn[s] = Img{};
        if (pieces[s] < 0) continue;
        uint16_t* px = pool + kFurnOff + s * kFurnPx;
        tama::art::DrawFurniture(px, glow, pieces[s]);
        out.furn[s] = Make(px, tama::art::kFurnW, tama::art::kFurnH);
    }
}

art::HeroPose PickHeroPose(const Engine& e, uint32_t tick) {
    using art::HeroPose;
    if (e.hurt_anim_ms() > 0) return HeroPose::kHurt;
    if (e.dash_ms() > 0) return e.dash_ms() > kDashIframeMs / 2 ? HeroPose::kDash0 : HeroPose::kDash1;
    if (e.attack_anim_ms() > 0) return e.attack_anim_ms() > 160 ? HeroPose::kAttack0 : HeroPose::kAttack1;
    if (e.walking()) return static_cast<HeroPose>(static_cast<int>(HeroPose::kWalk0) + (tick / 3) % 4);
    return (tick / 12) & 1 ? HeroPose::kIdle1 : HeroPose::kIdle0;
}

void BuildProcedural(uint16_t* pool, Zone zone, Job job, LaneAssets& out) {
    RebuildZone(pool, zone, out);
    RebuildHero(pool, job, 0, -1, 0, out);
    const int8_t none[3] = {-1, -1, -1};
    RebuildSafehouse(pool, none, out);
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
    for (int i = 0; i < 2; i++) {
        px = p.Take(art::kCrateW * art::kCrateH);
        art::DrawCrate(px, i == 1);
        out.crate[i] = Make(px, art::kCrateW, art::kCrateH);
        px = p.Take(art::kNodeW * art::kNodeH);
        art::DrawNode(px, i == 1);
        out.node[i] = Make(px, art::kNodeW, art::kNodeH);
        px = p.Take(art::kNodeW * art::kNodeH);
        art::DrawHerbNode(px, i == 1);
        out.herb[i] = Make(px, art::kNodeW, art::kNodeH);
    }
    for (int i = 0; i < 4; i++) {
        px = p.Take(art::kBirdW * art::kBirdH);
        art::DrawBird(px, i);
        out.bird[i] = Make(px, art::kBirdW, art::kBirdH);
    }
    px = p.Take(art::kDoorW * art::kDoorH);
    art::DrawDoor(px);
    out.door = Make(px, art::kDoorW, art::kDoorH);
    px = p.Take(art::kStallW * art::kStallH);
    art::DrawStall(px);
    out.stall = Make(px, art::kStallW, art::kStallH);
    px = p.Take(art::kExitW * art::kExitH);
    art::DrawExitSign(px);
    out.exit = Make(px, art::kExitW, art::kExitH);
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

// ------------------------------------------------------------------ fx

void FxList::Clear() {
    for (Fx& f : fx) f.kind = 0;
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
    auto foe_top = [&](int slot) {
        const Actor& a = e.thing(slot);
        const int scale = a.thing == Thing::kEnemy ? kFoeTable[a.sub].scale : kCharScale;
        return kFeetY - art::kCell * scale - 2;
    };
    Fx f;
    switch (ev.type) {
        case EventType::kHit:
        case EventType::kCrit:
        case EventType::kCounter:
            if (ev.b < 0 || ev.b >= kMaxThings) return;
            if (ev.type != EventType::kCounter && RangedJob(e.job()) && e.attack_anim_ms() > 0) {
                Fx s;  // the shot flies from the player to the target
                s.kind = 5;
                s.x = static_cast<int16_t>(e.player_x() + (e.facing_left() ? -20 : 20));
                s.value = e.thing(ev.b).x;
                s.y = static_cast<int16_t>(kFeetY - 38);
                s.life = 140;
                Add(s);
            }
            f.kind = 1;
            f.x = e.thing(ev.b).x;
            f.y = static_cast<int16_t>(foe_top(ev.b));
            f.value = ev.a;
            f.life = 700;
            f.color = ev.type == EventType::kHit ? kWhite : ev.type == EventType::kCrit ? kYellow : kCyan;
            Add(f);
            if (ev.type != EventType::kHit) {
                Fx b;
                b.kind = ev.type == EventType::kCounter ? 2 : 3;  // blue counter, orange crit
                b.x = e.thing(ev.b).x;
                b.y = static_cast<int16_t>(kFeetY - 40);
                b.life = 4 * 90;
                Add(b);
                if (ev.type == EventType::kCounter) {
                    Fx w;
                    w.kind = 4;
                    w.word = "COUNTER!";
                    w.color = kCyan;
                    w.x = e.thing(ev.b).x;
                    w.y = static_cast<int16_t>(foe_top(ev.b) - 12);
                    w.life = 900;
                    Add(w);
                    shake_ms = 180;
                }
            }
            break;
        case EventType::kHurt:
            f.kind = 1;
            f.x = static_cast<int16_t>(e.player_x());
            f.y = static_cast<int16_t>(kFeetY - 70);
            f.value = ev.a;
            f.life = 700;
            f.color = kRed;
            Add(f);
            shake_ms = std::max(shake_ms, 120);
            break;
        case EventType::kDodge:
            f.kind = 4;
            f.word = "DODGE";
            f.color = kCyan;
            f.x = static_cast<int16_t>(e.player_x());
            f.y = static_cast<int16_t>(kFeetY - 78);
            f.life = 700;
            Add(f);
            break;
        case EventType::kHeal:
            if (ev.a <= 0) return;
            f.kind = 1;
            f.x = static_cast<int16_t>(e.player_x());
            f.y = static_cast<int16_t>(kFeetY - 70);
            f.value = ev.a;
            f.life = 800;
            f.color = kGreen;
            Add(f);
            break;
        case EventType::kLevelUp:
            f.kind = 4;
            f.word = "LEVEL UP!";
            f.color = kYellow;
            f.x = static_cast<int16_t>(e.player_x());
            f.y = static_cast<int16_t>(kFeetY - 86);
            f.life = 1400;
            Add(f);
            break;
        case EventType::kBoss:
            shake_ms = 400;
            break;
        case EventType::kDefeat:
        case EventType::kZone:
            Clear();
            break;
        default:
            break;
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

// ------------------------------------------------------------------ weather

void WeatherOverlay(uint16_t* frame, Weather w, uint32_t tick) {
    switch (w) {
        case Weather::kNeonRain: {
            static constexpr uint16_t kRain[2] = {art::Rgb(0x5AA8FF), art::Rgb(0xC040FF)};
            for (int i = 0; i < 48; i++) {
                const int x0 = static_cast<int>((i * 37u + tick * 5u) % (kLaneW + 40)) - 20;
                const int y0 = static_cast<int>((i * 53u + tick * 9u) % kLaneH);
                for (int k = 0; k < 4; k++) {
                    const int x = x0 - k, y = y0 + 2 * k;
                    if (x >= 0 && x < kLaneW && y >= 0 && y < kLaneH) frame[y * kLaneW + x] = kRain[i & 1];
                }
            }
            break;
        }
        case Weather::kAcidSmog: {
            // Dithered green haze over the skyline (a checker of 50 % blends).
            const uint16_t haze = art::Rgb(0x6A8A2A);
            for (int y = 0; y < art::kStreetY; y++) {
                uint16_t* row = frame + y * kLaneW;
                for (int x = (y + static_cast<int>(tick / 6)) & 1; x < kLaneW; x += 2) {
                    row[x] = static_cast<uint16_t>(((row[x] & 0xF7DE) >> 1) + ((haze & 0xF7DE) >> 1));
                }
            }
            break;
        }
        case Weather::kDataStorm: {
            // Glitch bars (rows shifted + tinted), and a flash every ~5 s.
            for (int b = 0; b < 3; b++) {
                const uint32_t h = (tick / 3 + b * 977u) * 2654435761u;
                const int y = static_cast<int>(h % kLaneH);
                uint16_t* row = frame + y * kLaneW;
                memmove(row + 4, row, (kLaneW - 4) * 2);
                for (int x = 0; x < kLaneW; x += 3) row[x] = kMagenta;
            }
            if (tick % 125 < 2) {
                for (int y = 0; y < art::kFarY + 10; y++)
                    for (int x = 0; x < kLaneW; x++) frame[y * kLaneW + x] |= 0x8410;
            }
            break;
        }
        default:
            break;
    }
}

// ------------------------------------------------------------------ lane

int CameraX(const Engine& e) {
    const int len = e.lane_length();
    return std::clamp(e.player_x() - kLaneW * 2 / 5, 0, std::max(0, len - kLaneW));
}

void ComposeLane(uint16_t* frame, const Engine& e, const LaneAssets& a, const FxList& fx, uint32_t tick) {
    int cam = CameraX(e);
    if (fx.shake_ms > 0) cam += ((tick & 1) ? 2 : -2);
    // Backdrop and parallax.
    if (a.sky.ok()) {
        for (int y = 0; y < kLaneH; y++) memcpy(frame + y * kLaneW, a.sky.px + y * a.sky.stride, kLaneW * 2);
    } else {
        Fill(frame, 0, 0, kLaneW - 1, kLaneH - 1, kDark);
    }
    Layer(frame, a.far, cam / 4, art::kFarY);
    Layer(frame, a.mid, cam / 2, art::kMidY);
    art::DrawStreet(frame, kLaneW, kLaneH, e.zone(), cam, tick);

    const int px = e.player_x();
    const bool step = (tick / 2) & 1;
    // Things (props and NPCs first, enemies above them).
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < e.things(); i++) {
            const Actor& t = e.thing(i);
            if (t.thing == Thing::kNone || (pass == 0) == (t.thing == Thing::kEnemy)) continue;
            const int sx = t.x - cam;
            if (sx < -100 || sx > kLaneW + 100) continue;
            switch (t.thing) {
                case Thing::kKiosk:
                    Blit(frame, kLaneW, kLaneH, a.kiosk, sx - art::kKioskW, kFeetY - 2 * art::kKioskH + 1, 2, false);
                    break;
                case Thing::kCrate:
                    Blit(frame, kLaneW, kLaneH, a.crate[t.state ? 1 : 0], sx - art::kCrateW, kFeetY - 2 * art::kCrateH + 1, 2,
                         false);
                    break;
                case Thing::kNode:
                    Blit(frame, kLaneW, kLaneH, (t.sub == kNodeHerb ? a.herb : a.node)[t.state ? 1 : 0], sx - art::kNodeW,
                         kFeetY - 2 * art::kNodeH + 1, 2, false);
                    break;
                case Thing::kExit:
                    Blit(frame, kLaneW, kLaneH, a.exit, sx - art::kExitW / 2, kFeetY - art::kExitH * 2 + 1, 2, false);
                    break;
                case Thing::kBird: {
                    int f = ((tick / 4) + i) & 1;
                    const int sc = a.bird[0].w > 16 ? 1 : 2;  // SD birds are 32 x 32 cells
                    int by = kFeetY - sc * a.bird[0].h + 1, bx = sx - sc * a.bird[0].w / 2;
                    if (t.flags & kFlagFled) {
                        f = 2 + ((tick / 2) & 1);
                        by -= t.timer / 12;
                        bx += t.timer / 10;
                    }
                    if (by > -40) Blit(frame, kLaneW, kLaneH, a.bird[f], bx, by, sc, false);
                    if (t.sub == kBirdCourier && by > -40) {  // the parcel, blinking until tapped
                        Fill(frame, bx + 4, by + sc * a.bird[0].h - 4, bx + 9, by + sc * a.bird[0].h + 1,
                             (tick & 4) ? kYellow : art::Rgb(0xFF9F1C));
                        if (!(t.flags & kFlagFled) && (tick & 8)) DrawText(frame, kLaneW, kLaneH, bx + 2, by - 9, "!", kYellow, 1);
                    }
                    break;
                }
                case Thing::kNpc: {
                    const Npc n = static_cast<Npc>(t.sub);
                    if (n == Npc::kSafeRoom) {
                        // Safehouse spots: the back piece behind the door line (dimmed), then left / right.
                        constexpr int kSpotDx[3] = {-68, 62, 130};
                        const int fh = 2 * tama::art::kFurnH;
                        if (a.furn[1].ok()) {
                            Blit(frame, kLaneW, kLaneH, a.furn[1], sx + kSpotDx[1] - tama::art::kFurnW, kFeetY - fh - 5, 2, false);
                        }
                        Blit(frame, kLaneW, kLaneH, a.door, sx - art::kDoorW, kFeetY - 2 * art::kDoorH + 1, 2, false);
                        for (int s : {0, 2}) {
                            if (a.furn[s].ok()) {
                                Blit(frame, kLaneW, kLaneH, a.furn[s], sx + kSpotDx[s] - tama::art::kFurnW, kFeetY - fh + 1, 2,
                                     false);
                            }
                        }
                        break;
                    }
                    if (n == Npc::kRamenStall) {
                        Blit(frame, kLaneW, kLaneH, a.stall, sx - art::kStallW - 10, kFeetY - 2 * art::kStallH + 1, 2,
                             false);
                    }
                    const Img& img = a.npc[t.sub][((tick / 6) + i) % 4 == 0 ? 1 : 0];
                    const bool want_left = px < t.x;  // they turn to the player
                    Blit(frame, kLaneW, kLaneH, img, sx - art::kCell, kFeetY - art::kCell * kCharScale + 1, kCharScale,
                         tama::MirrorFor(want_left, img.faces_left));
                    break;
                }
                case Thing::kEnemy: {
                    const FoeInfo& f = kFoeTable[t.sub];
                    const FoeState st = static_cast<FoeState>(t.state);
                    const int scale = f.scale;
                    const bool tele = st == FoeState::kTelegraph;
                    const Img& img = a.foe[t.sub][tele ? 2 : (step ? 1 : 0)];
                    int ox = sx - 16 * scale;
                    if (st == FoeState::kMarch) ox += ((tick & 2) ? 1 : 0);
                    if (tele) ox += (tick & 1) ? 1 : -1;  // shiver while charging
                    uint16_t flash = 0;
                    if (t.hit_ms > 0) flash = kWhite;
                    if (st == FoeState::kDead) {
                        if ((t.timer / 60) & 1) break;  // blink out
                        flash = art::Rgb(0x5A6A8A);
                    }
                    const bool want_left = px < t.x;
                    Blit(frame, kLaneW, kLaneH, img, ox, kFeetY - art::kCell * scale + 1, scale,
                         tama::MirrorFor(want_left, img.faces_left), flash);
                    if (st == FoeState::kDead) break;
                    const int top = kFeetY - art::kCell * scale - 6;
                    Bar(frame, sx - 14, top, 28, t.hp, t.max_hp, (t.flags & kFlagElite) ? kMagenta : kRed);
                    if (t.flags & kFlagElite) DrawText(frame, kLaneW, kLaneH, sx + 16, top - 2, (t.flags & kFlagBoss) ? "B" : "E",
                                                      kMagenta, 1);
                    if (tele) {
                        // The 1.2 s warning: a red "!" and a bar that empties as the strike nears.
                        if ((tick & 2) == 0) DrawText(frame, kLaneW, kLaneH, sx - 3, top - 18, "!", kRed, 3);
                        Bar(frame, sx - 14, top - 4, 28, t.timer, kTelegraphMs, kYellow);
                    }
                    if (t.stun_ms > 0) DrawText(frame, kLaneW, kLaneH, sx - 6, top - 10, "ZZ", kCyan, 1);
                    break;
                }
                default:
                    break;
            }
        }
    }
    // Player.
    {
        const int sx = px - cam;
        const art::HeroPose pose = PickHeroPose(e, tick);
        const Img& img = a.hero[static_cast<int>(pose)];
        const int ox = sx - art::kCell;
        const bool mirror = tama::MirrorFor(e.facing_left(), img.faces_left);
        const int fy = kFeetY - art::kCell * kCharScale + 1;
        if (e.dash_ms() > 0) {  // after-images trailing the dash
            const int back = e.facing_left() ? 1 : -1;
            Blit(frame, kLaneW, kLaneH, img, ox + back * 26, fy, kCharScale, mirror, art::Rgb(0x0A3A4A));
            Blit(frame, kLaneW, kLaneH, img, ox + back * 13, fy, kCharScale, mirror, art::Rgb(0x0E6A80));
        }
        const uint16_t flash = e.hurt_anim_ms() > 200 && (tick & 1) ? kWhite : 0;
        Blit(frame, kLaneW, kLaneH, img, ox, fy, kCharScale, mirror, flash);
        if (e.turret_ms() > 0) {  // Techie turret hovering behind
            const int tx = sx + (e.facing_left() ? 26 : -34);
            Fill(frame, tx, kFeetY - 58, tx + 7, kFeetY - 53, art::Rgb(0x5A6A80));
            Fill(frame, tx + (e.facing_left() ? -3 : 8), kFeetY - 56, tx + (e.facing_left() ? -1 : 10), kFeetY - 55,
                 (tick & 2) ? kYellow : kRed);
        }
    }
    // Effects.
    for (const Fx& f : fx.fx) {
        if (f.kind == 0) continue;
        const int sx = f.x - cam;
        const int rise = f.age / 40;
        if (f.kind == 1) {
            char buf[8];
            snprintf(buf, sizeof(buf), "%d", f.value);
            const int scale = f.color == kYellow || f.color == kCyan ? 2 : 1;
            DrawText(frame, kLaneW, kLaneH, sx - TextWidth(buf, scale) / 2, f.y - rise, buf, f.color, scale);
        } else if (f.kind == 2 || f.kind == 3) {
            const int fr = std::min(art::kFxFrames - 1, f.age / 90);
            const Img& img = f.kind == 2 ? a.fx_blue[fr] : a.fx_org[fr];
            Blit(frame, kLaneW, kLaneH, img, sx - art::kFxCell, f.y - art::kFxCell, 2, false);
        } else if (f.kind == 5) {
            const int x = f.x + (f.value - f.x) * f.age / std::max<int>(1, f.life) - cam;
            const Img& img = a.proj[static_cast<int>(e.job()) % 4];
            // Point where it flies (sprite_facing.h): SD proj art faces left
            // unless index.txt says right; the procedural shot faces right.
            Blit(frame, kLaneW, kLaneH, img, x - img.w / 2, f.y - img.h / 2, 1,
                 tama::ProjectileFlip(img.faces_left, f.value - f.x));
        } else if (f.kind == 4 && f.word != nullptr) {
            DrawText(frame, kLaneW, kLaneH, sx - TextWidth(f.word, 1) / 2, f.y - rise / 2, f.word, f.color, 1);
        }
    }
    WeatherOverlay(frame, e.weather(), tick);
    // World status: weather, a live event, the rest buff (top right, under the log line).
    {
        static constexpr const char* kTag[kWeathers] = {"", "RAIN", "SMOG", "STORM"};
        static constexpr uint32_t kTagColor[kWeathers] = {0, 0x5AA8FF, 0x9AFF3A, 0xFF2E97};
        const int w = static_cast<int>(e.weather());
        int y = 16;
        if (w > 0) {
            DrawText(frame, kLaneW, kLaneH, kLaneW - 6 - TextWidth(kTag[w], 1), y, kTag[w], art::Rgb(kTagColor[w]), 1);
            y += 8;
        }
        char buf[24];
        if (e.active_event() == WorldEvent::kMerchantSale || e.active_event() == WorldEvent::kFestival) {
            snprintf(buf, sizeof(buf), "%s %d", e.active_event() == WorldEvent::kMerchantSale ? "SALE" : "FEST",
                     e.event_ms_left() / 1000);
            DrawText(frame, kLaneW, kLaneH, kLaneW - 6 - TextWidth(buf, 1), y, buf, kYellow, 1);
            y += 8;
        }
        if (e.rest_buff_ms() > 0) {
            snprintf(buf, sizeof(buf), "REST %d", e.rest_buff_ms() / 1000);
            DrawText(frame, kLaneW, kLaneH, kLaneW - 6 - TextWidth(buf, 1), y, buf, kGreen, 1);
        }
    }
    // Edge hints for walking (faint arrows inside the tap zones).
    if (px > kLaneMargin + 4) DrawText(frame, kLaneW, kLaneH, 6, kFeetY - 40, "<", art::Rgb(0x5A6A8A), 2);
    if (px < e.lane_length() - kLaneMargin - 4)
        DrawText(frame, kLaneW, kLaneH, kLaneW - 12, kFeetY - 40, ">", art::Rgb(0x5A6A8A), 2);
}

}  // namespace rpg::render

#ifndef CYBERDECK_RPG_RENDER_H
#define CYBERDECK_RPG_RENDER_H

#include <cstdint>

#include "rpg_art.h"
#include "rpg_controls.h"
#include "rpg_engine.h"
#include "rpg_ui_kit.h"

// [ RPG ] v2 view compositor (PR C). Pure C++: the page calls it on its LVGL
// timer with PSRAM buffers, the host tests call the very same code.
//
// Frame-loop rules (audit, CLAUDE.md rule 58):
// - no file I/O and no heap allocation here: every pixel comes from the
//   caller's PSRAM pool / frame, RpgCache's bounded sprites (fetched again
//   under RpgCache::Hold() for each compose, never kept across frames), or
//   the page's own WeaponSwing buffer;
// - a 640 x 150 SD map is copied opaque (no lane clear first, no colour key);
// - caps: 6 mobs (kMaxMobs), 8 ground drops (the oldest lying one replaced),
//   12 popups / FX (FxList::kMax), 16 particles (ParticleList::kMax, the
//   oldest replaced);
// - no per-pixel rotation: the weapon's 4 swing angles are built once per
//   equip (WeaponSwing), then blitted with a flip and whole-pixel offsets.
namespace rpg::render {

struct Img {
    const uint16_t* px = nullptr;
    int w = 0, h = 0, stride = 0;  // stride in pixels (strips hold several frames)
    bool faces_left = false;       // sprite_facing.h: the blit mirrors with MirrorFor
    bool ok() const { return px != nullptr && w > 0 && h > 0; }
};
// Frame n of a horizontal strip of square frames (h x h); a single frame as is.
Img FrameOf(const Img& strip, int n);

// ---- map transition ---------------------------------------------------------
// What the backdrop shows while a zone's SD map streams in (~70-130 ms): dark,
// never the procedural backdrop for a moment (that was the flash). After
// kHoldMaxMs with no map the procedural backdrop shows; a map that arrives
// after a dark hold fades in over kFadeInMs.
enum class Backdrop : uint8_t { kProcedural = 0, kSd, kDark };
struct MapFade {
    static constexpr int kHoldMaxMs = 300;
    // PR #72: the map file exists on the card (index.txt / maps/<zone>.bin
    // opened) and is still streaming in: stay dark until it arrives, never the
    // procedural backdrop for a moment. Only a safety cap for a stalled card.
    static constexpr int kHoldFoundMaxMs = 1500;
    static constexpr int kFadeInMs = 120;
    int zone = -1;
    int since_change = 0;
    int since_sd = -1;  // ms since the SD map first showed, -1 not yet
    bool was_dark = false;
    void Begin(int z) {
        if (z == zone) return;
        zone = z;
        since_change = 0;
        since_sd = -1;
        was_dark = false;
    }
    void Advance(int ms) {
        if (ms < 0) ms = 0;
        since_change = since_change + ms > 60000 ? 60000 : since_change + ms;
        if (since_sd >= 0) since_sd = since_sd + ms > 60000 ? 60000 : since_sd + ms;
    }
    // sd_found: the file is on the card and being read (RpgCache::MapFound).
    Backdrop Pick(bool sd_ready, bool sd_missing, bool sd_found = false) {
        if (sd_ready) {
            if (since_sd < 0) since_sd = 0;
            return Backdrop::kSd;
        }
        if (sd_missing || since_change >= (sd_found ? kHoldFoundMaxMs : kHoldMaxMs)) return Backdrop::kProcedural;
        was_dark = true;
        return Backdrop::kDark;
    }
    // 0 none, 1 half, 2 quarter brightness (only after a dark hold).
    int Dim() const {
        if (!was_dark || since_sd < 0 || since_sd >= kFadeInMs) return 0;
        return since_sd < kFadeInMs / 2 ? 2 : 1;
    }
};

// ---- weapon swing -----------------------------------------------------------
// The equipped weapon icon (<= 24 x 24, pointing up-right like the item art)
// turned to 4 fixed angles once per equip: 4 x 24 x 24 RGB565 = 4,608 bytes in
// a buffer the page owns (never cache memory). GetHeroRenderDesc's
// weapon_swing_deg picks the nearest angle.
constexpr int kSwingFrames = 4;
constexpr int kSwingCell = art::kWeaponIcon;
constexpr int kSwingDeg[kSwingFrames] = {-45, 0, 45, 90};
constexpr int kSwingPixels = kSwingFrames * kSwingCell * kSwingCell;
static_assert(kSwingPixels * 2 == 4608, "4 swing angles = 4.6 KB per weapon");
constexpr int SwingFrameOf(int deg) {
    int best = 0, best_d = 1 << 20;
    for (int i = 0; i < kSwingFrames; i++) {
        const int d = deg > kSwingDeg[i] ? deg - kSwingDeg[i] : kSwingDeg[i] - deg;
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}
enum : uint8_t { kSwingNone = 0, kSwingProcedural = 1, kSwingSd = 2 };
struct SwingKey {
    uint16_t item = kNoItem;
    uint8_t source = kSwingNone;
    uint8_t w = 0, h = 0;
    bool operator==(const SwingKey& o) const { return item == o.item && source == o.source && w == o.w && h == o.h; }
    bool operator!=(const SwingKey& o) const { return !(*this == o); }
};
class WeaponSwing {
public:
    void Attach(uint16_t* buf) { buf_ = buf; }
    bool Needs(const SwingKey& k) const { return k != key_; }
    // Copies `src` (read under RpgCache::Hold() when it is SD art) into the
    // 4 frames; only the centre 24 x 24 of a bigger source is used.
    void Build(const Img& src, const SwingKey& k);
    void Clear() { key_ = SwingKey{}; }  // unarmed: Frame() is empty at once
    Img Frame(int i) const;
    const SwingKey& key() const { return key_; }
    int builds() const { return builds_; }

private:
    uint16_t* buf_ = nullptr;
    SwingKey key_;
    int builds_ = 0;
};

// Where the swing frame goes (pure: tests check anchors, layers, mirroring).
struct WeaponPlacement {
    bool visible = false;  // armed (a weapon path): false hides it the same frame
    int frame = 0;         // kSwingDeg index
    bool mirror = false;   // facing left
    bool behind = false;   // drawn before the hero
    int x = 0, y = 0;      // top-left of the 24 x 24 frame, view px
};
// PR #72: the icon's grip (handle end) in the un-rotated frame, px from the
// cell centre: up-right art holds at its bottom-left. Each swing frame turns
// it with the art, so the handle, not the icon's middle, sits in the hand.
constexpr int kGripX = -7, kGripY = 7;
// `hero_h` = the drawn hero's height: anchors are authored for the 32 px
// procedural hero and scale with a taller SD hero (48 px: hands at hip height).
WeaponPlacement PlaceWeapon(const HeroRenderDesc& d, int feet_x, int feet_y, int hero_h = art::kCell);
// The grip of swing frame `f` after rotation (px from the cell centre).
void GripOf(int f, int* gx, int* gy);
// PR #72: the front hand of an 8-frame hero strip (index::HeroFrameFor
// order, 48 px frames, facing right, px from the bottom-centre), measured on
// the weaponless strips: idle / walk at the hip, wind-up raised, strike
// thrust forward, hurt pulled back. Strips with real frames hold the weapon
// there instead of the class anchor, so it moves with the arm.
constexpr int kStripHandFrames = 8;
constexpr int8_t kStripHand[kStripHandFrames][2] = {{8, -20}, {9, -20}, {7, -19}, {7, -20},
                                                    {7, -21}, {13, -27}, {18, -28}, {9, -25}};
// Placement from a hand point already in view orientation (x mirrored for
// facing left, y up negative), relative to the feet.
WeaponPlacement PlaceWeaponAtHand(const HeroRenderDesc& d, int feet_x, int feet_y, int hand_x, int hand_y);
// The hand for strip frame `f` of a hero drawn `hero_h` px tall, facing as d.
void StripHand(const HeroRenderDesc& d, int f, int hero_h, int* hx, int* hy);

// ---- assets -----------------------------------------------------------------
struct LaneAssets {
    // Procedural (always present once BuildProcedural ran).
    Img sky, far, mid;               // backdrop, 1/4 and 1/2 speed layers
    Img hero[art::kHeroPoses];       // rpg_hero_art.h HeroPose order, empty hands
    Img npc[kNpcKinds][2];           // idle / step
    Img foe[kFoeKinds][3];           // frame 0, frame 1, attack
    Img kiosk;                       // portals
    Img fx_blue[art::kFxFrames], fx_org[art::kFxFrames];
    Img proj[4];                     // ranged classes' shots
    Img ui[art::kUiIcons];           // control skins' icons
    Img proc_weapon;                 // the equipped weapon's procedural icon (RebuildWeapon)
    // Optional SD art (RPGS v1 from RpgCache, valid only for this compose).
    Img sd_map;                      // maps/<zone>.bin 640 x 150, opaque
    Img sd_hero;                     // hero strip (frame 0 idle, 1.. walk)
    Img sd_weapon;                   // the equipped weapon icon (the swing source)
    Img sd_mob[kMobsPerRegion];      // this region's mob strips
    Img sd_npc[kNpcRoles];
    bool npc_wait[kNpcRoles] = {};   // PR #74: SD art still loading: draw nothing (no built-in flash)
    // Set by the page each compose.
    Img swing[kSwingFrames];         // WeaponSwing frames (empty: unarmed)
    // PR D: the optional UI kit (RpgCache::Ui, immutable once loaded; empty
    // entries fall back to the drawn markers / icons).
    Img kit[uikit::kCount];
    // PR D.1: kit pieces pre-scaled once (page-owned PSRAM, BuildHudKit): the
    // quick-bar icons (SKILL gears, HP potion, MP potion in blue, MENU bag),
    // the round buttons' icons (JUMP, EVADE, ATTACK) and the three bars at the
    // HUD's 92 x 10 (full + empty copies). Empty = the drawn HUD, as before.
    Img hud_slot[controls::kSlots];
    Img hud_act[3];
    Img bar_full[3], bar_empty[3];
    Img wallet_coin;                 // ic_coin at 8 x 8 beside the wallet
    Backdrop backdrop = Backdrop::kProcedural;
    int dim = 0;                     // MapFade::Dim()
};

// Procedural art for the fixed LaneAssets slots, in one caller-owned pool of
// kProceduralPixels RGB565 pixels (PSRAM on the device).
constexpr int kProceduralPixels = art::kLaneW * art::kLaneH + art::kFarW * art::kFarH + art::kMidW * art::kMidH +
                                  art::kHeroPoses * 1024 + kNpcKinds * 2 * 1024 + kFoeKinds * 3 * 1024 +
                                  art::kKioskW * art::kKioskH + 2 * art::kFxFrames * 1024 +
                                  4 * art::kProjectile * art::kProjectile + art::kUiIcons * art::kUiIcon * art::kUiIcon +
                                  art::kWeaponIcon * art::kWeaponIcon;
// Theme (Phase 4 palette set) of a v2 zone: hub Neon Alley, regions by climate.
Zone ThemeOf(int zone);
void BuildProcedural(uint16_t* pool, int zone, LaneAssets& out);
void RebuildZone(uint16_t* pool, int zone, LaneAssets& out);
// Hero poses for a class / job_tier with empty hands (the weapon is the overlay).
void RebuildHero(uint16_t* pool, PlayerClass cls, int job_tier, LaneAssets& out);
// The equipped weapon's procedural icon (the swing source without SD art);
// kNoItem / a consumable clears it.
void RebuildWeapon(uint16_t* pool, uint16_t weapon, LaneAssets& out);
constexpr bool RangedClass(PlayerClass c) { return ClassOf(c).ranged; }
// Pose shown this frame (pure: tests check the choice). `tick` = page ticks.
art::HeroPose PickHeroPose(const Engine& e, uint32_t tick);
// Audit fix: an SD hero without attack frames (< 6 in its strip) leans back on
// the wind-up and steps 3 px in on the strike, so the body moves with the swing.
struct HeroNudge {
    int dx = 0, dy = 0;
};
HeroNudge HeroNudgeFor(int frames, const HeroRenderDesc& d);

// ---- effects ----------------------------------------------------------------
// Particles: sparks, dust, swishes. Integer physics in 1/16 px, aged on page
// time; a full list replaces its oldest particle.
struct Particle {
    int32_t x = 0, y = 0;    // world, 1/16 px
    int16_t vx = 0, vy = 0;  // 1/16 px per 10 ms
    int16_t age = 0, life = 0;
    uint16_t color = 0;
    uint8_t size = 1;
    bool on = false;
    uint32_t serial = 0;     // emission order: a full list drops the lowest
};
struct ParticleList {
    static constexpr int kMax = 16;
    static constexpr int kGravity = 3;  // 1/16 px per 10 ms, per 10 ms
    Particle p[kMax];
    uint32_t seed = 0x2545F491u;
    uint32_t next_serial = 1;
    void Emit(int x, int y, int vx, int vy, int life, uint16_t color, int size);
    void Burst(int x, int y, int n, uint16_t color, int speed, int life);
    void Tick(int ms);
    void Clear();
    int Live() const;
    int Rand(int lo, int hi);
};

// Popups (damage numbers, bursts, words, shots) + particles. Fed with the
// engine's events; ages on page time. Never changes game state. x / y are
// world coordinates.
struct Fx {
    uint8_t kind = 0;   // 0 free, 1 number, 2 burst blue, 3 burst orange, 4 word, 5 shot, 6 muzzle flash (PR #73)
    int16_t x = 0, y = 0;
    int16_t age = 0, life = 0;
    int16_t value = 0;  // number / shot target x
    uint16_t color = 0;
    const char* word = nullptr;
};
struct FxList {
    static constexpr int kMax = 12;
    Fx fx[kMax];
    ParticleList parts;
    int shake_ms = 0;   // screen shake after a crit / advancement
    void OnEvent(const Event& ev, const Engine& e);
    void Tick(int ms);
    void Clear();
    int Live() const;
    // PR #54: an effect, a particle or a screen shake is still playing.
    bool Busy() const { return shake_ms > 0 || Live() > 0 || parts.Live() > 0; }
private:
    void Add(const Fx& f);
};

// Camera left edge (more room ahead of the player), clamped to the map.
int CameraX(const Engine& e);
// World x of a tap at view x.
inline int WorldX(const Engine& e, int view_x) { return CameraX(e) + view_x; }

// The world: backdrop (a.backdrop), platforms, portals, NPCs, mobs, drops,
// hero + weapon overlay, effects. `tick` animates idle frames / signs.
void ComposeLane(uint16_t* frame, const Engine& e, const LaneAssets& a, const FxList& fx, uint32_t tick);

// ---- HUD / controls -----------------------------------------------------------
struct HudState {
    const char* zone_name = "";
    int level = 1;
    int hp = 0, max_hp = 1, mp = 0, max_mp = 1;
    uint32_t exp = 0, exp_next = 1;
    uint32_t wallet = 0;
    bool buff = false;        // pet-care buff
    bool badge = false;       // AP to spend / advancement ready (MENU dot)
    int skill_cd = 0, skill_cd_max = 1, skill_mp = 0;
    int evade_cd = 0, evade_cd_max = 1;
    int hp_pots = 0, mp_pots = 0;
    bool airborne = false, double_jump = false;  // JUMP glows while a double jump is left
    uint16_t pressed = 0;     // bit per controls::Control
    controls::Dir dir = controls::Dir::kNone;
    // PR D: the quest tracker pill (top centre). quest_title nullptr: no
    // tracked quest; the pill then reads QUESTS with the count of new ones.
    const char* quest_title = nullptr;
    int quest_prog = 0, quest_count = 0;
    bool quest_ready = false;
    int quests_new = 0;       // available (!) quests for this character
    int skill_mp_left = 0;    // unused by the HUD (kept for diagnostics)
    const char* banner = nullptr;  // PR D.1: kit ribbon with this text (top centre), nullptr = none
};
constexpr uint16_t PressedBit(controls::Control c) { return static_cast<uint16_t>(1u << static_cast<int>(c)); }
// D-pad, bars, quick bar, action buttons, top corners. Every icon goes
// through controls::FitIcon inside its skin (integer scale or centred clip).
void ComposeHud(uint16_t* frame, const HudState& h, const LaneAssets& a);

// PR D: a 9-slice frame (corners kept, plain edges, centre tiled, the top
// ornament `crest_half` px either side of the middle drawn once) into `frame`,
// clipped to it; used for the drawer window from the UI kit.
void DrawNineSlice(uint16_t* frame, int fw, int fh, const Img& img, int corner, int x, int y, int w, int h,
                   int crest_half = 0);
// PR D: true if `icon` fits `area` at scale >= 1 (no clipping): kit icons are
// used only then, else the drawn icon.
bool IconFits(const Img& icon, const controls::Rect& area);

// ---- PR D.1: UI kit drawing (pure; the drawer canvas and the HUD) -----------
// Box-filter (area average) `src` into `dst` at dw x dh: every output pixel
// averages the source pixels it covers; it is drawn (not kKey) when at least
// half of them are. Crisp for integer ratios, clean for the rest (no nearest-
// neighbour dropouts). Returns the image over `dst` (caller-owned, dw * dh).
Img ScaleBox(const Img& src, uint16_t* dst, int dw, int dh);
// The largest dw x dh with src's aspect inside max_w x max_h (>= 1 px).
void FitSize(int sw, int sh, int max_w, int max_h, int* dw, int* dh);
// Swap red and blue of every drawn pixel in place (the kit's red potion as the
// MP potion): same shading, no second sheet needed.
void SwapRedBlue(uint16_t* px, int count);
// Colour-keyed blit centred in a rect (no scaling), clipped to the frame.
void BlitCentered(uint16_t* frame, const Img& img, const controls::Rect& r);
// Fill / darken a rect of the 640 x 150 frame (inclusive corners, clipped).
void FillRect(uint16_t* frame, int x, int y, int w, int h, uint16_t c);
void DarkenRect(uint16_t* frame, int x, int y, int w, int h, int level);
void OutlineRect(uint16_t* frame, int x, int y, int w, int h, int t, uint16_t c);
// Chrome states of drawer buttons / tabs / slots.
enum class Chrome : uint8_t { kNormal = 0, kActive, kSelected, kDisabled, kEquipped, kPlate };
// Riveted steel 9-slice (kit steel_panel, corner kSteelCorner) or, without the
// kit, a flat panel; `edge` is a 1 px state outline drawn inside (0 = none).
constexpr int kSteelCorner = 10;
void DrawSteel(uint16_t* frame, const Img& steel, int x, int y, int w, int h, Chrome state, uint16_t edge);
// The kit grid panel (86 x 68, 4 x 3 slots on an 18 px pitch): its ornate
// border as a frame (corner kGridCorner) around a slot grid, and one slot tile
// (kSlotSrc in the panel) drawn 2x = 36 x 36 px (integer, crisp).
constexpr int kGridCorner = 7;
constexpr controls::Rect kSlotSrc{5, 7, 18, 18};
constexpr int kSlotPx = kSlotSrc.w * 2;
void DrawGridFrame(uint16_t* frame, const Img& grid, int x, int y, int w, int h);
void DrawSlot(uint16_t* frame, const Img& grid, int x, int y, Chrome state, uint16_t rarity);
// Red ribbon banner (kit banner, 3-slice: kBannerEnd px ends, middle repeated)
// across `w` px at its own height; a drawn ribbon without the kit.
constexpr int kBannerEnd = 14;
void DrawBanner(uint16_t* frame, const Img& banner, int x, int y, int w);
// Pre-scale one kit bar (92 x 20) to w x h into `full`, and a copy with the
// tube's inside darkened into `empty` (both caller-owned, w * h px each).
void BuildBar(const Img& src, uint16_t* full_px, uint16_t* empty_px, int w, int h, Img* full, Img* empty);
// The bar's fill span inside its end caps (x from, x to), for a w px bar.
constexpr int BarFillX0(int w) { return w * 9 / 100; }
constexpr int BarFillX1(int w) { return w - w * 9 / 100; }
// value / max of the bar: full columns up to the fill, empty columns after.
void DrawKitBar(uint16_t* frame, const Img& full, const Img& empty, int x, int y, int value, int max);
// The column a value / max fill reaches (pure: tests check the ratio).
constexpr int BarFillColumn(int w, int value, int max) {
    const int x0 = BarFillX0(w), x1 = BarFillX1(w);
    if (max <= 0 || value <= 0) return x0;
    if (value >= max) return x1;
    return x0 + static_cast<int>(static_cast<int64_t>(x1 - x0) * value / max);
}

// 3 x 5 pixel font (digits, A-Z, + ! ? / : - . < >) drawn at `scale`.
void DrawText(uint16_t* frame, int w, int h, int x, int y, const char* text, uint16_t color, int scale);
int TextWidth(const char* text, int scale);

// Blit with colour key, integer scale, optional mirror; `flash` paints every
// opaque pixel `flash_color` (hit flash) when non-zero.
void Blit(uint16_t* frame, int fw, int fh, const Img& img, int x, int y, int scale, bool mirror,
          uint16_t flash_color = 0);

}  // namespace rpg::render

#endif  // CYBERDECK_RPG_RENDER_H

#ifndef CYBERDECK_RPG_RENDER_H
#define CYBERDECK_RPG_RENDER_H

#include <cstdint>

#include "rpg_art.h"
#include "rpg_engine.h"

// [ RPG ] v2 view compositor (PR B adapter: draws the platformer world of
// rpg_engine.h with the Phase 4 procedural art; PR C replaces the look).
// Pure C++: the page calls it on its LVGL timer with PSRAM buffers, the host
// tests call the very same code. Never reads files: SD art comes in through
// LaneAssets::sd_* (RpgCache's bounded PSRAM sprites), else procedural art.
namespace rpg::render {

struct Img {
    const uint16_t* px = nullptr;
    int w = 0, h = 0, stride = 0;  // stride in pixels (strips hold several frames)
    bool faces_left = false;       // sprite_facing.h: the blit mirrors with MirrorFor
    bool ok() const { return px != nullptr && w > 0 && h > 0; }
};
// Frame n of a horizontal strip of square frames (h x h); a single frame as is.
Img FrameOf(const Img& strip, int n);

struct LaneAssets {
    // Procedural (always present once BuildProcedural ran).
    Img sky, far, mid;               // backdrop, 1/4 and 1/2 speed layers
    Img hero[art::kHeroPoses];       // rpg_hero_art.h HeroPose order
    Img npc[kNpcKinds][2];           // idle / step
    Img foe[kFoeKinds][3];           // frame 0, frame 1, attack
    Img kiosk;                       // portals
    Img fx_blue[art::kFxFrames], fx_org[art::kFxFrames];
    Img proj[4];                     // ranged classes' shots
    // Optional SD art (RPGS v1 from RpgCache; null = procedural).
    Img sd_map;                      // maps/<zone>.bin 640 x 150, scrolled at 1/2 speed
    Img sd_hero;                     // hero strip (frame 0 idle, 1.. walk)
    Img sd_weapon;                   // the equipped weapon icon
    Img sd_mob[kMobsPerRegion];      // this region's mob strips
    Img sd_npc[kNpcRoles];
};

// Procedural art for the fixed LaneAssets slots, in one caller-owned pool of
// kProceduralPixels RGB565 pixels (PSRAM on the device).
constexpr int kProceduralPixels = art::kLaneW * art::kLaneH + art::kFarW * art::kFarH + art::kMidW * art::kMidH +
                                  art::kHeroPoses * 1024 + kNpcKinds * 2 * 1024 + kFoeKinds * 3 * 1024 +
                                  art::kKioskW * art::kKioskH + 2 * art::kFxFrames * 1024 +
                                  4 * art::kProjectile * art::kProjectile;
// Theme (Phase 4 palette set) of a v2 zone: hub Neon Alley, regions by climate.
Zone ThemeOf(int zone);
void BuildProcedural(uint16_t* pool, int zone, LaneAssets& out);
void RebuildZone(uint16_t* pool, int zone, LaneAssets& out);
// Hero poses for a class / job_tier holding the equipped weapon (kNoItem:
// the class's default prop).
void RebuildHero(uint16_t* pool, PlayerClass cls, int job_tier, uint16_t weapon, LaneAssets& out);
constexpr bool RangedClass(PlayerClass c) { return ClassOf(c).ranged; }
// Pose shown this frame (pure: tests check the choice). `tick` = page ticks.
art::HeroPose PickHeroPose(const Engine& e, uint32_t tick);

// Render-side effects (damage numbers, bursts, words, shots). Fed with the
// engine's events; ages on page time. Never changes game state. x / y are
// world coordinates.
struct Fx {
    uint8_t kind = 0;   // 0 free, 1 number, 2 burst blue, 3 burst orange, 4 word, 5 shot
    int16_t x = 0, y = 0;
    int16_t age = 0, life = 0;
    int16_t value = 0;  // number / shot target x
    uint16_t color = 0;
    const char* word = nullptr;
};
struct FxList {
    static constexpr int kMax = 12;
    Fx fx[kMax];
    int shake_ms = 0;   // screen shake after a crit / advancement
    void OnEvent(const Event& ev, const Engine& e);
    void Tick(int ms);
    void Clear();
    // PR #54: an effect or a screen shake is still playing (the lane keeps 25 fps).
    bool Busy() const {
        if (shake_ms > 0) return true;
        for (const Fx& f : fx) {
            if (f.kind != 0) return true;
        }
        return false;
    }
private:
    void Add(const Fx& f);
};

// Camera left edge (more room ahead of the player), clamped to the map.
int CameraX(const Engine& e);
// World x of a tap at view x.
inline int WorldX(const Engine& e, int view_x) { return CameraX(e) + view_x; }

// The whole kLaneW x kLaneH view. `tick` animates idle frames / signs.
void ComposeLane(uint16_t* frame, const Engine& e, const LaneAssets& a, const FxList& fx, uint32_t tick);

// 3 x 5 pixel font (digits, A-Z, + ! / : - . < >) drawn at `scale`.
void DrawText(uint16_t* frame, int w, int h, int x, int y, const char* text, uint16_t color, int scale);
int TextWidth(const char* text, int scale);

// Blit with colour key, integer scale, optional mirror; `flash` paints every
// opaque pixel `flash_color` (hit flash) when non-zero.
void Blit(uint16_t* frame, int fw, int fh, const Img& img, int x, int y, int scale, bool mirror,
          uint16_t flash_color = 0);

}  // namespace rpg::render

#endif  // CYBERDECK_RPG_RENDER_H

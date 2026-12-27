#ifndef CYBERDECK_RPG_RENDER_H
#define CYBERDECK_RPG_RENDER_H

#include <cstdint>

#include "rpg_art.h"
#include "rpg_engine.h"

// [ RPG ] lane compositor (Phase 4A). Pure C++: the page calls it on its LVGL
// timer with PSRAM buffers, the host tests / desktop previews call the very
// same code. Never reads files: art comes in through LaneAssets (procedural
// buffers, swapped for /sdcard/rpg_assets/ images once RpgCache has them).
namespace rpg::render {

struct Img {
    const uint16_t* px = nullptr;
    int w = 0, h = 0, stride = 0;  // stride in pixels (SD strips hold 3 frames)
    bool faces_left = false;       // sprite_facing.h: the blit mirrors with MirrorFor
    bool ok() const { return px != nullptr && w > 0 && h > 0; }
};

struct LaneAssets {
    Img sky, far, mid;              // backdrop (no scroll), 1/4 and 1/2 speed layers
    Img hero[art::kHeroPoses];      // Phase 4B poses (rpg_hero_art.h HeroPose order)
    Img npc[kNpcKinds][2];          // idle / step
    Img foe[kFoeKinds][3];          // frame 0, frame 1, telegraph
    Img kiosk, crate[2], node[2], herb[2], bird[4], door, stall, exit;
    Img furn[3];                    // Safehouse spots (left / back / right), tama FURN art
    Img fx_blue[art::kFxFrames], fx_org[art::kFxFrames];
    Img proj[4];                    // ranged jobs' shots (Decker, Medtech, Scav)
};

// Procedural art for every LaneAssets slot, laid out in one caller-owned
// pool of kProceduralPixels RGB565 pixels (PSRAM on the device). The zone
// layers and the hero are redrawn when the zone / job changes.
constexpr int kProceduralPixels =
    art::kLaneW * art::kLaneH + art::kFarW * art::kFarH + art::kMidW * art::kMidH + art::kHeroPoses * 1024 +
    4 * 32 * 26 /* Safehouse furniture x 3 + glow scratch */ + 2 * art::kNodeW * art::kNodeH +
    kNpcKinds * 2 * 1024 + kFoeKinds * 3 * 1024 + art::kKioskW * art::kKioskH + 2 * art::kCrateW * art::kCrateH +
    2 * art::kNodeW * art::kNodeH + 4 * art::kBirdW * art::kBirdH + art::kDoorW * art::kDoorH +
    art::kStallW * art::kStallH + art::kExitW * art::kExitH + 2 * art::kFxFrames * 1024 +
    4 * art::kProjectile * art::kProjectile;
// Ranged Tier 1 jobs fire a visible shot (render-side only).
constexpr bool RangedJob(Job j) { return j == Job::kDecker || j == Job::kMedtech || j == Job::kScav; }
void BuildProcedural(uint16_t* pool, Zone zone, Job job, LaneAssets& out);
void RebuildZone(uint16_t* pool, Zone zone, LaneAssets& out);
// Hero poses for a job / tier (0..2) holding a weapon kind (-1: the job's
// default) tinted by rarity.
void RebuildHero(uint16_t* pool, Job job, int tier, int weapon_kind, int rarity, LaneAssets& out);
// The three Safehouse spots (tama FURN piece ids, -1 = empty).
void RebuildSafehouse(uint16_t* pool, const int8_t pieces[3], LaneAssets& out);
// Pose shown this frame (pure: tests check the choice).
art::HeroPose PickHeroPose(const Engine& e, uint32_t tick);

// Render-side effects (damage numbers, explosions, words). Fed with the
// engine's events; ages on page time. Never changes game state.
struct Fx {
    uint8_t kind = 0;   // 0 free, 1 number, 2 burst blue, 3 burst orange, 4 word, 5 shot
    int16_t x = 0, y = 0;
    int16_t age = 0, life = 0;
    int16_t value = 0;
    uint16_t color = 0;
    const char* word = nullptr;
};
struct FxList {
    static constexpr int kMax = 12;
    Fx fx[kMax];
    int shake_ms = 0;   // screen shake after a counter-crit / boss hit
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

// Camera left edge for the player's position (keeps more lane ahead).
int CameraX(const Engine& e);
// Lane x of a tap at view x.
inline int WorldX(const Engine& e, int view_x) { return CameraX(e) + view_x; }

// The whole kLaneW x kLaneH strip. `tick` animates idle frames / signs.
void ComposeLane(uint16_t* frame, const Engine& e, const LaneAssets& a, const FxList& fx, uint32_t tick);

// Weather tint over the composed lane (rain streaks, smog haze, storm glitches).
void WeatherOverlay(uint16_t* frame, Weather w, uint32_t tick);

// 3 x 5 pixel font (digits, A-Z, + ! / : -) drawn at `scale`, for numbers and
// short words inside the frame.
void DrawText(uint16_t* frame, int w, int h, int x, int y, const char* text, uint16_t color, int scale);
int TextWidth(const char* text, int scale);

// Blit with colour key, integer scale, optional mirror; `flash` paints every
// opaque pixel `flash_color` (hit flash / telegraph tint) when non-zero.
void Blit(uint16_t* frame, int fw, int fh, const Img& img, int x, int y, int scale, bool mirror,
          uint16_t flash_color = 0);

}  // namespace rpg::render

#endif  // CYBERDECK_RPG_RENDER_H

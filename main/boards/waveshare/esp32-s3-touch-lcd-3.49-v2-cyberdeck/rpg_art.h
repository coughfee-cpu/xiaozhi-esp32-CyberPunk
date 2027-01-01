#ifndef CYBERDECK_RPG_ART_H
#define CYBERDECK_RPG_ART_H

#include <cstdint>

#include "rpg_hero_art.h"
#include "rpg_art_looks.h"

// [ RPG ] built-in procedural pixel art (Phase 4A), used whenever
// /sdcard/rpg_assets/ has no override. Pure functions on RGB565 buffers
// (native endianness, like LVGL's RGB565 images and tama_art.h), kKey
// transparent, so they also run on the host (desktop previews, tests).
//
// SD override format = tama_art.h's "TMA1" (u16 w, u16 h, RGB565 LE, kKey
// 0xF81F transparent), written by scripts/convert_rpg_sprites.py:
//   /sdcard/rpg_assets/index.txt            id=relative/path.bin [left|right]
//   /sdcard/rpg_assets/weapons/wpn_NN.bin   24 x 24 weapon icons
//   /sdcard/rpg_assets/weapons/proj_NN.bin  16 x 16 projectiles
//   /sdcard/rpg_assets/weapons/fx_exp_blue.bin / fx_exp_org.bin
//                                           32 x 32 frames side by side (1..4)
//   /sdcard/rpg_assets/npcs/<id>.bin        96 x 32: idle | walk 0 | walk 1,
//                                           feet on the bottom row
//   /sdcard/maps/zone_<1..5>.bin            optional mid parallax strip
//                                           (w <= 1024, h = kMapH)
namespace rpg::art {

constexpr uint16_t kKey = 0xF81F;
constexpr int kCell = 32;       // characters (drawn 2x, bosses 3x)
constexpr int kWeaponIcon = 24;
constexpr int kProjectile = 16;
constexpr int kFxCell = 32;
constexpr int kFxFrames = 4;
constexpr int kNpcStripW = 96;  // idle | walk0 | walk1

// Lane geometry (the page draws a kLaneW x kLaneH strip).
constexpr int kLaneW = 640;     // PR C: the whole view (controls drawn over it)
constexpr int kLaneH = 150;
constexpr int kFeetY = 112;     // feet line of every character (PR C: HUD band 112..149)
constexpr int kStreetY = 96;    // top of the street
constexpr int kFarW = 320;      // parallax tiles (repeat horizontally)
constexpr int kFarH = 80;
constexpr int kFarY = 26;
constexpr int kMidW = 384;
constexpr int kMidH = 96;
constexpr int kMidY = kStreetY - kMidH;
constexpr int kMapH = kMidH;    // /sdcard/maps strips replace the mid layer

constexpr uint16_t Rgb(uint32_t c) {
    return static_cast<uint16_t>((((c >> 16) & 0xF8) << 8) | (((c >> 8) & 0xFC) << 3) | ((c & 0xFF) >> 3));
}

// 32 x 32 characters, facing right, feet on row 31. frame 0 idle / 1 step.
void DrawHero(uint16_t* out, Job job, int frame, bool attacking);  // Phase 4A shim -> DrawHeroPose
// Phase 4B hero (rpg_hero_art.h): job x tier (0..2) x pose, the held weapon
// (kind, -1 = the job's default) tinted by its rarity.
void DrawHeroPose(uint16_t* out, Job job, int tier, HeroPose pose, int weapon_kind, int rarity);
void DrawNpc(uint16_t* out, Npc npc, int frame);
void DrawFoe(uint16_t* out, Foe foe, int frame, bool telegraph);

// PR C: DrawHeroPose(..., kNoWeapon, ...) draws the empty hand; the renderer
// overlays the equipped weapon (rpg_render.h WeaponSwing) on every hero.
constexpr int kNoWeapon = -2;

// PR C control skins: 16 x 16 icons, kKey transparent, facing / pointing as named.
constexpr int kUiIcon = 16;
enum class UiIcon : uint8_t {
    kArrowLeft = 0, kArrowRight, kArrowUp, kArrowDown, kJump, kEvade, kSword, kSkill, kPotionHp, kPotionMp, kMenu,
    kCount
};
constexpr int kUiIcons = static_cast<int>(UiIcon::kCount);
void DrawUiIcon(uint16_t* out, UiIcon icon);
const char* const* UiIconRows(UiIcon icon);  // 16 rows of 16 chars (tests check the shape)

// Items / FX.
void DrawWeapon(uint16_t* out, int kind);              // 24 x 24, kind % kWeaponKinds
void DrawProjectile(uint16_t* out, int kind);          // 16 x 16
void DrawExplosion(uint16_t* out, bool blue, int frame);  // 32 x 32, frame 0..3
void DrawLootIcon(uint16_t* out, int cat, int kind);   // 24 x 24 (cyberware / plan / snack / scrap)

// Props (kKey transparent).
constexpr int kKioskW = 24, kKioskH = 48;
void DrawKiosk(uint16_t* out);
constexpr int kCrateW = 20, kCrateH = 16;
void DrawCrate(uint16_t* out, bool opened);
constexpr int kNodeW = 24, kNodeH = 14;
void DrawNode(uint16_t* out, bool used);
void DrawHerbNode(uint16_t* out, bool used);           // Bio-Botany planter (same size)
constexpr int kBirdW = 12, kBirdH = 10;
void DrawBird(uint16_t* out, int frame);               // frame 2/3: wings up (flying)
constexpr int kDoorW = 28, kDoorH = 46;
void DrawDoor(uint16_t* out);
constexpr int kStallW = 56, kStallH = 44;
void DrawStall(uint16_t* out);
constexpr int kExitW = 20, kExitH = 34;
void DrawExitSign(uint16_t* out);

// Parallax layers for a zone (kKey where the layer behind shows through).
void DrawSky(uint16_t* out, int w, int h, Zone zone);       // static backdrop (stars, moon, haze)
void DrawFar(uint16_t* out, Zone zone);                     // kFarW x kFarH skyline silhouettes
void DrawMid(uint16_t* out, Zone zone);                     // kMidW x kMidH buildings + neon signs
// The street (scrolls 1:1): rows kStreetY.. of a kLaneW-wide frame.
void DrawStreet(uint16_t* frame, int w, int h, Zone zone, int cam_x, uint32_t tick);

}  // namespace rpg::art

#endif  // CYBERDECK_RPG_ART_H

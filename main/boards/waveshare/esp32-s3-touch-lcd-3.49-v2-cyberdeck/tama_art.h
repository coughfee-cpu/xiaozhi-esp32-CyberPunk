#ifndef CYBERDECK_TAMA_ART_H
#define CYBERDECK_TAMA_ART_H

#include <cstdint>

#include "tama_data.h"

// Built-in procedural pixel art for the [ TAMA ] tab, used whenever
// /sdcard/tama/ has no override. Pure functions on RGB565 buffers (native
// endianness, as LVGL's RGB565 images), so they also run on the host.
//
// SD override format (tools/tama_assets.py writes it):
//   "TMA1"  u16 width  u16 height  (little-endian)  then width*height RGB565
//   pixels, little-endian; kKey (0xF81F, magenta) is transparent.
//   /sdcard/tama/pet/pet_<egg>_<local:02>.bin  64 x 32 (frame 0 | frame 1)
//   /sdcard/tama/bg/bg_01.bin .. bg_10.bin         400 x 116
//   /sdcard/tama/food/meal_01.bin .. meal_10.bin   20 x 20 food icons
//   /sdcard/tama/food/snack_01.bin .. snack_10.bin
namespace tama::art {

constexpr int kSprite = 32;             // pet cell (drawn 2x)
constexpr uint16_t kKey = 0xF81F;       // transparent colour key
constexpr int kHabitatW = 400;
constexpr int kHabitatH = 116;
constexpr int kFloorY = 106;            // feet line in the habitat

constexpr uint16_t Rgb(uint32_t c) {
    return static_cast<uint16_t>((((c >> 16) & 0xF8) << 8) | (((c >> 8) & 0xFC) << 3) |
                                 ((c & 0xFF) >> 3));
}

// Head centre / radius inside the 32 x 32 cell, for faces (and CloseEyes).
struct Anchor {
    int hx, hy, hr;
};
Anchor PetAnchor(int egg, int local);

// 32 x 32 sprite, kKey where transparent. frame 0/1 animates (walk / bob).
// The sprite faces right; the page mirrors it for leftward walks.
void DrawPet(uint16_t* out, int egg, int local, int frame, bool sick, bool has_accent, uint32_t accent);
void DrawBackground(uint16_t* out, int w, int h, int index);

// Small fixed icons (kKey transparent).
constexpr int kPoopSize = 12;
void DrawPoop(uint16_t* out, int frame);  // 12 x 12, frame 0/1 = stink lines
constexpr int kIconSize = 10;
void DrawSickIcon(uint16_t* out);   // 10 x 10 skull bubble
void DrawHeartIcon(uint16_t* out);  // 10 x 10
void DrawZzzIcon(uint16_t* out);    // 10 x 10 "Z" (sleep)

// Sleep cycle (render-side only: no SD files, so tools/tama_assets.py has no port).
// Closes the eyes of a DrawPet() frame-0 sprite of this species in place (works
// for SD sheets too: tama_assets.py draws the same eye positions).
void CloseEyes(uint16_t* sprite, Anchor anchor);
// Bed with the blanket pulled up: kBedW x kBedH (drawn 2x), kKey transparent.
// The blanket's top edge is row kBedBlanketY.
constexpr int kBedW = 40;
constexpr int kBedH = 16;
constexpr int kBedBlanketY = 3;
void DrawBed(uint16_t* out);
// Lights off: dim an RGB565 buffer into a blue night palette, in place.
void NightTint(uint16_t* px, int n);

// ---- PR #37 (render-side only: no SD files, no tools/tama_assets.py port)
// Festival room 1..6 (season::Festival order): the static scene, then the
// animated layer (snow, twinkles, fireworks, flames, bats) drawn each frame
// over the composed habitat, a few dozen pixels per tick.
void DrawFestival(uint16_t* out, int w, int h, int festival);
void FestivalOverlay(uint16_t* frame, int w, int h, int festival, uint32_t tick);
// ---- PR #42 house furniture (render-side only: no SD files). Nothing is
// ever drawn on the pet's head any more.
// One kFurnW x kFurnH cell (drawn 2x), kKey transparent, standing on the
// floor at (kFurnX, kFurnY) in the habitat, behind the pet. `glow` gets the
// same size: kKey except the lit pixels (flames, screens, bulbs), which the
// page re-lights after the night tint so they keep glowing with lights off.
constexpr int kFurnW = 32;
constexpr int kFurnH = 26;
constexpr int kFurnScale = 2;
constexpr int kFurnX = 118;  // between the bed (24..104) and the festival tree (220..280)
constexpr int kFurnY = kFloorY - kFurnScale * kFurnH + 1;
void DrawFurniture(uint16_t* out, uint16_t* glow, int piece);
// Every glow pixel is also a drawn pixel of the same colour.
bool FurnitureGlowOk(const uint16_t* out, const uint16_t* glow);
// Sick distress cue: `src` tinted toward a pale sickly green into `dst`
// (kKey kept). n pixels.
void SickTint(uint16_t* dst, const uint16_t* src, int n);

constexpr int kFoodSize = 20;
// 20 x 20 food icon: 0..kFoods-1 meals, kFoods.. snacks (tama::kFoodIcons).
void DrawFood(uint16_t* out, int icon);

// Copy `src` (sw x sh, kKey transparent) into `dst` at (x, y), scaled by an
// integer factor, optionally mirrored horizontally. Clipped to dst.
void Blit(uint16_t* dst, int dw, int dh, const uint16_t* src, int sw, int sh, int x, int y, int scale,
          bool flip);

}  // namespace tama::art

#endif  // CYBERDECK_TAMA_ART_H

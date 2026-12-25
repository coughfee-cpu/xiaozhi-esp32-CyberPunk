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
//   /sdcard/tama/wear/wear_01.bin .. wear_30.bin   32 x 32 overlay drawn
//                                                 around kWearAnchor
//   /sdcard/tama/bg/bg_01.bin .. bg_10.bin         400 x 116
//   /sdcard/tama/food/meal_01.bin .. meal_10.bin   20 x 20 food icons
//   /sdcard/tama/food/snack_01.bin .. snack_10.bin
namespace tama::art {

constexpr int kSprite = 32;             // pet / wearable cell (drawn 2x)
constexpr uint16_t kKey = 0xF81F;       // transparent colour key
constexpr int kHabitatW = 400;
constexpr int kHabitatH = 116;
constexpr int kFloorY = 106;            // feet line in the habitat

constexpr uint16_t Rgb(uint32_t c) {
    return static_cast<uint16_t>((((c >> 16) & 0xF8) << 8) | (((c >> 8) & 0xFC) << 3) |
                                 ((c & 0xFF) >> 3));
}

// Head centre / radius inside the 32 x 32 cell, for faces and wearables.
struct Anchor {
    int hx, hy, hr;
};
Anchor PetAnchor(int egg, int local);
// SD wearables are drawn around this head; the page shifts them per species.
inline constexpr Anchor kWearAnchor = {16, 14, 7};

// 32 x 32 sprite, kKey where transparent. frame 0/1 animates (walk / bob).
// The sprite faces right; the page mirrors it for leftward walks.
void DrawPet(uint16_t* out, int egg, int local, int frame, bool sick, bool has_accent, uint32_t accent);
// 32 x 32 overlay aligned with DrawPet()'s cell for the same species.
void DrawWear(uint16_t* out, int wear_index, Anchor anchor);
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
// 32 x 32 accessory overlay (AccKind index 0..kAccessories-1) around `anchor`,
// kKey transparent; mirrored together with the pet sprite.
void DrawAccessory(uint16_t* out, int acc_kind, Anchor anchor);
// Shop thumbnails (PR #38): a dim head silhouette (and eyes) at `anchor`,
// drawn only on transparent (kKey) pixels of a 32 x 32 wearable / accessory,
// so the item reads as worn.
void UnderlayHead(uint16_t* out, Anchor anchor);
// Head of an SD (or any) 32 x 32 sprite, measured from its top rows: hx the
// middle of the top 6 opaque rows, hr half their width (4..10), hy = top + hr.
// Returns `fallback` for an empty sprite.
Anchor HeadAnchorOf(const uint16_t* sprite, Anchor fallback);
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

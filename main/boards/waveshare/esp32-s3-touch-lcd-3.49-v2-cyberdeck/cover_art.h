#ifndef CYBERDECK_COVER_ART_H
#define CYBERDECK_COVER_ART_H

#include <cstddef>
#include <cstdint>

// Album art for the MP3 tab: a kSize x kSize RGB565 square.
namespace cover_art {

constexpr int kSize = 96;

// Decodes a baseline JPEG (embedded APIC or cover.jpg) with esp_new_jpeg,
// downscaling large pictures in the decoder, then centre-crops to a square
// and resamples into `out` (kSize * kSize pixels). Returns false for PNG,
// progressive JPEG or anything else the decoder refuses.
bool DecodeJpeg(const uint8_t* data, size_t len, uint16_t* out);

// Centre-crop + nearest-neighbour resample of an RGB565 picture into `out`.
void CropToSquare(const uint16_t* src, int width, int height, uint16_t* out);

// Fallback art: a neon cassette tape.
void DrawCassette(uint16_t* out);

}  // namespace cover_art

#endif  // CYBERDECK_COVER_ART_H

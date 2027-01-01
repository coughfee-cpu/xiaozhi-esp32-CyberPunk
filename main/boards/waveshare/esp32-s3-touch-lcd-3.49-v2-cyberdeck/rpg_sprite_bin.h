#ifndef CYBERDECK_RPG_SPRITE_BIN_H
#define CYBERDECK_RPG_SPRITE_BIN_H

#include <cstddef>
#include <cstdint>
#include <cstdio>

// RPG v2 binary asset contract (PR A, pure C++ + stdio, host-tested by
// scripts/tests/test_cyberdeck_rpg_v2.py; spec: docs/RPG_V2_ASSET_SPEC.md).
// No ESP-IDF, no LVGL, no heap: every decoder writes into caller buffers whose
// sizes it checks against the validated header first, and every error is a
// BinError value (a missing / empty /sdcard/rpg_assets/ is just kMissingFile).
//
// RPGS v1 sprite (mobs, NPCs, weapons, consumables), little-endian:
//   "RPGS" | u8 version 1 | u8 flags 0 | u16 width | u16 height   (10 bytes)
//   width * height RGB565 pixels (u16 LE, row-major)
//   ceil(width * height / 8) mask bytes, 1 = opaque, MSB first (0x80 >> (i & 7))
// The file is exactly header + pixels + mask bytes long.
//
// Map backdrop: raw 640 x 150 RGB565 (u16 LE, row-major), exactly 192,000
// bytes, no header. Read it one row at a time (MapReader / ReadMapRow), never
// as one 192 KB allocation.
namespace rpg::v2 {

constexpr char kSpriteMagic[4] = {'R', 'P', 'G', 'S'};
constexpr uint8_t kSpriteVersion = 1;
constexpr uint8_t kSpriteFlags = 0;  // reserved: anything else is rejected
constexpr size_t kSpriteHeaderBytes = 10;
constexpr int kSpriteMaxDim = 128;  // height limit
// PR C: a hero strip holds 8 frames of up to 48 x 48 px side by side.
constexpr int kSpriteMaxW = 384;

constexpr int kMapW = 640;
constexpr int kMapH = 150;
constexpr size_t kMapRowBytes = static_cast<size_t>(kMapW) * 2;
constexpr size_t kMapBytes = kMapRowBytes * kMapH;
static_assert(kMapBytes == 192000, "map backdrops are 640 x 150 RGB565");

enum class BinError : uint8_t {
    kOk = 0,
    kNullBuffer,   // a null data / output pointer
    kBadMagic,     // not "RPGS"
    kBadVersion,   // version != 1
    kBadFlags,     // flags != 0
    kBadSize,      // width 0 or > kSpriteMaxW, height 0 or > kSpriteMaxDim, bad map row / width
    kTruncated,    // fewer bytes than the header promises
    kTrailing,     // more bytes than the header promises
    kBufferSmall,  // the caller's pixel / mask buffer can't hold the sprite
    kMissingFile,  // fopen failed (no card, no folder, no file)
    kIoError,      // fseek / fread failed mid-file
};

const char* BinErrorName(BinError e);

struct SpriteHeader {
    uint8_t version = 0;
    uint8_t flags = 0;
    uint16_t width = 0;
    uint16_t height = 0;
};

constexpr size_t SpritePixelCount(int w, int h) { return static_cast<size_t>(w) * static_cast<size_t>(h); }
constexpr size_t SpriteMaskBytes(int w, int h) { return (SpritePixelCount(w, h) + 7) / 8; }
constexpr size_t SpriteFileBytes(int w, int h) {
    return kSpriteHeaderBytes + SpritePixelCount(w, h) * 2 + SpriteMaskBytes(w, h);
}
constexpr size_t kSpriteMaxFileBytes = SpriteFileBytes(kSpriteMaxW, kSpriteMaxDim);

// 1 = opaque. idx = y * width + x.
inline bool MaskOpaque(const uint8_t* mask, size_t idx) { return (mask[idx >> 3] & (0x80u >> (idx & 7))) != 0; }
inline void MaskSet(uint8_t* mask, size_t idx, bool opaque) {
    const uint8_t bit = static_cast<uint8_t>(0x80u >> (idx & 7));
    if (opaque) {
        mask[idx >> 3] = static_cast<uint8_t>(mask[idx >> 3] | bit);
    } else {
        mask[idx >> 3] = static_cast<uint8_t>(mask[idx >> 3] & ~bit);
    }
}

// Header only (len >= 10); checks magic, version, flags and dimensions.
BinError ParseSpriteHeader(const uint8_t* data, size_t len, SpriteHeader* out);

// Whole sprite from memory. len must be exactly SpriteFileBytes(w, h).
// pixel_cap / mask_cap are element counts (uint16 pixels, mask bytes).
BinError DecodeSprite(const uint8_t* data, size_t len, SpriteHeader* hdr, uint16_t* pixels, size_t pixel_cap,
                      uint8_t* mask, size_t mask_cap);

// Writes an RPGS v1 file image into out (reference encoder, also used by the
// host tests). Returns the bytes written, 0 on bad size / null / small buffer.
size_t EncodeSprite(int width, int height, const uint16_t* pixels, const uint8_t* mask, uint8_t* out, size_t cap);

// Reads and validates the header of an open file, then checks the file length
// matches it (the position is restored to just after the header).
BinError ReadSpriteHeader(FILE* f, SpriteHeader* out);

// Header first, so a caller can size its (PSRAM) buffers before loading.
BinError ProbeSpriteFile(const char* path, SpriteHeader* out);

// Streams the file into caller buffers, after validating header and length.
BinError LoadSpriteFile(const char* path, SpriteHeader* hdr, uint16_t* pixels, size_t pixel_cap, uint8_t* mask,
                        size_t mask_cap);

// Row streamer for one 640 x 150 backdrop: Open() checks the file is exactly
// kMapBytes; ReadRow() seeks and reads one row (width <= kMapW pixels from the
// row start). Holds only the FILE*; closes itself on destruction.
class MapReader {
public:
    MapReader() = default;
    ~MapReader() { Close(); }
    MapReader(const MapReader&) = delete;
    MapReader& operator=(const MapReader&) = delete;

    // Audit fix: also accepts an RPGS-framed 640 x 150 file ("RPGS" header,
    // pixels, mask; the mask is ignored: maps are opaque). file_bytes() /
    // framed() say what Open saw (for the "UI diag: RPG map ..." log).
    BinError Open(const char* path);
    BinError ReadRow(int row_y, uint16_t* out, int width);
    void Close();
    bool is_open() const { return f_ != nullptr; }
    long file_bytes() const { return bytes_; }
    bool framed() const { return offset_ != 0; }
    const uint8_t* head() const { return head_; }
    size_t head_len() const { return head_len_; }

private:
    FILE* f_ = nullptr;
    long offset_ = 0;
    long bytes_ = -1;
    uint8_t head_[kSpriteHeaderBytes] = {};
    size_t head_len_ = 0;
};

// Size of an RPGS-framed map (header + 640 x 150 pixels + mask).
constexpr size_t kFramedMapBytes = kSpriteHeaderBytes + kMapBytes + (static_cast<size_t>(kMapW) * kMapH + 7) / 8;

// Log text for a file that failed to load: what its first bytes and length
// say vs the RPGS v1 rule, e.g. `magic "TMA1" (not RPGS), 4104 bytes` or
// `RPGS 48x48, 4906 bytes (expected 5194)`. `len` < 0 = unknown.
void DescribeBinHead(const uint8_t* head, size_t got, long len, char* out, size_t cap);
// Opens `path` and describes it (missing file -> "missing").
void DescribeBinFile(const char* path, char* out, size_t cap);

// One-shot convenience: open, read row_y, close.
BinError ReadMapRow(const char* path, int row_y, uint16_t* out, int width);

}  // namespace rpg::v2

#endif  // CYBERDECK_RPG_SPRITE_BIN_H

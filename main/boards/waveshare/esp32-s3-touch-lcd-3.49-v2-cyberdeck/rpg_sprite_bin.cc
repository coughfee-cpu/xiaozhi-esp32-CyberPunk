#include "rpg_sprite_bin.h"

#include <cstring>

namespace rpg::v2 {

namespace {

uint16_t Le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

void PutLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>(v >> 8);
}

// Pixels are read straight into uint16 buffers; this only does work on a
// big-endian host (the ESP32-S3 and the CI hosts are little-endian).
void FixLe(uint16_t* px, size_t n) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    for (size_t i = 0; i < n; i++) px[i] = static_cast<uint16_t>((px[i] >> 8) | (px[i] << 8));
#else
    (void)px;
    (void)n;
#endif
}

bool WidthOk(int v) { return v >= 1 && v <= kSpriteMaxW; }
bool HeightOk(int v) { return v >= 1 && v <= kSpriteMaxDim; }

// File length without moving the read position for the caller.
long FileLength(FILE* f) {
    const long here = ftell(f);
    if (here < 0 || fseek(f, 0, SEEK_END) != 0) return -1;
    const long end = ftell(f);
    if (fseek(f, here, SEEK_SET) != 0) return -1;
    return end;
}

}  // namespace

const char* BinErrorName(BinError e) {
    switch (e) {
        case BinError::kOk: return "ok";
        case BinError::kNullBuffer: return "null buffer";
        case BinError::kBadMagic: return "bad magic";
        case BinError::kBadVersion: return "unsupported version";
        case BinError::kBadFlags: return "unsupported flags";
        case BinError::kBadSize: return "bad size";
        case BinError::kTruncated: return "truncated";
        case BinError::kTrailing: return "trailing bytes";
        case BinError::kBufferSmall: return "buffer too small";
        case BinError::kMissingFile: return "missing file";
        case BinError::kIoError: return "read error";
    }
    return "unknown";
}

BinError ParseSpriteHeader(const uint8_t* data, size_t len, SpriteHeader* out) {
    if (data == nullptr || out == nullptr) return BinError::kNullBuffer;
    if (len < kSpriteHeaderBytes) return BinError::kTruncated;
    if (memcmp(data, kSpriteMagic, 4) != 0) return BinError::kBadMagic;
    SpriteHeader h;
    h.version = data[4];
    h.flags = data[5];
    h.width = Le16(data + 6);
    h.height = Le16(data + 8);
    if (h.version != kSpriteVersion) return BinError::kBadVersion;
    if (h.flags != kSpriteFlags) return BinError::kBadFlags;
    if (!WidthOk(h.width) || !HeightOk(h.height)) return BinError::kBadSize;
    *out = h;
    return BinError::kOk;
}

BinError DecodeSprite(const uint8_t* data, size_t len, SpriteHeader* hdr, uint16_t* pixels, size_t pixel_cap,
                      uint8_t* mask, size_t mask_cap) {
    if (hdr == nullptr || pixels == nullptr || mask == nullptr) return BinError::kNullBuffer;
    SpriteHeader h;
    const BinError e = ParseSpriteHeader(data, len, &h);
    if (e != BinError::kOk) return e;
    const size_t n = SpritePixelCount(h.width, h.height);
    const size_t mbytes = SpriteMaskBytes(h.width, h.height);
    const size_t want = SpriteFileBytes(h.width, h.height);
    if (len < want) return BinError::kTruncated;
    if (len > want) return BinError::kTrailing;
    if (pixel_cap < n || mask_cap < mbytes) return BinError::kBufferSmall;
    const uint8_t* p = data + kSpriteHeaderBytes;
    for (size_t i = 0; i < n; i++) pixels[i] = Le16(p + i * 2);
    memcpy(mask, p + n * 2, mbytes);
    *hdr = h;
    return BinError::kOk;
}

size_t EncodeSprite(int width, int height, const uint16_t* pixels, const uint8_t* mask, uint8_t* out, size_t cap) {
    if (!WidthOk(width) || !HeightOk(height) || pixels == nullptr || mask == nullptr || out == nullptr) return 0;
    const size_t n = SpritePixelCount(width, height);
    const size_t mbytes = SpriteMaskBytes(width, height);
    const size_t total = SpriteFileBytes(width, height);
    if (cap < total) return 0;
    memcpy(out, kSpriteMagic, 4);
    out[4] = kSpriteVersion;
    out[5] = kSpriteFlags;
    PutLe16(out + 6, static_cast<uint16_t>(width));
    PutLe16(out + 8, static_cast<uint16_t>(height));
    uint8_t* p = out + kSpriteHeaderBytes;
    for (size_t i = 0; i < n; i++) PutLe16(p + i * 2, pixels[i]);
    memcpy(p + n * 2, mask, mbytes);
    // Unused low bits of the last mask byte are written as 0 (transparent).
    const size_t spare = mbytes * 8 - n;
    if (spare != 0) p[n * 2 + mbytes - 1] = static_cast<uint8_t>(p[n * 2 + mbytes - 1] & (0xFFu << spare));
    return total;
}

BinError ReadSpriteHeader(FILE* f, SpriteHeader* out) {
    if (f == nullptr || out == nullptr) return BinError::kNullBuffer;
    uint8_t raw[kSpriteHeaderBytes];
    const size_t got = fread(raw, 1, sizeof(raw), f);
    SpriteHeader h;
    const BinError e = ParseSpriteHeader(raw, got, &h);
    if (e != BinError::kOk) return e;
    const long len = FileLength(f);
    if (len < 0) return BinError::kIoError;
    const size_t want = SpriteFileBytes(h.width, h.height);
    if (static_cast<size_t>(len) < want) return BinError::kTruncated;
    if (static_cast<size_t>(len) > want) return BinError::kTrailing;
    *out = h;
    return BinError::kOk;
}

BinError ProbeSpriteFile(const char* path, SpriteHeader* out) {
    if (path == nullptr || out == nullptr) return BinError::kNullBuffer;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return BinError::kMissingFile;
    const BinError e = ReadSpriteHeader(f, out);
    fclose(f);
    return e;
}

BinError LoadSpriteFile(const char* path, SpriteHeader* hdr, uint16_t* pixels, size_t pixel_cap, uint8_t* mask,
                        size_t mask_cap) {
    if (path == nullptr || hdr == nullptr || pixels == nullptr || mask == nullptr) return BinError::kNullBuffer;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return BinError::kMissingFile;
    SpriteHeader h;
    BinError e = ReadSpriteHeader(f, &h);
    if (e == BinError::kOk) {
        const size_t n = SpritePixelCount(h.width, h.height);
        const size_t mbytes = SpriteMaskBytes(h.width, h.height);
        if (pixel_cap < n || mask_cap < mbytes) {
            e = BinError::kBufferSmall;
        } else if (fread(pixels, 2, n, f) != n || fread(mask, 1, mbytes, f) != mbytes) {
            e = BinError::kIoError;
        } else {
            FixLe(pixels, n);
            *hdr = h;
        }
    }
    fclose(f);
    return e;
}

BinError MapReader::Open(const char* path) {
    Close();
    offset_ = 0;
    bytes_ = -1;
    head_len_ = 0;
    if (path == nullptr) return BinError::kNullBuffer;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return BinError::kMissingFile;
    const long len = FileLength(f);
    bytes_ = len;
    if (len < 0) {
        fclose(f);
        return BinError::kIoError;
    }
    head_len_ = fread(head_, 1, sizeof(head_), f);
    if (static_cast<size_t>(len) == kMapBytes) {
        offset_ = 0;
    } else if (static_cast<size_t>(len) == kFramedMapBytes && head_len_ == kSpriteHeaderBytes &&
               memcmp(head_, kSpriteMagic, 4) == 0 && head_[4] == kSpriteVersion && head_[5] == kSpriteFlags &&
               Le16(head_ + 6) == kMapW && Le16(head_ + 8) == kMapH) {
        offset_ = static_cast<long>(kSpriteHeaderBytes);
    } else {
        fclose(f);
        return static_cast<size_t>(len) < kMapBytes ? BinError::kTruncated : BinError::kTrailing;
    }
    f_ = f;
    return BinError::kOk;
}

BinError MapReader::ReadRow(int row_y, uint16_t* out, int width) {
    if (out == nullptr || f_ == nullptr) return BinError::kNullBuffer;
    if (row_y < 0 || row_y >= kMapH || width < 1 || width > kMapW) return BinError::kBadSize;
    if (fseek(f_, offset_ + static_cast<long>(row_y) * static_cast<long>(kMapRowBytes), SEEK_SET) != 0) {
        return BinError::kIoError;
    }
    const size_t n = static_cast<size_t>(width);
    if (fread(out, 2, n, f_) != n) return BinError::kIoError;
    FixLe(out, n);
    return BinError::kOk;
}

void MapReader::Close() {
    if (f_ != nullptr) {
        fclose(f_);
        f_ = nullptr;
    }
}

BinError ReadMapRow(const char* path, int row_y, uint16_t* out, int width) {
    if (path == nullptr || out == nullptr) return BinError::kNullBuffer;
    if (row_y < 0 || row_y >= kMapH || width < 1 || width > kMapW) return BinError::kBadSize;
    MapReader r;
    const BinError e = r.Open(path);
    if (e != BinError::kOk) return e;
    return r.ReadRow(row_y, out, width);
}

}  // namespace rpg::v2

namespace rpg::v2 {

void DescribeBinHead(const uint8_t* head, size_t got, long len, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    out[0] = 0;
    char bytes[32];
    if (len >= 0) {
        snprintf(bytes, sizeof(bytes), "%ld bytes", len);
    } else {
        snprintf(bytes, sizeof(bytes), "size unknown");
    }
    if (head == nullptr || got < 4) {
        snprintf(out, cap, "too short for a header, %s", bytes);
        return;
    }
    if (memcmp(head, kSpriteMagic, 4) != 0) {
        char m[5] = {};
        for (int i = 0; i < 4; i++) m[i] = head[i] >= 0x20 && head[i] < 0x7F ? static_cast<char>(head[i]) : '.';
        snprintf(out, cap, "magic \"%s\" (not RPGS; raw 640x150 maps are %u bytes), %s", m,
                 static_cast<unsigned>(kMapBytes), bytes);
        return;
    }
    if (got < kSpriteHeaderBytes) {
        snprintf(out, cap, "RPGS header cut short, %s", bytes);
        return;
    }
    const int w = Le16(head + 6), h = Le16(head + 8);
    if (head[4] != kSpriteVersion || head[5] != kSpriteFlags) {
        snprintf(out, cap, "RPGS version %u flags %u (need 1 / 0), %dx%d, %s", head[4], head[5], w, h, bytes);
        return;
    }
    if (w < 1 || h < 1 || w > kSpriteMaxW || h > kSpriteMaxDim) {
        snprintf(out, cap, "RPGS %dx%d (limit %dx%d), %s", w, h, kSpriteMaxW, kSpriteMaxDim, bytes);
        return;
    }
    snprintf(out, cap, "RPGS %dx%d, %s (expected %u)", w, h, bytes, static_cast<unsigned>(SpriteFileBytes(w, h)));
}

void DescribeBinFile(const char* path, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    FILE* f = path != nullptr ? fopen(path, "rb") : nullptr;
    if (f == nullptr) {
        snprintf(out, cap, "missing");
        return;
    }
    uint8_t head[kSpriteHeaderBytes] = {};
    const size_t got = fread(head, 1, sizeof(head), f);
    const long len = FileLength(f);
    fclose(f);
    DescribeBinHead(head, got, len, out, cap);
}

}  // namespace rpg::v2

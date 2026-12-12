#include "cover_art.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifndef COVER_ART_HOST_TEST
#include <esp_heap_caps.h>
#include <esp_jpeg_dec.h>
#include <esp_log.h>
#define TAG "CoverArt"
#endif

namespace cover_art {

namespace {

constexpr uint16_t Rgb(uint32_t c) {
    return static_cast<uint16_t>((((c >> 16) & 0xF8) << 8) | (((c >> 8) & 0xFC) << 3) |
                                 ((c & 0xFF) >> 3));
}

void Fill(uint16_t* out, int x0, int y0, int x1, int y1, uint16_t c) {
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, kSize - 1);
    y1 = std::min(y1, kSize - 1);
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            out[y * kSize + x] = c;
        }
    }
}

void Frame(uint16_t* out, int x0, int y0, int x1, int y1, uint16_t c) {
    Fill(out, x0, y0, x1, y0, c);
    Fill(out, x0, y1, x1, y1, c);
    Fill(out, x0, y0, x0, y1, c);
    Fill(out, x1, y0, x1, y1, c);
}

void Reel(uint16_t* out, int cx, int cy, uint16_t ring, uint16_t hub) {
    for (int y = -10; y <= 10; y++) {
        for (int x = -10; x <= 10; x++) {
            int d2 = x * x + y * y;
            uint16_t* p = &out[(cy + y) * kSize + cx + x];
            if (d2 <= 100 && d2 >= 64) {
                *p = ring;
            } else if (d2 <= 16) {
                *p = hub;
            } else if (d2 < 64 && (x == 0 || y == 0)) {
                *p = ring;  // spokes
            }
        }
    }
}

}  // namespace

void CropToSquare(const uint16_t* src, int width, int height, uint16_t* out) {
    if (src == nullptr || out == nullptr || width <= 0 || height <= 0) {
        return;
    }
    int side = std::min(width, height);
    int ox = (width - side) / 2;
    int oy = (height - side) / 2;
    for (int y = 0; y < kSize; y++) {
        int sy = oy + (y * side + side / 2) / kSize;
        const uint16_t* row = src + static_cast<size_t>(sy) * width;
        for (int x = 0; x < kSize; x++) {
            out[y * kSize + x] = row[ox + (x * side + side / 2) / kSize];
        }
    }
}

void DrawCassette(uint16_t* out) {
    const uint16_t bg = Rgb(0x0B0F1E);
    const uint16_t shell = Rgb(0x1C1030);
    const uint16_t magenta = Rgb(0xFF2E97);
    const uint16_t cyan = Rgb(0x00F0FF);
    const uint16_t yellow = Rgb(0xFFD23F);
    const uint16_t dark = Rgb(0x05060F);
    // Diagonal scanline backdrop.
    for (int y = 0; y < kSize; y++) {
        for (int x = 0; x < kSize; x++) {
            out[y * kSize + x] = ((x + y) % 8 == 0) ? Rgb(0x141A33) : bg;
        }
    }
    // Shell
    Fill(out, 8, 22, 87, 75, shell);
    Frame(out, 8, 22, 87, 75, magenta);
    Frame(out, 9, 23, 86, 74, Rgb(0x6A1446));
    // Label strip
    Fill(out, 14, 27, 81, 37, yellow);
    Fill(out, 18, 31, 60, 32, dark);
    Fill(out, 64, 31, 76, 32, magenta);
    // Window with reels and tape
    Fill(out, 22, 42, 73, 63, dark);
    Frame(out, 22, 42, 73, 63, cyan);
    Reel(out, 34, 52, cyan, magenta);
    Reel(out, 61, 52, cyan, magenta);
    Fill(out, 40, 60, 55, 61, Rgb(0x6A3A1A));  // tape between reels
    // Bottom trapezoid with screw holes
    for (int y = 66; y <= 75; y++) {
        int inset = (y - 66) / 2;
        Fill(out, 24 - inset, y, 71 + inset, y, Rgb(0x2A1C44));
    }
    Fill(out, 30, 70, 31, 71, dark);
    Fill(out, 64, 70, 65, 71, dark);
    // "NO ART" ticks under the tape
    Fill(out, 30, 82, 65, 83, magenta);
    Fill(out, 38, 86, 57, 87, cyan);
}

#ifndef COVER_ART_HOST_TEST
bool DecodeJpeg(const uint8_t* data, size_t len, uint16_t* out) {
    if (data == nullptr || len < 4 || out == nullptr || data[0] != 0xFF || data[1] != 0xD8) {
        return false;
    }
    // Pass 1: header only, to choose a decoder-side downscale.
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t dec = nullptr;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) {
        return false;
    }
    jpeg_dec_io_t io = {};
    io.inbuf = const_cast<uint8_t*>(data);
    io.inbuf_len = static_cast<int>(len);
    jpeg_dec_header_info_t info = {};
    jpeg_error_t err = jpeg_dec_parse_header(dec, &io, &info);
    jpeg_dec_close(dec);
    if (err != JPEG_ERR_OK || info.width == 0 || info.height == 0) {
        ESP_LOGW(TAG, "JPEG header rejected (%d)", err);
        return false;
    }
    const int w = info.width;
    const int h = info.height;

    // The decoder can scale down to 1/8 into multiples of 8. Aim for the
    // smallest picture whose short side still covers kSize.
    int out_w = w;
    int out_h = h;
    if (static_cast<int64_t>(w) * h > 160 * 160) {
        float ratio = std::max(static_cast<float>(kSize) / std::min(w, h), 0.125f);
        auto round8 = [](float v, int limit) {
            int r = (static_cast<int>(std::ceil(v)) + 7) / 8 * 8;
            return std::min(r, limit / 8 * 8);
        };
        out_w = round8(w * ratio, w);
        out_h = round8(h * ratio, h);
        if (out_w >= 8 && out_h >= 8 && (out_w != w || out_h != h)) {
            cfg.scale.width = static_cast<uint16_t>(out_w);
            cfg.scale.height = static_cast<uint16_t>(out_h);
        } else {
            out_w = w;
            out_h = h;
        }
    }
    if (static_cast<int64_t>(out_w) * out_h > 1024 * 1024) {
        ESP_LOGW(TAG, "Cover %dx%d too large", w, h);
        return false;
    }

    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) {
        return false;
    }
    io = {};
    io.inbuf = const_cast<uint8_t*>(data);
    io.inbuf_len = static_cast<int>(len);
    err = jpeg_dec_parse_header(dec, &io, &info);
    int out_len = 0;
    if (err == JPEG_ERR_OK) {
        err = jpeg_dec_get_outbuf_len(dec, &out_len);
    }
    uint8_t* pixels = nullptr;
    if (err == JPEG_ERR_OK && out_len > 0) {
        pixels = static_cast<uint8_t*>(heap_caps_aligned_alloc(16, out_len, MALLOC_CAP_SPIRAM));
        if (pixels == nullptr) {
            err = JPEG_ERR_NO_MEM;
        }
    }
    if (err == JPEG_ERR_OK && pixels != nullptr) {
        io.outbuf = pixels;
        err = jpeg_dec_process(dec, &io);
    }
    jpeg_dec_close(dec);
    bool ok = err == JPEG_ERR_OK && pixels != nullptr && out_len >= out_w * out_h * 2;
    if (ok) {
        CropToSquare(reinterpret_cast<const uint16_t*>(pixels), out_w, out_h, out);
    } else {
        ESP_LOGW(TAG, "Cover decode failed (%d) for %dx%d", err, w, h);
    }
    if (pixels != nullptr) {
        heap_caps_free(pixels);
    }
    return ok;
}
#endif

}  // namespace cover_art

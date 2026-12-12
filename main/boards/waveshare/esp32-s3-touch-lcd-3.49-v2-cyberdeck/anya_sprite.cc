#include "anya_sprite.h"

#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>

#define TAG "AnyaSprite"

namespace {
// Palette indices
enum : uint8_t {
    BG = 0,
    OUTLINE,
    SKIN,
    SKIN_SHADE,
    HAIR,
    HAIR_SHADE,
    STREAK,
    EYE_WHITE,
    IRIS,
    JACKET,
    TRIM,
    MOUTH,
    BLUSH,
    METAL,
    ARMOR,
    LAPTOP,
    GLOW,
    VISOR,
    RED,
    TEAR,
    kPaletteSize
};

constexpr uint32_t kPaletteRgb[kPaletteSize] = {
    0x0B0F1E,  // BG (matches the ANYA tab portrait panel)
    0x1A1030,  // OUTLINE
    0xF6D2B8,  // SKIN
    0xE0A890,  // SKIN_SHADE
    0x19C3C9,  // HAIR (teal)
    0x0E7C8C,  // HAIR_SHADE
    0xFF2E97,  // STREAK (neon magenta)
    0xFFFFFF,  // EYE_WHITE
    0x2DE2FF,  // IRIS (cyan)
    0x2A2350,  // JACKET
    0xFFD23F,  // TRIM (neon yellow)
    0xB0304A,  // MOUTH
    0xFF8FB1,  // BLUSH
    0x8A93B8,  // METAL
    0xFFC93C,  // ARMOR (gold)
    0x3A3F5A,  // LAPTOP
    0x39FF14,  // GLOW (screen green)
    0xFF2E97,  // VISOR
    0xFF3344,  // RED (anger vein / angry blush)
    0x7FD8FF,  // TEAR (tear / sweat drop)
};

inline uint16_t ToRgb565(uint32_t rgb) {
    return static_cast<uint16_t>(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F));
}
}  // namespace

AnyaSprite::AnyaSprite() {
    pixels_ = static_cast<uint16_t*>(
        heap_caps_malloc(kPixels * kPixels * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (pixels_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate sprite buffer in PSRAM");
        return;
    }
    memset(pixels_, 0, kPixels * kPixels * sizeof(uint16_t));
    dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc_.header.w = kPixels;
    dsc_.header.h = kPixels;
    dsc_.header.stride = kPixels * sizeof(uint16_t);
    dsc_.data_size = kPixels * kPixels * sizeof(uint16_t);
    dsc_.data = reinterpret_cast<const uint8_t*>(pixels_);
}

AnyaSprite::~AnyaSprite() {
    if (pixels_ != nullptr) {
        heap_caps_free(pixels_);
    }
}

lv_obj_t* AnyaSprite::Create(lv_obj_t* parent) {
    image_ = lv_image_create(parent);
    lv_obj_set_size(image_, kPixels, kPixels);
    if (pixels_ != nullptr) {
        Render(Frame{});
        lv_image_set_src(image_, &dsc_);
    }
    return image_;
}

void AnyaSprite::Px(int x, int y, uint8_t c) {
    if (tilt_ != 0 && y < 47) {
        x += tilt_ * (47 - y) / 16;  // tilt the head about the neck
    }
    x += ox_;
    y += oy_;
    if (x >= 0 && x < kSize && y >= 0 && y < kSize) {
        idx_[y * kSize + x] = c;
    }
}

void AnyaSprite::Rect(int x0, int y0, int x1, int y1, uint8_t c) {
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            Px(x, y, c);
        }
    }
}

void AnyaSprite::Ellipse(int cx, int cy, int rx, int ry, uint8_t c) {
    for (int y = -ry; y <= ry; y++) {
        for (int x = -rx; x <= rx; x++) {
            if (x * x * ry * ry + y * y * rx * rx <= rx * rx * ry * ry) {
                Px(cx + x, cy + y, c);
            }
        }
    }
}

void AnyaSprite::Compose(const Frame& f) {
    memset(idx_, BG, sizeof(idx_));
    ox_ = f.offset_x;
    oy_ = f.offset_y;
    tilt_ = f.tilt;  // Px() only shears rows above the neck, so the body stays put
    const bool henshin = f.pose == Pose::kHenshin;
    const uint8_t hair = henshin ? STREAK : HAIR;
    const uint8_t hair_shade = henshin ? HAIR_SHADE : HAIR_SHADE;
    const uint8_t streak = henshin ? ARMOR : STREAK;

    // Back hair: rounded bob framing the face.
    Ellipse(32, 26, 23, 22, OUTLINE);
    Ellipse(32, 26, 22, 21, hair);
    Rect(9, 24, 18, 49, OUTLINE);
    Rect(10, 24, 18, 48, hair);
    Rect(46, 24, 55, 49, OUTLINE);
    Rect(46, 24, 54, 48, hair);
    Rect(10, 44, 14, 48, hair_shade);
    Rect(50, 44, 54, 48, hair_shade);

    // Neck + jacket (high collar with neon trim).
    Rect(28, 44, 36, 51, SKIN_SHADE);
    Rect(14, 51, 50, 63, OUTLINE);
    Rect(15, 52, 49, 63, henshin ? ARMOR : JACKET);
    Rect(24, 51, 40, 54, henshin ? METAL : JACKET);
    for (int y = 52; y < 64; y++) {
        Px(31, y, TRIM);
        Px(32, y, TRIM);
    }
    Rect(15, 52, 22, 53, TRIM);
    Rect(42, 52, 49, 53, TRIM);
    if (henshin) {
        // Shoulder plates + chest core.
        Rect(10, 50, 20, 55, ARMOR);
        Rect(44, 50, 54, 55, ARMOR);
        Rect(10, 50, 20, 50, OUTLINE);
        Rect(44, 50, 54, 50, OUTLINE);
        Ellipse(32, 58, 3, 3, IRIS);
    }

    // Face.
    Ellipse(32, 31, 16, 16, OUTLINE);
    Ellipse(32, 31, 15, 15, SKIN);
    Rect(20, 42, 44, 44, SKIN);
    Rect(22, 45, 42, 45, SKIN_SHADE);

    // Bangs with a jagged fringe and the signature magenta streak.
    Rect(15, 11, 49, 19, hair);
    for (int x = 15; x <= 49; x += 5) {
        for (int d = 0; d < 5; d++) {
            Rect(x, 20 + d, x + 4 - d, 20 + d, hair);
        }
    }
    Rect(22, 10, 25, 24, streak);
    Rect(16, 12, 49, 12, hair_shade);

    // Cyber ear-piece with status LED.
    Rect(14, 28, 17, 36, METAL);
    Px(15, 30, STREAK);
    Px(15, 31, STREAK);
    Rect(14, 36, 21, 37, METAL);  // mic boom

    // Eyes. side = -1 for her right eye (screen left), +1 for the other one;
    // "inner" means toward the nose.
    auto open_eye = [&](int ex) {
        Rect(ex - 3, 28, ex + 3, 34, OUTLINE);
        Rect(ex - 2, 29, ex + 2, 34, EYE_WHITE);
        Rect(ex - 1, 30, ex + 2, 34, IRIS);
        Rect(ex, 31, ex + 1, 33, OUTLINE);
        Px(ex - 1, 30, EYE_WHITE);
        Px(ex + 2, 33, EYE_WHITE);
    };
    auto draw_eye = [&](int ex, int side) {
        const int inner = -side;  // direction toward the nose
        switch (f.eyes) {
            case Eyes::kOpen:
                open_eye(ex);
                break;
            case Eyes::kClosed:
                Rect(ex - 3, 32, ex + 3, 32, OUTLINE);
                Px(ex - 3, 31, OUTLINE);
                break;
            case Eyes::kHappy:  // ^ ^
                Px(ex - 3, 33, OUTLINE);
                Px(ex - 2, 32, OUTLINE);
                Px(ex - 1, 31, OUTLINE);
                Px(ex, 30, OUTLINE);
                Px(ex + 1, 31, OUTLINE);
                Px(ex + 2, 32, OUTLINE);
                Px(ex + 3, 33, OUTLINE);
                break;
            case Eyes::kSad:  // droopy lids, worried brows (inner end raised)
                Rect(ex - 3, 32, ex + 3, 33, OUTLINE);
                Rect(ex - 2, 33, ex + 2, 34, IRIS);
                Px(ex + 3 * side, 34, OUTLINE);  // outer corner droops
                for (int i = 0; i <= 4; i++) {
                    Px(ex + inner * (2 - i), 25 + (i * 2) / 4, OUTLINE);
                }
                break;
            case Eyes::kAngry:  // open eyes cut by furrowed brows (inner end low)
                open_eye(ex);
                for (int i = 0; i <= 6; i++) {
                    int bx = ex + inner * (3 - i);
                    int by = 29 - (i + 1) / 2;  // inner end at y=29, outer at y=26
                    Px(bx, by, OUTLINE);
                    Px(bx, by - 1, OUTLINE);
                    for (int y = by + 1; y <= 29; y++) {
                        Px(bx, y, SKIN);  // lid follows the brow
                    }
                }
                break;
            case Eyes::kFlat:  // half-lidded flat stare
                Rect(ex - 3, 31, ex + 3, 31, OUTLINE);
                Rect(ex - 2, 32, ex + 2, 33, EYE_WHITE);
                Rect(ex - 1, 32, ex + 1, 33, IRIS);
                Rect(ex - 3, 34, ex + 3, 34, OUTLINE);
                Rect(ex - 2, 27, ex + 2, 27, OUTLINE);  // flat brow
                break;
            case Eyes::kCurious:  // one brow up, that eye a little wider
                open_eye(ex);
                if (side > 0) {
                    Rect(ex - 3, 27, ex + 3, 27, OUTLINE);  // widen upward
                    Rect(ex - 2, 28, ex + 2, 28, EYE_WHITE);
                    Px(ex - 3, 28, OUTLINE);
                    Px(ex + 3, 28, OUTLINE);
                    Rect(ex - 2, 24, ex + 2, 24, OUTLINE);  // raised brow
                    Px(ex - 3, 25, OUTLINE);
                    Px(ex + 3, 25, OUTLINE);
                } else {
                    Rect(ex - 2, 26, ex + 2, 26, OUTLINE);
                }
                break;
            case Eyes::kSpiral: {  // @_@ : ring with a rotating gap + centre dot
                static const int8_t kRing[12][2] = {
                    {-1, -3}, {0, -3}, {1, -3}, {2, -2}, {3, -1}, {3, 0},
                    {3, 1},   {2, 2},  {1, 3},  {0, 3},  {-1, 3}, {-2, 2},
                };
                // Remaining ring points close the circle on the left side.
                static const int8_t kRingLeft[4][2] = {{-3, 1}, {-3, 0}, {-3, -1}, {-2, -2}};
                Rect(ex - 3, 28, ex + 3, 34, SKIN);
                int gap = (f.phase * 2 + (side > 0 ? 6 : 0)) % 16;
                for (int i = 0; i < 16; i++) {
                    if (i == gap || i == (gap + 1) % 16) {
                        continue;
                    }
                    const int8_t* pt = i < 12 ? kRing[i] : kRingLeft[i - 12];
                    Px(ex + pt[0], 31 + pt[1], OUTLINE);
                }
                Rect(ex - 1, 30, ex + 1, 32, IRIS);
                Px(ex, 31, OUTLINE);
                break;
            }
        }
    };
    draw_eye(25, -1);
    draw_eye(39, +1);
    if (henshin) {
        Rect(17, 29, 47, 33, VISOR);
        Rect(17, 29, 47, 29, OUTLINE);
        Rect(19, 30, 26, 30, EYE_WHITE);
    }

    // Blush (bigger and red when angry).
    if (f.decor == Decor::kVein) {
        Rect(19, 36, 23, 38, RED);
        Rect(41, 36, 45, 38, RED);
    } else {
        Rect(20, 37, 22, 37, BLUSH);
        Rect(42, 37, 44, 37, BLUSH);
    }

    // Mouth (lip-sync level, or an expression shape).
    switch (f.mouth) {
        case 0:
            Rect(30, 40, 34, 40, MOUTH);
            break;
        case 1:
            Rect(31, 39, 33, 41, OUTLINE);
            Px(32, 40, MOUTH);
            break;
        case 2:
            Rect(30, 39, 34, 42, OUTLINE);
            Rect(31, 40, 33, 42, MOUTH);
            break;
        case 3:  // frown
            Rect(30, 40, 34, 40, MOUTH);
            Px(29, 41, MOUTH);
            Px(35, 41, MOUTH);
            break;
        default:  // 4: wavy (dizzy)
            Px(28, 41, MOUTH);
            Px(29, 40, MOUTH);
            Px(30, 40, MOUTH);
            Px(31, 41, MOUTH);
            Px(32, 41, MOUTH);
            Px(33, 40, MOUTH);
            Px(34, 40, MOUTH);
            Px(35, 41, MOUTH);
            break;
    }

    // Expression marks.
    switch (f.decor) {
        case Decor::kVein:  // cross-shaped anger vein on the temple
            Rect(43, 23, 43, 26, RED);
            Rect(46, 23, 46, 26, RED);
            Rect(42, 24, 47, 24, RED);
            Rect(42, 25, 47, 25, RED);
            Px(44, 24, SKIN);
            Px(45, 25, SKIN);
            break;
        case Decor::kTear:  // tear under her right eye (screen left)
            Px(24, 35, TEAR);
            Rect(23, 36, 25, 38, TEAR);
            Px(24, 39, TEAR);
            Px(22, 37, OUTLINE);
            Px(26, 37, OUTLINE);
            break;
        case Decor::kSweat:  // sweat drop on the side of the head
            Px(50, 18, TEAR);
            Rect(49, 19, 51, 20, TEAR);
            Rect(48, 21, 52, 23, TEAR);
            Rect(49, 24, 51, 24, TEAR);
            Px(48, 20, OUTLINE);
            Px(52, 20, OUTLINE);
            Px(49, 25, OUTLINE);
            Px(51, 25, OUTLINE);
            Px(49, 21, EYE_WHITE);
            break;
        case Decor::kQuestion: {  // "?" with a sparkle, top right
            const int saved_tilt = tilt_;
            tilt_ = 0;
            static const char* kGlyph[7] = {".###.", "#...#", "....#", "...#.", "..#..", ".....", "..#.."};
            for (int y = 0; y < 7; y++) {
                for (int x = 0; x < 5; x++) {
                    if (kGlyph[y][x] == '#') {
                        Px(55 + x, 2 + y, TRIM);
                    }
                }
            }
            int sp = f.phase % 2;  // twinkle
            Px(53, 10 - sp, EYE_WHITE);
            Px(52 + sp, 11, EYE_WHITE);
            Px(54 - sp, 11, EYE_WHITE);
            Px(53, 12 + sp, EYE_WHITE);
            tilt_ = saved_tilt;
            break;
        }
        case Decor::kStars: {  // three little stars orbiting the head
            const int saved_tilt = tilt_;
            tilt_ = 0;
            static const int8_t kOrbit[8][2] = {{32, 2},  {50, 5},  {58, 14}, {50, 22},
                                                {32, 24}, {14, 22}, {6, 14},  {14, 5}};
            for (int k = 0; k < 3; k++) {
                const int8_t* p = kOrbit[(f.phase + k * 3) % 8];
                if (p[1] > 20) {
                    continue;  // behind the face this frame
                }
                Px(p[0], p[1], TRIM);
                Px(p[0] - 1, p[1], TRIM);
                Px(p[0] + 1, p[1], TRIM);
                Px(p[0], p[1] - 1, TRIM);
                Px(p[0], p[1] + 1, TRIM);
            }
            tilt_ = saved_tilt;
            break;
        }
        case Decor::kNone:
            break;
    }

    if (f.pose == Pose::kWorking) {
        // Headphones over the hair + laptop on the desk.
        Ellipse(32, 14, 21, 9, OUTLINE);
        Ellipse(32, 15, 19, 8, hair);
        Rect(8, 24, 15, 36, OUTLINE);
        Rect(9, 25, 14, 35, METAL);
        Rect(49, 24, 56, 36, OUTLINE);
        Rect(50, 25, 55, 35, METAL);
        Px(11, 28, GLOW);
        Px(52, 28, GLOW);
        Rect(12, 50, 52, 63, OUTLINE);
        Rect(13, 51, 51, 63, LAPTOP);
        Rect(15, 53, 49, 61, OUTLINE);
        for (int y = 54; y <= 60; y += 2) {
            Rect(17, y, 17 + ((y * 7) % 25), y, GLOW);
        }
    }
}

void AnyaSprite::Render(const Frame& frame) {
    if (pixels_ == nullptr || (drawn_ && frame == last_)) {
        return;
    }
    Compose(frame);
    static uint16_t palette[kPaletteSize];
    static bool palette_ready = false;
    if (!palette_ready) {
        for (int i = 0; i < kPaletteSize; i++) {
            palette[i] = ToRgb565(kPaletteRgb[i]);
        }
        palette_ready = true;
    }
    for (int y = 0; y < kSize; y++) {
        uint16_t* row0 = pixels_ + (y * kScale) * kPixels;
        uint16_t* row1 = row0 + kPixels;
        for (int x = 0; x < kSize; x++) {
            uint16_t c = palette[idx_[y * kSize + x]];
            row0[x * 2] = c;
            row0[x * 2 + 1] = c;
            row1[x * 2] = c;
            row1[x * 2 + 1] = c;
        }
    }
    last_ = frame;
    drawn_ = true;
    if (image_ != nullptr) {
        // The descriptor points straight at pixels_ (RGB565 needs no decode), so
        // invalidating the widget is enough to redraw the updated frame.
        lv_obj_invalidate(image_);
    }
}

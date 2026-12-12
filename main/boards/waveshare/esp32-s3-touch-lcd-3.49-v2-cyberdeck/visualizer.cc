#include "visualizer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int W = Visualizer::kWidth;
constexpr int H = Visualizer::kHeight;

struct Rgb {
    uint8_t r, g, b;
};

constexpr Rgb Hex(uint32_t c) {
    return {static_cast<uint8_t>(c >> 16), static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)};
}

inline uint16_t To565(Rgb c) {
    return static_cast<uint16_t>(((c.r & 0xF8) << 8) | ((c.g & 0xFC) << 3) | (c.b >> 3));
}

inline Rgb From565(uint16_t v) {
    return {static_cast<uint8_t>((v >> 8) & 0xF8), static_cast<uint8_t>((v >> 3) & 0xFC),
            static_cast<uint8_t>((v << 3) & 0xF8)};
}

inline Rgb Mix(Rgb a, Rgb b, int t256) {  // t256: 0 = a, 256 = b
    return {static_cast<uint8_t>(a.r + ((b.r - a.r) * t256 >> 8)),
            static_cast<uint8_t>(a.g + ((b.g - a.g) * t256 >> 8)),
            static_cast<uint8_t>(a.b + ((b.b - a.b) * t256 >> 8))};
}

inline Rgb Scale(Rgb c, int t256) {
    return {static_cast<uint8_t>(c.r * t256 >> 8), static_cast<uint8_t>(c.g * t256 >> 8),
            static_cast<uint8_t>(c.b * t256 >> 8)};
}

inline uint32_t Hash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

inline void Put(uint16_t* buf, int x, int y, Rgb c) {
    if (x >= 0 && x < W && y >= 0 && y < H) {
        buf[y * W + x] = To565(c);
    }
}

// Additive blend (glow).
inline void Add(uint16_t* buf, int x, int y, Rgb c, int t256 = 256) {
    if (x < 0 || x >= W || y < 0 || y >= H) {
        return;
    }
    Rgb d = From565(buf[y * W + x]);
    d.r = static_cast<uint8_t>(std::min(255, d.r + (c.r * t256 >> 8)));
    d.g = static_cast<uint8_t>(std::min(255, d.g + (c.g * t256 >> 8)));
    d.b = static_cast<uint8_t>(std::min(255, d.b + (c.b * t256 >> 8)));
    buf[y * W + x] = To565(d);
}

void FillRect(uint16_t* buf, int x0, int y0, int x1, int y1, Rgb c) {
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, W - 1);
    y1 = std::min(y1, H - 1);
    uint16_t v = To565(c);
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            buf[y * W + x] = v;
        }
    }
}

void Line(uint16_t* buf, int x0, int y0, int x1, int y1, Rgb c, bool additive = false) {
    int dx = std::abs(x1 - x0);
    int sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0);
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (int guard = 0; guard < 4 * (W + H); guard++) {
        if (additive) {
            Add(buf, x0, y0, c);
        } else {
            Put(buf, x0, y0, c);
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

// 5 x 7 glyphs: 0-9, A-F and katakana-style shapes (original pixel art).
const uint8_t kGlyphs[][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},  // 0
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},  // 1
    {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},  // 2
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},  // 3
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},  // 4
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},  // 5
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},  // 6
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},  // 7
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},  // 8
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},  // 9
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11},  // A
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E},  // B
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E},  // C
    {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C},  // D
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F},  // E
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10},  // F
    {0x1F, 0x01, 0x05, 0x06, 0x04, 0x04, 0x08},  // a-like
    {0x01, 0x02, 0x04, 0x0C, 0x14, 0x04, 0x04},  // i-like
    {0x04, 0x1F, 0x11, 0x01, 0x02, 0x04, 0x08},  // u-like
    {0x00, 0x1F, 0x04, 0x04, 0x04, 0x04, 0x1F},  // e-like
    {0x02, 0x1F, 0x02, 0x06, 0x0A, 0x12, 0x02},  // o-like
    {0x04, 0x1F, 0x05, 0x05, 0x09, 0x09, 0x13},  // ka-like
    {0x08, 0x1F, 0x04, 0x1F, 0x02, 0x02, 0x02},  // ki-like
    {0x08, 0x0F, 0x09, 0x11, 0x01, 0x02, 0x0C},  // ku-like
    {0x10, 0x1F, 0x12, 0x12, 0x02, 0x04, 0x08},  // ke-like
    {0x00, 0x1F, 0x01, 0x01, 0x01, 0x01, 0x1F},  // ko-like
    {0x00, 0x15, 0x15, 0x01, 0x02, 0x04, 0x18},  // tsu-like
    {0x1F, 0x01, 0x01, 0x0F, 0x01, 0x01, 0x1F},  // yo-like
};
constexpr int kGlyphCount = sizeof(kGlyphs) / sizeof(kGlyphs[0]);

void DrawGlyph(uint16_t* buf, int x, int y, int glyph, Rgb c) {
    const uint8_t* g = kGlyphs[glyph % kGlyphCount];
    for (int row = 0; row < 7; row++) {
        for (int col = 0; col < 5; col++) {
            if (g[row] & (0x10 >> col)) {
                Put(buf, x + col, y + row, c);
            }
        }
    }
}

// 8 bands -> value at a fractional position (0..1), linear interpolation.
int BandAt(const uint8_t* bands, float pos) {
    float f = pos * (Visualizer::kBands - 1);
    int i = std::clamp(static_cast<int>(f), 0, Visualizer::kBands - 2);
    float t = f - i;
    return static_cast<int>(bands[i] * (1.0f - t) + bands[i + 1] * t);
}

}  // namespace

const char* Visualizer::ModeName(Mode mode) {
    switch (mode) {
        case Mode::kDrive: return "DRIVE";
        case Mode::kMatrix: return "MATRIX";
        case Mode::kCity: return "CITY";
        default: return "DRIVE";
    }
}

void Visualizer::Render(uint16_t* buf, Mode mode, uint8_t level, const uint8_t* bands,
                        uint32_t dt_ms) {
    if (buf == nullptr) {
        return;
    }
    dt_ms = std::min<uint32_t>(dt_ms, 200);
    t_ms_ += dt_ms;
    dt_s_ = dt_ms / 1000.0f;
    float target = level / 255.0f;
    beat_ += (target - beat_) * (target > beat_ ? 0.6f : 0.15f);  // fast attack, slow release
    uint8_t smoothed[kBands];
    for (int i = 0; i < kBands; i++) {
        uint8_t v = bands != nullptr ? bands[i] : 0;
        peak_[i] = v > peak_[i] ? v : static_cast<uint8_t>(std::max(0, peak_[i] - 12));
        smoothed[i] = peak_[i];
    }
    const float speed = 0.35f + 1.6f * beat_;
    road_phase_ += speed * dt_ms / 1000.0f;
    road_phase_ -= std::floor(road_phase_);
    city_x_ += (12.0f + 50.0f * beat_) * dt_ms / 1000.0f;

    switch (mode) {
        case Mode::kMatrix:
            RenderMatrix(buf, level, smoothed);
            break;
        case Mode::kCity:
            RenderCity(buf, level, smoothed);
            break;
        default:
            RenderDrive(buf, level, smoothed);
            break;
    }
}

// ---------------------------------------------------------------- DRIVE
void Visualizer::RenderDrive(uint16_t* buf, uint8_t level, const uint8_t* bands) {
    (void)level;
    constexpr int kHorizon = 40;
    constexpr int kVpX = W / 2;
    const Rgb sky_top = Hex(0x0A0020), sky_low = Hex(0x5A0F6A);
    const Rgb magenta = Hex(0xFF2E97), cyan = Hex(0x00F0FF), yellow = Hex(0xFFD23F);

    // Sky gradient + a few stars.
    for (int y = 0; y < kHorizon; y++) {
        Rgb c = Mix(sky_top, sky_low, y * 256 / kHorizon);
        uint16_t v = To565(c);
        for (int x = 0; x < W; x++) {
            buf[y * W + x] = v;
        }
    }
    for (int i = 0; i < 14; i++) {
        uint32_t h = Hash(i * 977u + 13u);
        int sx = h % W;
        int sy = (h >> 8) % (kHorizon - 12);
        int tw = ((t_ms_ / 300 + i) % 5 == 0) ? 120 : 220;
        Put(buf, sx, sy, Scale(Hex(0xFFFFFF), tw));
    }

    // Striped synthwave sun.
    constexpr int kSunR = 24;
    for (int y = kHorizon - kSunR; y < kHorizon; y++) {
        int dy = kHorizon - y;
        int stripe = (kHorizon - y);
        if (stripe < 14 && (stripe % 4 == 1 || (stripe < 7 && stripe % 4 == 2))) {
            continue;  // horizontal cut-outs near the horizon
        }
        int half = static_cast<int>(std::sqrt(static_cast<float>(kSunR * kSunR - dy * dy)));
        Rgb c = Mix(yellow, magenta, (y - (kHorizon - kSunR)) * 256 / kSunR);
        for (int x = kVpX - half; x <= kVpX + half; x++) {
            Put(buf, x, y, c);
        }
    }

    // Horizon equalizer bars (16 bars).
    constexpr int kBars = 16;
    const int bar_w = W / kBars;
    for (int i = 0; i < kBars; i++) {
        int v = BandAt(bands, i / static_cast<float>(kBars - 1));
        int hgt = 2 + v * (kHorizon - 6) / 255;
        int x0 = i * bar_w + 2;
        for (int y = kHorizon - hgt; y < kHorizon; y++) {
            int fade = 120 + 136 * (kHorizon - y) / std::max(1, hgt);
            for (int x = x0; x < x0 + bar_w - 4; x++) {
                Add(buf, x, y, Scale(cyan, std::min(fade, 256) / 2));
            }
        }
        Put(buf, x0, kHorizon - hgt, cyan);
        Put(buf, x0 + bar_w - 5, kHorizon - hgt, cyan);
    }

    // Ground.
    FillRect(buf, 0, kHorizon, W - 1, H - 1, Hex(0x0B0016));
    // Perspective grid: horizontal lines move toward the viewer.
    for (int k = 0; k < 12; k++) {
        float z = 1.0f + k - road_phase_;
        if (z < 0.35f) {
            continue;
        }
        int y = kHorizon + static_cast<int>(60.0f / z);
        if (y >= H) {
            continue;
        }
        int bright = std::clamp(static_cast<int>(256 - z * 18), 60, 256);
        for (int x = 0; x < W; x++) {
            Put(buf, x, y, Scale(magenta, bright));
        }
    }
    // Lines converging on the vanishing point.
    for (int i = -7; i <= 7; i++) {
        int bottom_x = kVpX + i * 34;
        Line(buf, kVpX + i * 3, kHorizon, bottom_x, H - 1, Scale(magenta, 170));
    }
    // Horizon glow.
    for (int x = 0; x < W; x++) {
        Put(buf, x, kHorizon, magenta);
        Add(buf, x, kHorizon - 1, Scale(magenta, 90));
    }

    // Road with cyan edges and a moving centre line.
    for (int y = kHorizon + 1; y < H; y++) {
        float t = (y - kHorizon) / static_cast<float>(H - kHorizon);
        int half = 4 + static_cast<int>(t * 46);
        for (int x = kVpX - half; x <= kVpX + half; x++) {
            Put(buf, x, y, Hex(0x14101E));
        }
        Put(buf, kVpX - half, y, cyan);
        Put(buf, kVpX + half, y, cyan);
        Add(buf, kVpX - half - 1, y, Scale(cyan, 80));
        Add(buf, kVpX + half + 1, y, Scale(cyan, 80));
        float z = 60.0f / std::max(1, y - kHorizon);
        if (static_cast<int>((z + road_phase_) * 2.0f) % 2 == 0) {
            Put(buf, kVpX, y, yellow);
        }
    }

    // Rear view of the car (bounces on the beat), tail-light trails behind it.
    const int bounce = beat_ > 0.55f ? -1 : 0;
    const int cx = kVpX;
    const int cy = 80 + bounce;  // top of the body
    const Rgb body = Hex(0x1C1030), outline = magenta, glass = Hex(0x2DE2FF);
    const Rgb red = Hex(0xFF2030);
    // Tail-light trails: streaks toward the viewer, fading, longer when loud.
    int trail = 6 + static_cast<int>(beat_ * 14);
    for (int s = 0; s < trail; s++) {
        int fade = 220 - s * 200 / trail;
        for (int side = -1; side <= 1; side += 2) {
            int tx = cx + side * (17 + s / 3);
            Add(buf, tx, cy + 9 + s, Scale(red, fade));
            Add(buf, tx + side, cy + 9 + s, Scale(red, fade / 2));
        }
    }
    // Wheels.
    FillRect(buf, cx - 22, cy + 12, cx - 15, cy + 17, Hex(0x050308));
    FillRect(buf, cx + 15, cy + 12, cx + 22, cy + 17, Hex(0x050308));
    // Body: lower block + cabin trapezoid.
    FillRect(buf, cx - 23, cy + 4, cx + 23, cy + 13, body);
    for (int y = cy - 4; y < cy + 4; y++) {
        int half = 12 + (y - (cy - 4));
        FillRect(buf, cx - half, y, cx + half, y, body);
    }
    // Rear window.
    for (int y = cy - 3; y < cy + 2; y++) {
        int half = 10 + (y - (cy - 3));
        for (int x = cx - half; x <= cx + half; x++) {
            Put(buf, x, y, Mix(body, glass, 90 + (y - cy + 3) * 20));
        }
    }
    // Outline + spoiler.
    Line(buf, cx - 23, cy + 4, cx + 23, cy + 4, outline);
    Line(buf, cx - 12, cy - 4, cx + 12, cy - 4, outline);
    Line(buf, cx - 12, cy - 4, cx - 20, cy + 4, outline);
    Line(buf, cx + 12, cy - 4, cx + 20, cy + 4, outline);
    Line(buf, cx - 25, cy + 3, cx + 25, cy + 3, Hex(0x8A93B8));
    // Tail-light bar with glow (brighter on the beat).
    int glow = 150 + static_cast<int>(beat_ * 106);
    for (int x = cx - 21; x <= cx + 21; x++) {
        bool lamp = x < cx - 10 || x > cx + 10;
        Put(buf, x, cy + 7, lamp ? red : Scale(red, 110));
        if (lamp) {
            Add(buf, x, cy + 6, Scale(red, glow / 2));
            Add(buf, x, cy + 8, Scale(red, glow / 2));
        }
    }
    // Plate.
    FillRect(buf, cx - 5, cy + 9, cx + 5, cy + 11, Hex(0xE8F7FF));
}

// ---------------------------------------------------------------- MATRIX
void Visualizer::RenderMatrix(uint16_t* buf, uint8_t level, const uint8_t* bands) {
    (void)level;
    constexpr int kCell = 8;
    constexpr int kRows = (H + kCell - 1) / kCell;
    if (!matrix_init_) {
        for (int c = 0; c < kCols; c++) {
            uint32_t h = Hash(c * 7919u + 1u);
            head_[c] = -static_cast<float>(h % (kRows * 2));
            speed_[c] = 4.0f + (h >> 8) % 7;
            length_[c] = static_cast<uint8_t>(5 + (h >> 16) % 8);
        }
        matrix_init_ = true;
    }
    // Dark background with a faint green scanline tint.
    for (int y = 0; y < H; y++) {
        uint16_t v = To565((y & 1) ? Hex(0x000804) : Hex(0x000A06));
        for (int x = 0; x < W; x++) {
            buf[y * W + x] = v;
        }
    }
    const Rgb green = Hex(0x39FF14), cyan = Hex(0x00F0FF), white = Hex(0xE8FFF0);
    const float dt = dt_s_;
    for (int c = 0; c < kCols; c++) {
        int band = bands[c * kBands / kCols];
        head_[c] += speed_[c] * dt * (0.6f + beat_ * 1.8f + band / 400.0f);
        if (head_[c] - length_[c] > kRows) {
            uint32_t h = Hash(c * 31u + t_ms_);
            head_[c] = -static_cast<float>(h % 6);
            speed_[c] = 4.0f + (h >> 8) % 7;
            length_[c] = static_cast<uint8_t>(5 + (h >> 16) % 8);
        }
        int head_row = static_cast<int>(head_[c]);
        Rgb tint = (c % 3 == 0) ? cyan : green;
        for (int k = 0; k < length_[c]; k++) {
            int row = head_row - k;
            if (row < 0 || row >= kRows) {
                continue;
            }
            // Glyphs mutate now and then.
            uint32_t g = Hash(c * 131u + row * 17u + (t_ms_ / (k == 0 ? 90 : 400)));
            Rgb col;
            if (k == 0) {
                // Leading head: white-hot, pulses with the beat.
                col = Mix(white, tint, static_cast<int>(60 - beat_ * 60));
            } else {
                int fade = 230 - k * 200 / length_[c];
                col = Scale(tint, fade);
            }
            int x = c * kCell + 1;
            int y = row * kCell;
            DrawGlyph(buf, x, y, static_cast<int>(g % kGlyphCount), col);
            if (k == 0 && beat_ > 0.45f) {
                // Bloom around a loud head.
                for (int gx = -1; gx <= 6; gx++) {
                    Add(buf, x + gx, y - 1, Scale(tint, 60));
                    Add(buf, x + gx, y + 7, Scale(tint, 60));
                }
            }
        }
    }
}

// ---------------------------------------------------------------- CITY
void Visualizer::RenderCity(uint16_t* buf, uint8_t level, const uint8_t* bands) {
    (void)level;
    const Rgb sky_top = Hex(0x050818), sky_low = Hex(0x3A1450);
    for (int y = 0; y < H; y++) {
        uint16_t v = To565(Mix(sky_top, sky_low, y * 256 / H));
        for (int x = 0; x < W; x++) {
            buf[y * W + x] = v;
        }
    }
    for (int i = 0; i < 18; i++) {
        uint32_t h = Hash(i * 613u + 7u);
        Put(buf, h % W, (h >> 9) % 40, Scale(Hex(0xFFFFFF), 120 + (h >> 20) % 100));
    }
    // Moon.
    for (int dy = -6; dy <= 6; dy++) {
        for (int dx = -6; dx <= 6; dx++) {
            if (dx * dx + dy * dy <= 36 && (dx + 3) * (dx + 3) + (dy - 1) * (dy - 1) > 25) {
                Put(buf, 168 + dx, 14 + dy, Hex(0xFFE8B0));
            }
        }
    }

    struct Layer {
        float speed;
        int unit;      // building width step
        int min_h, max_h;
        Rgb body;
        int window_chance;  // out of 16
        uint32_t seed;
    };
    const Layer layers[3] = {
        {0.25f, 14, 30, 60, Hex(0x161A34), 3, 11u},
        {0.55f, 20, 22, 55, Hex(0x241A44), 7, 23u},
        {1.00f, 28, 14, 38, Hex(0x07060E), 4, 37u},
    };
    const Rgb win_yellow = Hex(0xFFD23F), win_cyan = Hex(0x00F0FF);
    const Rgb neon[3] = {Hex(0xFF2E97), Hex(0x00F0FF), Hex(0x39FF14)};

    for (int li = 0; li < 3; li++) {
        const Layer& L = layers[li];
        float cam = city_x_ * L.speed;
        int first = static_cast<int>(std::floor(cam / L.unit)) - 1;
        int offset = static_cast<int>(cam) % L.unit;
        for (int b = 0; b < W / L.unit + 3; b++) {
            uint32_t id = static_cast<uint32_t>(first + b);
            uint32_t h = Hash(id * 2654435761u + L.seed);
            int bw = L.unit - 2 - static_cast<int>(h % 4);
            int bh = L.min_h + static_cast<int>((h >> 4) % (L.max_h - L.min_h));
            int x0 = (b - 1) * L.unit - offset;
            int top = H - bh;
            FillRect(buf, x0, top, x0 + bw, H - 1, L.body);
            // Windows.
            for (int wy = top + 3; wy < H - 2; wy += 4) {
                for (int wx = x0 + 2; wx < x0 + bw - 1; wx += 3) {
                    uint32_t wh = Hash(id * 977u + wy * 31u + wx * 7u + L.seed);
                    if (static_cast<int>(wh % 16) >= L.window_chance) {
                        continue;
                    }
                    bool flicker = (wh >> 8) % 23 == 0 && (t_ms_ / 250 + wh) % 3 == 0;
                    if (flicker) {
                        continue;
                    }
                    Rgb wc = ((wh >> 12) % 4 == 0) ? win_cyan : win_yellow;
                    int dim = li == 0 ? 110 : (li == 1 ? 200 : 230);
                    Put(buf, wx, wy, Scale(wc, dim));
                    if (li > 0) {
                        Put(buf, wx + 1, wy, Scale(wc, dim));
                    }
                }
            }
            if (li == 2) {
                // Neon sign on some near buildings.
                if ((h >> 12) % 3 == 0) {
                    Rgb nc = neon[(h >> 14) % 3];
                    int sy = top + 4 + static_cast<int>((h >> 16) % 6);
                    int pulse = ((t_ms_ / 500 + h) % 4 == 0) ? 140 : 256;
                    FillRect(buf, x0 + 3, sy, x0 + bw - 3, sy + 3, Scale(nc, pulse));
                    for (int x = x0 + 2; x <= x0 + bw - 2; x++) {
                        Add(buf, x, sy - 1, Scale(nc, 70));
                        Add(buf, x, sy + 4, Scale(nc, 70));
                    }
                }
                // Rooftop EQ tower reacting to one band.
                int band = bands[id % kBands];
                int tower = 2 + band * 26 / 255;
                int tx = x0 + bw / 2;
                Rgb tc = neon[id % 3];
                for (int y = top - tower; y < top; y++) {
                    Put(buf, tx, y, tc);
                    Put(buf, tx - 1, y, Scale(tc, 120));
                    Put(buf, tx + 1, y, Scale(tc, 120));
                }
                Add(buf, tx, top - tower - 1, Hex(0xFFFFFF));
                Add(buf, tx - 1, top - tower - 1, Scale(tc, 160));
                Add(buf, tx + 1, top - tower - 1, Scale(tc, 160));
            }
        }
        if (li == 1) {
            // Flying traffic between the mid and near layers.
            if (!city_init_) {
                for (int i = 0; i < kCars; i++) {
                    car_x_[i] = static_cast<float>(Hash(i + 99u) % W);
                }
                city_init_ = true;
            }
            for (int i = 0; i < kCars; i++) {
                bool right = i % 2 == 0;
                float v = (30.0f + (Hash(i + 5u) % 40)) * (0.7f + beat_);
                car_x_[i] += (right ? 1.0f : -1.0f) * v * dt_s_;
                if (car_x_[i] > W + 30) car_x_[i] = -30;
                if (car_x_[i] < -30) car_x_[i] = W + 30;
                int y = 30 + i * 7;
                Rgb head = right ? Hex(0xFFFFFF) : Hex(0xFF2030);
                int x = static_cast<int>(car_x_[i]);
                for (int s = 0; s < 18; s++) {
                    int tx = right ? x - s : x + s;
                    Add(buf, tx, y, Scale(head, 230 - s * 12));
                }
                Put(buf, x, y, head);
            }
        }
    }
}

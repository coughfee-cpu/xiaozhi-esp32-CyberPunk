#ifndef CYBERDECK_ANYA_SPRITE_H
#define CYBERDECK_ANYA_SPRITE_H

#include <cstdint>

#include <lvgl.h>

// Procedural 64x64 pixel-art portrait of Cyberpunk Anya / 小雯 (original design:
// teal bob, magenta streak, cyber ear-piece), rendered 2x into a 128x128 RGB565
// image held in PSRAM. Each call to Render() redraws only when the frame changed.
class AnyaSprite {
public:
    enum class Pose : uint8_t { kNormal, kWorking, kHenshin };
    // kSad: droopy lids + worried brows; kAngry: open eyes under furrowed brows;
    // kFlat: half-lidded stare; kCurious: one brow raised, wide eye;
    // kSpiral: dizzy "@_@" (rotates with Frame::phase).
    enum class Eyes : uint8_t { kOpen, kClosed, kHappy, kSad, kAngry, kFlat, kCurious, kSpiral };
    // Extra marks drawn on top: anger vein + red blush, tear drop, sweat drop,
    // "?" sparkle, or dizzy stars circling the head.
    enum class Decor : uint8_t { kNone, kVein, kTear, kSweat, kQuestion, kStars };

    struct Frame {
        Pose pose = Pose::kNormal;
        Eyes eyes = Eyes::kOpen;
        Decor decor = Decor::kNone;
        uint8_t mouth = 0;    // 0 closed, 1 small, 2 open (lip-sync), 3 frown, 4 wavy
        int8_t offset_x = 0;  // idle fidget / restless sway, in sprite pixels
        int8_t offset_y = 0;
        int8_t tilt = 0;      // head tilt (-2..2): shears the head, not the body
        uint8_t phase = 0;    // animation phase for spiral eyes / dizzy stars
        bool operator==(const Frame& o) const {
            return pose == o.pose && eyes == o.eyes && decor == o.decor && mouth == o.mouth &&
                   offset_x == o.offset_x && offset_y == o.offset_y && tilt == o.tilt &&
                   phase == o.phase;
        }
    };

    static constexpr int kSize = 64;
    static constexpr int kScale = 2;
    static constexpr int kPixels = kSize * kScale;  // 128

    AnyaSprite();
    ~AnyaSprite();

    // Creates the lv_image under parent. Call with the LVGL lock held.
    lv_obj_t* Create(lv_obj_t* parent);
    // Redraws if needed. Call with the LVGL lock held.
    void Render(const Frame& frame);
    lv_obj_t* obj() const { return image_; }

private:
    void Compose(const Frame& f);
    void Rect(int x0, int y0, int x1, int y1, uint8_t c);
    void Ellipse(int cx, int cy, int rx, int ry, uint8_t c);
    void Px(int x, int y, uint8_t c);

    uint8_t idx_[kSize * kSize];
    uint16_t* pixels_ = nullptr;
    lv_image_dsc_t dsc_ = {};
    lv_obj_t* image_ = nullptr;
    Frame last_ = {};
    bool drawn_ = false;
    int ox_ = 0;
    int oy_ = 0;
    int tilt_ = 0;
};

#endif  // CYBERDECK_ANYA_SPRITE_H

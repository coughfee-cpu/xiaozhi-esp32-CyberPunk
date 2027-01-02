#ifndef CYBERDECK_RPG_CONTROLS_H
#define CYBERDECK_RPG_CONTROLS_H

#include <algorithm>
#include <cstdint>
#include <cstdlib>

#include "rpg_types.h"

// [ RPG ] v2 on-screen controls (PR C, pure C++, host-tested by
// test_cyberdeck_rpg.py). The view is one full-width 640 x 150 image: the
// world with the controls drawn over its bottom band, laid out like the HUD
// mockup (D-pad bottom-left; HP / MP / EXP bars and a 4-slot quick bar
// bottom-centre, under the feet line; JUMP / EVADE / ATTACK bottom-right).
//
// Thumb rules (mobile touch: >= 44 px targets, feedback on every press, no
// precise timing):
// - every hit box is >= 44 px on both sides and no two overlap (static_assert
//   below, tested); the visible skins are smaller and sit inside them;
// - the D-pad is one 124 x 98 region split into four sectors by the angle
//   from its centre (a rolling thumb changes direction without lifting);
// - the panel reports ONE touch point (LVGL pointer), so a press that starts
//   on a control owns the touch until release (capture), holding ATTACK
//   keeps attacking, and a quick DOWN tap on a one-way ledge drops through
//   (DOWN + JUMP needs two fingers);
// - JUMP / EVADE / ATTACK / SKILL fire on press-down (no release wait); the
//   quick bar's potions and MENU fire on release inside the slot, so a thumb
//   sliding over them never drinks a potion or opens the drawer;
// - the top-left 76 x 12 px belongs to the hub's back sign (rule 52), so no
//   control sits there.
namespace rpg::controls {

constexpr int kViewW = 640;
constexpr int kViewH = 150;

struct Rect {
    int16_t x = 0, y = 0, w = 0, h = 0;
    constexpr bool Contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    constexpr bool Inside(const Rect& o) const { return x >= o.x && y >= o.y && x + w <= o.x + o.w && y + h <= o.y + o.h; }
    constexpr bool Overlaps(const Rect& o) const { return x < o.x + o.w && o.x < x + w && y < o.y + o.h && o.y < y + h; }
    constexpr int cx() const { return x + w / 2; }
    constexpr int cy() const { return y + h / 2; }
};

enum class Control : uint8_t {
    kNone = 0, kDpad, kSkill, kHpPotion, kMpPotion, kMenu, kJump, kEvade, kAttack,
    kQuest,  // PR D: the quest tracker pill (top centre): opens the quest log on release
    kWorld
};
constexpr int kControls = 11;
constexpr Control kLastControl = Control::kQuest;  // the last control with a hit box
enum class Dir : uint8_t { kNone = 0, kLeft, kRight, kUp, kDown };

// ---- layout (view coordinates) ------------------------------------------------
// D-pad: four 28 px keys around (46, 104); the whole region is the hit box.
constexpr int kDpadCx = 46, kDpadCy = 104, kDpadKey = 28, kDpadStep = 29;
constexpr Rect kDpadHit{0, 52, 124, 98};
constexpr int kDpadDeadZone = 8;  // px from the centre: keep the last direction
constexpr Rect DpadKey(Dir d) {
    const int o = kDpadKey / 2;
    return d == Dir::kLeft    ? Rect{int16_t(kDpadCx - kDpadStep - o), int16_t(kDpadCy - o), kDpadKey, kDpadKey}
           : d == Dir::kRight ? Rect{int16_t(kDpadCx + kDpadStep - o), int16_t(kDpadCy - o), kDpadKey, kDpadKey}
           : d == Dir::kUp    ? Rect{int16_t(kDpadCx - o), int16_t(kDpadCy - kDpadStep - o), kDpadKey, kDpadKey}
           : d == Dir::kDown  ? Rect{int16_t(kDpadCx - o), int16_t(kDpadCy + kDpadStep - o), kDpadKey, kDpadKey}
                              : Rect{};
}
// HP / MP / EXP bars (display only), under the feet line.
constexpr Rect kBars{130, 116, 92, 30};
// Quick bar: SKILL, HP potion, MP potion, MENU. 46 x 50 hit boxes, 34 px skins.
constexpr int kSlots = 4;
constexpr int kSlotX0 = 226, kSlotStep = 46, kSlotHitY = 100, kSlotHitH = 50, kSlotSkin = 34, kSlotSkinY = 112;
constexpr Control kSlotControl[kSlots] = {Control::kSkill, Control::kHpPotion, Control::kMpPotion, Control::kMenu};
constexpr Rect SlotHit(int i) { return Rect{int16_t(kSlotX0 + i * kSlotStep), kSlotHitY, kSlotStep, kSlotHitH}; }
constexpr Rect SlotSkin(int i) {
    return Rect{int16_t(kSlotX0 + i * kSlotStep + (kSlotStep - kSlotSkin) / 2), kSlotSkinY, kSlotSkin, kSlotSkin};
}
// Action buttons: 76 x 90 columns, round skins (the rect bounds the circle).
constexpr Rect kJumpHit{412, 60, 76, 90};
constexpr Rect kEvadeHit{488, 60, 76, 90};
constexpr Rect kAttackHit{564, 60, 76, 90};
constexpr Rect kJumpSkin{429, 103, 42, 42};
constexpr Rect kEvadeSkin{505, 103, 42, 42};
constexpr Rect kAttackSkin{576, 92, 52, 52};
// PR D: quest tracker pill, top centre: a thin 168 x 14 skin (the active
// quest and its progress) inside a 176 x 44 hit box, clear of the back sign
// and of every bottom control. Fires on release inside, like MENU.
constexpr Rect kQuestHit{232, 0, 176, 44};
constexpr Rect kQuestSkin{236, 2, 168, 14};
// The hub back sign's corner (rule 52): nothing tappable of ours there.
constexpr Rect kBackCorner{0, 0, 76, 12};

constexpr int kMinTarget = 44;  // px, both sides of every hit box

constexpr Rect HitOf(Control c) {
    switch (c) {
        case Control::kDpad: return kDpadHit;
        case Control::kSkill: return SlotHit(0);
        case Control::kHpPotion: return SlotHit(1);
        case Control::kMpPotion: return SlotHit(2);
        case Control::kMenu: return SlotHit(3);
        case Control::kJump: return kJumpHit;
        case Control::kEvade: return kEvadeHit;
        case Control::kAttack: return kAttackHit;
        case Control::kQuest: return kQuestHit;
        default: return Rect{};
    }
}
constexpr Rect SkinOf(Control c) {
    switch (c) {
        case Control::kSkill: return SlotSkin(0);
        case Control::kHpPotion: return SlotSkin(1);
        case Control::kMpPotion: return SlotSkin(2);
        case Control::kMenu: return SlotSkin(3);
        case Control::kJump: return kJumpSkin;
        case Control::kEvade: return kEvadeSkin;
        case Control::kAttack: return kAttackSkin;
        case Control::kQuest: return kQuestSkin;
        default: return Rect{};
    }
}
constexpr bool RoundSkin(Control c) { return c == Control::kJump || c == Control::kEvade || c == Control::kAttack; }

// The control under a touch (kWorld = the scene: talk / take a portal).
constexpr Control HitTest(int x, int y) {
    for (int i = 1; i <= static_cast<int>(kLastControl); i++) {
        if (HitOf(static_cast<Control>(i)).Contains(x, y)) return static_cast<Control>(i);
    }
    return x >= 0 && y >= 0 && x < kViewW && y < kViewH ? Control::kWorld : Control::kNone;
}

// D-pad sector by the dominant axis (horizontal wins ties: walking is the
// main use). Inside the dead zone the previous direction is kept.
constexpr Dir DpadDirOf(int x, int y, Dir prev) {
    const int dx = x - kDpadCx, dy = y - kDpadCy;
    if (dx * dx + dy * dy <= kDpadDeadZone * kDpadDeadZone) return prev;
    const int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (ax >= ay) return dx < 0 ? Dir::kLeft : Dir::kRight;
    return dy < 0 ? Dir::kUp : Dir::kDown;
}

// ---- skin fitting ----------------------------------------------------------------
// The icon area of a skin: a round skin's inscribed square (side d * 0.7071,
// floored) or a square skin minus its 2 px border; then `pad` px more.
constexpr int kSkinBorder = 2;
constexpr int kIconPad = 2;
constexpr Rect InnerOf(const Rect& skin, bool round, int pad = kIconPad) {
    if (round) {
        const int d = std::min(skin.w, skin.h);
        const int side = d * 7071 / 10000 - 2 * pad;
        return Rect{int16_t(skin.cx() - side / 2), int16_t(skin.cy() - side / 2), int16_t(side), int16_t(side)};
    }
    const int b = kSkinBorder + pad;
    return Rect{int16_t(skin.x + b), int16_t(skin.y + b), int16_t(skin.w - 2 * b), int16_t(skin.h - 2 * b)};
}
// Integer nearest-neighbour fit: the biggest whole scale that fits, centred;
// an icon bigger than the area is clipped around its centre (src_x / src_y =
// first source pixel), never squeezed.
struct IconFit {
    int scale = 1;
    int x = 0, y = 0, w = 0, h = 0;   // destination rect
    int src_x = 0, src_y = 0;         // first source pixel (clip)
    bool clipped = false;
};
constexpr IconFit FitIcon(int iw, int ih, const Rect& inner) {
    IconFit f;
    if (iw <= 0 || ih <= 0 || inner.w <= 0 || inner.h <= 0) return f;
    const int s = std::min(inner.w / iw, inner.h / ih);
    if (s >= 1) {
        f.scale = s;
        f.w = iw * s;
        f.h = ih * s;
    } else {
        f.clipped = true;
        f.w = std::min<int>(iw, inner.w);
        f.h = std::min<int>(ih, inner.h);
        f.src_x = (iw - f.w) / 2;
        f.src_y = (ih - f.h) / 2;
    }
    f.x = inner.x + (inner.w - f.w) / 2;
    f.y = inner.y + (inner.h - f.h) / 2;
    return f;
}
// A quick-bar slot keeps its bottom 8 px for the count / cost micro text (3 x 5
// font), so the icon area stops above it and the two never overlap.
constexpr int kSlotTextH = 8;
constexpr Rect SlotIconArea(const Rect& skin) {
    const Rect in = InnerOf(skin, false);
    return Rect{in.x, in.y, in.w, int16_t(in.h - kSlotTextH)};
}
constexpr Rect SlotTextArea(const Rect& skin) {
    const Rect in = InnerOf(skin, false);
    return Rect{in.x, int16_t(in.y + in.h - kSlotTextH + 2), in.w, int16_t(kSlotTextH - 2)};
}

// ---- input mapping ------------------------------------------------------------
constexpr uint32_t kTapMs = 250;       // DOWN shorter than this = drop through
constexpr uint32_t kFlashMs = 140;     // a quick tap still shows its pressed skin
constexpr int kSlideSlopPx = 8;        // a released slot tap may wander this far
// PR #72: a LEFT / RIGHT tap shorter than this still walks (and turns) for
// this long from its press: with an 80 ms touch gap a press + release could
// arrive between two engine steps and the tap did nothing at all.
constexpr uint32_t kMinWalkMs = 60;
// PR #77: past the pad's right edge a LEFT / RIGHT walk keeps its direction
// only in the lane up to the end of JUMP (the quick bar and JUMP sit on the
// way there, so slide-to-jump still works); from the EVADE column on, the
// thumb is parked on the buttons and the hero stops. Back inside the pad the
// direction follows the thumb again.
constexpr int kSlideLaneEndX = kEvadeHit.x;
// PR #77: `RPG hold:` diagnostic when one direction is held this long.
constexpr uint32_t kLongHoldMs = 1500;

// PR D.1: elapsed ms from `start` to `now` on the same UI tick clock, 0 when
// `start` is ahead (a fresh pre-step read stamps a touch after the tick's own
// `now`: `now - start` used to wrap to 4294967294). Wrap-safe across the
// 49-day tick rollover: a gap is at most 2^31 - 1 ms.
constexpr uint32_t Since(uint32_t now, uint32_t start) {
    const uint32_t d = now - start;
    return d < 0x80000000u ? d : 0;
}

constexpr uint8_t PressBit(Press p) { return static_cast<uint8_t>(1u << static_cast<int>(p)); }

// Touch samples in, engine holds / presses out. The page feeds Down on
// LV_EVENT_PRESSED, Move on PRESSING, Up on RELEASED / PRESS_LOST, Cancel when
// the drawer opens or the tab hides; after each call (and every page tick) it
// sends hold() to Engine::SetHold and each bit of TakePresses() to
// PressButton, and handles TakeMenu() / TakePotion().
class Mapper {
public:
    void Down(int x, int y, uint32_t now) {
        Cancel();
        now_hint_ = now;
        active_ = HitTest(x, y);
        down_ms_ = now;
        x0_ = x;
        y0_ = y;
        last_x_ = x;
        last_y_ = y;
        inside_ = true;
        switch (active_) {
            case Control::kDpad:
                SetDir(DpadDirOf(x, y, Dir::kNone));
                break;
            case Control::kJump: presses_ |= PressBit(Press::kJump); break;
            case Control::kEvade: presses_ |= PressBit(Press::kEvade); break;
            case Control::kAttack:
                presses_ |= PressBit(Press::kAttack);
                attack_held_ = true;
                break;
            case Control::kSkill: presses_ |= PressBit(Press::kSkill); break;
            case Control::kWorld: presses_ |= PressBit(Press::kInteract); break;
            default: break;  // potions / MENU wait for the release
        }
        Flash(active_, now);
    }
    void Move(int x, int y, uint32_t now) {
        if (active_ == Control::kNone) return;
        now_hint_ = now;
        last_x_ = x;
        last_y_ = y;
        if (active_ == Control::kDpad) {
            // PR #73: slide-to-jump. A walking thumb that slides onto JUMP
            // jumps once per entry and keeps its direction (the engine carries
            // it through the arc), so one finger can run and jump.
            const bool in_jump = kJumpHit.Contains(x, y);
            if (in_jump && !slid_jump_) {
                presses_ |= PressBit(Press::kJump);
                Flash(Control::kJump, now);
            }
            slid_jump_ = in_jump;
            // PR #73: past the pad's right edge (toward the buttons) a LEFT /
            // RIGHT walk keeps its direction; inside the pad, and above /
            // below / left of it, the direction follows the thumb (PR C).
            // PR #77: only up to the end of JUMP (kSlideLaneEndX); a thumb
            // resting on EVADE / ATTACK no longer keeps the hero walking.
            if (x >= kDpadHit.x + kDpadHit.w) {
                if (x >= kSlideLaneEndX) {
                    if (dir_ != Dir::kNone) dir_changed_ = true;
                    SetDir(Dir::kNone);  // parked on the buttons: stop (still captured)
                    parked_ = true;
                    return;
                }
                if (dir_ == Dir::kLeft || dir_ == Dir::kRight) return;
                if (parked_) return;  // back from the buttons: stay stopped until the pad
            }
            parked_ = false;
            // Captured: the direction follows the thumb even past the region.
            const Dir d = DpadDirOf(x, y, dir_);
            if (d != dir_) dir_changed_ = true;
            SetDir(d);
            return;
        }
        const Rect hit = HitOf(active_);
        inside_ = hit.Contains(x, y) ||
                  (std::abs(x - x0_) <= kSlideSlopPx && std::abs(y - y0_) <= kSlideSlopPx);
        if (active_ == Control::kAttack) attack_held_ = inside_;
    }
    void Up(uint32_t now) {
        if (active_ == Control::kDpad && dir_ == Dir::kDown && !dir_changed_ && Since(now, down_ms_) < kTapMs) {
            presses_ |= PressBit(Press::kDrop);  // quick DOWN tap: drop through a ledge
        }
        tap_hold_ = 0;
        if (active_ == Control::kDpad && (dir_ == Dir::kLeft || dir_ == Dir::kRight) && Since(now, down_ms_) < kMinWalkMs) {
            tap_hold_ = hold_;  // the released direction alone, never the other one
            tap_until_ = down_ms_ + kMinWalkMs;
        }
        if (inside_) {
            if (active_ == Control::kMenu) menu_ = true;
            if (active_ == Control::kQuest) quest_ = true;
            if (active_ == Control::kHpPotion) potion_ = 1;
            if (active_ == Control::kMpPotion) potion_ = 2;
        }
        active_ = Control::kNone;
        dir_ = Dir::kNone;
        hold_ = 0;
        attack_held_ = false;
        dir_changed_ = false;
        slid_jump_ = false;
        parked_ = false;
    }
    void Cancel() {
        parked_ = false;
        active_ = Control::kNone;
        dir_ = Dir::kNone;
        hold_ = 0;
        tap_hold_ = 0;
        attack_held_ = false;
        dir_changed_ = false;
        slid_jump_ = false;
        inside_ = false;
        presses_ = 0;
        menu_ = false;
        quest_ = false;
        potion_ = 0;
    }

    uint8_t hold() const { return hold_; }
    // What the engine holds at `now`: the live direction, else a short tap's
    // direction until kMinWalkMs after its press. A new press replaces it.
    uint8_t HoldAt(uint32_t now) const {
        if (active_ != Control::kNone || tap_hold_ == 0) return hold_;
        return now - tap_until_ < 0x80000000u ? 0 : tap_hold_;  // now >= tap_until_: over
    }
    // One-shot presses since the last call. A held ATTACK re-arms its press on
    // every call, so the engine swings again as soon as its cooldown allows.
    uint8_t TakePresses() {
        const uint8_t p = static_cast<uint8_t>(presses_ | (attack_held_ ? PressBit(Press::kAttack) : 0));
        presses_ = 0;
        return p;
    }
    bool TakeMenu() {
        const bool m = menu_;
        menu_ = false;
        return m;
    }
    bool TakeQuest() {  // PR D: the tracker pill was tapped
        const bool q = quest_;
        quest_ = false;
        return q;
    }
    int TakePotion() {  // 0 none, 1 HP, 2 MP
        const int p = potion_;
        potion_ = 0;
        return p;
    }

    Control active() const { return active_; }
    Dir dir() const { return dir_; }
    // PR #77 (RPG hold diagnostic): the last touch point and how long the
    // current direction has been held (0 with none).
    int last_x() const { return last_x_; }
    int last_y() const { return last_y_; }
    uint32_t HeldFor(uint32_t now) const { return dir_ == Dir::kNone ? 0 : Since(now, dir_ms_); }
    bool attack_held() const { return attack_held_; }
    // Pressed skin: held now, or tapped less than kFlashMs ago.
    bool Pressed(Control c, uint32_t now) const {
        if (c == Control::kNone || c == Control::kWorld) return false;
        if (active_ == c && (inside_ || c == Control::kDpad)) return true;
        return Since(now, flash_ms_[static_cast<int>(c)]) < kFlashMs && flash_ms_[static_cast<int>(c)] != 0;
    }

private:
    void SetDir(Dir d) {
        const bool new_up = d == Dir::kUp && dir_ != Dir::kUp;
        if (d != dir_) dir_ms_ = now_hint_;
        dir_ = d;
        hold_ = d == Dir::kLeft    ? kHoldLeft
                : d == Dir::kRight ? kHoldRight
                : d == Dir::kUp    ? kHoldUp
                : d == Dir::kDown  ? kHoldDown
                                   : 0;
        if (new_up) presses_ |= PressBit(Press::kInteract);  // UP: climb, talk, take a portal
    }
    void Flash(Control c, uint32_t now) {
        if (c != Control::kNone && c != Control::kWorld) flash_ms_[static_cast<int>(c)] = now == 0 ? 1 : now;
    }

    Control active_ = Control::kNone;
    Dir dir_ = Dir::kNone;
    uint8_t hold_ = 0;
    uint8_t tap_hold_ = 0;      // PR #72: a short LEFT / RIGHT tap (kMinWalkMs)
    uint32_t tap_until_ = 0;
    uint8_t presses_ = 0;
    bool attack_held_ = false;
    bool dir_changed_ = false;
    bool slid_jump_ = false;    // PR #73: the D-pad thumb is on JUMP
    bool parked_ = false;       // PR #77: slid past the lane onto EVADE / ATTACK
    int last_x_ = 0, last_y_ = 0;
    uint32_t dir_ms_ = 0;       // when the current direction started
    uint32_t now_hint_ = 0;     // the time of the sample being mapped
    bool inside_ = false;
    bool menu_ = false;
    bool quest_ = false;
    int potion_ = 0;
    uint32_t down_ms_ = 0;
    int x0_ = 0, y0_ = 0;
    uint32_t flash_ms_[kControls] = {};
};

// ---- layout checks --------------------------------------------------------------
namespace detail {
constexpr bool LayoutValid() {
    const Rect view{0, 0, kViewW, kViewH};
    for (int i = 1; i <= static_cast<int>(kLastControl); i++) {
        const Control c = static_cast<Control>(i);
        const Rect h = HitOf(c);
        if (h.w < kMinTarget || h.h < kMinTarget || !h.Inside(view) || h.Overlaps(kBackCorner)) return false;
        for (int j = i + 1; j <= static_cast<int>(kLastControl); j++) {
            if (h.Overlaps(HitOf(static_cast<Control>(j)))) return false;
        }
        if (c != Control::kDpad && !SkinOf(c).Inside(h)) return false;
    }
    for (int d = 1; d <= 4; d++) {
        if (!DpadKey(static_cast<Dir>(d)).Inside(kDpadHit)) return false;
        if (DpadDirOf(DpadKey(static_cast<Dir>(d)).cx(), DpadKey(static_cast<Dir>(d)).cy(), Dir::kNone) !=
            static_cast<Dir>(d)) {
            return false;
        }
    }
    return !kBars.Overlaps(kDpadHit) && !kBars.Overlaps(SlotHit(0));
}
}  // namespace detail
static_assert(detail::LayoutValid(), "RPG controls: >= 44 px hit boxes, no overlaps, skins inside");

}  // namespace rpg::controls

#endif  // CYBERDECK_RPG_CONTROLS_H

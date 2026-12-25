#include "tama_page.h"

#include "sprite_facing.h"
#include "sprite_pose.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include "tama_cache.h"
#include "tama_game.h"
#include "tama_season.h"

using namespace tama;

namespace {

constexpr const char* TAG = "TamaPage";

constexpr uint32_t kBg = 0x05060F;
constexpr uint32_t kPanel = 0x0B0F1E;
constexpr uint32_t kCyan = 0x00F0FF;
constexpr uint32_t kMagenta = 0xFF2E97;
constexpr uint32_t kYellow = 0xFFD23F;
constexpr uint32_t kText = 0xE8F7FF;
constexpr uint32_t kDim = 0x5A6A8A;
constexpr uint32_t kGreen = 0x39FF14;
constexpr uint32_t kRed = 0xFF3B3B;
constexpr uint32_t kAmber = 0xFF9F1C;

constexpr int kHabW = art::kHabitatW;
constexpr int kHabH = art::kHabitatH;
constexpr int kBarY = 116;  // right under the 116 px habitat, to the page's bottom edge
constexpr int kIconW = 44;  // 9 icons = 396 px
constexpr int kIconH = 34;
// Touch targets (PR #33): each 42 px tile grows 1 px on every side, so the 44 px
// columns meet but never overlap. The old 6 px growth overlapped the next tile,
// and LVGL hit the right-hand neighbour (created later) near an icon's edge.
constexpr int kIconExtClick = (kIconW - (kIconW - 2)) / 2;
constexpr int kPanelX = 404;
constexpr int kPanelW = 232;
constexpr int kRowW = 222;
constexpr int kPetPx = art::kSprite * 2;  // drawn 2x
constexpr int kPetY = art::kFloorY - kPetPx + 1;
constexpr int kRoamMin = 6;
constexpr int kRoamMax = kHabW - kPetPx - 6;
constexpr int kLogMs = 3500;
constexpr int kBedX = 24;      // the bed stands at the left wall
constexpr int kBedY = art::kFloorY - 2 * art::kBedH + 1;
constexpr int kBedPetX = kBedX + 6;

const char* const kIconNames[static_cast<int>(Screen::kCount)] = {
    "STAT", "FEED", "WC", "!", "EXPL", "ITEM", "LOVE", "CARE", "VS",
};
const char* const kScreenTitles[static_cast<int>(Screen::kCount)] = {
    "STATUS", "FEED", "TOILET", "ALERT", "EXPLORE", "ITEMS", "RELATIONS", "ANYA DAY CARE", "BATTLE",
};

enum Action : uint8_t {
    kActFeed = 1,
    kActSnack,
    kActCleanPoop,
    kActCleanRoom,
    kActPlay,
    kActExplore,
    kActBuyFood,
    kActBuySnack,
    kActBuyWear,
    kActBuyBg,
    kActEquipWear,
    kActEquipBg,
    kActMate,
    kActDaycare,
    kActEgg,
    kActItemMode,
    kActLights,
    kActTrain,
    kActSpar,
    kActCup,
    kActCupQuit,
    kActForfeit,
    kActWake,
    kActVsView,     // arg: TamaPage::VsView
    kActAdventure,  // arg: area 1..7
    kActAdvQuit,
    kActVsFight,    // the prompt's FIGHT (next wave / round)
    kActVsExit,     // the prompt's EXIT (leave the run)
    kActVsResume,   // CONTINUE a run kept in the engine
    kActShopCat,    // ITEM category tab (render-side), arg: shop::Category
    kActBuySupp,
    kActUseSupp,
    kActRoomAuto,   // arg 1: AUTO on
};

void NoScroll(lv_obj_t* obj) {
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

// A row inside a scrolling TAMA list: none of the theme's styles (shadow, focus
// outline, pressed transition animation, translucent fills), not focusable on
// click (focus could scroll the list), never scrollable itself, so a drag that
// starts on it scrolls the list straight away. Callers set an opaque fill (or
// none) and a radius <= 4.
void FastRow(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_style_anim_duration(obj, 0, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

void InitDsc(lv_image_dsc_t& dsc, uint16_t* buf, int w, int h) {
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    dsc.header.w = w;
    dsc.header.h = h;
    dsc.header.stride = w * 2;
    dsc.data_size = w * h * 2;
    dsc.data = reinterpret_cast<const uint8_t*>(buf);
}

intptr_t Pack(uint8_t action, int arg) {
    return static_cast<intptr_t>((static_cast<uint32_t>(action) << 16) | static_cast<uint16_t>(arg + 1));
}

void Whiten(uint16_t* dst, const uint16_t* src, int n) {
    for (int i = 0; i < n; i++) {
        dst[i] = src[i] == art::kKey ? art::kKey : 0xFFFF;
    }
}

// Projectile tint: dark pixels (luma < ~38 %) take `ink`; `whole` paints every
// opaque pixel (a CRITICAL's white flash). Colour icons keep their light parts.
void TintShot(uint16_t* dst, const uint16_t* src, uint16_t ink, bool whole) {
    for (int i = 0; i < tama::kShotSize * tama::kShotSize; i++) {
        const uint16_t c = src[i];
        if (c == art::kKey) {
            dst[i] = art::kKey;
            continue;
        }
        const int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
        dst[i] = whole || (r * 299 + g * 587 + b * 114) < 96 * 1000 ? ink : c;
    }
}

}  // namespace

bool TamaPage::AlertActive() { return TamaGame::GetInstance().EngineCopy().alert(); }

// ============================================================== build

void TamaPage::Build(lv_obj_t* page) {
    if (page == nullptr) {
        return;
    }
    page_ = page;
    // Touches on the TAMA page stay on it (PR #33): the page never scrolls and
    // passes no gesture up to the tab container.
    NoScroll(page);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLL_CHAIN);
    const size_t hab = static_cast<size_t>(kHabW) * kHabH;
    const size_t spr = static_cast<size_t>(art::kSprite) * art::kSprite;
    frame_ = static_cast<uint16_t*>(heap_caps_calloc(hab, 2, MALLOC_CAP_SPIRAM));
    room_ = static_cast<uint16_t*>(heap_caps_calloc(hab, 2, MALLOC_CAP_SPIRAM));
    uint16_t* small = static_cast<uint16_t*>(heap_caps_calloc(
        spr * (12 + 2 * kEggTypes) + art::kPoopSize * art::kPoopSize * 2 + art::kIconSize * art::kIconSize * 3 +
            art::kBedW * art::kBedH,
        2,
        MALLOC_CAP_SPIRAM));
    if (frame_ == nullptr || room_ == nullptr || small == nullptr) {
        ESP_LOGE(TAG, "No PSRAM for the habitat");
        lv_obj_t* l = lv_label_create(page);
        lv_label_set_text(l, "TAMA: out of memory");
        lv_obj_center(l);
        return;
    }
    pet_[0] = small;
    pet_[1] = pet_[0] + spr;
    wear_ = pet_[1] + spr;
    scratch_ = wear_ + spr;
    poop_[0] = scratch_ + spr;
    poop_[1] = poop_[0] + art::kPoopSize * art::kPoopSize;
    sick_icon_ = poop_[1] + art::kPoopSize * art::kPoopSize;
    heart_icon_ = sick_icon_ + art::kIconSize * art::kIconSize;
    zzz_icon_ = heart_icon_ + art::kIconSize * art::kIconSize;
    sleep_pet_ = zzz_icon_ + art::kIconSize * art::kIconSize;
    bed_ = sleep_pet_ + spr;
    eggs_ = bed_ + art::kBedW * art::kBedH;
    foe_[0] = eggs_ + spr * 2 * kEggTypes;
    foe_[1] = foe_[0] + spr;
    foe_flash_ = foe_[1] + spr;
    foe2_[0] = foe_flash_ + spr;
    foe2_[1] = foe2_[0] + spr;
    ally_[0] = foe2_[1] + spr;
    ally_[1] = ally_[0] + spr;
    for (int e = 0; e < kEggTypes; e++) {
        for (int f = 0; f < 2; f++) {
            art::DrawPet(eggs_ + spr * (e * 2 + f), e, 0, f, false, false, 0);
        }
    }
    art::DrawPoop(poop_[0], 0);
    art::DrawZzzIcon(zzz_icon_);
    art::DrawBed(bed_);
    art::DrawPoop(poop_[1], 1);
    art::DrawSickIcon(sick_icon_);
    art::DrawHeartIcon(heart_icon_);

    constexpr size_t kFoodPx = static_cast<size_t>(art::kFoodSize) * art::kFoodSize;
    food_ = static_cast<uint16_t*>(heap_caps_calloc(kFoodPx * kFoodIcons, 2, MALLOC_CAP_SPIRAM));
    food_ui_ = static_cast<uint8_t*>(heap_caps_calloc(kFoodPx * 2 * kFoodIcons, 1, MALLOC_CAP_SPIRAM));
    BuildFoodIcons();

    const lv_font_t* font = lv_obj_get_style_text_font(page, LV_PART_MAIN);
    lv_font_glyph_dsc_t g;
    yen_glyph_ = font != nullptr && lv_font_get_glyph_dsc(font, &g, 0x00A5, 0);

    st_ = TamaGame::GetInstance().Snapshot();
    seen_event_ = TamaGame::GetInstance().event_seq();
    seen_daycare_ = st_.daycare_actions;
    LoadAssets();
    Render();

    InitDsc(habitat_dsc_, frame_, kHabW, kHabH);
    habitat_img_ = lv_image_create(page);
    lv_image_set_src(habitat_img_, &habitat_dsc_);
    lv_obj_set_pos(habitat_img_, 0, 0);
    // Tap the pet to pet it.
    lv_obj_add_flag(habitat_img_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(habitat_img_, OnHabitatPressed, LV_EVENT_PRESSED, this);

    log_label_ = lv_label_create(page);
    lv_label_set_long_mode(log_label_, LV_LABEL_LONG_DOT);
    lv_obj_set_width(log_label_, 270);
    lv_obj_set_pos(log_label_, 4, 2);
    lv_obj_set_style_bg_color(log_label_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(log_label_, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(log_label_, 3, 0);
    lv_obj_add_flag(log_label_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(log_label_, LV_OBJ_FLAG_CLICKABLE);  // taps fall through to the habitat

    credits_label_ = lv_label_create(page);
    lv_obj_set_style_text_color(credits_label_, lv_color_hex(kYellow), 0);
    lv_obj_set_style_bg_color(credits_label_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(credits_label_, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(credits_label_, 3, 0);
    lv_obj_align(credits_label_, LV_ALIGN_TOP_RIGHT, -(640 - kHabW) - 36, 4);
    lv_obj_remove_flag(credits_label_, LV_OBJ_FLAG_CLICKABLE);

    alert_label_ = lv_label_create(page);
    lv_label_set_text(alert_label_, " ! ");
    lv_obj_set_style_text_color(alert_label_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_color(alert_label_, lv_color_hex(kRed), 0);
    lv_obj_set_style_bg_opa(alert_label_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(alert_label_, 3, 0);
    lv_obj_set_pos(alert_label_, kHabW - 30, 4);
    lv_obj_add_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);

    BuildIconBar(page);
    BuildSleepButton(page);

    lv_obj_t* panel = lv_obj_create(page);
    lv_obj_set_pos(panel, kPanelX, 0);
    lv_obj_set_size(panel, kPanelW, 150);
    lv_obj_set_style_radius(panel, 4, 0);
    lv_obj_set_style_pad_all(panel, 4, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(kPanel), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(kCyan), 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    NoScroll(panel);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_GESTURE_BUBBLE);
    panel_title_ = lv_label_create(panel);
    lv_obj_set_style_text_color(panel_title_, lv_color_hex(kMagenta), 0);
    lv_obj_set_pos(panel_title_, 2, 0);
    panel_list_ = lv_obj_create(panel);
    lv_obj_set_pos(panel_list_, 0, 22);
    lv_obj_set_size(panel_list_, kPanelW - 10, 150 - 32);
    lv_obj_set_style_bg_opa(panel_list_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(panel_list_, 0, 0);
    lv_obj_set_style_pad_all(panel_list_, 0, 0);
    lv_obj_set_style_pad_row(panel_list_, 3, 0);
    lv_obj_set_flex_flow(panel_list_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(panel_list_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(panel_list_, LV_SCROLLBAR_MODE_AUTO);
    // No rubber-band at the ends (it stalls the throw) and an opaque, square
    // scrollbar (the theme's is translucent: a per-pixel blend every frame).
    lv_obj_remove_flag(panel_list_, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_add_flag(panel_list_, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    // A drag past the list's end stops here (no chaining to the page / tabs).
    lv_obj_remove_flag(panel_list_, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(panel_list_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_style_bg_color(panel_list_, lv_color_hex(kDim), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(panel_list_, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(panel_list_, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(panel_list_, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(panel_list_, 0, LV_PART_SCROLLBAR);
    // Pause the habitat animation while the list scrolls (incl. the throw), so
    // the frames go to the list. Game state is unaffected: it ticks in TamaGame.
    lv_obj_add_event_cb(panel_list_, OnListScroll, LV_EVENT_SCROLL_BEGIN, this);
    lv_obj_add_event_cb(panel_list_, OnListScroll, LV_EVENT_SCROLL_END, this);

    ShowScreen(Screen::kStatus);
}

// Food icons: the cached /sdcard/tama/food/ art, else the built-in drawing.
// Called at Build() and once more when TamaCache becomes ready.
void TamaPage::BuildFoodIcons() {
    if (food_ == nullptr || food_ui_ == nullptr) {
        return;
    }
    constexpr size_t kFoodPx = static_cast<size_t>(art::kFoodSize) * art::kFoodSize;
    auto& cache = TamaCache::GetInstance();
    for (int i = 0; i < kFoodIcons; i++) {
        uint16_t* dst = food_ + kFoodPx * i;
        if (const uint16_t* sd = cache.food(i); sd != nullptr) {
            memcpy(dst, sd, kFoodPx * 2);
        } else {
            art::DrawFood(dst, i);
        }
    }
    // Menu rows are always opaque kBg (pressed only recolours the border and
    // text), so the icons are composited onto kBg once: plain RGB565, the
    // display's own format, drawn as a straight copy with no alpha blending.
    const uint16_t bg = lv_color_to_u16(lv_color_hex(kBg));
    constexpr size_t kUiBytes = kFoodPx * 2;
    for (int i = 0; i < kFoodIcons; i++) {
        const uint16_t* src = food_ + kFoodPx * i;
        uint16_t* rgb = reinterpret_cast<uint16_t*>(food_ui_ + kUiBytes * i);
        for (size_t p = 0; p < kFoodPx; p++) {
            rgb[p] = src[p] == art::kKey ? bg : src[p];
        }
        lv_image_dsc_t& d = food_dsc_[i];
        d.header.magic = LV_IMAGE_HEADER_MAGIC;
        d.header.cf = LV_COLOR_FORMAT_RGB565;
        d.header.w = art::kFoodSize;
        d.header.h = art::kFoodSize;
        d.header.stride = art::kFoodSize * 2;
        d.data_size = kUiBytes;
        d.data = food_ui_ + kUiBytes * i;
    }
}

// A rendered pixel icon (ui_icons.h) in `rgb`, cached: each (icon, colour)
// pair is drawn once into PSRAM. nullptr when out of memory / slots.
lv_image_dsc_t* TamaPage::IconDsc(ui_icons::Icon icon, uint32_t rgb) {
    for (int i = 0; i < icon_slot_count_; i++) {
        if (icon_slots_[i].icon == icon && icon_slots_[i].rgb == rgb) {
            return &icon_slots_[i].dsc;
        }
    }
    constexpr size_t kPx = static_cast<size_t>(kIconPx) * kIconPx;
    if (icon_px_ == nullptr) {
        icon_px_ = static_cast<uint32_t*>(heap_caps_calloc(kPx * kIconSlots, 4, MALLOC_CAP_SPIRAM));
    }
    if (icon_px_ == nullptr || icon_slot_count_ >= kIconSlots) {
        return nullptr;
    }
    IconSlot& slot = icon_slots_[icon_slot_count_];
    uint32_t* px = icon_px_ + kPx * icon_slot_count_;
    icon_slot_count_++;
    ui_icons::RenderIcon(icon, px, kIconScale, rgb);
    slot.icon = icon;
    slot.rgb = rgb;
    slot.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    slot.dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    slot.dsc.header.w = kIconPx;
    slot.dsc.header.h = kIconPx;
    slot.dsc.header.stride = kIconPx * 4;
    slot.dsc.data_size = kPx * 4;
    slot.dsc.data = reinterpret_cast<const uint8_t*>(px);
    return &slot.dsc;
}

// Icon bar: one pixel icon per screen (same order as tama::Screen), cyan on
// the panel colour; the open screen is a filled cyan tile with a dark icon.
void TamaPage::BuildIconBar(lv_obj_t* page) {
    for (int i = 0; i < static_cast<int>(Screen::kCount); i++) {
        lv_obj_t* btn = lv_button_create(page);
        lv_obj_set_pos(btn, i * kIconW + 1, kBarY);
        lv_obj_set_size(btn, kIconW - 2, kIconH);
        lv_obj_set_style_radius(btn, 3, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(kPanel), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(kCyan), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_opa(btn, LV_OPA_60, 0);
        lv_obj_set_style_text_color(btn, lv_color_hex(kCyan), 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(kCyan), LV_STATE_CHECKED);
        lv_obj_set_style_border_opa(btn, LV_OPA_COVER, LV_STATE_CHECKED);
        lv_obj_set_style_text_color(btn, lv_color_hex(kBg), LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x3A1030), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(btn, lv_color_hex(kMagenta), LV_STATE_PRESSED);
        lv_obj_set_style_border_opa(btn, LV_OPA_COVER, LV_STATE_PRESSED);
        // 42 x 34 visually, 44 x 36 to the finger (its own column only).
        lv_obj_set_ext_click_area(btn, kIconExtClick);
        // A tap or a small drag on the bar stays here: it never scrolls or
        // bubbles a gesture to the page / tab level, and a slide within the
        // tile still clicks it.
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLL_CHAIN);
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICK_FOCUSABLE);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_PRESS_LOCK);
        if (lv_image_dsc_t* dsc = IconDsc(static_cast<ui_icons::Icon>(i), kCyan); dsc != nullptr) {
            lv_obj_t* img = lv_image_create(btn);
            lv_image_set_src(img, dsc);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_center(img);
            icon_imgs_[i] = img;
        } else {
            lv_obj_t* label = lv_label_create(btn);  // no PSRAM: the old text
            lv_label_set_text(label, kIconNames[i]);
            lv_obj_center(label);
        }
        lv_obj_set_user_data(btn, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(btn, OnIconClicked, LV_EVENT_CLICKED, this);
        icons_[i] = btn;
    }
}

// Light / WAKE button in the habitat's top-right corner, under the alert badge:
// bulb (lights on: tap = off), moon (lights off: tap = on), sun on amber while
// the pet sleeps (tap = WAKE, one sleep disturbance). 34 x 30, 48 x 44 touch.
void TamaPage::BuildSleepButton(lv_obj_t* page) {
    sleep_btn_ = lv_button_create(page);
    lv_obj_set_pos(sleep_btn_, kHabW - 38, 26);
    lv_obj_set_size(sleep_btn_, 34, 30);
    lv_obj_set_style_radius(sleep_btn_, 4, 0);
    lv_obj_set_style_shadow_width(sleep_btn_, 0, 0);
    lv_obj_set_style_pad_all(sleep_btn_, 0, 0);
    lv_obj_set_style_bg_color(sleep_btn_, lv_color_hex(kPanel), 0);
    lv_obj_set_style_bg_opa(sleep_btn_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(sleep_btn_, 1, 0);
    lv_obj_set_style_border_color(sleep_btn_, lv_color_hex(kYellow), 0);
    lv_obj_set_style_bg_color(sleep_btn_, lv_color_hex(0x3A1030), LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(sleep_btn_, 7);
    sleep_img_ = lv_image_create(sleep_btn_);
    lv_obj_remove_flag(sleep_img_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(sleep_img_);
    lv_obj_add_event_cb(sleep_btn_, OnSleepClicked, LV_EVENT_CLICKED, this);
    sleep_mode_ = -1;
    UpdateSleepButton();
}

void TamaPage::UpdateSleepButton() {
    if (sleep_btn_ == nullptr) {
        return;
    }
    int mode = 3;
    if (!st_.choosing_egg && StageOf(st_.local) != Stage::kEgg && !flow_.active()) {
        mode = st_.sleep != 0 ? 2 : (st_.lights_off ? 1 : 0);
    }
    if (mode == sleep_mode_) {
        return;
    }
    sleep_mode_ = mode;
    if (mode == 3) {
        lv_obj_add_flag(sleep_btn_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    static constexpr ui_icons::Icon kIcon[3] = {ui_icons::kBulb, ui_icons::kMoon, ui_icons::kSun};
    static constexpr uint32_t kInk[3] = {kYellow, kCyan, kBg};
    static constexpr uint32_t kBorder[3] = {kYellow, kCyan, kAmber};
    static constexpr uint32_t kFill[3] = {kPanel, kPanel, kAmber};
    lv_obj_set_style_border_color(sleep_btn_, lv_color_hex(kBorder[mode]), 0);
    lv_obj_set_style_bg_color(sleep_btn_, lv_color_hex(kFill[mode]), 0);
    if (lv_image_dsc_t* dsc = IconDsc(kIcon[mode], kInk[mode]); dsc != nullptr && sleep_img_ != nullptr) {
        lv_image_set_src(sleep_img_, dsc);
    }
    lv_obj_remove_flag(sleep_btn_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(sleep_btn_);
}

void TamaPage::OnSleepClicked(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    const int mode = self->sleep_mode_;
    if (mode < 0 || mode > 2) {
        return;
    }
    self->PlaySfx(Sfx::kButton);
    TamaGame::GetInstance().Do([mode](Engine& eng) -> Result {
        if (mode == 2) {
            return eng.WakeUp();
        }
        return eng.SetLights(mode == 0);
    });
    // The button and panel refresh on the next Tick() from the new state.
}

void TamaPage::OnIconClicked(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    auto* btn = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    int i = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    if (i >= 0 && i < static_cast<int>(Screen::kCount)) {
        self->PlaySfx(Sfx::kButton);
        self->ShowScreen(static_cast<Screen>(i));
    }
}

void TamaPage::ShowScreen(Screen screen) {
    if (screen == Screen::kBattle && screen_ != Screen::kBattle && !flow_.active()) {
        vs_view_ = VsView::kMenu;  // the VS icon opens its menu
    }
    if (screen != Screen::kBattle && flow_.phase == vs::Phase::kPrompt) {
        flow_.Stop();  // between waves: the run waits in the engine (CONTINUE)
    }
    screen_ = screen;
    for (int i = 0; i < static_cast<int>(Screen::kCount); i++) {
        if (icons_[i] == nullptr) {
            continue;
        }
        const bool on = i == static_cast<int>(screen);
        if (on) {
            lv_obj_add_state(icons_[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(icons_[i], LV_STATE_CHECKED);
        }
        if (icon_imgs_[i] != nullptr) {
            if (lv_image_dsc_t* dsc = IconDsc(static_cast<ui_icons::Icon>(i), on ? kBg : kCyan); dsc != nullptr) {
                lv_image_set_src(icon_imgs_[i], dsc);
            }
        }
    }
    if (panel_list_ != nullptr) {
        lv_obj_scroll_to_y(panel_list_, 0, LV_ANIM_OFF);
    }
    panel_dirty_ = true;
    // The icon highlight above renders first; the panel rows are rebuilt on the
    // next LVGL cycle (PR #33), so the tap never waits for a long list.
    if (!rebuild_queued_) {
        rebuild_queued_ = true;
        lv_async_call(
            [](void* arg) {
                auto* self = static_cast<TamaPage*>(arg);
                self->rebuild_queued_ = false;
                self->RebuildPanel();
            },
            this);
    }
}

// ============================================================== panel rows

lv_obj_t* TamaPage::AddText(const char* text, uint32_t color) {
    lv_obj_t* l = lv_label_create(panel_list_);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, kRowW);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

lv_obj_t* TamaPage::AddButton(const char* text, uint32_t color, uint8_t action, int arg, bool enabled, int icon) {
    lv_obj_t* btn = lv_button_create(panel_list_);
    FastRow(btn);
    lv_obj_set_size(btn, kRowW, 30);
    lv_obj_set_style_radius(btn, 3, 0);
    lv_obj_set_style_pad_hor(btn, 6, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    uint32_t c = enabled ? color : kDim;
    lv_obj_set_style_border_color(btn, lv_color_hex(c), 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_text_color(btn, lv_color_hex(c), 0);
    // Pressed: brighter border + text only. The fill stays kBg, so the icons
    // (pre-composited on kBg) never need blending.
    lv_obj_set_style_border_color(btn, lv_color_hex(kText), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(btn, 2, LV_STATE_PRESSED);
    lv_obj_set_style_text_color(btn, lv_color_hex(kText), LV_STATE_PRESSED);
    // "name\tinfo": name on the left, info right-aligned; one line each.
    const char* tab = strchr(text, '\t');
    int line_h = lv_font_get_line_height(lv_obj_get_style_text_font(btn, LV_PART_MAIN));
    lv_obj_t* info = nullptr;
    int info_w = 0;
    if (tab != nullptr) {
        info = lv_label_create(btn);
        lv_label_set_text(info, tab + 1);
        lv_obj_align(info, LV_ALIGN_RIGHT_MID, 0, 0);
        // Measure the text instead of a layout pass on the label: that laid out the
        // whole screen once per row (a shop list did it dozens of times).
        lv_point_t size;
        lv_text_get_size(&size, tab + 1, lv_obj_get_style_text_font(info, LV_PART_MAIN),
                         lv_obj_get_style_text_letter_space(info, LV_PART_MAIN), 0, LV_COORD_MAX,
                         LV_TEXT_FLAG_NONE);
        info_w = size.x + 6;
    }
    int icon_w = 0;
    if (icon >= 0 && icon < kFoodIcons && food_ui_ != nullptr) {
        lv_obj_t* img = lv_image_create(btn);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);  // hits fall through to the row
        lv_image_set_src(img, &food_dsc_[icon]);
        lv_obj_align(img, LV_ALIGN_LEFT_MID, -2, 0);
        icon_w = art::kFoodSize + 4;
    }
    lv_obj_t* label = lv_label_create(btn);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_size(label, std::max(40, kRowW - 12 - info_w - icon_w), line_h);
    if (tab != nullptr) {
        char name[48];
        size_t n = std::min(sizeof(name) - 1, static_cast<size_t>(tab - text));
        memcpy(name, text, n);
        name[n] = 0;
        lv_label_set_text(label, name);
    } else {
        lv_label_set_text(label, text);
    }
    lv_obj_align(label, LV_ALIGN_LEFT_MID, icon_w, 0);
    lv_obj_set_user_data(btn, reinterpret_cast<void*>(Pack(action, arg)));
    lv_obj_add_event_cb(btn, OnRowClicked, LV_EVENT_CLICKED, this);
    return btn;
}

lv_obj_t* TamaPage::AddBar(const char* label, int value, int max, uint32_t color) {
    lv_obj_t* row = lv_obj_create(panel_list_);
    FastRow(row);  // no fill at all: nothing to blend
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(row, kRowW, 20);
    lv_obj_t* l = lv_label_create(row);
    lv_label_set_text(l, label);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    // One segment per point, like an LCD pet.
    for (int i = 0; i < max; i++) {
        lv_obj_t* seg = lv_obj_create(row);
        FastRow(seg);
        lv_obj_remove_flag(seg, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(seg, 22, 12);
        lv_obj_align(seg, LV_ALIGN_LEFT_MID, 48 + i * 26, 0);
        lv_obj_set_style_radius(seg, 2, 0);
        lv_obj_set_style_border_width(seg, 1, 0);
        lv_obj_set_style_border_color(seg, lv_color_hex(color), 0);
        lv_obj_set_style_bg_color(seg, lv_color_hex(color), 0);
        lv_obj_set_style_bg_opa(seg, i < value ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    return row;
}

uint32_t TamaPage::PanelSignature() const {
    // Fields the panels show (not the per-minute timers), FNV-1a.
    uint32_t h = 2166136261u;
    auto mix = [&h](uint32_t v) {
        for (int i = 0; i < 4; i++) {
            h = (h ^ ((v >> (i * 8)) & 0xFF)) * 16777619u;
        }
    };
    mix(st_.choosing_egg | (st_.egg << 8) | (st_.local << 16) | (st_.gen << 24));
    mix(st_.hunger | (st_.happy << 8) | (st_.poop << 16) | (st_.sick << 24));
    mix(st_.daycare | (static_cast<uint8_t>(st_.wear_equipped) << 8) | (st_.bg_equipped << 16));
    mix(st_.credits);
    mix(st_.wear_owned);
    mix(st_.bg_owned | (static_cast<uint32_t>(st_.npc_met) << 16));
    mix(st_.total_cm | (static_cast<uint32_t>(st_.stage_cm) << 16));
    mix(st_.age_min / 60);
    mix(st_.explore_cd);
    mix(st_.play_cd > 0);
    mix(st_.daycare_actions);
    mix(st_.sleep | (st_.lights_off << 8));
    for (int i = 0; i < kFoods; i++) mix(st_.food_inv[i]);
    for (int i = 0; i < kSnacks; i++) mix(st_.snack_inv[i]);
    for (int i = 0; i < kNpcs; i++) mix(st_.hearts[i]);
    mix(static_cast<uint32_t>(screen_) | (item_shop_ ? 0x100u : 0u) | (static_cast<uint32_t>(flow_.phase) << 12) |
        (static_cast<uint32_t>(vs_view_) << 16) | (static_cast<uint32_t>(flow_.mode) << 20));
    mix(st_.trainings_total | (static_cast<uint32_t>(st_.effort) << 16) | (static_cast<uint32_t>(st_.strength) << 24));
    mix(st_.weight | (static_cast<uint32_t>(st_.sick) << 8));
    mix(st_.battles_total ^ (st_.wins_total << 16));
    mix(static_cast<uint16_t>(st_.pending_foe) | (static_cast<uint32_t>(st_.cup_active) << 16) |
        (static_cast<uint32_t>(st_.cup_round) << 24));
    mix(st_.trophies[0] | (st_.trophies[1] << 8) | (st_.trophies[2] << 16) | (static_cast<uint32_t>(st_.trophies[3]) << 24));
    mix(static_cast<uint32_t>(bfoe_ + 1) | (static_cast<uint32_t>(flow_.train_round) << 16));
    mix(st_.dp | (static_cast<uint32_t>(st_.areas_cleared) << 8) | (static_cast<uint32_t>(st_.adv_area) << 16) |
        (static_cast<uint32_t>(st_.adv_wave) << 24));
    mix(st_.trophy_bits | (static_cast<uint32_t>(st_.hunger) << 16));
    // PR #37: shop tab, the day (shelf rotation), AUTO room, new inventories.
    mix(static_cast<uint32_t>(shop_cat_) | (static_cast<uint32_t>(st_.bg_auto) << 8) |
        (static_cast<uint32_t>(st_.acc_owned) << 16));
    mix(static_cast<uint32_t>(today_));
    for (uint8_t v : st_.meal_inv2) mix(v);
    for (uint8_t v : st_.snack_inv2) mix(v);
    for (uint8_t v : st_.supp_inv) mix(v);
    return h;
}

void TamaPage::RebuildPanel() {
    if (panel_list_ == nullptr) {
        return;
    }
    uint32_t sig = PanelSignature();
    if (!panel_dirty_ && sig == panel_sig_) {
        return;
    }
    panel_sig_ = sig;
    panel_dirty_ = false;
    int32_t scroll = lv_obj_get_scroll_y(panel_list_);
    lv_obj_clean(panel_list_);
    if (fight_shown()) {
        BuildBattle();  // the fight owns the panel until it ends
    } else if (st_.choosing_egg && screen_ != Screen::kLove && screen_ != Screen::kItem) {
        BuildEggChoice();
    } else {
        switch (screen_) {
            case Screen::kStatus: BuildStatus(); break;
            case Screen::kFeed: BuildFeed(); break;
            case Screen::kToilet: BuildToilet(); break;
            case Screen::kAlert: BuildAlert(); break;
            case Screen::kExplore: BuildExplore(); break;
            case Screen::kItem: BuildItem(); break;
            case Screen::kLove: BuildLove(); break;
            case Screen::kCare: BuildCare(); break;
            case Screen::kBattle: BuildBattle(); break;
            case Screen::kCount: break;
        }
    }
    lv_obj_update_layout(panel_list_);
    lv_obj_scroll_to_y(panel_list_, scroll, LV_ANIM_OFF);
}

// ============================================================== screens

void TamaPage::BuildEggChoice() {
    char buf[80];
    lv_label_set_text(panel_title_, "CHOOSE AN EGG");
    snprintf(buf, sizeof(buf), "GEN %u%s", static_cast<unsigned>(st_.gen),
             st_.has_accent ? " - inherits its parent's accent" : "");
    AddText(buf, kText);
    for (int e = 0; e < kEggTypes; e++) {
        snprintf(buf, sizeof(buf), "%d %s\tegg_%d", e + 1, kEggNames[e], e + 1);
        AddButton(buf, Species(e, 0).body, kActEgg, e);
    }
    AddText("7 lines, Stage I to VI + Super. Care, training and battles decide who it becomes.", kDim);
}

void TamaPage::BuildStatus() {
    char buf[96];
    Stage stg = StageOf(st_.local);
    snprintf(buf, sizeof(buf), "%s [%s]", Species(st_.egg, st_.local).name, StageRoman(stg));
    lv_label_set_text(panel_title_, buf);
    snprintf(buf, sizeof(buf), "GEN %u   AGE %lud %luh", static_cast<unsigned>(st_.gen),
             static_cast<unsigned long>(st_.age_min / 1440), static_cast<unsigned long>(st_.age_min / 60 % 24));
    AddText(buf, kText);
    if (st_.sleep != 0) {
        AddButton("WAKE UP\t+1 disturb", kAmber, kActWake, 0);
    }
    AddBar("HUN", st_.hunger, kMaxStat, st_.hunger <= kAlertLow ? kRed : kGreen);
    AddBar("HAP", st_.happy, kMaxStat, st_.happy <= kAlertLow ? kRed : kMagenta);
    snprintf(buf, sizeof(buf), "POOP %u   CM %u%s", static_cast<unsigned>(st_.poop),
             static_cast<unsigned>(st_.total_cm), st_.sick ? "   SICK!" : "");
    AddText(buf, st_.sick || st_.poop >= kAlertPoop ? kAmber : kText);
    snprintf(buf, sizeof(buf), "%s%lu   STP %lu (stage)", Money(), static_cast<unsigned long>(st_.credits),
             static_cast<unsigned long>(st_.stage_steps));
    AddText(buf, kYellow);
    if (const Favorite& fav = FavoriteOf(st_.egg, st_.local); fav.meal >= 0) {
        snprintf(buf, sizeof(buf), "<3 %s + %s", kFoodTable[fav.meal].name, kSnackTable[fav.snack].name);
        AddText(buf, kMagenta);
    }
    SleepWindow w;
    if (SleepWindowFor(st_.egg, st_.local, w)) {
        const char* now = st_.sleep == static_cast<uint8_t>(Sleep::kNight) ? "ZZZ asleep"
                          : st_.sleep == static_cast<uint8_t>(Sleep::kNap) ? "ZZZ napping"
                                                                           : "awake";
        snprintf(buf, sizeof(buf), "%s   BED %02u:%02u-%02u:%02u", now, static_cast<unsigned>(w.start / 60),
                 static_cast<unsigned>(w.start % 60), static_cast<unsigned>(w.end / 60),
                 static_cast<unsigned>(w.end % 60));
        AddText(buf, st_.sleep ? kCyan : kDim);
    }
    if (stg != Stage::kEgg) {
        const Engine probe = TamaGame::GetInstance().EngineCopy();
        snprintf(buf, sizeof(buf), "%s PWR %d  DP %u/%d", AttrName(probe.attr()), probe.effective_power(),
                 static_cast<unsigned>(st_.dp), kMaxDp);
        AddText(buf, kCyan);
        snprintf(buf, sizeof(buf), "EFF %u/%d  STR %u/%d  %ug", static_cast<unsigned>(st_.effort), kMaxEffort,
                 static_cast<unsigned>(st_.strength), kMaxStrength, static_cast<unsigned>(st_.weight));
        AddText(buf, kCyan);
        snprintf(buf, sizeof(buf), "TRN %u  WIN %d%%  AREA %d/7", static_cast<unsigned>(st_.trainings_total),
                 WinRatioPercent(st_.wins_total, st_.battles_total), HighestArea(st_.areas_cleared));
        AddText(buf, kDim);
        AddButton(st_.play_cd > 0 ? "PLAY\tresting" : "PLAY\t+1 HAP", kCyan, kActPlay, 0,
                  st_.play_cd == 0 && st_.sleep == 0);
    }
}

// LIGHTS ON / OFF row (WC + CARE screens).
void TamaPage::AddLightsButton() {
    const bool night = st_.sleep == static_cast<uint8_t>(Sleep::kNight);
    if (st_.sleep != 0 && !st_.choosing_egg) {
        // WAKE: rouses it (counts as a sleep disturbance for evolution).
        AddButton("WAKE UP\t+1 disturb", kAmber, kActWake, 0);
    }
    if (st_.lights_off) {
        AddButton("LIGHTS\tOFF", kDim, kActLights, 0);
    } else {
        AddButton(night ? "LIGHTS\tON  (bedtime!)" : "LIGHTS\tON", night ? kRed : kYellow, kActLights, 1);
    }
}

void TamaPage::BuildFeed() {
    // The free ration, whatever is stocked, and today's FOOD / SNACK shelf
    // (pay as you eat). Everything else comes from the ITEM shop.
    char buf[80];
    lv_label_set_text(panel_title_, "FEED   (<3 = favourite)");
    const Favorite& fav = FavoriteOf(st_.egg, st_.local);
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const shop::Shelf meals = probe.ShelfOf(shop::Category::kFood, today_);
    const shop::Shelf snacks = probe.ShelfOf(shop::Category::kSnack, today_);
    auto on = [](const shop::Shelf& sh, int id) {
        for (int i = 0; i < sh.count; i++) {
            if (sh.item[i] == id) return true;
        }
        return false;
    };
    for (int f = 0; f < kMeals; f++) {
        const FoodInfo& fi = MealInfo(f);
        const int have = probe.meal_count(f);
        if (fi.price != 0 && have == 0 && !on(meals, f)) {
            continue;
        }
        const char* heart = fav.meal == f ? "<3 " : "";
        if (fi.price == 0) {
            snprintf(buf, sizeof(buf), "%s%s\tFREE +%u", heart, fi.name, static_cast<unsigned>(fi.hunger));
        } else if (have > 0) {
            snprintf(buf, sizeof(buf), "%s%s\tx%d +%u", heart, fi.name, have, static_cast<unsigned>(fi.hunger));
        } else {
            snprintf(buf, sizeof(buf), "%s%s\t%s%u +%u", heart, fi.name, Money(), static_cast<unsigned>(fi.price),
                     static_cast<unsigned>(fi.hunger));
        }
        const bool can = (fi.price == 0 || have > 0 || st_.credits >= fi.price) && st_.sleep == 0;
        AddButton(buf, fav.meal == f ? kYellow : kGreen, kActFeed, f, can, MealIcon(f));
    }
    AddText("-- SNACKS (+HAP) --", kDim);
    for (int sn = 0; sn < kAllSnacks; sn++) {
        const FoodInfo& fi = SnackInfo(sn);
        const int have = probe.snack_count(sn);
        if (have == 0 && !on(snacks, sn)) {
            continue;
        }
        const char* heart = fav.snack == sn ? "<3 " : "";
        if (have > 0) {
            snprintf(buf, sizeof(buf), "%s%s\tx%d +%u", heart, fi.name, have, static_cast<unsigned>(fi.happy));
        } else {
            snprintf(buf, sizeof(buf), "%s%s\t%s%u +%u", heart, fi.name, Money(), static_cast<unsigned>(fi.price),
                     static_cast<unsigned>(fi.happy));
        }
        AddButton(buf, fav.snack == sn ? kYellow : kMagenta, kActSnack, sn,
                  (have > 0 || st_.credits >= fi.price) && st_.sleep == 0, SnackIcon(sn));
    }
    AddText("More food rotates daily in ITEMS > SHOP.", kDim);
}

void TamaPage::BuildToilet() {
    char buf[64];
    lv_label_set_text(panel_title_, "TOILET");
    snprintf(buf, sizeof(buf), "Poop: %u%s", static_cast<unsigned>(st_.poop), st_.sick ? "   (sick!)" : "");
    AddText(buf, st_.poop >= kAlertPoop || st_.sick ? kAmber : kText);
    AddButton("CLEAN POOP\tFREE", kGreen, kActCleanPoop, 0, st_.poop > 0);
    snprintf(buf, sizeof(buf), "DEEP CLEAN\t%s%u", Money(), static_cast<unsigned>(kCleanRoomPrice));
    AddButton(buf, kCyan, kActCleanRoom, 0, (st_.poop > 0 || st_.sick) && st_.credits >= kCleanRoomPrice);
    AddText("3+ poops for 30 min makes your pet sick.", kDim);
    AddLightsButton();
}

void TamaPage::BuildAlert() {
    lv_label_set_text(panel_title_, "ALERT");
    bool any = false;
    const bool night = st_.sleep == static_cast<uint8_t>(Sleep::kNight);
    const bool resting = st_.sleep == static_cast<uint8_t>(Sleep::kNap) || (night && st_.lights_off);
    if (night && !st_.lights_off) {
        AddButton("BEDTIME - lights off", kRed, kActLights, 0);
        any = true;
    }
    if (StageOf(st_.local) != Stage::kEgg && !resting) {
        if (st_.hunger <= kAlertLow) {
            AddButton("HUNGRY - feed a ration", kRed, kActFeed, 0, st_.sleep == 0);
            any = true;
        }
        if (st_.happy <= kAlertLow) {
            AddButton("SAD - play together", kRed, kActPlay, 0, st_.play_cd == 0 && st_.sleep == 0);
            any = true;
        }
        if (st_.poop >= kAlertPoop) {
            AddButton("MESSY - clean poop", kAmber, kActCleanPoop, 0);
            any = true;
        }
        if (st_.sick) {
            AddButton("SICK - clean room (cure)", kAmber, kActCleanRoom, 0, st_.credits >= kCleanRoomPrice);
            any = true;
        }
    }
    if (StageOf(st_.local) != Stage::kEgg && resting && st_.sick) {
        AddButton("SICK - clean room (cure)", kAmber, kActCleanRoom, 0, st_.credits >= kCleanRoomPrice);
        any = true;
    }
    if (!any) {
        AddText(resting ? "Sleeping soundly. Zzz..." : "All good! No care needed right now.", kGreen);
    }
    AddText(st_.daycare ? "ANYA DAY CARE is ON: she handles alerts." : "Tip: turn on ANYA DAY CARE when busy.",
            kDim);
}

void TamaPage::BuildExplore() {
    char buf[80];
    lv_label_set_text(panel_title_, "EXPLORE");
    Stage stg = StageOf(st_.local);
    if (!AtLeast(stg, Stage::kAdult)) {
        AddText("LOCKED", kRed);
        const int32_t left = std::max<int32_t>(0, TamaGame::GetInstance().EngineCopy().minutes_to_next_stage());
        snprintf(buf, sizeof(buf), "Stage IV+ only. Next evolution in %luh %lum.",
                 static_cast<unsigned long>(left / 60), static_cast<unsigned long>(left % 60));
        AddText(buf, kDim);
        return;
    }
    if (st_.explore_cd > 0) {
        snprintf(buf, sizeof(buf), "Resting: next trip in %u min", static_cast<unsigned>(st_.explore_cd));
        AddText(buf, kAmber);
    } else {
        AddText("Pick a destination (-1 HUN):", kText);
    }
    for (int d = 0; d < kDestinations; d++) {
        AddButton(kDestinationNames[d], kCyan, kActExplore, d, st_.explore_cd == 0 && st_.hunger > 0);
    }
}

// ITEMS (PR #37): 5 category tabs (BG / FOOD / SNACK / SUPP / ACC), today's
// shelf of at most 5 per category (tama_shop.h, rotates daily, a festival
// item featured in slot 0) or the OWNED view, where bought rooms and
// accessories can always be equipped.
void TamaPage::BuildItem() {
    char buf[80];
    const auto cat = static_cast<shop::Category>(shop_cat_);
    snprintf(buf, sizeof(buf), "%s: %s", item_shop_ ? "SHOP" : "OWNED", shop::CategoryName(cat));
    lv_label_set_text(panel_title_, buf);
    AddShopTabs();
    AddButton(item_shop_ ? "OWNED / EQUIP\t>>" : "TODAY'S SHOP\t>>", kYellow, kActItemMode, 0);
    snprintf(buf, sizeof(buf), "Wallet %s%lu", Money(), static_cast<unsigned long>(st_.credits));
    AddText(buf, kYellow);
    if (item_shop_) {
        BuildShopShelf();
    } else {
        BuildOwned();
    }
}

// One row of 5 tabs, 44 px each (rule 24: columns meet, never overlap).
void TamaPage::AddShopTabs() {
    lv_obj_t* row = lv_obj_create(panel_list_);
    FastRow(row);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(row, kRowW, 30);
    for (int i = 0; i < shop::kCategories; i++) {
        const bool on = i == shop_cat_;
        lv_obj_t* tab = lv_button_create(row);
        FastRow(tab);
        lv_obj_set_size(tab, 44, 30);
        lv_obj_set_pos(tab, 1 + i * 44, 0);
        lv_obj_set_style_radius(tab, 3, 0);
        lv_obj_set_style_bg_color(tab, lv_color_hex(on ? kCyan : kBg), 0);
        lv_obj_set_style_bg_opa(tab, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(tab, lv_color_hex(on ? kCyan : kDim), 0);
        lv_obj_set_style_border_width(tab, 1, 0);
        lv_obj_set_style_border_color(tab, lv_color_hex(kText), LV_STATE_PRESSED);
        lv_obj_set_style_border_width(tab, 2, LV_STATE_PRESSED);
        lv_obj_t* l = lv_label_create(tab);
        lv_label_set_text(l, shop::CategoryName(static_cast<shop::Category>(i)));
        lv_obj_set_style_text_color(l, lv_color_hex(on ? kBg : kCyan), 0);
        lv_obj_center(l);
        lv_obj_set_user_data(tab, reinterpret_cast<void*>(Pack(kActShopCat, i)));
        lv_obj_add_event_cb(tab, OnRowClicked, LV_EVENT_CLICKED, this);
    }
}

void TamaPage::BuildShopShelf() {
    char buf[96];
    char name[40];
    const auto cat = static_cast<shop::Category>(shop_cat_);
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const shop::Shelf shelf = probe.ShelfOf(cat, today_);
    const season::Festival fest = season::FestivalOn(today_);
    if (shelf.featured >= 0) {
        snprintf(buf, sizeof(buf), "SEASON: %s special!", season::FestivalName(fest));
        AddText(buf, kMagenta);
    } else {
        AddText(today_ != 0 ? "Today's picks (new stock daily)" : "Today's picks (set the clock for festivals)", kDim);
    }
    for (int i = 0; i < shelf.count; i++) {
        const int id = shelf.item[i];
        const char* badge = id == shelf.featured ? "SEASON " : "";
        switch (cat) {
            case shop::Category::kBg: {
                const bool own = probe.owns_bg(id);
                if (own) {
                    snprintf(buf, sizeof(buf), "%s\t%sOWNED", RoomName(id), badge);
                } else {
                    snprintf(buf, sizeof(buf), "%s\t%s%s%u", RoomName(id), badge, Money(),
                             static_cast<unsigned>(RoomPrice(id)));
                }
                AddButton(buf, id == shelf.featured ? kMagenta : kCyan, kActBuyBg, id, own || st_.credits >= RoomPrice(id));
                break;
            }
            case shop::Category::kFood: {
                const FoodInfo& fi = MealInfo(id);
                snprintf(buf, sizeof(buf), "%s\t%s%u x%d", fi.name, Money(), static_cast<unsigned>(fi.price),
                         probe.meal_count(id));
                AddButton(buf, kGreen, kActBuyFood, id, st_.credits >= fi.price, MealIcon(id));
                break;
            }
            case shop::Category::kSnack: {
                const FoodInfo& fi = SnackInfo(id);
                snprintf(buf, sizeof(buf), "%s\t%s%u x%d", fi.name, Money(), static_cast<unsigned>(fi.price),
                         probe.snack_count(id));
                AddButton(buf, kMagenta, kActBuySnack, id, st_.credits >= fi.price, SnackIcon(id));
                break;
            }
            case shop::Category::kSupp: {
                const SuppInfo& si = kSuppTable[id];
                snprintf(buf, sizeof(buf), "%s\t%s%u", si.name, Money(), static_cast<unsigned>(si.price));
                AddButton(buf, kYellow, kActBuySupp, id, st_.credits >= si.price, si.icon);
                break;
            }
            default: {  // ACC
                shop::AccItemName(id, name, sizeof(name));
                const bool own = probe.owns_wear(id);
                if (own) {
                    snprintf(buf, sizeof(buf), "%s\t%sOWNED", name, badge);
                } else {
                    snprintf(buf, sizeof(buf), "%s\t%s%s%u", name, badge, Money(),
                             static_cast<unsigned>(AccItemPrice(id)));
                }
                AddButton(buf, id == shelf.featured ? kMagenta : AccItemColor(id), kActBuyWear, id,
                          own || st_.credits >= AccItemPrice(id));
                break;
            }
        }
    }
    if (cat == shop::Category::kSupp) {
        AddText("Vitamin +HUN/HAP, Tea +2 DP, Drink +DP/HAP, Tonic +STR, Bite +EFF, Balm cures.", kDim);
    }
}

void TamaPage::BuildOwned() {
    char buf[96];
    char name[40];
    const auto cat = static_cast<shop::Category>(shop_cat_);
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    bool any = false;
    switch (cat) {
        case shop::Category::kBg: {
            const season::Festival fest = season::FestivalOn(today_);
            snprintf(buf, sizeof(buf), "%sAUTO (seasonal)\t%s", st_.bg_auto ? "> " : "",
                     fest == season::Festival::kNone ? "normal" : season::FestivalName(fest));
            AddButton(buf, kMagenta, kActRoomAuto, 1);
            for (int b = 0; b < kRooms; b++) {
                if (!probe.owns_bg(b)) continue;
                snprintf(buf, sizeof(buf), "%s%s", !st_.bg_auto && st_.bg_equipped == b ? "> " : "", RoomName(b));
                AddButton(buf, kCyan, kActEquipBg, b);
            }
            AddText("AUTO shows the festival room in season, else your room.", kDim);
            return;
        }
        case shop::Category::kFood:
            for (int f = 1; f < kMeals; f++) {
                if (probe.meal_count(f) == 0) continue;
                snprintf(buf, sizeof(buf), "Eat %s\tx%d", MealInfo(f).name, probe.meal_count(f));
                AddButton(buf, kGreen, kActFeed, f, st_.sleep == 0, MealIcon(f));
                any = true;
            }
            break;
        case shop::Category::kSnack:
            for (int sn = 0; sn < kAllSnacks; sn++) {
                if (probe.snack_count(sn) == 0) continue;
                snprintf(buf, sizeof(buf), "Eat %s\tx%d", SnackInfo(sn).name, probe.snack_count(sn));
                AddButton(buf, kMagenta, kActSnack, sn, st_.sleep == 0, SnackIcon(sn));
                any = true;
            }
            break;
        case shop::Category::kSupp:
            for (int i = 0; i < kSupps; i++) {
                if (st_.supp_inv[i] == 0) continue;
                snprintf(buf, sizeof(buf), "Use %s\tx%u %s", kSuppTable[i].name,
                         static_cast<unsigned>(st_.supp_inv[i]), kSuppTable[i].hint);
                AddButton(buf, kYellow, kActUseSupp, i, st_.sleep == 0, kSuppTable[i].icon);
                any = true;
            }
            break;
        default:  // ACC: one at a time
            AddButton(st_.wear_equipped < 0 ? "> NONE" : "NONE\ttake it off", kDim, kActEquipWear, -1);
            for (int w = 0; w < kAccItems; w++) {
                if (!probe.owns_wear(w)) continue;
                shop::AccItemName(w, name, sizeof(name));
                snprintf(buf, sizeof(buf), "%s%s", st_.wear_equipped == w ? "> " : "", name);
                AddButton(buf, AccItemColor(w), kActEquipWear, w);
                any = true;
            }
            break;
    }
    if (!any) {
        AddText("Nothing here yet: check today's shop.", kDim);
    }
}

void TamaPage::BuildLove() {
    char buf[80];
    lv_label_set_text(panel_title_, "RELATIONS");
    bool adult = !st_.choosing_egg && AtLeast(StageOf(st_.local), Stage::kAdult);
    for (int n = 0; n < kNpcs; n++) {
        bool known = (st_.npc_met >> n) & 1u;
        if (!known) {
            const char* hint = n == kNpcGlitchPhantom  ? "a late-night lift (22-04h)"
                               : n == kNpcSolarKitsune ? "3,000 steps in a day"
                                                       : kDestinationNames[n / 2];
            snprintf(buf, sizeof(buf), "???  (%s)", hint);
            AddText(buf, kDim);
            continue;
        }
        char hearts[kMaxHearts + 1];
        for (int i = 0; i < kMaxHearts; i++) {
            hearts[i] = i < st_.hearts[n] ? '*' : '-';
        }
        hearts[kMaxHearts] = 0;
        if (adult && st_.hearts[n] >= kMaxHearts) {
            snprintf(buf, sizeof(buf), "MATE %s\t%s", kNpcTable[n].name, hearts);
            AddButton(buf, kMagenta, kActMate, n);
        } else {
            snprintf(buf, sizeof(buf), "%s [%s]", kNpcTable[n].name, hearts);
            AddText(buf, n >= kExploreNpcs ? kYellow : kText);
        }
    }
    AddText("5/5 hearts + Stage IV+: mate for a GEN+1 egg with their accent.", kDim);
}

void TamaPage::BuildCare() {
    char buf[64];
    lv_label_set_text(panel_title_, "ANYA DAY CARE");
    AddButton(st_.daycare ? "DAY CARE\tON" : "DAY CARE\tOFF", st_.daycare ? kGreen : kDim,
              kActDaycare, st_.daycare ? 0 : 1);
    AddText("Anya feeds, plays and cleans for free, even offline (RTC ticks).", kText);
    snprintf(buf, sizeof(buf), "She has helped %lu times.", static_cast<unsigned long>(st_.daycare_actions));
    AddText(buf, kDim);
    AddLightsButton();
    AddText("At bedtime turn the lights off (day care does it). Lights on for 30 min = 1 care mistake.",
            kDim);
}

// ============================================================== actions

void TamaPage::OnRowClicked(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    auto* btn = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    self->PlaySfx(Sfx::kButton);
    uint32_t packed = static_cast<uint32_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    uint8_t action = static_cast<uint8_t>(packed >> 16);
    int arg = static_cast<int>(packed & 0xFFFF) - 1;
    if (self->HandleVsAction(action, arg)) {
        return;  // VS rows (TRAIN / SPAR / ADVENTURE / COLOSSEUM and the runs)
    }
    if (action == kActShopCat) {
        self->shop_cat_ = std::clamp(arg, 0, shop::kCategories - 1);
        self->panel_dirty_ = true;
        lv_obj_scroll_to_y(self->panel_list_, 0, LV_ANIM_OFF);
        return;  // rebuilt on the next Tick(), never inside this click (rule 24)
    }
    if (action == kActItemMode) {
        self->item_shop_ = !self->item_shop_;
        self->panel_dirty_ = true;
        lv_obj_scroll_to_y(self->panel_list_, 0, LV_ANIM_OFF);
        // Rebuilding from inside the clicked button's own event would delete
        // it mid-dispatch: the next Tick() rebuilds instead.
        return;
    }
    TamaGame::GetInstance().Do([action, arg](Engine& eng) -> Result {
        switch (action) {
            case kActFeed: return eng.Feed(arg);
            case kActSnack: return eng.Snack(arg);
            case kActCleanPoop: return eng.CleanPoop();
            case kActCleanRoom: return eng.CleanRoom();
            case kActPlay: return eng.Play();
            case kActExplore: return eng.Explore(arg);
            case kActBuyFood: return eng.BuyFood(arg);
            case kActBuySnack: return eng.BuySnack(arg);
            case kActBuyWear: return eng.BuyWear(arg);
            case kActBuyBg: return eng.BuyBackground(arg);
            case kActEquipWear: return eng.EquipWear(arg);
            case kActEquipBg: return eng.EquipBackground(arg);
            case kActMate: return eng.Mate(arg);
            case kActDaycare: return eng.SetDaycare(arg == 1);
            case kActEgg: return eng.ChooseEgg(arg);
            case kActLights: return eng.SetLights(arg == 0);
            case kActWake: return eng.WakeUp();
            case kActBuySupp: return eng.BuySupp(arg);
            case kActUseSupp: return eng.UseSupp(arg);
            case kActRoomAuto: return eng.SetRoomAuto(arg == 1);
            default: return Result{};
        }
    });
    // The panel refreshes on the next Tick() from the new state.
}

void TamaPage::OnHabitatPressed(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (self == nullptr || indev == nullptr || self->habitat_img_ == nullptr) {
        return;
    }
    if (self->fight_shown()) {
        self->OnBattleTap();  // anywhere on the habitat locks the meter / starts the wave
        return;
    }
    if (self->st_.choosing_egg) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t area;
    lv_obj_get_coords(self->habitat_img_, &area);
    int x = p.x - area.x1, y = p.y - area.y1;
    int px = static_cast<int>(self->pet_x_);
    constexpr int kSlop = 10;  // fingers are wider than pixels
    if (x < px - kSlop || x > px + kPetPx + kSlop || y < kPetY - 20 - kSlop || y > art::kFloorY + kSlop) {
        return;
    }
    if (self->st_.sleep != 0) {
        TamaGame::GetInstance().PetTap();  // "Shh... sleeping": no hop, no chirp
        return;
    }
    // The hop + heart always play; TamaGame decides whether happiness rises
    // (cooldown) and its message arrives through the event sequence.
    self->hop_ticks_ = 12;
    self->big_hop_ = false;
    self->SpawnHearts(1);
    self->PlaySfx(Sfx::kPet);
    TamaGame::GetInstance().PetTap();
}

void TamaPage::SpawnHearts(int count) {
    for (Heart& h : hearts_) {
        if (count <= 0) {
            break;
        }
        if (h.ttl > 0) {
            continue;
        }
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        h.drift = static_cast<int8_t>(static_cast<int>(rng_ % 3) - 1);
        h.x = static_cast<int16_t>(static_cast<int>(pet_x_) + 22 + h.drift * 8);
        h.y = static_cast<int16_t>(kPetY - 6);
        h.ttl = 14;
        count--;
    }
}

void TamaPage::ShowLog(const char* text, bool ok) {
    if (log_label_ == nullptr || text == nullptr || text[0] == 0) {
        return;
    }
    lv_label_set_text(log_label_, text);
    lv_obj_set_style_text_color(log_label_, lv_color_hex(ok ? kGreen : kAmber), 0);
    lv_obj_remove_flag(log_label_, LV_OBJ_FLAG_HIDDEN);
    log_left_ms_ = kLogMs;
}

// ============================================================== animation

void TamaPage::LoadAssets() {
    auto& cache = TamaCache::GetInstance();
    if (!cache_seen_ && cache.ready()) {
        // The SD art finished loading: re-pick every asset from the cache.
        cache_seen_ = true;
        asset_species_ = -1;
        wear_anchor_ = {-1, -1, -1};
        asset_bg_ = -1;
        BuildFoodIcons();
        if (panel_list_ != nullptr) {
            lv_obj_invalidate(panel_list_);
        }
    }
    const bool choosing = st_.choosing_egg != 0;
    int species = choosing ? -2 : st_.egg * kLocalSpecies + st_.local;
    bool sick = st_.sick != 0;
    bool accent = st_.has_accent != 0;
    constexpr size_t kSprBytes = static_cast<size_t>(art::kSprite) * art::kSprite * 2;
    if (species != asset_species_ || sick != asset_sick_ || accent != asset_accent_) {
        cache.RequestSprites(0, choosing ? -1 : species);  // optional /sdcard/tama_sprites/ frame set
        if (choosing) {
            // The 7 eggs are pre-drawn in eggs_ (Build).
        } else {
            // /sdcard/tama/pet art is used sick or not (PR #37: sick no longer
            // bypasses SD art); it has no sick variant, so Render adds the
            // distress cue. The built-in art draws its own sick face.
            const uint16_t* f0 = cache.pet(st_.egg, st_.local, 0);
            const uint16_t* f1 = cache.pet(st_.egg, st_.local, 1);
            pet_from_sd_ = f0 != nullptr && f1 != nullptr;
            if (pet_from_sd_) {
                memcpy(pet_[0], f0, kSprBytes);
                memcpy(pet_[1], f1, kSprBytes);
            } else {
                for (int f = 0; f < 2; f++) {
                    art::DrawPet(pet_[f], st_.egg, st_.local, f, sick, accent, st_.accent);
                }
            }
            if (asset_species_ >= 0 && asset_species_ != species) {
                flash_ticks_ = 16;  // evolution flash
            }
        }
        asset_species_ = species;
        asset_sick_ = sick;
        asset_accent_ = accent;
        wear_anchor_ = {-1, -1, -1};  // re-anchor the wearable
    }
    // The room: AUTO shows the festival room of today's date (tama_season.h),
    // else the equipped room. The date is re-read every 64 ticks (~8 s).
    if (today_ == 0 || (ticks_ & 63) == 0) {
        today_ = TamaGame::Today();
    }
    const int fest_room = FestivalRoom(static_cast<int>(season::FestivalOn(today_)));
    int bg = st_.bg_auto && fest_room >= 0 ? fest_room : st_.bg_equipped;
    if (bg < 0 || bg >= kRooms) {
        bg = 0;
    }
    if (bg != asset_bg_) {
        if (bg >= kBackgrounds) {
            art::DrawFestival(room_, kHabW, kHabH, bg - kBackgrounds + 1);
        } else if (const uint16_t* sd = cache.background(bg); sd != nullptr) {
            memcpy(room_, sd, static_cast<size_t>(kHabW) * kHabH * 2);
        } else {
            art::DrawBackground(room_, kHabW, kHabH, bg);
        }
        festival_ = bg >= kBackgrounds ? bg - kBackgrounds + 1 : 0;
        asset_bg_ = bg;
    }
}

void TamaPage::OnListScroll(lv_event_t* e) {
    auto self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    if (self == nullptr) {
        return;
    }
    self->SetScrolling(lv_event_get_code(e) == LV_EVENT_SCROLL_BEGIN);
}

void TamaPage::PollScroll() {
    if (scrolling_ && (panel_list_ == nullptr || !lv_obj_is_scrolling(panel_list_))) {
        SetScrolling(false);
    }
}

void TamaPage::SetScrolling(bool scrolling) {
    if (scrolling_ == scrolling) {
        return;
    }
    scrolling_ = scrolling;
    if (scroll_hook_) {
        scroll_hook_();
    }
}

void TamaPage::UpdateRoaming() {
    auto rnd = [this](uint32_t n) {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        rng_ ^= rng_ << 5;
        return n == 0 ? 0u : rng_ % n;
    };
    if (hop_ticks_ > 0 && st_.sleep == 0) {
        hop_ticks_--;
        return;
    }
    hop_ticks_ = st_.sleep != 0 ? 0 : hop_ticks_;
    Stage stg = StageOf(st_.local);
    if (st_.choosing_egg || stg == Stage::kEgg) {
        motion_ = Motion::kIdle;
        pet_x_ = target_x_ = (kHabW - kPetPx) / 2.0f;
        return;
    }
    if (st_.sleep != 0) {
        // No roaming while asleep: in bed at night, where it stood for a nap.
        motion_ = Motion::kIdle;
        motion_ticks_ = 10;
        if (st_.sleep == static_cast<uint8_t>(Sleep::kNight)) {
            pet_x_ = target_x_ = static_cast<float>(kBedPetX);
            face_left_ = false;
        }
        return;
    }
    float speed = st_.sick ? 0.8f : (st_.happy <= kAlertLow || st_.hunger <= kAlertLow) ? 1.2f : 2.2f;
    if (motion_ == Motion::kWalk) {
        float dx = target_x_ - pet_x_;
        if (std::fabs(dx) <= speed) {
            pet_x_ = target_x_;
            motion_ = Motion::kIdle;
            // Sad or sick pets mope around longer.
            motion_ticks_ = 8 + static_cast<int>(rnd(st_.sick || st_.happy <= kAlertLow ? 50 : 24));
        } else {
            pet_x_ += dx > 0 ? speed : -speed;
            face_left_ = dx < 0;
        }
        return;
    }
    if (--motion_ticks_ <= 0) {
        motion_ = Motion::kWalk;
        target_x_ = static_cast<float>(kRoamMin + static_cast<int>(rnd(kRoamMax - kRoamMin)));
        face_left_ = target_x_ < pet_x_;
    }
}

// The sick skull floats beside the pet, outside its 64 px box (accessories
// stay inside it), on the side it faces unless that clips.
int TamaPage::SkullX(int x) const {
    constexpr int kSkullW = art::kIconSize * 2;
    int sx = face_left_ ? x - kSkullW - 2 : x + kPetPx + 2;
    if (sx < 0) sx = x + kPetPx + 2;
    if (sx + kSkullW > kHabW) sx = x - kSkullW - 2;
    return sx;
}

void TamaPage::Render() {
    if (frame_ == nullptr || room_ == nullptr) {
        return;
    }
    memcpy(frame_, room_, static_cast<size_t>(kHabW) * kHabH * 2);
    if (festival_ != 0) {
        art::FestivalOverlay(frame_, kHabW, kHabH, festival_, ticks_);  // snow, fireworks, flames, bats
    }
    // Poop piles along the right side; a flush washes them off to the right.
    const int piles = flush_.active() ? flush_.piles() : st_.poop;
    for (int i = 0; i < piles && !st_.choosing_egg; i++) {
        const int base = kHabW - 34 - i * 28;
        const int px = flush_.active() ? flush_.PileX(base, kHabW, 2 * art::kPoopSize) : base;
        art::Blit(frame_, kHabW, kHabH, poop_[(ticks_ / 4 + i) & 1], art::kPoopSize, art::kPoopSize, px,
                  art::kFloorY - 2 * art::kPoopSize + 3, 2, false);
    }
    if (st_.choosing_egg) {
        // All 7 eggs in a row, wobbling in turn.
        constexpr size_t kSpr = static_cast<size_t>(art::kSprite) * art::kSprite;
        for (int e = 0; e < kEggTypes; e++) {
            int f = ((ticks_ / 3) + static_cast<uint32_t>(e)) & 1;
            art::Blit(frame_, kHabW, kHabH, eggs_ + kSpr * (e * 2 + f), art::kSprite, art::kSprite, 12 + e * 54,
                      art::kFloorY - art::kSprite - 20, 1, false);
        }
        return;
    }
    Stage stg = StageOf(st_.local);
    if (st_.sleep != 0 && stg != Stage::kEgg) {
        RenderSleeper(static_cast<int>(pet_x_), st_.sleep == static_cast<uint8_t>(Sleep::kNight));
        RenderFlush();
        return;
    }
    int frame;
    if (stg == Stage::kEgg) {
        frame = (ticks_ / 3) & 1;  // wobble
    } else if (motion_ == Motion::kWalk) {
        frame = (ticks_ / 2) & 1;
    } else {
        frame = (ticks_ / 5) & 1;  // breathing
    }
    int y = kPetY;
    if (hop_ticks_ > 0) {
        // 3 hops of 4 ticks each.
        int phase = hop_ticks_ % 4;
        int high = big_hop_ ? 20 : 12;  // favourite food: bigger jumps
        y -= (phase == 1 || phase == 2) ? high : (phase == 3 ? high / 2 : 0);
        frame = 1;
    }
    int x = static_cast<int>(pet_x_);
    // SD frame sets (if any) add eating / happy / refusing / sad poses; a sick
    // pet shows hurt / sick frames (sprite_pose.h).
    int pose = frame ? TamaCache::kIdle1 : TamaCache::kIdle0;
    if (eat_ticks_ > 0) {
        pose = (ticks_ / 2) & 1 ? TamaCache::kEat1 : TamaCache::kEat0;
    } else if (hop_ticks_ > 0) {
        pose = TamaCache::kHappy;
    } else if (refuse_ticks_ > 0) {
        pose = TamaCache::kRefuse;
    } else if (st_.happy <= kAlertLow && motion_ != Motion::kWalk) {
        pose = TamaCache::kSad;
    }
    const uint16_t* sprite = PetFrame(pose, st_.sick ? static_cast<int>((ticks_ / 4) & 1) : frame);
    const uint16_t* shape = sprite;  // untinted: the head is measured on it
    bool white = false;
    if (flash_ticks_ > 0) {
        flash_ticks_--;
        if (flash_ticks_ & 2) {
            Whiten(scratch_, sprite, art::kSprite * art::kSprite);
            sprite = scratch_;
            white = true;
        }
    }
    if (!white && pet_distress_) {
        // Sick on a healthy frame: a sickly tint and a 1 px shiver.
        art::SickTint(scratch_, sprite, art::kSprite * art::kSprite);
        sprite = scratch_;
        x += (ticks_ & 2) ? 1 : -1;
    }
    // SD frame sets may face left (sprite_facing.h): mirror so the art faces
    // face_left_, which is also the side the food is drawn on.
    const bool flip = MirrorFor(face_left_, pet_art_left_);
    art::Blit(frame_, kHabW, kHabH, sprite, art::kSprite, art::kSprite, x, y, 2, flip);
    if (st_.wear_equipped >= 0 && stg != Stage::kEgg && !white) {
        // Wearables and accessories sit on the head: the species anchor for
        // built-in art, the measured top of an SD frame (it bobs with it).
        const art::Anchor a = pet_from_frames_ ? art::HeadAnchorOf(shape, art::PetAnchor(st_.egg, st_.local))
                                               : art::PetAnchor(st_.egg, st_.local);
        const int wear = st_.wear_equipped;
        if (wear != asset_wear_ || a.hx != wear_anchor_.hx || a.hy != wear_anchor_.hy || a.hr != wear_anchor_.hr) {
            wear_from_sd_ = false;
            if (IsAccessory(wear)) {
                art::DrawAccessory(wear_, wear - kWearables, a);
            } else if (const uint16_t* sd = TamaCache::GetInstance().wear(wear); sd != nullptr) {
                memcpy(wear_, sd, static_cast<size_t>(art::kSprite) * art::kSprite * 2);
                wear_from_sd_ = true;
            } else {
                art::DrawWear(wear_, wear, a);
            }
            asset_wear_ = wear;
            wear_anchor_ = a;
        }
        // SD wearable files are drawn for kWearAnchor: shift them onto this head.
        int wx = 0, wy = 0;
        if (wear_from_sd_) {
            wx = (a.hx - art::kWearAnchor.hx) * 2;
            wy = (a.hy - art::kWearAnchor.hy) * 2;
        }
        const int bob = pet_from_frames_ ? 0 : (frame ? 2 : 0);
        art::Blit(frame_, kHabW, kHabH, wear_, art::kSprite, art::kSprite, x + (flip ? -wx : wx), y + wy + bob, 2,
                  flip);
    }
    if (st_.sick) {
        art::Blit(frame_, kHabW, kHabH, sick_icon_, art::kIconSize, art::kIconSize, SkullX(x),
                  y - 6 + static_cast<int>((ticks_ / 4) & 1), 2, false);
    }
    if (eat_ticks_ > 0 && eat_icon_ >= 0 && eat_icon_ < kFoodIcons && food_ != nullptr &&
        !(eat_ticks_ < 5 && (eat_ticks_ & 1))) {
        const uint16_t* icon = food_ + static_cast<size_t>(art::kFoodSize) * art::kFoodSize * eat_icon_;
        int fx = face_left_ ? x - 2 * art::kFoodSize + 4 : x + kPetPx - 4;
        art::Blit(frame_, kHabW, kHabH, icon, art::kFoodSize, art::kFoodSize, fx,
                  art::kFloorY - 2 * art::kFoodSize + 1, 2, false);
    }
    RenderFlush();  // the water runs over the floor, in front of the pet's feet
    for (const Heart& h : hearts_) {
        if (h.ttl > 0) {
            art::Blit(frame_, kHabW, kHabH, heart_icon_, art::kIconSize, art::kIconSize, h.x, h.y,
                      h.ttl > 4 ? 2 : 1, false);
        }
    }
    if (hop_ticks_ > 0) {
        int hy = y - 18 - (12 - hop_ticks_);
        art::Blit(frame_, kHabW, kHabH, heart_icon_, art::kIconSize, art::kIconSize, x + 6, hy, 2, false);
        art::Blit(frame_, kHabW, kHabH, heart_icon_, art::kIconSize, art::kIconSize, x + 40, hy + 6, 1, false);
    }
    if (st_.lights_off) {
        art::NightTint(frame_, kHabW * kHabH);
    }
}

// Asleep: eyes closed, tucked into bed at night (napping on the floor by
// day), Zzz floating up. Lights off dims the room into the night palette.
// A sick sleeper keeps its SD sleep frames (PR #37) and the skull.
void TamaPage::RenderSleeper(int x, bool in_bed) {
    const art::Anchor a = art::PetAnchor(st_.egg, st_.local);
    const int species = st_.egg * kLocalSpecies + st_.local;
    auto& cache = TamaCache::GetInstance();
    if (const uint16_t* sd = cache.sprite(0, species, (ticks_ / 6) & 1 ? TamaCache::kSleep1 : TamaCache::kSleep0);
        sd != nullptr) {
        memcpy(sleep_pet_, sd, static_cast<size_t>(art::kSprite) * art::kSprite * 2);  // drawn asleep already
    } else {
        const uint16_t* idle = cache.sprite(0, species, TamaCache::kIdle0);
        memcpy(sleep_pet_, idle != nullptr ? idle : pet_[0], static_cast<size_t>(art::kSprite) * art::kSprite * 2);
        art::CloseEyes(sleep_pet_, a);
    }
    int y = kPetY;
    if (in_bed) {
        // Head on the pillow just above the blanket's hem.
        y = std::max(0, kBedY + 2 * art::kBedBlanketY - 2 * (a.hy + 3));
        art::Blit(frame_, kHabW, kHabH, bed_, art::kBedW, art::kBedH, kBedX, kBedY, 2, false);
    }
    art::Blit(frame_, kHabW, kHabH, sleep_pet_, art::kSprite, art::kSprite, x, y, 2, false);
    if (in_bed) {
        // The blanket again, over the body: everything below its hem.
        const int hem = kBedY + 2 * art::kBedBlanketY;
        for (int row = hem; row < kBedY + 2 * art::kBedH && row < kHabH; row++) {
            int sy = (row - kBedY) / 2;
            for (int sx = 3; sx < art::kBedW - 3; sx++) {
                uint16_t c = bed_[sy * art::kBedW + sx];
                if (c == art::kKey) {
                    continue;
                }
                int px = kBedX + sx * 2;
                if (px >= 0 && px + 1 < kHabW) {
                    frame_[row * kHabW + px] = c;
                    frame_[row * kHabW + px + 1] = c;
                }
            }
        }
    }
    if (st_.sick) {
        art::Blit(frame_, kHabW, kHabH, sick_icon_, art::kIconSize, art::kIconSize, SkullX(x), y - 6, 2, false);
    }
    if (st_.lights_off) {
        art::NightTint(frame_, kHabW * kHabH);
    }
    // Three Zs drifting up and growing, drawn after the tint so they glow.
    for (int k = 0; k < 3; k++) {
        int phase = static_cast<int>((ticks_ / 2 + static_cast<uint32_t>(k) * 6) % 18);
        int zx = x + 46 + phase;
        int zy = y + 10 - phase * 2;
        art::Blit(frame_, kHabW, kHabH, zzz_icon_, art::kIconSize, art::kIconSize, zx, zy, phase > 8 ? 2 : 1,
                  false);
    }
}

void TamaPage::Tick() {
    if (page_ == nullptr || frame_ == nullptr) {
        return;
    }
    ticks_++;
    auto& game = TamaGame::GetInstance();
    st_ = game.Snapshot();
    UpdateSleepButton();

    if (uint32_t seq = game.event_seq(); seq != seen_event_) {
        seen_event_ = seq;
        TamaGame::Event ev = game.LastEvent();
        ShowLog(ev.msg, ev.ok);
        if (!ev.ok) {
            refuse_ticks_ = 10;
        }
        if (ev.hop) {
            hop_ticks_ = ev.celebrate ? 16 : 12;
            big_hop_ = ev.celebrate;
        }
        if (ev.celebrate) {
            SpawnHearts(3);
        }
        if (ev.food_icon >= 0) {
            eat_icon_ = ev.food_icon;
            eat_ticks_ = 16;
        }
        if (ev.flush > 0) {
            flush_.Start(ev.flush);  // WC: water washes the piles away (timer-driven)
            PlaySfx(Sfx::kFlush);
        }
    }
    if (flush_.active() && !fight_shown()) {
        const FlushAnim::Phase before = flush_.phase();
        flush_.Step();
        if (before != FlushAnim::Phase::kSparkle && flush_.phase() == FlushAnim::Phase::kSparkle) {
            PlaySfx(Sfx::kSparkle);
        }
    }
    if (st_.daycare_actions != seen_daycare_) {
        if (st_.daycare_actions > seen_daycare_ && log_left_ms_ <= 0) {
            if (st_.sleep != 0) {
                ShowLog("ANYA DAY CARE: tucked in, lights off", true);
            } else {
                ShowLog("ANYA DAY CARE: fed, played & cleaned up", true);
                hop_ticks_ = 12;
                big_hop_ = false;
            }
        }
        seen_daycare_ = st_.daycare_actions;
    }
    if (log_left_ms_ > 0) {
        log_left_ms_ -= static_cast<int>(period_ms());
    }
    if (log_label_ != nullptr && log_left_ms_ <= 0 && !lv_obj_has_flag(log_label_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(log_label_, LV_OBJ_FLAG_HIDDEN);
    }

    if (eat_ticks_ > 0) {
        eat_ticks_--;
    }
    if (refuse_ticks_ > 0) {
        refuse_ticks_--;
    }
    for (Heart& h : hearts_) {  // float up and fade
        if (h.ttl > 0) {
            h.ttl--;
            h.y = static_cast<int16_t>(h.y - 2);
            if (ticks_ & 1) {
                h.x = static_cast<int16_t>(h.x + h.drift);
            }
        }
    }
    LoadAssets();
    // The fight runs while the VS screen shows it; elsewhere it is paused,
    // except a result / banner, which needs no input and finishes on its own.
    if (fight_shown() || (flow_.active() && (flow_.phase == vs::Phase::kResult || flow_.phase == vs::Phase::kBanner))) {
        TickBattle();
    }
    UpdateOverlays();
    if (fight_shown()) {
        RenderBattle();
    } else {
        UpdateRoaming();
        Render();
    }
    if (habitat_img_ != nullptr) {
        lv_obj_invalidate(habitat_img_);
    }

    Engine eng = game.EngineCopy();
    bool alert = eng.alert();
    if (alert && !alert_seen_) {
        PlaySfx(Sfx::kAlert);  // the "!" just appeared
    }
    alert_seen_ = alert;
    if (alert_label_ != nullptr) {
        if (alert && (ticks_ & 4) && !fight_shown()) {  // never over the shot meter
            lv_obj_remove_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (lv_obj_t* icon = icons_[static_cast<int>(Screen::kAlert)]; icon != nullptr) {
        uint32_t c = alert && (ticks_ & 4) ? kRed : kCyan;
        lv_obj_set_style_border_color(icon, lv_color_hex(c), 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(c), 0);
    }
    if (credits_label_ != nullptr) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%s%lu", Money(), static_cast<unsigned long>(st_.credits));
        if (strcmp(lv_label_get_text(credits_label_), buf) != 0) {
            lv_label_set_text(credits_label_, buf);
            lv_obj_align(credits_label_, LV_ALIGN_TOP_RIGHT, -(640 - kHabW) - 36, 4);  // left of the "!"
        }
    }
    RebuildPanel();
}

// ============================================================== battles

namespace {

constexpr int kMeX = 40;                          // pet stands here in a fight
constexpr int kFoeX = kHabW - 40 - kPetPx;        // foe (mirrored)
constexpr int kGaugeX = 100, kGaugeY = 6, kGaugeW = 200, kGaugeH = 8;
constexpr int kShotTicks = 12;                    // projectile flight
constexpr int kImpactTicks = 8;                   // flash / dodge after it lands
constexpr int kDummyX = kHabW - 90;
// Overlay labels during a fight sit below the meter's bounding box: the meter
// frame (kGaugeY - 2 .. + kGaugeH + 2), its time bar (+3 .. +5) and the HP
// pips / pool bars (y 19..27) all end above kFightLogY.
constexpr int kMeterBottom = kGaugeY + kGaugeH + 5;
constexpr int kHpBottom = 27;
constexpr int kFightLogY = std::max(kMeterBottom, kHpBottom) + 3;
constexpr int kIdleLogY = 2;
static_assert(kFightLogY > kGaugeY + kGaugeH + 5, "the log must clear the shot meter");
// 2v2: the pet in front of its ally, foe 1 in front of foe 2.
constexpr int kTagAllyX = 14;
constexpr int kTagPetX = 84;
constexpr int kTagFoe1X = kHabW - 84 - kPetPx;
constexpr int kTagFoe2X = kHabW - 14 - kPetPx;

uint16_t C565(uint32_t c) { return art::Rgb(c); }

void FillRect(uint16_t* f, int x, int y, int w, int h, uint16_t c) {
    for (int yy = std::max(0, y); yy < std::min(kHabH, y + h); yy++) {
        for (int xx = std::max(0, x); xx < std::min(kHabW, x + w); xx++) {
            f[yy * kHabW + xx] = c;
        }
    }
}

void FillCircle(uint16_t* f, int cx, int cy, int r, uint16_t c) {
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r * r) {
                FillRect(f, cx + dx, cy + dy, 1, 1, c);
            }
        }
    }
}

// 3 x 5 digits + '-' for the floating damage numbers.
constexpr uint16_t kGlyphs[11] = {
    0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF, 0x01C0,
};
void DrawGlyph(uint16_t* f, int x, int y, int g, int scale, uint16_t c) {
    for (int row = 0; row < 5; row++) {
        for (int col = 0; col < 3; col++) {
            if ((kGlyphs[g] >> (14 - row * 3 - col)) & 1) {
                FillRect(f, x + col * scale, y + row * scale, scale, scale, c);
            }
        }
    }
}

void DrawHp(uint16_t* f, int x, int hp, bool right) {
    for (int i = 0; i < battle::kMaxHp; i++) {
        int px = right ? x - (i + 1) * 8 : x + i * 8;
        FillRect(f, px, 20, 7, 6, C565(0x05060F));
        FillRect(f, px + 1, 21, 5, 4, i < hp ? C565(right ? 0xFF3B3B : 0x39FF14) : C565(0x2A3048));
    }
}

// One team's 30 HP pool (2v2): 4 px per HP, green / red, from the edge in.
void DrawPool(uint16_t* f, int x, int hp, bool right) {
    constexpr int kW = battle::kTagHp * 4;
    const int x0 = right ? x - kW : x;
    FillRect(f, x0 - 1, 19, kW + 2, 8, C565(0x05060F));
    FillRect(f, x0, 20, kW, 6, C565(0x2A3048));
    const int w = std::clamp(hp, 0, static_cast<int>(battle::kTagHp)) * 4;
    FillRect(f, right ? x0 + kW - w : x0, 20, w, 6, C565(right ? 0xFF3B3B : 0x39FF14));
    for (int i = 1; i < 3; i++) {
        FillRect(f, x0 + i * kW / 3, 20, 1, 6, C565(0x05060F));  // 10 HP ticks
    }
}

// 1..3 digits, 2x glyphs.
void DrawNumber(uint16_t* f, int x, int y, int n, uint16_t c) {
    n = std::clamp(n, 0, 999);
    char d[4];
    const int len = snprintf(d, sizeof(d), "%d", n);
    for (int i = 0; i < len; i++) {
        DrawGlyph(f, x + i * 8, y, d[i] - '0', 2, c);
    }
}

}  // namespace

// WC flush (tama_flush.h): water floods the floor, a foamy crest sweeps the
// piles off to the right, then it drains with sparkles. ~2.75 s at 8 FPS.
void TamaPage::RenderFlush() {
    if (!flush_.active() || frame_ == nullptr) {
        return;
    }
    const uint16_t water = C565(0x1E78D8), deep = C565(0x1450A0), foam = 0xFFFF, drop = C565(0xA8E0FF);
    const int depth = flush_.WaterHeight(14);
    const int front = flush_.FrontX(kHabW);
    const bool sweep = flush_.phase() == FlushAnim::Phase::kSweep;
    static constexpr int8_t kWave[8] = {0, 1, 2, 2, 1, 0, -1, -1};
    for (int x = 0; x < kHabW; x++) {
        // Ahead of the crest the water is shallow; behind it full depth.
        const int d = sweep && x > front ? depth / 3 : depth;
        if (d <= 0) continue;
        const int top = art::kFloorY + 4 - d + kWave[(x / 4 + static_cast<int>(ticks_)) & 7];
        FillRect(frame_, x, top, 1, art::kFloorY + 6 - top, (x / 6 + static_cast<int>(ticks_)) % 5 ? water : deep);
        if (((x + static_cast<int>(ticks_) * 3) % 7) == 0) FillRect(frame_, x, top, 1, 1, foam);
    }
    if (sweep && front < kHabW) {
        // The crest: a foam wall with droplets flying ahead of it.
        FillRect(frame_, front - 3, art::kFloorY - depth - 4, 4, depth + 10, foam);
        for (int k = 0; k < 6; k++) {
            const int dx = front + 3 + (k * 5 + static_cast<int>(ticks_) * 2) % 14;
            const int dy = art::kFloorY - depth - 6 - (k * 7 + static_cast<int>(ticks_)) % 12;
            FillRect(frame_, dx, dy, 2, 2, drop);
        }
    }
    if (flush_.phase() == FlushAnim::Phase::kSparkle) {
        for (int k = 0; k < 10; k++) {
            const int sx = (k * 41 + flush_.tick() * 17) % kHabW;
            const int sy = art::kFloorY - 6 - (k * 13 + flush_.tick() * 5) % 40;
            const uint16_t c = (k + flush_.tick()) & 1 ? 0xFFFF : C565(0xFFD23F);
            FillRect(frame_, sx - 2, sy, 5, 1, c);
            FillRect(frame_, sx, sy - 2, 1, 5, c);
        }
    }
}

// The pet's frame: its SD frame set when one is loaded (sprite_pose.h picks
// the pose; a sick / injured pet gets hurt_0/1, else sick_0/1, else idle +
// distress), else pet_[] (/sdcard/tama/pet or built-in art).
const uint16_t* TamaPage::PetFrame(int sd_frame, int fallback) const {
    pet_distress_ = false;
    pet_from_frames_ = false;
    if (!st_.choosing_egg) {
        auto& cache = TamaCache::GetInstance();
        const int species = st_.egg * kLocalSpecies + st_.local;
        const pose::Pick pick = pose::PickPetPose(cache.sprite_frames(0, species), sd_frame, fallback & 1, st_.sick != 0);
        if (pick.frame >= 0) {
            if (const uint16_t* sd = cache.sprite(0, species, pick.frame); sd != nullptr) {
                pet_art_left_ = cache.sprite_faces_left(0, species);
                pet_distress_ = pick.distress;
                pet_from_frames_ = true;
                return sd;
            }
        }
    }
    pet_art_left_ = false;  // built-in art faces right / front
    pet_distress_ = st_.sick != 0 && pet_from_sd_;  // /sdcard/tama/pet art has no sick face
    return pet_[fallback & 1];
}

const uint16_t* TamaPage::FoeFrame(int sd_frame, int fallback) const {
    auto& cache = TamaCache::GetInstance();
    foe_art_left_ = cache.sprite_faces_left(1, bfoe_);
    if (const uint16_t* sd = cache.sprite(1, bfoe_, sd_frame); sd != nullptr) {
        return sd;
    }
    if (const uint16_t* idle = cache.sprite(1, bfoe_, fallback ? TamaCache::kIdle1 : TamaCache::kIdle0);
        idle != nullptr) {
        return idle;
    }
    foe_art_left_ = false;
    return foe_[fallback & 1];
}

void TamaPage::LoadFoe(int foe, uint16_t* const dst[2], int& loaded) {
    if (foe < 0 || foe == loaded || dst[0] == nullptr) {
        return;
    }
    loaded = foe;
    const int egg = foe / kLocalSpecies, local = foe % kLocalSpecies;
    auto& cache = TamaCache::GetInstance();
    for (int f = 0; f < 2; f++) {
        if (const uint16_t* sd = cache.pet(egg, local, f); sd != nullptr) {
            memcpy(dst[f], sd, static_cast<size_t>(art::kSprite) * art::kSprite * 2);
        } else {
            art::DrawPet(dst[f], egg, local, f, false, false, 0);
        }
    }
}

void TamaPage::StartVs(vs::Mode mode, BattleKind kind, int foe, int foe2, bool prompt_first) {
    bkind_ = kind;
    bfoe_ = foe;
    bfoe2_ = foe2;
    bally_ = -1;
    recorded_ = false;
    train_hits_ = 0;
    for (int i = 0; i < 4; i++) {
        flash_[i] = dodge_[i] = 0;
    }
    dmg_ttl_ = 0;
    plan_ = {};
    vol_ = vt_ = 0;
    flow_.Begin(mode, foe2 >= 0, prompt_first);
    if (prompt_first) {
        PreparePrompt();
    } else {
        SetupFight();
    }
    panel_dirty_ = true;  // rebuilt on the next Tick (this may run inside a row's click)
    if (screen_ != Screen::kBattle) {
        screen_ = Screen::kBattle;
        for (int i = 0; i < static_cast<int>(Screen::kCount); i++) {
            if (icons_[i] != nullptr) {
                if (i == static_cast<int>(Screen::kBattle)) {
                    lv_obj_add_state(icons_[i], LV_STATE_CHECKED);
                } else {
                    lv_obj_remove_state(icons_[i], LV_STATE_CHECKED);
                }
            }
        }
    }
}

// The next adventure wave / cup round, from the engine (the run lives there).
void TamaPage::PreparePrompt() {
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const PetState& s = probe.state();
    char buf[64];
    if (flow_.mode == vs::Mode::kAdventure) {
        bfoe_ = probe.adventure_foe();
        bfoe2_ = -1;
        run_area_ = s.adv_area;
        snprintf(buf, sizeof(buf), "Area %u wave %u/%d: tap to fight", static_cast<unsigned>(s.adv_area),
                 static_cast<unsigned>(s.adv_wave + 1), probe.adventure_waves(s.adv_area));
    } else {
        bfoe_ = probe.cup_foe();
        bfoe2_ = probe.cup_foe2();
        snprintf(buf, sizeof(buf), "%s round %u: tap to fight", CupName(s.cup_active),
                 static_cast<unsigned>(s.cup_round + 1));
    }
    if (bfoe_ < 0) {
        flow_.Stop();  // the run ended (injury, quit by voice)
        panel_dirty_ = true;
        return;
    }
    flow_.tag = bfoe2_ >= 0;
    bally_ = flow_.tag ? probe.tag_ally() : -1;
    LoadFoe(bfoe_, foe_, bfoe_loaded_);
    TamaCache::GetInstance().RequestSprites(1, bfoe_);
    LoadFoe(bfoe2_, foe2_, bfoe2_loaded_);
    LoadFoe(bally_, ally_, bally_loaded_);
    ShowLog(buf, true);
    panel_dirty_ = true;
}

void TamaPage::SetupFight() {
    recorded_ = false;
    train_hits_ = 0;
    plan_ = {};
    vol_ = vt_ = 0;
    if (flow_.mode == vs::Mode::kTrain) {
        ShowLog("TRAIN: tap to lock the meter (3 tries)", true);
        return;
    }
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    LoadFoe(bfoe_, foe_, bfoe_loaded_);
    TamaCache::GetInstance().RequestSprites(1, bfoe_);
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    const uint32_t seed = rng_ ^ st_.rng ^ static_cast<uint32_t>(bfoe_ * 7919);
    run_area_ = probe.state().adv_area;
    char buf[64];
    if (bfoe2_ >= 0) {
        // 2v2 tag: the pet + its stage-matched CPU ally share one 30 HP pool.
        bally_ = probe.tag_ally();
        LoadFoe(bfoe2_, foe2_, bfoe2_loaded_);
        LoadFoe(bally_, ally_, bally_loaded_);
        tag_.Start(probe.PetFighter(), probe.FoeFighter(bally_), probe.FoeFighter(bfoe_), probe.FoeFighter(bfoe2_),
                   seed, probe.cup_meter(1), probe.cup_meter(2));
        my_hp_view_ = tag_.team_hp;
        foe_hp_view_ = tag_.foe_hp;
        snprintf(buf, sizeof(buf), "TAG vs %s + %s!", kSpecies[bfoe_].name, kSpecies[bfoe2_].name);
    } else {
        const int foe_meter = bkind_ == BattleKind::kCup         ? probe.cup_meter(1)
                              : bkind_ == BattleKind::kAdventure ? probe.adventure_meter()
                                                                 : battle::kNeutralMeter;
        battle_.Start(probe.PetFighter(), probe.FoeFighter(bfoe_), seed, foe_meter);
        my_hp_view_ = battle_.me.hp;
        foe_hp_view_ = battle_.foe.hp;
        snprintf(buf, sizeof(buf), "VS %s! Tap to lock the meter", kSpecies[bfoe_].name);
    }
    ShowLog(buf, true);
}

// VS rows. Returns false for actions that aren't VS actions.
bool TamaPage::HandleVsAction(uint8_t action, int arg) {
    switch (action) {
        case kActTrain: case kActSpar: case kActVsView: case kActAdventure: case kActCup: case kActVsResume:
        case kActVsFight: case kActVsExit: case kActAdvQuit: case kActCupQuit: case kActForfeit: break;
        default: return false;  // not a VS row: no engine copy
    }
    auto& game = TamaGame::GetInstance();
    Engine probe = game.EngineCopy();  // a throwaway copy: checks without changing the pet
    Result chk;
    const PetState& s = probe.state();
    switch (action) {
        case kActTrain:
            chk = probe.Train(0);
            if (!chk.ok) {
                ShowLog(chk.msg, false);
            } else {
                StartVs(vs::Mode::kTrain, BattleKind::kWild, -1, -1, false);
            }
            return true;
        case kActSpar: {
            if (!probe.CanBattle(chk, vs::Entry::kSpar)) {
                ShowLog(chk.msg, false);
                return true;
            }
            // A wild foe met while training takes the SPAR slot (no extra row).
            const bool wild = s.pending_foe >= 0;
            const int foe = wild ? s.pending_foe : probe.WildFoe();
            StartVs(wild ? vs::Mode::kWild : vs::Mode::kSpar, wild ? BattleKind::kWild : BattleKind::kSpar, foe, -1,
                    false);
            return true;
        }
        case kActVsView: {
            const VsView view = static_cast<VsView>(arg);
            const vs::Entry entry = view == VsView::kAdventure ? vs::Entry::kAdventure : vs::Entry::kColosseum;
            if (view != VsView::kMenu && !AtLeast(probe.stage(), Stage::kBaby2)) {
                ShowLog(vs::GateMessage(entry, probe.stage(), s.hunger, s.sick != 0, s.dp), false);
                return true;  // Egg / Stage I: say what unlocks it, stay on the menu
            }
            vs_view_ = view;
            panel_dirty_ = true;
            lv_obj_scroll_to_y(panel_list_, 0, LV_ANIM_OFF);
            return true;
        }
        case kActAdventure: {
            Result r = game.Do([arg](Engine& e) { return e.StartAdventure(arg); });
            if (r.ok && r.foe >= 0) {
                StartVs(vs::Mode::kAdventure, BattleKind::kAdventure, r.foe, -1, false);
            } else {
                ShowLog(r.msg, false);
            }
            return true;
        }
        case kActCup: {
            Result r = game.Do([arg](Engine& e) { return e.StartCup(arg); });
            if (r.ok && r.foe >= 0) {
                StartVs(vs::Mode::kCup, BattleKind::kCup, r.foe, game.EngineCopy().cup_foe2(), false);
            } else {
                ShowLog(r.msg, false);
            }
            return true;
        }
        case kActVsResume:
            // A run kept in the engine (the screen was left, the pet slept):
            // back to its FIGHT / EXIT prompt.
            if (s.adv_area != 0) {
                StartVs(vs::Mode::kAdventure, BattleKind::kAdventure, -1, -1, true);
            } else if (s.cup_active != 0) {
                StartVs(vs::Mode::kCup, BattleKind::kCup, -1, -1, true);
            }
            return true;
        case kActVsFight: {
            if (flow_.phase != vs::Phase::kPrompt) {
                return true;
            }
            const vs::Entry entry = flow_.mode == vs::Mode::kAdventure ? vs::Entry::kAdventure : vs::Entry::kColosseum;
            if (!probe.CanBattle(chk, entry)) {
                ShowLog(chk.msg, false);  // e.g. no DP left: rest or a snack, then CONTINUE
                return true;
            }
            PreparePrompt();
            if (flow_.phase != vs::Phase::kPrompt) {
                return true;
            }
            flow_.Fight(bfoe2_ >= 0);
            SetupFight();
            panel_dirty_ = true;
            return true;
        }
        case kActVsExit:
        case kActAdvQuit:
        case kActCupQuit: {
            Result r = game.Do([](Engine& e) {
                if (e.state().adv_area != 0) return e.QuitAdventure();
                return e.QuitCup();
            });
            if (r.msg[0] != 0) {
                ShowLog(r.msg, r.ok);
            }
            if (flow_.phase == vs::Phase::kPrompt) {
                flow_.Stop();
            }
            panel_dirty_ = true;
            return true;
        }
        case kActForfeit:
            if (flow_.fighting() && !recorded_ && flow_.mode != vs::Mode::kTrain) {
                FinishBattle(true);  // a forfeit counts as a loss
            }
            flow_.Stop();
            panel_dirty_ = true;
            return true;
        default: return false;
    }
}

void TamaPage::UpdateOverlays() {
    const bool fight = fight_shown();
    const bool meter_live = fight && flow_.phase == vs::Phase::kMeter && !flow_.volley_ready;
    if (log_label_ != nullptr) {
        const int32_t y = fight ? kFightLogY : kIdleLogY;
        if (lv_obj_get_y(log_label_) != y) {
            lv_obj_set_y(log_label_, y);
        }
        // While the meter sweeps (meter 1 and meter 2) no message covers it:
        // older lines are cleared; it is marked in the habitat itself.
        if (meter_live && !lv_obj_has_flag(log_label_, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(log_label_, LV_OBJ_FLAG_HIDDEN);
            log_left_ms_ = 0;
        }
    }
    // The credits sit over the meter's value digits: hidden for the fight.
    if (credits_label_ != nullptr && lv_obj_has_flag(credits_label_, LV_OBJ_FLAG_HIDDEN) != fight) {
        if (fight) {
            lv_obj_add_flag(credits_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(credits_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (fight && alert_label_ != nullptr) {
        lv_obj_add_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);
    }
}

void TamaPage::OnBattleTap() {
    if (flow_.phase == vs::Phase::kPrompt) {
        PlaySfx(Sfx::kButton);
        HandleVsAction(kActVsFight, 0);  // tap the habitat to start the wave / round
        return;
    }
    const bool meter = flow_.phase == vs::Phase::kMeter && !flow_.volley_ready;
    const int index = flow_.meter_index;
    flow_.Tap();
    if (meter) {
        PlaySfx(Sfx::kButton);
        // Meter 2 (the ally) is marked in the habitat (cyan "2"): no log line
        // over the meter while it sweeps.
        (void)index;
    }
}

void TamaPage::FinishBattle(bool forfeit) {
    if (recorded_) {
        return;
    }
    recorded_ = true;
    auto& game = TamaGame::GetInstance();
    if (flow_.mode == vs::Mode::kTrain) {
        const int hits = train_hits_;
        Result r = game.Do([hits](Engine& e) { return e.Train(hits); });
        if (r.ok && r.foe >= 0) {
            SpawnHearts(1);
        }
        PlaySfx(hits >= 2 ? Sfx::kWin : Sfx::kLose);
        flow_.EndBattle(hits >= 2, false, false);
        return;
    }
    const int foe = bfoe_;
    const bool won = !forfeit && (bfoe2_ >= 0 ? tag_.won : battle_.won);
    const BattleKind kind = bkind_;
    const Engine before = game.EngineCopy();
    const int cup = before.state().cup_active - 1;
    const int trophy = cup >= 0 ? before.cup_trophy(cup) : 0;
    const int area = before.state().adv_area;
    Result r = game.Do([foe, won, kind](Engine& e) { return e.RecordBattle(foe, won, kind); });
    const Engine after = game.EngineCopy();
    const bool run = kind == BattleKind::kAdventure || kind == BattleKind::kCup;
    const bool next = r.ok && won && run &&
                      (kind == BattleKind::kAdventure ? after.state().adv_area != 0 : after.state().cup_active != 0);
    const bool banner = r.ok && won && run && r.celebrate;
    banner_trophy_ = kind == BattleKind::kCup ? trophy : 0;
    banner_area_ = area;
    flow_.EndBattle(r.ok && won, next, banner);
    if (r.msg[0] != 0) {
        ShowLog(r.msg, r.ok && won);
    }
    PlaySfx(r.ok && won ? Sfx::kWin : Sfx::kLose);
}

void TamaPage::PlayImpact(int volley, int shot) {
    const vs::PlayVolley& v = plan_.v[volley];
    const bool hit = shot < v.hits;
    const int to = v.to;
    PlaySfx(hit ? Sfx::kHit : Sfx::kButton);  // a hit, or a whiff past a dodge
    if (!hit) {
        dodge_[to] = kImpactTicks;
        return;
    }
    flash_[to] = kImpactTicks;
    dmg_ = v.per_hit;
    dmg_crit_ = v.crit;
    dmg_ttl_ = 16;
    dmg_x_ = flow_.mode == vs::Mode::kTrain && to == vs::kFoe1 ? kDummyX + 4 : ActorX(to) + 20;
    dmg_y_ = kPetY - 4;
    if (flow_.mode == vs::Mode::kTrain) {
        return;
    }
    if (to == vs::kPet || to == vs::kAlly) {
        my_hp_view_ = std::max(0, my_hp_view_ - v.per_hit);
    } else {
        foe_hp_view_ = std::max(0, foe_hp_view_ - v.per_hit);
    }
}

void TamaPage::TickBattle() {
    for (int i = 0; i < 4; i++) {
        if (flash_[i] > 0) flash_[i]--;
        if (dodge_[i] > 0) dodge_[i]--;
    }
    if (dmg_ttl_ > 0) {
        dmg_ttl_--;
        dmg_y_--;
    }
    // A pet that fell asleep / evolved mid-fight (catch-up) ends it quietly;
    // a run stays in the engine (CONTINUE on the VS screen).
    if (st_.choosing_egg || st_.sleep != 0) {
        flow_.Stop();
        panel_dirty_ = true;
        return;
    }
    const vs::Phase before = flow_.phase;
    flow_.Update(static_cast<int>(kBattleTickMs));
    if (flow_.phase == vs::Phase::kMeter && flow_.volley_ready) {
        // Both meters locked (or timed out at vs::kTimeoutMeter): resolve the round.
        if (flow_.mode == vs::Mode::kTrain) {
            const battle::Zone zone = battle::ShotOf(flow_.meters[0]);
            plan_ = vs::PlanTrain(zone);
            train_hits_ += plan_.v[0].hits;
            round_over_ = false;
        } else if (bfoe2_ >= 0) {
            const battle::TagExchange ex = tag_.Round(flow_.meters[0], flow_.meters[1]);
            plan_ = vs::PlanTag(ex);
            round_over_ = ex.over;
        } else {
            const battle::Exchange ex = battle_.Round(flow_.meters[0]);
            plan_ = vs::PlanRound(ex);
            round_over_ = ex.over;
        }
        if (flow_.meter.timed_out) {
            ShowLog("Too slow: the meter locked low", false);
        }
        flow_.TakeVolley();
        vol_ = vt_ = 0;
    } else if (flow_.phase == vs::Phase::kPlayback) {
        if (vol_ < plan_.count) {
            const vs::PlayVolley& v = plan_.v[vol_];
            for (int k = 0; k < v.shots; k++) {
                if (vt_ == kShotTicks + k * vs::kStaggerTicks) {
                    PlayImpact(vol_, k);
                }
            }
            if (++vt_ >= vs::VolleyTicks(v, kShotTicks, kImpactTicks)) {
                vol_++;
                vt_ = 0;
            }
        }
        if (vol_ >= plan_.count) {
            // The engine's HP is the truth once the volleys have played.
            if (flow_.mode != vs::Mode::kTrain) {
                my_hp_view_ = bfoe2_ >= 0 ? tag_.team_hp : battle_.me.hp;
                foe_hp_view_ = bfoe2_ >= 0 ? tag_.foe_hp : battle_.foe.hp;
            }
            flow_.RoundPlayed(round_over_);
            if (flow_.phase == vs::Phase::kResult) {
                FinishBattle(false);
            }
        }
    }
    if (flow_.phase != before) {
        panel_dirty_ = true;
        if (flow_.phase == vs::Phase::kPrompt && screen_ != Screen::kBattle) {
            flow_.Stop();  // reached off-screen: the run waits in the engine (CONTINUE)
        } else if (flow_.phase == vs::Phase::kPrompt) {
            PreparePrompt();  // the next wave / round
        } else if (flow_.phase == vs::Phase::kBanner) {
            PlaySfx(Sfx::kWin);
        }
    }
}

int TamaPage::ActorX(int actor) const {
    if (flow_.tag) {
        switch (actor) {
            case vs::kPet: return kTagPetX;
            case vs::kAlly: return kTagAllyX;
            case vs::kFoe1: return kTagFoe1X;
            default: return kTagFoe2X;
        }
    }
    return actor == vs::kPet ? kMeX : kFoeX;
}

void TamaPage::DrawActor(int actor, int x, int y, int anim) {
    const vs::Phase ph = flow_.phase;
    const bool result = ph == vs::Phase::kResult;
    const bool won = flow_.won;
    const bool attacking = ph == vs::Phase::kPlayback && vol_ < plan_.count && plan_.v[vol_].from == actor &&
                           vt_ < kShotTicks + (plan_.v[vol_].shots - 1) * vs::kStaggerTicks;
    const bool mine = actor == vs::kPet || actor == vs::kAlly;
    const uint16_t* spr = nullptr;
    bool art_left = false;
    if (actor == vs::kPet || actor == vs::kFoe1) {
        const int pose = flash_[actor] > 0 ? (anim ? TamaCache::kHurt1 : TamaCache::kHurt0)
                         : attacking       ? TamaCache::kAttack
                         : result          ? ((won == mine) ? TamaCache::kHappy : (mine ? TamaCache::kAngry : TamaCache::kSad))
                                           : (anim ? TamaCache::kIdle1 : TamaCache::kIdle0);
        const int fallback = attacking ? 1 : anim;
        if (actor == vs::kPet) {
            spr = PetFrame(pose, fallback);
            art_left = pet_art_left_;
        } else {
            spr = FoeFrame(pose, fallback);
            art_left = foe_art_left_;
        }
    } else {
        // The 2v2 extras use the built-in art (it faces right / front).
        uint16_t* const* frames = actor == vs::kAlly ? ally_ : foe2_;
        spr = frames[(attacking ? 1 : anim) & 1];
    }
    if (spr == nullptr) {
        return;
    }
    if (flash_[actor] & 2) {
        uint16_t* buf = mine ? scratch_ : foe_flash_;
        Whiten(buf, spr, art::kSprite * art::kSprite);
        spr = buf;
    }
    if (dodge_[actor] > 0) {
        y -= 14;
    }
    const bool fainted = result && won && !mine;  // a beaten foe blinks out
    if (fainted && (flow_.phase_ms & 80) && flow_.phase_ms > 800) {
        return;
    }
    if (result && won == mine && mine && (ticks_ / 4) % 2) {
        y -= 10;  // victory hop
    }
    // Pet side faces right (toward the foes and its own shots), foes face left.
    art::Blit(frame_, kHabW, kHabH, spr, art::kSprite, art::kSprite, x, y + (fainted ? flow_.phase_ms / 120 : 0), 2,
              MirrorFor(!mine, art_left));
}

void TamaPage::RenderBattle() {
    if (frame_ == nullptr || room_ == nullptr) {
        return;
    }
    memcpy(frame_, room_, static_cast<size_t>(kHabW) * kHabH * 2);
    if (flow_.phase == vs::Phase::kBanner) {
        RenderBanner();
        return;
    }
    const bool train = flow_.mode == vs::Mode::kTrain;
    const int anim = (ticks_ / 4) & 1;
    const vs::Phase ph = flow_.phase;

    // Opponents slide in during the intro.
    const int slide = ph == vs::Phase::kIntro ? (kHabW / 2) * (vs::kIntroMs - std::min(flow_.phase_ms, vs::kIntroMs)) /
                                                    vs::kIntroMs
                                              : 0;
    if (train) {
        const int shake = flash_[vs::kFoe1] > 0 ? ((flash_[vs::kFoe1] & 1) ? 2 : -2) : 0;
        FillRect(frame_, kDummyX + 12 + shake, art::kFloorY - 52, 6, 52, C565(0x7A5030));
        FillCircle(frame_, kDummyX + 15 + shake, art::kFloorY - 56, 12, C565(0xE8F7FF));
        FillCircle(frame_, kDummyX + 15 + shake, art::kFloorY - 56, 8, C565(0xFF3B3B));
        FillCircle(frame_, kDummyX + 15 + shake, art::kFloorY - 56, 4, C565(0xE8F7FF));
        for (int i = 0; i < vs::kTrainRounds; i++) {  // tries: lit = hit
            FillRect(frame_, kHabW - 70 + i * 20, 22, 14, 6,
                     i < flow_.train_round ? C565(i < train_hits_ ? 0x39FF14 : 0x5A6A8A) : C565(0x2A3048));
        }
    } else {
        if (bfoe2_ >= 0) {
            DrawActor(vs::kFoe2, ActorX(vs::kFoe2) + slide, kPetY, anim);
        }
        DrawActor(vs::kFoe1, ActorX(vs::kFoe1) + slide, kPetY, anim);
    }
    if (bally_ >= 0 && flow_.tag) {
        DrawActor(vs::kAlly, ActorX(vs::kAlly), kPetY, anim);
    }
    DrawActor(vs::kPet, ActorX(vs::kPet), kPetY, anim);

    // HP: 10 pips each in 1v1, one 30 HP pool bar per team in 2v2.
    if (!train) {
        if (flow_.tag) {
            DrawPool(frame_, 8, my_hp_view_, false);
            DrawPool(frame_, kHabW - 8, foe_hp_view_, true);
        } else {
            DrawHp(frame_, 8, my_hp_view_, false);
            DrawHp(frame_, kHabW - 8, foe_hp_view_, true);
        }
    }

    // Prompt: wave / round pips (the boss / final one red) and a blinking cue.
    if (ph == vs::Phase::kPrompt) {
        const Engine probe = TamaGame::GetInstance().EngineCopy();
        const PetState& s = probe.state();
        int total = 0, done = 0, boss = -1;
        if (flow_.mode == vs::Mode::kAdventure && s.adv_area != 0) {
            total = probe.adventure_waves(s.adv_area);
            done = s.adv_wave;
            for (int w = 1; w <= total; w++) {
                if (probe.AdventureFoeOf(s.adv_area, w).is_boss) {
                    boss = w - 1;
                }
            }
        } else if (s.cup_active != 0) {
            total = probe.cup_rounds(s.cup_active - 1);
            done = s.cup_round;
            boss = total - 1;
        }
        const int x0 = kHabW / 2 - total * 9;
        for (int i = 0; i < total; i++) {
            const uint16_t c = i < done ? C565(0x39FF14) : i == done ? ((ticks_ & 4) ? 0xFFFF : C565(0x00F0FF))
                               : i == boss ? C565(0xFF3B3B)
                                           : C565(0x2A3048);
            FillRect(frame_, x0 + i * 18, 6, 14, 8, c);
        }
        if (ticks_ & 4) {  // "tap" cue: a down arrow over the foe
            const int ax = ActorX(vs::kFoe1) + kPetPx / 2;
            for (int r = 0; r < 5; r++) {
                FillRect(frame_, ax - 5 + r, kPetY - 18 + r, 11 - 2 * r, 1, C565(0xFFD23F));
            }
        }
    }

    // Projectiles of the volley in flight: 1 (SINGLE), 2 staggered (DOUBLE),
    // 1 big flickering one (CRITICAL).
    if (ph == vs::Phase::kPlayback && vol_ < plan_.count) {
        const vs::PlayVolley& v = plan_.v[vol_];
        const bool mine = v.from == vs::kPet || v.from == vs::kAlly;
        const int fx = ActorX(v.from);
        const int x0 = mine ? fx + kPetPx - 6 : fx + 6;
        const int tx = train ? kDummyX + 15 : ActorX(v.to) + (mine ? 24 : 30);
        const int who = v.from == vs::kPet    ? st_.egg * kLocalSpecies + st_.local
                        : v.from == vs::kFoe1 ? bfoe_
                        : v.from == vs::kAlly ? bally_
                                              : bfoe2_;
        const SpeciesInfo& sp = kSpecies[std::clamp(who, 0, kSpeciesTotal - 1)];
        // SD shots exist for the pet (slot 0) and foe 1 (slot 1); the 2v2
        // extras use the procedural orb in their accent.
        const uint16_t* shot = v.from == vs::kPet    ? TamaCache::GetInstance().shot(0, who)
                               : v.from == vs::kFoe1 ? TamaCache::GetInstance().shot(1, who)
                                                     : nullptr;
        for (int k = 0; k < v.shots; k++) {
            const int t = vt_ - k * vs::kStaggerTicks;
            if (t < 0 || t >= kShotTicks) {
                continue;
            }
            const int x = x0 + (tx - x0) * t / kShotTicks;
            const int y = kPetY + 30 - (k ? 6 : 0) - static_cast<int>(10.0f * std::sin(3.14159f * t / kShotTicks));
            if (shot != nullptr) {
                // SD projectile (16 x 16, drawn 2x, 3x on a CRITICAL): dark ink takes
                // the attacker's accent; a CRITICAL flickers white / hot pink.
                // Mirrored when a foe fires.
                const uint16_t ink = v.crit ? ((vt_ & 1) ? 0xFFFF : C565(0xFF2E97)) : C565(sp.accent);
                TintShot(shot_buf_, shot, ink, v.crit && (vt_ & 1));
                const int scale = v.crit ? 3 : 2;
                const int half = tama::kShotSize * scale / 2;
                art::Blit(frame_, kHabW, kHabH, shot_buf_, tama::kShotSize, tama::kShotSize, x - half, y - half, scale,
                          !mine);
            } else {
                const uint16_t c = v.crit ? ((vt_ & 1) ? 0xFFFF : C565(0xFF2E97)) : C565(sp.accent);
                FillCircle(frame_, x, y, v.crit ? 6 : 4, c);
                FillCircle(frame_, x, y, v.crit ? 3 : 2, 0xFFFF);
            }
        }
    }

    // Floating damage number.
    if (dmg_ttl_ > 0) {
        const uint16_t c = C565(dmg_crit_ ? 0xFF2E97 : 0xFFD23F);
        DrawGlyph(frame_, dmg_x_, dmg_y_, 10, 3, c);
        DrawGlyph(frame_, dmg_x_ + 12, dmg_y_, std::clamp(dmg_, 0, 9), 3, c);
    }

    // Shot meter 1..100: SINGLE | DOUBLE | CRITICAL, the sweeping marker, its
    // value, which meter (1 = pet, 2 = ally in a tag round) and the time left.
    if (ph != vs::Phase::kPrompt) {
        const bool live = ph == vs::Phase::kMeter && !flow_.volley_ready;
        FillRect(frame_, kGaugeX - 2, kGaugeY - 2, kGaugeW + 4, kGaugeH + 4, C565(live ? 0xE8F7FF : 0x5A6A8A));
        const int strike = kGaugeX + kGaugeW * battle::kStrikeFrom / battle::kGaugeMax;
        const int crit = kGaugeX + kGaugeW * battle::kCriticalFrom / battle::kGaugeMax;
        FillRect(frame_, kGaugeX, kGaugeY, strike - kGaugeX, kGaugeH, C565(0x2A3048));
        FillRect(frame_, strike, kGaugeY, crit - strike, kGaugeH, C565(live ? 0x00F0FF : 0x00606A));
        FillRect(frame_, crit, kGaugeY, kGaugeX + kGaugeW - crit, kGaugeH, C565(live ? 0xFF2E97 : 0x6A1040));
        const int value = live || ph == vs::Phase::kMeter ? flow_.meter.value : flow_.meters[flow_.tag ? 1 : 0];
        const int mx = kGaugeX + kGaugeW * (value - 1) / battle::kGaugeMax;
        FillRect(frame_, mx - 1, kGaugeY - 4, 3, kGaugeH + 8, live || (ticks_ & 2) ? 0xFFFF : C565(0x5A6A8A));
        DrawNumber(frame_, kGaugeX + kGaugeW + 8, kGaugeY - 1, value, live ? 0xFFFF : C565(0x5A6A8A));
        if (flow_.tag) {
            DrawGlyph(frame_, kGaugeX - 12, kGaugeY - 1, flow_.meter_index + 1, 2,
                      C565(flow_.meter_index == 0 ? 0x39FF14 : 0x00F0FF));
        }
        if (live) {
            const int left = kGaugeW * flow_.meter.left_ms() / vs::kMeterTimeoutMs;
            FillRect(frame_, kGaugeX, kGaugeY + kGaugeH + 3, left, 2, C565(left < kGaugeW / 4 ? 0xFF3B3B : 0xFFD23F));
        }
    }

    if (st_.lights_off) {
        art::NightTint(frame_, kHabW * kHabH);
    }
}

// Area cleared / cup trophy: a band across the habitat with a pixel flag or
// trophy; the Mega Masters trophy (id 4, unlocks Super Ultimate) is gold +
// hot pink. The text is in the log line.
void TamaPage::RenderBanner() {
    const bool mega = banner_trophy_ == kTrophyMegaMasters;
    const uint16_t band = C565(mega ? 0x3A0A28 : 0x0B0F1E);
    FillRect(frame_, 0, 26, kHabW, 64, band);
    FillRect(frame_, 0, 26, kHabW, 2, C565(mega ? 0xFF2E97 : 0x00F0FF));
    FillRect(frame_, 0, 88, kHabW, 2, C565(mega ? 0xFF2E97 : 0x00F0FF));
    const int cx = kHabW / 2;
    if (banner_trophy_ > 0) {
        const uint16_t gold = C565(0xFFD23F);
        FillRect(frame_, cx - 16, 34, 32, 22, gold);           // cup
        FillRect(frame_, cx - 22, 36, 6, 12, gold);            // handles
        FillRect(frame_, cx + 16, 36, 6, 12, gold);
        FillRect(frame_, cx - 4, 56, 8, 12, gold);             // stem
        FillRect(frame_, cx - 14, 68, 28, 6, gold);            // base
        DrawNumber(frame_, cx - 6, 40, banner_trophy_, C565(mega ? 0xFF2E97 : 0x05060F));
    } else {
        FillRect(frame_, cx - 2, 32, 3, 50, C565(0xE8F7FF));   // flag pole
        FillRect(frame_, cx + 1, 34, 26, 16, C565(0x39FF14));  // flag
        DrawGlyph(frame_, cx + 8, 37, std::clamp(banner_area_, 0, 9), 2, C565(0x05060F));
    }
    for (int i = 0; i < 8; i++) {  // sparkles
        const int sx = (i * 53 + static_cast<int>(ticks_) * 7) % kHabW;
        const int sy = 30 + (i * 29 + static_cast<int>(ticks_) * 3) % 56;
        FillRect(frame_, sx, sy, 2, 2, (ticks_ + i) & 2 ? 0xFFFF : C565(0xFF2E97));
    }
    DrawActor(vs::kPet, 40, kPetY, (ticks_ / 4) & 1);
}

// ------------------------------------------------------------ VS panel

void TamaPage::BuildBattle() {
    if (fight_shown()) {
        BuildFight();
        return;
    }
    switch (vs_view_) {
        case VsView::kAdventure: BuildAdventure(); break;
        case VsView::kColosseum: BuildColosseum(); break;
        default: BuildVsMenu(); break;
    }
}

void TamaPage::BuildFight() {
    char buf[96];
    const vs::Phase ph = flow_.phase;
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const PetState& s = probe.state();
    if (flow_.mode == vs::Mode::kTrain) {
        snprintf(buf, sizeof(buf), "TRAINING %d/%d", std::min(flow_.train_round + 1, vs::kTrainRounds), vs::kTrainRounds);
        lv_label_set_text(panel_title_, buf);
        AddText("Tap the habitat to lock the meter: DOUBLE or CRITICAL hits. 2+ hits fill an effort heart.", kText);
        snprintf(buf, sizeof(buf), "Hits %d   Effort %u/%d", train_hits_, static_cast<unsigned>(st_.effort), kMaxEffort);
        AddText(buf, kCyan);
        if (ph != vs::Phase::kResult) {
            AddButton("STOP TRAINING", kDim, kActForfeit, 0);
        }
        return;
    }
    // Title: the run and its progress.
    if (flow_.mode == vs::Mode::kAdventure && run_area_ > 0) {
        const int wave = s.adv_wave + 1;
        const bool boss = probe.AdventureFoeOf(run_area_, wave).is_boss;
        snprintf(buf, sizeof(buf), "AREA %d  WAVE %d/%d%s", run_area_, wave, probe.adventure_waves(run_area_),
                 boss ? " BOSS" : "");
    } else if (flow_.mode == vs::Mode::kCup && s.cup_active > 0) {
        snprintf(buf, sizeof(buf), "%s R%u/%d %s", CupName(s.cup_active), static_cast<unsigned>(s.cup_round + 1),
                 probe.cup_rounds(s.cup_active - 1), flow_.tag ? "2v2" : "1v1");
    } else {
        snprintf(buf, sizeof(buf), "%s BATTLE", flow_.mode == vs::Mode::kSpar ? "SPAR" : "WILD");
    }
    lv_label_set_text(panel_title_, buf);
    if (bfoe_ < 0) {
        return;
    }
    // Foes and the attribute hint (the triangle adds +32 power to a shot).
    const battle::Fighter me = probe.PetFighter();
    const battle::Fighter f1 = probe.FoeFighter(bfoe_);
    if (bfoe2_ >= 0) {
        snprintf(buf, sizeof(buf), "vs %s + %s", kSpecies[bfoe_].name, kSpecies[bfoe2_].name);
    } else {
        snprintf(buf, sizeof(buf), "vs %s [%s]", kSpecies[bfoe_].name, StageRoman(StageOf(bfoe_ % kLocalSpecies)));
    }
    AddText(buf, kText);
    const int adv = Advantage(me.attr, f1.attr);
    snprintf(buf, sizeof(buf), "%s %u vs %s %u%s", AttrName(me.attr), static_cast<unsigned>(me.power),
             AttrName(f1.attr), static_cast<unsigned>(f1.power), adv > 0 ? "  ADV" : adv < 0 ? "  disadv" : "");
    AddText(buf, adv > 0 ? kGreen : adv < 0 ? kAmber : kDim);
    if (bfoe2_ >= 0 && bally_ >= 0) {
        const battle::Fighter al = probe.FoeFighter(bally_);
        const battle::Fighter f2 = probe.FoeFighter(bfoe2_);
        const int adv2 = Advantage(al.attr, f2.attr);
        snprintf(buf, sizeof(buf), "Ally %s: %s %u vs %s %u%s", kSpecies[bally_].name, AttrName(al.attr),
                 static_cast<unsigned>(al.power), AttrName(f2.attr), static_cast<unsigned>(f2.power),
                 adv2 > 0 ? " ADV" : adv2 < 0 ? " disadv" : "");
        AddText(buf, adv2 > 0 ? kGreen : adv2 < 0 ? kAmber : kDim);
    }
    if (ph == vs::Phase::kPrompt) {
        snprintf(buf, sizeof(buf), "DP %u/%d  %ug  Each fight: -1 DP, -4 g, 15%% injury", static_cast<unsigned>(s.dp),
                 kMaxDp, static_cast<unsigned>(s.weight));
        AddText(buf, s.dp == 0 ? kAmber : kDim);
        if (const char* why = vs::GateMessage(flow_.mode == vs::Mode::kAdventure ? vs::Entry::kAdventure
                                                                                 : vs::Entry::kColosseum,
                                              probe.stage(), s.hunger, s.sick != 0, s.dp);
            why != nullptr) {
            AddText(why, kAmber);  // e.g. no DP: rest or a snack, then CONTINUE
        }
        AddButton(flow_.mode == vs::Mode::kAdventure ? "FIGHT\tnext wave" : "FIGHT\tnext round", kMagenta, kActVsFight,
                  0);
        AddButton(flow_.mode == vs::Mode::kAdventure ? "EXIT\tleave the area" : "EXIT\tleave the cup", kDim,
                  kActVsExit, 0);
        return;
    }
    if (flow_.tag) {
        AddText("TEAM 30 HP each. Lock METER 1 (you), then METER 2 (ally).", kCyan);
    }
    AddText("Meter 1-49 SINGLE 2 HP, 50-84 DOUBLE, 85+ CRITICAL 4 HP. No tap in 4 s locks it at 40.", kDim);
    if (ph != vs::Phase::kResult) {
        AddButton("FORFEIT\t(a loss)", kRed, kActForfeit, 0);
    }
}

void TamaPage::BuildVsMenu() {
    char buf[96];
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const PetState& s = probe.state();
    const Stage stg = probe.stage();
    const bool open = AtLeast(stg, Stage::kBaby2);
    lv_label_set_text(panel_title_, "VS");
    // Four entries (no duplicates). Rows stay tappable: a refusal says why.
    if (open) {
        snprintf(buf, sizeof(buf), "TRAIN\tEFF %u STR %u %ug", static_cast<unsigned>(s.effort),
                 static_cast<unsigned>(s.strength), static_cast<unsigned>(s.weight));
    } else {
        snprintf(buf, sizeof(buf), "TRAIN\tAT STAGE II");  // Stage I / Egg (PR #34)
    }
    const bool can_train = open && s.sleep == 0 && !s.sick;
    AddButton(buf, can_train ? kYellow : kDim, kActTrain, 0);
    const bool can_fight = vs::GateMessage(vs::Entry::kSpar, stg, s.hunger, s.sick != 0, s.dp) == nullptr && s.sleep == 0;
    if (!open) {
        snprintf(buf, sizeof(buf), "SPAR\tAT STAGE II");
    } else if (s.pending_foe >= 0) {
        snprintf(buf, sizeof(buf), "SPAR\tWILD %s!", kSpecies[s.pending_foe].name);
    } else {
        snprintf(buf, sizeof(buf), "SPAR\trandom foe");
    }
    AddButton(buf, can_fight ? (s.pending_foe >= 0 ? kRed : kCyan) : kDim, kActSpar, 0);
    int cleared = 0;
    for (int a = 1; a <= kAreas; a++) {
        cleared += (s.areas_cleared >> (a - 1)) & 1;
    }
    if (!open) {
        snprintf(buf, sizeof(buf), "ADVENTURE\tAT STAGE II");
    } else if (s.adv_area != 0) {
        snprintf(buf, sizeof(buf), "ADVENTURE\tAREA %u W%u", static_cast<unsigned>(s.adv_area),
                 static_cast<unsigned>(s.adv_wave + 1));
    } else {
        snprintf(buf, sizeof(buf), "ADVENTURE\t%d/%d CLEAR", cleared, kAreas);
    }
    AddButton(buf, open ? kGreen : kDim, kActVsView, static_cast<int>(VsView::kAdventure));
    int trophies = 0;
    for (int id = 1; id <= kMaxTrophyId; id++) {
        trophies += probe.has_trophy(id) ? 1 : 0;
    }
    if (!open) {
        snprintf(buf, sizeof(buf), "COLOSSEUM\tAT STAGE II");
    } else if (s.cup_active != 0) {
        snprintf(buf, sizeof(buf), "COLOSSEUM\tR%u/%d", static_cast<unsigned>(s.cup_round + 1),
                 probe.cup_rounds(s.cup_active - 1));
    } else {
        snprintf(buf, sizeof(buf), "COLOSSEUM\t%d TROPHIES", trophies);
    }
    AddButton(buf, open ? kMagenta : kDim, kActVsView, static_cast<int>(VsView::kColosseum));
    if (!open) {
        AddText("Egg / Stage I: TRAIN, SPAR, ADVENTURE and COLOSSEUM unlock at Stage II (Baby II).", kAmber);
    } else if (const char* why = vs::GateMessage(vs::Entry::kSpar, stg, s.hunger, s.sick != 0, s.dp); why != nullptr) {
        AddText(why, kAmber);
    }
    snprintf(buf, sizeof(buf), "%s PWR %u  DP %u/%d", AttrName(probe.attr()), static_cast<unsigned>(probe.effective_power()),
             static_cast<unsigned>(s.dp), kMaxDp);
    AddText(buf, kCyan);
    snprintf(buf, sizeof(buf), "Battles %lu  Wins %d%%  XP %lu", static_cast<unsigned long>(s.battles_total),
             WinRatioPercent(s.wins_total, s.battles_total), static_cast<unsigned long>(s.xp));
    AddText(buf, kText);
    int seen = 0, beaten = 0;
    for (int i = 0; i < kSpeciesTotal; i++) {
        seen += (s.guide_seen[i / 8] >> (i % 8)) & 1;
        beaten += (s.guide_beaten[i / 8] >> (i % 8)) & 1;
    }
    snprintf(buf, sizeof(buf), "FIELD GUIDE %d seen / %d beaten / %d", seen, beaten, kSpeciesTotal);
    AddText(buf, kDim);
    if (const char* gate = probe.evolution_gate(); gate[0] != 0) {
        snprintf(buf, sizeof(buf), "Evolution %s (%u so far)", gate, static_cast<unsigned>(s.stage_battles));
        AddText(buf, kAmber);
    }
}

void TamaPage::BuildAdventure() {
    char buf[64];
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const PetState& s = probe.state();
    int cleared = 0;
    for (int a = 1; a <= kAreas; a++) {
        cleared += (s.areas_cleared >> (a - 1)) & 1;
    }
    snprintf(buf, sizeof(buf), "ADVENTURE %d/%d", cleared, kAreas);
    lv_label_set_text(panel_title_, buf);
    AddButton("< BACK", kDim, kActVsView, static_cast<int>(VsView::kMenu));
    if (s.adv_area != 0) {
        snprintf(buf, sizeof(buf), "CONTINUE\tAREA %u W%u/%d", static_cast<unsigned>(s.adv_area),
                 static_cast<unsigned>(s.adv_wave + 1), probe.adventure_waves(s.adv_area));
        AddButton(buf, kGreen, kActVsResume, 0);
        AddButton("LEAVE AREA", kDim, kActAdvQuit, 0);
    }
    if (probe.area_7_cleared()) {
        AddText("ALL 7 AREAS CLEARED", kYellow);
    } else {
        AddText("Clear an area's boss wave to open the next one. -1 DP per wave.", kDim);
    }
    for (int a = 1; a <= kAreas; a++) {
        const vs::AreaBadge b = vs::AreaBadgeOf(s.areas_cleared, a);
        const int waves = probe.adventure_waves(a);
        snprintf(buf, sizeof(buf), "AREA %d\t%dW [%s]%s", a, waves, vs::AreaBadgeName(b),
                 a == kAreas && b == vs::AreaBadge::kCleared ? " *" : "");
        const uint32_t c = b == vs::AreaBadge::kCleared ? kGreen : b == vs::AreaBadge::kOpen ? kCyan : kDim;
        AddButton(buf, c, kActAdventure, a);  // a locked area says which to clear first
    }
}

void TamaPage::BuildColosseum() {
    char buf[64];
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const PetState& s = probe.state();
    const Stage stg = probe.stage();
    lv_label_set_text(panel_title_, "COLOSSEUM");
    AddButton("< BACK", kDim, kActVsView, static_cast<int>(VsView::kMenu));
    if (s.cup_active != 0) {
        snprintf(buf, sizeof(buf), "CONTINUE\t%s R%u/%d", probe.cup_mode(s.cup_active - 1) == 2 ? "2v2" : "1v1",
                 static_cast<unsigned>(s.cup_round + 1), probe.cup_rounds(s.cup_active - 1));
        AddButton(buf, kMagenta, kActVsResume, 0);
        snprintf(buf, sizeof(buf), "LEAVE %s", CupName(s.cup_active));
        AddButton(buf, kDim, kActCupQuit, 0);
    }
    for (int i = 0; i < kCupsAll; i++) {
        const Stage need = CupMinStage(i + 1);
        const int trophy = probe.cup_trophy(i);
        const bool have = probe.has_trophy(trophy);
        snprintf(buf, sizeof(buf), "%s\t%s %s+ %s", CupName(i + 1), probe.cup_mode(i) == 2 ? "2v2" : "1v1",
                 StageRoman(need), have ? "[T]" : "");
        const bool mega = trophy == kTrophyMegaMasters;
        const uint32_t c = !AtLeast(stg, need) ? kDim : have ? kYellow : mega ? kMagenta : kCyan;
        AddButton(buf, c, kActCup, i);
    }
    const bool mega = probe.has_trophy(kTrophyMegaMasters);
    AddText(mega ? "MEGA MASTERS TROPHY (4): Super Ultimate unlocked"
                 : "Win Mega Masters (trophy 4) to unlock Super Ultimate at Stage VI.",
            mega ? kYellow : kMagenta);
    char ids[48] = "";
    size_t n = 0;
    for (int id = 1; id <= kMaxTrophyId && n + 4 < sizeof(ids); id++) {
        if (probe.has_trophy(id)) {
            n += static_cast<size_t>(snprintf(ids + n, sizeof(ids) - n, "%s%d", n ? " " : "", id));
        }
    }
    snprintf(buf, sizeof(buf), "Trophies: %s", n ? ids : "none yet");
    AddText(buf, kText);
}

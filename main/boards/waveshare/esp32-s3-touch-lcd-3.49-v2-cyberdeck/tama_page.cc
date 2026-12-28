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
    "STATUS", "FEED", "TOILET", "ALERT", "EXPLORE", "SHOP", "RELATIONS", "HOME", "BATTLE",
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
    kActBuyFurn,
    kActBuyBg,
    kActPlaceFurn,
    kActEquipBg,
    kActMate,
    kActDaycare,
    kActEgg,
    kActFeedTab,    // FEED tab (render-side), arg: 0..shop::kFeedTabs-1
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
    kActShopSel,    // arg = item id + 8 (select a grid slot)
    kActShopGo,     // the action button: BUY / EAT / USE / EQUIP the selection
    kActHomeTab,    // HOME tab (render-side), arg: shop::HomeTab
    kActOutingClaim,   // EXPLORE: claim the find (PR #41)
    kActOutingCancel,  // EXPLORE: bring the pet home early
    kActLoveSel,       // RELATIONS: select a character (PR #42), arg: npc
    kActFarewell,      // PR #59: after "return to egg": goodbye -> egg picker
};

// PR #51: the FEED actions that chirp (kSparkle) when the engine accepts them.
constexpr bool FeedChirps(uint8_t action, bool ok) {
    return ok && (action == kActFeed || action == kActSnack || action == kActUseSupp);
}

// PR #58: clicks whose sound waits for the engine's answer (one sound per tap:
// the FeedChirps chirp or the click, never both).
constexpr bool ClickMayChirp(uint8_t action) {
    return action == kActFeed || action == kActSnack || action == kActUseSupp || action == kActShopGo;
}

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
        spr * (14 + 2 * kEggTypes) + art::kPoopSize * art::kPoopSize * 2 + art::kIconSize * art::kIconSize * 3 +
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
    furn_ = pet_[1] + spr;  // kFurnW x kFurnH each (<= one sprite cell)
    furn_glow_ = furn_ + spr;
    static_assert(art::kFurnW * art::kFurnH <= art::kSprite * art::kSprite, "furniture fits a sprite cell");
    scratch_ = furn_glow_ + spr;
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
    held_ = ally_[1] + spr;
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
    // "+N" coin cue under the wallet, left of the light button (x <= kHabW - 44):
    // clear of the log line, the credits, the light button and every fight
    // overlay (it waits while a fight is on screen).
    coin_label_ = lv_label_create(page);
    lv_obj_remove_flag(coin_label_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_color(coin_label_, lv_color_hex(kYellow), 0);
    lv_obj_add_flag(coin_label_, LV_OBJ_FLAG_HIDDEN);
    patrol_.SetBounds(kRoamMin, kRoamMax);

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
    if (self != nullptr) self->tick_now_ = true;  // PR #55: one tick now, no 5 s of 8 fps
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
    if (self != nullptr) self->tick_now_ = true;  // PR #55: one tick now, no 5 s of 8 fps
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
    if (screen != screen_) {
        shop_sel_ = kSelNothing;  // FEED / HOME / SHOP each start with nothing selected
        love_sel_ = -1;
    }
    screen_ = screen;
    if (screen == Screen::kBattle) {
        WarmFoe();  // PR #46: the next foe's SD frames load while the menu shows
    }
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
    mix(st_.bg_owned | (static_cast<uint32_t>(st_.npc_met) << 16));
    mix(st_.total_cm | (static_cast<uint32_t>(st_.stage_cm) << 16));
    mix(st_.age_min / 60);
    mix(st_.outing | (static_cast<uint32_t>(st_.outing_dest) << 8));  // not the countdown: the card updates live
    mix(st_.play_cd > 0);
    mix(st_.daycare_actions);
    mix(st_.sleep | (st_.lights_off << 8));
    for (int i = 0; i < kFoods; i++) mix(st_.food_inv[i]);
    for (int i = 0; i < kSnacks; i++) mix(st_.snack_inv[i]);
    for (int i = 0; i < kNpcs; i++) mix(st_.hearts[i]);
    mix(static_cast<uint32_t>(screen_) | (static_cast<uint32_t>(feed_tab_) << 8) | (static_cast<uint32_t>(home_tab_) << 10) | (static_cast<uint32_t>(flow_.phase) << 12) |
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
    mix(st_.passed | (static_cast<uint32_t>(st_.sick_episodes) << 8) | (static_cast<uint32_t>(st_.injuries) << 16));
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
    outing_time_lbl_ = outing_time_fill_ = outing_step_lbl_ = outing_step_fill_ = nullptr;
    love_bar_ = nullptr;
    lv_obj_clean(panel_list_);
    if (fight_shown()) {
        BuildBattle();  // the fight owns the panel until it ends
    } else if (st_.choosing_egg && st_.passed != 0) {
        BuildFarewell();  // PR #59: on every screen until the goodbye
    } else if (st_.choosing_egg && screen_ != Screen::kItem) {
        // PR #42: after MATE the egg picker replaces RELATIONS at once.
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
    if (love_scroll_bar_ && love_bar_ != nullptr) {
        lv_obj_scroll_to_view(love_bar_, LV_ANIM_OFF);  // the MATE bar for the row just tapped
    }
    love_scroll_bar_ = false;
}

// ============================================================== screens

// PR #59: a small gravestone (rounded slab, cross, grass tufts), drawn into
// the habitat frame like the rest of the room.
void TamaPage::DrawGrave() {
    if (frame_ == nullptr) {
        return;
    }
    constexpr int kW = 40, kH = 50;
    const int x0 = kHabW / 2 - kW / 2;
    const int y0 = art::kFloorY - kH;
    const uint16_t stone = art::Rgb(0x8A90A4), edge = art::Rgb(0x4A4F60), mark = art::Rgb(0x2A2E3A),
                   grass = art::Rgb(0x3FA85A);
    for (int y = 0; y < kH; y++) {
        for (int x = 0; x < kW; x++) {
            const int dx = x < 10 ? 10 - x : (x >= kW - 10 ? x - (kW - 11) : 0);
            const int dy = y < 10 ? 10 - y : 0;
            if (dx * dx + dy * dy > 100) continue;  // the rounded top
            const bool border = x == 0 || x == kW - 1 || y == kH - 1 || dx * dx + dy * dy > 81;
            const int px = x0 + x, py = y0 + y;
            if (px < 0 || px >= kHabW || py < 0 || py >= kHabH) continue;
            frame_[py * kHabW + px] = border ? edge : stone;
        }
    }
    for (int y = 12; y < 34; y++) {
        for (int x = kW / 2 - 2; x < kW / 2 + 2; x++) frame_[(y0 + y) * kHabW + x0 + x] = mark;
    }
    for (int x = kW / 2 - 9; x < kW / 2 + 9; x++) {
        for (int y = 18; y < 22; y++) frame_[(y0 + y) * kHabW + x0 + x] = mark;
    }
    for (int i = -6; i < kW + 6; i += 5) {
        for (int h = 0; h < 4; h++) {
            const int px = x0 + i + (h & 1), py = art::kFloorY - 1 - h;
            if (px >= 0 && px < kHabW && py >= 0 && py < kHabH) frame_[py * kHabW + px] = grass;
        }
    }
}

// PR #59: "return to egg" (tama_life.h). The old pet's fields stay in the
// save until the new egg is picked, so the summary reads them directly.
void TamaPage::BuildFarewell() {
    char buf[96];
    lv_label_set_text(panel_title_, "FAREWELL");
    const Stage stg = StageOf(st_.local);
    snprintf(buf, sizeof(buf), "%s [%s] passed away", TamaGame::GetInstance().NameOf(st_.egg * kLocalSpecies + st_.local),
             StageRoman(stg));
    AddText(buf, kText);
    const unsigned days = static_cast<unsigned>(st_.age_min / 1440);
    const unsigned hours = static_cast<unsigned>((st_.age_min / 60) % 24);
    snprintf(buf, sizeof(buf), "GEN %u, age %ud %uh, %u care mistakes", static_cast<unsigned>(st_.gen), days, hours,
             static_cast<unsigned>(st_.total_cm));
    AddText(buf, kText);
    snprintf(buf, sizeof(buf), "Cause: %s", life::CauseText(static_cast<life::Cause>(st_.passed)));
    AddText(buf, kAmber);
    AddButton("SAY GOODBYE\tNEW EGG", kCyan, kActFarewell, 0);
    AddText("Credits, trophies, items, rooms and furniture stay.", kDim);
}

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
    snprintf(buf, sizeof(buf), "%s [%s]", TamaGame::GetInstance().NameOf(st_.egg * kLocalSpecies + st_.local), StageRoman(stg));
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
    // PR #40: the stocked consumables as icons, grouped like the SHOP (FOOD /
    // SNACK / SUPP tabs): the free basics + every item with a count > 0. A tap
    // only selects; the action button names the item and EATs / USEs it.
    char buf[48];
    const auto cat = GridCat();
    snprintf(buf, sizeof(buf), "FEED: %s", shop::CategoryName(cat));
    lv_label_set_text(panel_title_, buf);
    static constexpr ui_icons::Icon kFeedIcons[shop::kFeedTabs] = {ui_icons::kShopFood, ui_icons::kShopSnack,
                                                                   ui_icons::kShopSupp};
    AddCatTabs(kFeedIcons, shop::kFeedTabs, feed_tab_, kActFeedTab);
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const shop::Stock stock = probe.stock();
    int ids[kMeals > kAllSnacks ? kMeals : kAllSnacks];
    const int n = shop::FeedItems(cat, stock, ids, static_cast<int>(sizeof(ids) / sizeof(ids[0])));
    ShopSlot slots[sizeof(ids) / sizeof(ids[0])] = {};
    bool found = false;
    for (int i = 0; i < n; i++) {
        ShopSlot& sl = slots[i];
        sl.id = static_cast<int16_t>(ids[i]);
        sl.flags = 0;
        if (shop::FreeItem(cat, ids[i])) {
            snprintf(sl.text, sizeof(sl.text), "%s", "FREE");
        } else {
            const int have = cat == shop::Category::kFood ? stock.meal[ids[i]]
                             : cat == shop::Category::kSnack ? stock.snack[ids[i]]
                                                             : stock.supp[ids[i]];
            snprintf(sl.text, sizeof(sl.text), "x%d", have);
        }
        found |= ids[i] == shop_sel_;
    }
    if (!found) shop_sel_ = kSelNothing;  // eaten up
    if (n == 0) {
        AddText(cat == shop::Category::kSupp ? "No supplements yet: buy some in SHOP > SUPP."
                                             : "No snacks stocked: buy some in SHOP > SNACK.",
                kDim);
        return;
    }
    AddItemGrid(slots, n);
    AddShopAction();
}

void TamaPage::BuildToilet() {
    char buf[64];
    lv_label_set_text(panel_title_, "TOILET");
    snprintf(buf, sizeof(buf), "Poop: %u%s", static_cast<unsigned>(st_.poop), st_.sick ? "   (sick!)" : "");
    AddText(buf, st_.poop >= kAlertPoop || st_.sick ? kAmber : kText);
    AddButton("CLEAN POOP\tFREE", kGreen, kActCleanPoop, 0, st_.poop > 0);
    // PR #59: MEDICINE replaced DEEP CLEAN. Always tappable: healthy = "Not sick!" (free).
    snprintf(buf, sizeof(buf), "MEDICINE\t%s%u", Money(), static_cast<unsigned>(kMedicinePrice));
    AddButton(buf, kCyan, kActCleanRoom, 0, !st_.sick || st_.credits >= kMedicinePrice);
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
            AddButton("SICK - give MEDICINE", kAmber, kActCleanRoom, 0, st_.credits >= kMedicinePrice);
            any = true;
        }
    }
    if (StageOf(st_.local) != Stage::kEgg && resting && st_.sick) {
        AddButton("SICK - give MEDICINE", kAmber, kActCleanRoom, 0, st_.credits >= kMedicinePrice);
        any = true;
    }
    if (!any) {
        AddText(resting ? "Sleeping soundly. Zzz..." : "All good! No care needed right now.", kGreen);
    }
    AddText(st_.daycare ? "ANYA DAY CARE is ON: she handles alerts." : "Tip: turn on ANYA DAY CARE when busy.",
            kDim);
}

// SHOP (ITEM screen; PR #37 grouped shelf, PR #38 icon grid, PR #40 for sale
// only): the 5 category tabs (BG / FOOD / SNACK / SUPP / ACC), today's shelf
// of at most 5 unowned / restockable items (tama_shop.h, rotates daily, a
// festival item featured in slot 0 until bought), one action button for the
// selected slot. A slot tap only selects, so a tap never buys the wrong item.
// Owned rooms / accessories are under HOME, stocked food under FEED.
void TamaPage::BuildItem() {
    // PR #40: items for sale only (owned gear lives under HOME, stock under
    // FEED); the wallet sits in the title.
    char buf[48];
    snprintf(buf, sizeof(buf), "SHOP: %s   %s%lu", shop::CategoryName(GridCat()), Money(),
             static_cast<unsigned long>(st_.credits));
    lv_label_set_text(panel_title_, buf);
    AddShopTabs();
    BuildShopShelf();
}

TamaPage::GridView TamaPage::grid_view() const {
    if (screen_ == Screen::kFeed) return GridView::kFeed;
    if (screen_ == Screen::kCare) return GridView::kHome;
    return GridView::kShop;
}

shop::Category TamaPage::GridCat() const {
    switch (grid_view()) {
        case GridView::kFeed: return shop::kFeedTab[std::clamp(feed_tab_, 0, shop::kFeedTabs - 1)];
        case GridView::kHome: return shop::HomeCategory(static_cast<shop::HomeTab>(home_tab_));
        case GridView::kShop: break;
    }
    return static_cast<shop::Category>(shop_cat_);
}

namespace {

// A 44 px icon tile (shop tabs, view icons, grid slots): FastRow style, opaque
// kBg (or filled when `on`), border + pressed border only. Columns of 44 px
// meet but never overlap (rule 24).
lv_obj_t* ShopTile(lv_obj_t* parent, int x, int w, int h, bool on, uint32_t edge) {
    lv_obj_t* tile = lv_button_create(parent);
    FastRow(tile);
    lv_obj_set_size(tile, w, h);
    lv_obj_set_pos(tile, x, 0);
    lv_obj_set_style_radius(tile, 3, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(on ? kCyan : kBg), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(tile, lv_color_hex(on ? kCyan : edge), 0);
    lv_obj_set_style_border_width(tile, 1, 0);
    lv_obj_set_style_border_color(tile, lv_color_hex(kText), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(tile, 2, LV_STATE_PRESSED);
    return tile;
}

lv_obj_t* TileRow(lv_obj_t* list, int h) {
    lv_obj_t* row = lv_obj_create(list);
    FastRow(row);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(row, kRowW, h);
    return row;
}

void TileImage(lv_obj_t* tile, const lv_image_dsc_t* dsc, int dy) {
    if (dsc == nullptr) return;
    lv_obj_t* img = lv_image_create(tile);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);  // hits fall through to the tile
    lv_image_set_src(img, dsc);
    lv_obj_align(img, dy == 0 ? LV_ALIGN_CENTER : LV_ALIGN_TOP_MID, 0, dy);
}

void TileDot(lv_obj_t* tile, int x, int y, uint32_t color) {
    lv_obj_t* d = lv_obj_create(tile);
    lv_obj_remove_style_all(d);
    lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(d, 6, 6);
    lv_obj_set_pos(d, x, y);
    lv_obj_set_style_bg_color(d, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
}

constexpr ui_icons::Icon kCatIcon[shop::kCategories] = {ui_icons::kShopBg, ui_icons::kShopFood, ui_icons::kShopSnack,
                                                        ui_icons::kShopSupp, ui_icons::kShopFurn};
constexpr int kTabH = 34;   // same height as the TAMA icon bar
constexpr int kSlotH = 46;  // icon + price

}  // namespace

// EXPLORE (PR #41): pick a place (5 icon tiles, select then GO), then a card
// with the trip's live MM:SS and step bars and CANCEL; once the pet is back,
// CLAIM. Rows stay tappable: a refusal (sick, asleep, hungry) shows in the log
// with the refuse head shake.
namespace {
constexpr ui_icons::Icon kPlaceIcon[kDestinations] = {ui_icons::kPlaceAlley, ui_icons::kPlaceAkiba,
                                                      ui_icons::kPlaceDocks, ui_icons::kPlaceSpire,
                                                      ui_icons::kPlaceSewer};
constexpr int kCardBarW = kRowW - 54;  // the trip card's bars, right of the 44 px icon
}  // namespace

lv_obj_t* TamaPage::AddBar(lv_obj_t* parent, int x, int y, int w, uint32_t color) {
    lv_obj_t* bar = lv_obj_create(parent);
    FastRow(bar);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, 8);
    lv_obj_set_style_bg_color(bar, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bar, lv_color_hex(kDim), 0);
    lv_obj_set_style_border_width(bar, 1, 0);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_t* fill = lv_obj_create(bar);
    lv_obj_remove_style_all(fill);
    lv_obj_remove_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(fill, 1, 1);
    lv_obj_set_size(fill, 0, 6);
    lv_obj_set_style_bg_color(fill, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
    return fill;
}

void TamaPage::BuildExplore() {
    char buf[96];
    const auto state = static_cast<outing::State>(st_.outing);
    if (state != outing::State::kNone && !st_.choosing_egg) {
        const int d = std::min<int>(st_.outing_dest, kDestinations - 1);
        const bool back = state == outing::State::kBack;
        snprintf(buf, sizeof(buf), "EXPLORE: %s", kDestinationNames[d]);
        lv_label_set_text(panel_title_, buf);
        const uint32_t ink = back ? kGreen : kCyan;
        lv_obj_t* row = TileRow(panel_list_, kSlotH);
        lv_obj_t* tile = ShopTile(row, 1, 44, kSlotH, false, ink);
        lv_obj_remove_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        TileImage(tile, IconDsc(kPlaceIcon[d], ink), 0);
        if (back) {
            lv_obj_t* l = lv_label_create(row);
            lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(l, kRowW - 52);
            lv_obj_set_pos(l, 52, 4);
            lv_label_set_text(l, "BACK HOME!\nA find is waiting.");
            lv_obj_set_style_text_color(l, lv_color_hex(ink), 0);
            AddButton("CLAIM\tsee the find", kGreen, kActOutingClaim, 0);
            return;
        }
        // Inside the card, right of the icon: MM:SS + time bar, steps + step bar.
        outing_time_lbl_ = lv_label_create(row);
        lv_obj_set_pos(outing_time_lbl_, 52, -1);
        lv_obj_set_style_text_color(outing_time_lbl_, lv_color_hex(kText), 0);
        outing_time_fill_ = AddBar(row, 52, 15, kCardBarW, kCyan);
        outing_step_lbl_ = lv_label_create(row);
        lv_obj_set_pos(outing_step_lbl_, 52, 23);
        lv_obj_set_style_text_color(outing_step_lbl_, lv_color_hex(kText), 0);
        outing_step_fill_ = AddBar(row, 52, 38, kCardBarW, kGreen);
        UpdateOutingCard();
        AddButton("CANCEL\tHUN +1, no find", kAmber, kActOutingCancel, 0);
        return;
    }
    lv_label_set_text(panel_title_, "EXPLORE");
    Stage stg = StageOf(st_.local);
    if (!AtLeast(stg, Stage::kBaby2)) {
        AddText("AT STAGE II", kRed);
        const int32_t left = std::max<int32_t>(0, TamaGame::GetInstance().EngineCopy().minutes_to_next_stage());
        snprintf(buf, sizeof(buf), "EXPLORE opens at Stage II (Baby II). Next evolution in %luh %lum.",
                 static_cast<unsigned long>(left / 60), static_cast<unsigned long>(left % 60));
        AddText(buf, kDim);
        return;
    }
    snprintf(buf, sizeof(buf), "Pick a place: back in %u min or %lu steps (-1 HUN).",
             static_cast<unsigned>(outing::kOutingMinutes), static_cast<unsigned long>(outing::kOutingSteps));
    AddText(buf, kText);
    // Icon tiles only (like the icon bar): the GO button names the place.
    lv_obj_t* row = TileRow(panel_list_, kTabH);
    for (int d = 0; d < kDestinations; d++) {
        const bool sel = d == shop_sel_;
        lv_obj_t* tile = ShopTile(row, 1 + d * 44, 44, kTabH, sel, kDim);
        TileImage(tile, IconDsc(kPlaceIcon[d], sel ? kBg : kCyan), 0);
        lv_obj_set_user_data(tile, reinterpret_cast<void*>(Pack(kActShopSel, d + 8)));
        lv_obj_add_event_cb(tile, OnRowClicked, LV_EVENT_CLICKED, this);
    }
    const bool blocked = st_.sick || st_.sleep != 0 || st_.hunger == 0;
    if (st_.sick) {
        AddText("Sick / injured: no trips. MEDICINE or a Herbal Balm first.", kRed);
    } else if (st_.sleep != 0) {
        AddText("Asleep: trips start once it is awake.", kDim);
    } else if (st_.hunger == 0) {
        AddText("Too hungry to go out: feed it first.", kAmber);
    }
    if (shop_sel_ >= 0 && shop_sel_ < kDestinations) {
        snprintf(buf, sizeof(buf), "GO: %s\t-1 HUN", kDestinationNames[shop_sel_]);
        AddButton(buf, blocked ? kDim : kCyan, kActExplore, shop_sel_);  // tappable: a refusal is shown
    } else {
        AddText("Tap a place, then GO.", kDim);
    }
}

// The running trip's bars: MM:SS left (the seconds between the minute ticks
// are interpolated) and steps / target. Called on every Tick while shown.
void TamaPage::UpdateOutingCard() {
    if (outing_time_lbl_ == nullptr || st_.outing != static_cast<uint8_t>(outing::State::kAway)) {
        return;
    }
    const int secs = outing_phase_known_ ? static_cast<int>(std::min<uint32_t>(59, lv_tick_elaps(outing_cd_ms_) / 1000)) : 0;
    char left[12];
    outing::FormatLeft(left, sizeof(left), st_.explore_cd, secs);
    char buf[48];
    snprintf(buf, sizeof(buf), "%s left", left);
    lv_label_set_text(outing_time_lbl_, buf);
    snprintf(buf, sizeof(buf), "%lu / %lu steps",
             static_cast<unsigned long>(std::min<uint32_t>(st_.outing_steps, outing::kOutingSteps)),
             static_cast<unsigned long>(outing::kOutingSteps));
    lv_label_set_text(outing_step_lbl_, buf);
    constexpr int kFillW = kCardBarW - 2;
    lv_obj_set_width(outing_time_fill_, kFillW * outing::TimePercent(st_.explore_cd, secs) / 100);
    lv_obj_set_width(outing_step_fill_, kFillW * outing::StepPercent(st_.outing_steps) / 100);
}


// A row of category tabs: pixel icons, 44 x 34 (the icon bar's tile, 44 px
// columns that meet but never overlap), the open one filled cyan with a dark
// icon. SHOP: 5 categories; FEED: FOOD / SNACK / SUPP; HOME: BG / ACC / CARE.
void TamaPage::AddCatTabs(const ui_icons::Icon* icons, int n, int active, uint8_t action) {
    lv_obj_t* row = TileRow(panel_list_, kTabH);
    for (int i = 0; i < n; i++) {
        const bool on = i == active;
        lv_obj_t* tab = ShopTile(row, 1 + i * 44, 44, kTabH, on, kDim);
        lv_obj_set_size(tab, 44, 34);
        TileImage(tab, IconDsc(icons[i], on ? kBg : kCyan), 0);
        lv_obj_set_user_data(tab, reinterpret_cast<void*>(Pack(action, i)));
        lv_obj_add_event_cb(tab, OnRowClicked, LV_EVENT_CLICKED, this);
    }
}

void TamaPage::AddShopTabs() { AddCatTabs(kCatIcon, shop::kCategories, shop_cat_, kActShopCat); }

// Up to kGridCols slots per row: the item's art, its price / count, a magenta
// SEASON dot (top left), a yellow border when equipped / in use and a white
// one when selected.
void TamaPage::AddItemGrid(const ShopSlot* slots, int n) {
    const auto cat = GridCat();
    for (int first = 0; first < n; first += shop::kGridCols) {
        lv_obj_t* row = TileRow(panel_list_, kSlotH);
        for (int i = 0; i < shop::kGridCols && first + i < n; i++) {
            const ShopSlot& s = slots[first + i];
            const bool sel = s.id == shop_sel_;
            const uint32_t edge = sel ? kText : (s.flags & kSlotEquipped) ? kYellow : kDim;
            lv_obj_t* tile = ShopTile(row, 1 + i * 44, 44, kSlotH, false, edge);
            if (sel || (s.flags & kSlotEquipped)) {
                lv_obj_set_style_border_width(tile, 2, 0);
            }
            TileImage(tile, ItemDsc(cat, s.id), 3);
            lv_obj_t* l = lv_label_create(tile);
            lv_label_set_text(l, s.text);
            lv_obj_set_style_text_color(l, lv_color_hex((s.flags & kSlotDim) ? kDim : sel ? kText : kYellow), 0);
            lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -1);
            if (s.flags & kSlotSeason) TileDot(tile, 3, 3, kMagenta);
            // Packed arg = id + 8: ids go down to kSelAuto (-2).
            lv_obj_set_user_data(tile, reinterpret_cast<void*>(Pack(kActShopSel, s.id + 8)));
            lv_obj_add_event_cb(tile, OnRowClicked, LV_EVENT_CLICKED, this);
        }
    }
}

// What the action button does for the selection. false: nothing selected /
// nothing to do.
bool TamaPage::ShopGoAction(uint8_t& action, int& arg) const {
    const int id = shop_sel_;
    if (id == kSelNothing) return false;
    const auto cat = GridCat();
    arg = id;
    switch (grid_view()) {
        case GridView::kShop:  // for sale only (PR #40): always a purchase
            switch (cat) {
                case shop::Category::kBg: action = kActBuyBg; break;
                case shop::Category::kFood: action = kActBuyFood; break;
                case shop::Category::kSnack: action = kActBuySnack; break;
                case shop::Category::kSupp: action = kActBuySupp; break;
                default: action = kActBuyFurn; break;
            }
            return true;
        case GridView::kFeed:
            action = cat == shop::Category::kFood ? kActFeed : cat == shop::Category::kSnack ? kActSnack : kActUseSupp;
            return true;
        case GridView::kHome:
            if (cat == shop::Category::kBg) {
                if (id == kSelAuto) {
                    action = kActRoomAuto;
                    arg = 1;
                } else {
                    action = kActEquipBg;
                }
                return true;
            }
            if (cat == shop::Category::kFurn) {
                action = kActPlaceFurn;  // the placed one (or NONE) clears the room
                return true;
            }
            break;
    }
    return false;
}

// One button for the selected slot: "BUY Neon Visor  ¥40", "EAT Rice Bowl  x2"...
void TamaPage::AddShopAction() {
    const auto cat = GridCat();
    const int id = shop_sel_;
    if (id == kSelNothing) {
        const GridView v = grid_view();
        AddText(v == GridView::kShop ? "Tap an item to see it, then BUY."
                : v == GridView::kFeed ? "Tap a food, then EAT / USE it."
                                       : GridCat() == shop::Category::kBg ? "Tap a room, then SET it." : "Tap a piece, then PLACE it.",
                kDim);
        return;
    }
    char name[40] = {};
    char buf[96];
    uint32_t price = 0;
    int count = -1;
    const char* hint = nullptr;
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    switch (cat) {
        case shop::Category::kBg:
            snprintf(name, sizeof(name), "%s", id == kSelAuto ? "AUTO (seasonal)" : RoomName(id));
            price = id >= 0 ? RoomPrice(id) : 0;
            break;
        case shop::Category::kFood:
            snprintf(name, sizeof(name), "%s%s", grid_view() == GridView::kFeed && FavoriteOf(st_.egg, st_.local).meal == id ? "<3 " : "",
                     MealInfo(id).name);
            price = MealInfo(id).price;
            count = probe.meal_count(id);
            break;
        case shop::Category::kSnack:
            snprintf(name, sizeof(name), "%s%s", grid_view() == GridView::kFeed && FavoriteOf(st_.egg, st_.local).snack == id ? "<3 " : "",
                     SnackInfo(id).name);
            price = SnackInfo(id).price;
            count = probe.snack_count(id);
            break;
        case shop::Category::kSupp:
            snprintf(name, sizeof(name), "%s", kSuppTable[id].name);
            price = kSuppTable[id].price;
            count = st_.supp_inv[id];
            hint = kSuppTable[id].hint;
            break;
        default:
            if (id == kSelNone) {
                snprintf(name, sizeof(name), "%s", "furniture");
            } else {
                snprintf(name, sizeof(name), "%s", FurnName(id));
                price = FurnPrice(id);
            }
            break;
    }
    uint8_t action = 0;
    int arg = 0;
    ShopGoAction(action, arg);
    const bool buying = action == kActBuyBg || action == kActBuyFood || action == kActBuySnack ||
                        action == kActBuySupp || action == kActBuyFurn;
    const int placed = FurnFromStored(st_.wear_equipped);
    const bool in_room = cat == shop::Category::kFurn && (id == kSelNone || placed == id);
    const char* verb = buying ? "BUY" : in_room ? "REMOVE" : shop::ActionVerb(cat, false);
    if (action == kActRoomAuto) verb = "TURN ON";
    if (buying) {
        if (count >= 0) {
            snprintf(buf, sizeof(buf), "%s %s\t%s%lu x%d", verb, name, Money(), static_cast<unsigned long>(price),
                     count);
        } else {
            snprintf(buf, sizeof(buf), "%s %s\t%s%lu", verb, name, Money(), static_cast<unsigned long>(price));
        }
    } else if (shop::FreeItem(cat, id)) {
        snprintf(buf, sizeof(buf), "%s %s\tFREE", verb, name);  // unlimited basic (PR #40 FEED)
    } else if (count >= 0) {
        snprintf(buf, sizeof(buf), "%s %s\tx%d", verb, name, count);
    } else {
        snprintf(buf, sizeof(buf), "%s %s", verb, name);
    }
    // Eating / using needs an awake pet and stock (free basics are unlimited);
    // the engine still refuses a full / sick pet (refuse head shake).
    const bool consumable = shop::IsConsumable(cat) && !buying;
    const bool can = buying       ? st_.credits >= price
                     : consumable ? (shop::FreeItem(cat, id) || count > 0) && st_.sleep == 0
                                  : true;
    AddButton(buf, buying ? kYellow : kCyan, kActShopGo, 0, can);
    if (hint != nullptr) {
        AddText(hint, kDim);
    }
}

void TamaPage::BuildShopShelf() {
    // For sale only (PR #40): owned rooms / accessories never reach the shelf
    // (shop::ShelfFor), so there are no owned markers here.
    ShopSlot slots[shop::kShelfSize] = {};
    const auto cat = static_cast<shop::Category>(shop_cat_);
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    const shop::Shelf shelf = probe.ShelfOf(cat, today_);
    const season::Festival fest = season::FestivalOn(today_);
    const char* money = TileMoney();
    int n = 0;
    bool sel_on_shelf = false;
    for (int i = 0; i < shelf.count && n < shop::kShelfSize; i++) {
        const int id = shelf.item[i];
        ShopSlot& s = slots[n++];
        s.id = static_cast<int16_t>(id);
        s.flags = id == shelf.featured ? kSlotSeason : 0;
        uint32_t price = 0;
        switch (cat) {
            case shop::Category::kBg: price = RoomPrice(id); break;
            case shop::Category::kFood: price = MealInfo(id).price; break;
            case shop::Category::kSnack: price = SnackInfo(id).price; break;
            case shop::Category::kSupp: price = kSuppTable[id].price; break;
            default: price = FurnPrice(id); break;
        }
        snprintf(s.text, sizeof(s.text), "%s%lu", money, static_cast<unsigned long>(price));
        if (st_.credits < price) s.flags |= kSlotDim;
        sel_on_shelf |= id == shop_sel_;
    }
    if (!sel_on_shelf) {
        shop_sel_ = kSelNothing;  // the shelf rotated (new day), sold, or another tab
    }
    if (n == 0) {
        // Only rooms / furniture can run out: everything is owned.
        AddText(cat == shop::Category::kBg ? "All rooms are yours: set one in HOME > BG."
                                           : "All furniture is yours: place a piece in HOME > FURN.",
                kGreen);
        return;
    }
    if (shelf.featured >= 0) {
        char buf[48];
        snprintf(buf, sizeof(buf), "SEASON: %s special!", season::FestivalName(fest));
        AddText(buf, kMagenta);
    }
    AddItemGrid(slots, n);
    AddShopAction();
    if (cat == shop::Category::kBg && fest != season::Festival::kNone && !st_.bg_auto) {
        // PR #39: a room picked by hand (buying / equipping one turns AUTO off)
        // hides the festival room; say where AUTO is.
        char buf[72];
        snprintf(buf, sizeof(buf), "AUTO is off: HOME > BG > AUTO shows the %s room.", season::FestivalName(fest));
        AddText(buf, kYellow);
    }
}

// HOME > BG / FURN (PR #40 / #42): the AUTO / NONE tile + every owned room /
// furniture piece. Yellow border = in use, white = selected; SET / PLACE / REMOVE.
void TamaPage::BuildHomeGrid() {
    const auto tab = static_cast<shop::HomeTab>(home_tab_);
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    int ids[(tama::kRooms > tama::kFurniture ? tama::kRooms : tama::kFurniture) + 1];  // the largest tab + NONE / AUTO
    const int n = shop::HomeItems(tab, probe.owned(), ids, static_cast<int>(sizeof(ids) / sizeof(ids[0])));
    ShopSlot slots[sizeof(ids) / sizeof(ids[0])] = {};
    const bool festival_day = season::FestivalOn(today_) != season::Festival::kNone;
    bool found = false;
    for (int i = 0; i < n; i++) {
        const int id = ids[i];
        ShopSlot& sl = slots[i];
        sl.id = static_cast<int16_t>(id);
        sl.flags = 0;
        const char* text = "";
        if (tab == shop::HomeTab::kBg) {
            if (id == kSelAuto) {
                // AUTO; on a festival day it carries the SEASON dot (PR #39).
                sl.flags = static_cast<uint8_t>((st_.bg_auto ? kSlotEquipped : 0) | (festival_day ? kSlotSeason : 0));
                text = "AUTO";
            } else {
                // The thumbnail speaks for itself; the yellow border marks the room in use.
                sl.flags = !st_.bg_auto && st_.bg_equipped == id ? kSlotEquipped : 0;
                text = !st_.bg_auto && st_.bg_equipped == id ? "ON" : "";
            }
        } else if (id == kSelNone) {
            sl.flags = FurnFromStored(st_.wear_equipped) < 0 ? kSlotEquipped : 0;
            text = "NONE";
        } else {
            const bool placed = FurnFromStored(st_.wear_equipped) == id;
            sl.flags = placed ? kSlotEquipped : 0;
            text = placed ? "ON" : "";
        }
        snprintf(sl.text, sizeof(sl.text), "%s", text);
        found |= id == shop_sel_;
    }
    if (!found) shop_sel_ = kSelNothing;
    AddItemGrid(slots, n);
    AddShopAction();
    if (tab == shop::HomeTab::kFurn && n <= 1) {
        AddText("No furniture yet: buy a piece in SHOP > FURN, or find one on an EXPLORE trip.", kDim);
    }
    if (tab == shop::HomeTab::kBg) {
        const season::Festival fest = season::FestivalOn(today_);
        if (fest != season::Festival::kNone) {
            char buf[72];
            snprintf(buf, sizeof(buf), "AUTO today: the %s room%s", season::FestivalName(fest),
                     st_.bg_auto ? " (on)." : ". Tap AUTO.");
            AddText(buf, st_.bg_auto ? kMagenta : kYellow);
        } else {
            AddText(today_ == 0 ? "AUTO needs the clock (Wi-Fi time or RTC)." : "AUTO shows the festival room in season, else your room.",
                    kDim);
        }
    }
}

// Item art for a grid slot (cached; nullptr = no art yet / out of memory).
lv_image_dsc_t* TamaPage::ItemDsc(shop::Category c, int id) {
    if (c == shop::Category::kBg && id == kSelAuto) return IconDsc(ui_icons::kSun, kMagenta);
    if (c == shop::Category::kFurn && id == kSelNone) return IconDsc(ui_icons::kShopFurn, kDim);
    const shop::ItemIcon ic = shop::ItemIconOf(c, id);
    switch (ic.kind) {
        case shop::IconKind::kFood:
            return food_ui_ != nullptr && ic.index >= 0 && ic.index < kFoodIcons ? &food_dsc_[ic.index] : nullptr;
        case shop::IconKind::kRoom: return ThumbDsc(ic.index);
        case shop::IconKind::kFurn: return ThumbDsc(kRooms + ic.index);
        case shop::IconKind::kNone: break;
    }
    return nullptr;
}

// Thumbnail cell: 0..kRooms-1 a room (36 x 24, nearest-sampled from the
// 400 x 116 art), then the furniture pieces (32 x 26, their own art at 1x: no
// head outline, PR #42). Drawn once on first use, composited on kBg so LVGL
// copies them like the food icons. CPU only, no SD reads (TamaCache).
lv_image_dsc_t* TamaPage::ThumbDsc(int cell) {
    if (cell < 0 || cell >= kThumbCells) return nullptr;
    constexpr size_t kCell = static_cast<size_t>(kThumbW) * kThumbH;
    if (thumb_px_ == nullptr) {
        thumb_px_ = static_cast<uint16_t*>(heap_caps_calloc(kCell * kThumbCells, 2, MALLOC_CAP_SPIRAM));
        if (thumb_px_ == nullptr) return nullptr;
    }
    lv_image_dsc_t& d = thumb_dsc_[cell];
    if (thumb_ready_[cell]) return &d;
    uint16_t* out = thumb_px_ + kCell * cell;
    const uint16_t bg = lv_color_to_u16(lv_color_hex(kBg));
    auto& cache = TamaCache::GetInstance();
    int w = art::kFurnW, h = art::kFurnH;
    if (cell < kRooms) {
        w = kThumbW;
        h = kThumbH;
        const uint16_t* src = cell < kBackgrounds ? cache.background(cell) : nullptr;
        uint16_t* tmp = nullptr;
        if (src == nullptr) {
            tmp = static_cast<uint16_t*>(heap_caps_malloc(static_cast<size_t>(kHabW) * kHabH * 2, MALLOC_CAP_SPIRAM));
            if (tmp == nullptr) return nullptr;
            if (cell < kBackgrounds) {
                art::DrawBackground(tmp, kHabW, kHabH, cell);
            } else {
                art::DrawFestival(tmp, kHabW, kHabH, cell - kBackgrounds + 1);
            }
            src = tmp;
        }
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                const uint16_t p = src[(y * kHabH / h) * kHabW + x * kHabW / w];
                out[y * w + x] = p == art::kKey ? bg : p;
            }
        }
        heap_caps_free(tmp);
    } else {
        // scratch_ (32 x 32, PSRAM) is free here: Render() uses it only during
        // its own call, on this same LVGL thread. The glow mask is not needed.
        if (scratch_ == nullptr) return nullptr;
        static uint16_t glow[art::kFurnW * art::kFurnH];  // LVGL thread only; too big for the stack
        art::DrawFurniture(scratch_, glow, cell - kRooms);
        for (int i = 0; i < w * h; i++) {
            out[i] = scratch_[i] == art::kKey ? bg : scratch_[i];
        }
    }
    d.header.magic = LV_IMAGE_HEADER_MAGIC;
    d.header.cf = LV_COLOR_FORMAT_RGB565;
    d.header.w = static_cast<uint32_t>(w);
    d.header.h = static_cast<uint32_t>(h);
    d.header.stride = static_cast<uint32_t>(w * 2);
    d.data_size = static_cast<uint32_t>(w * h * 2);
    d.data = reinterpret_cast<const uint8_t*>(out);
    thumb_ready_[cell] = true;
    return &d;
}

// 10 x 10 heart pips for RELATIONS, composited on kBg once (plain RGB565
// copies, like the food icons): [0] filled magenta, [1] an empty dim heart.
const lv_image_dsc_t* TamaPage::LoveHeart(bool full) {
    constexpr int kN = art::kIconSize * art::kIconSize;
    if (!love_hearts_ready_) {
        uint16_t heart[kN];
        art::DrawHeartIcon(heart);
        const uint16_t bg = lv_color_to_u16(lv_color_hex(kBg));
        const uint16_t dim = lv_color_to_u16(lv_color_hex(0x4A3050));
        const uint16_t edge = lv_color_to_u16(lv_color_hex(0x8A5A90));
        for (int i = 0; i < kN; i++) {
            const bool on = heart[i] != art::kKey;
            love_heart_px_[0][i] = on ? heart[i] : bg;
            // Empty: the outline in a muted pink, the inside dim.
            const int x = i % art::kIconSize, y = i / art::kIconSize;
            auto solid = [&](int xx, int yy) {
                return xx >= 0 && yy >= 0 && xx < art::kIconSize && yy < art::kIconSize &&
                       heart[yy * art::kIconSize + xx] != art::kKey;
            };
            const bool border = on && !(solid(x - 1, y) && solid(x + 1, y) && solid(x, y - 1) && solid(x, y + 1));
            love_heart_px_[1][i] = !on ? bg : border ? edge : dim;
        }
        for (int k = 0; k < 2; k++) {
            lv_image_dsc_t& d = love_heart_dsc_[k];
            d.header.magic = LV_IMAGE_HEADER_MAGIC;
            d.header.cf = LV_COLOR_FORMAT_RGB565;
            d.header.w = art::kIconSize;
            d.header.h = art::kIconSize;
            d.header.stride = art::kIconSize * 2;
            d.data_size = kN * 2;
            d.data = reinterpret_cast<const uint8_t*>(love_heart_px_[k]);
        }
        love_hearts_ready_ = true;
    }
    return &love_heart_dsc_[full ? 0 : 1];
}

// RELATIONS (PR #42): one row per character, name on the left and 5 pixel
// heart pips on the right (no truncated text). Met characters are tappable:
// a tap selects (white border) and the MATE bar at the bottom names them.
// Unmet ones show "???" and a short hint; the two hidden characters are
// yellow. Rows keep the list's drag (FastRow: SCROLL_CHAIN + GESTURE_BUBBLE).
void TamaPage::BuildLove() {
    char buf[80];
    lv_label_set_text(panel_title_, "RELATIONS");
    const bool adult = !st_.choosing_egg && AtLeast(StageOf(st_.local), Stage::kAdult);
    constexpr int kRowH = 22, kPip = art::kIconSize + 2;
    if (love_sel_ >= 0 && !((st_.npc_met >> love_sel_) & 1u)) love_sel_ = -1;
    for (int n = 0; n < kNpcs; n++) {
        const bool known = (st_.npc_met >> n) & 1u;
        const bool hidden = n >= kExploreNpcs;
        const bool sel = known && n == love_sel_;
        lv_obj_t* row = lv_button_create(panel_list_);
        FastRow(row);
        lv_obj_set_size(row, kRowW, kRowH);
        lv_obj_set_style_radius(row, 3, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(kBg), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        const uint32_t ink = !known ? (hidden ? kYellow : kDim) : hidden ? kYellow : kText;
        lv_obj_set_style_border_color(row, lv_color_hex(sel ? kText : known ? (hidden ? kYellow : kCyan) : kPanel), 0);
        lv_obj_set_style_border_width(row, sel ? 2 : 1, 0);
        lv_obj_t* name = lv_label_create(row);
        lv_label_set_long_mode(name, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_color(name, lv_color_hex(ink), 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 5, 0);
        if (!known) {
            // Short hints: the place (2 characters each), or how to unlock.
            const char* hint = n == kNpcGlitchPhantom  ? "22-04h lift"
                               : n == kNpcSolarKitsune ? "3,000 steps/day"
                                                       : kDestinationNames[n / 2];
            snprintf(buf, sizeof(buf), "???  %s", hint);
            lv_label_set_text(name, buf);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
            continue;
        }
        lv_label_set_text(name, kNpcTable[n].name);
        for (int i = 0; i < kMaxHearts; i++) {
            lv_obj_t* img = lv_image_create(row);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_image_set_src(img, LoveHeart(i < st_.hearts[n]));
            lv_obj_align(img, LV_ALIGN_RIGHT_MID, -5 - (kMaxHearts - 1 - i) * kPip, 0);
        }
        lv_obj_set_user_data(row, reinterpret_cast<void*>(Pack(kActLoveSel, n)));
        lv_obj_add_event_cb(row, OnRowClicked, LV_EVENT_CLICKED, this);
    }
    // The MATE bar: always the selected character's full name.
    if (love_sel_ < 0) {
        AddText(st_.npc_met ? "Tap a friend to see them here, then MATE at 5/5." : "Meet friends on EXPLORE trips.",
                kDim);
    } else {
        const int n = love_sel_;
        const bool full = st_.hearts[n] >= kMaxHearts;
        if (adult && full) {
            // Ready: stays tappable even when sick / exploring, so the engine's
            // refusal shows (log + refuse head shake).
            snprintf(buf, sizeof(buf), "MATE %s", kNpcTable[n].name);
            love_bar_ = AddButton(buf, kMagenta, kActMate, n);
        } else {
            snprintf(buf, sizeof(buf), "MATE %s\t%u/%d", kNpcTable[n].name, static_cast<unsigned>(st_.hearts[n]),
                     kMaxHearts);
            love_bar_ = AddButton(buf, kMagenta, kActMate, n, false);
            AddText(!adult ? "MATE needs Stage IV (adult) or later." : "MATE needs 5/5 hearts: EXPLORE to meet again.",
                    kDim);
        }
    }
    AddText("5/5 hearts + Stage IV+: mate for a GEN+1 egg with their accent.", kDim);
}

void TamaPage::BuildCare() {
    // HOME (PR #40 / #42): owned rooms (BG), owned furniture (FURN) and the
    // ANYA CARE tab (day care + lights, unchanged), as pixel-icon tabs.
    static constexpr ui_icons::Icon kHomeIcons[shop::kHomeTabs] = {ui_icons::kShopBg, ui_icons::kShopFurn,
                                                                   ui_icons::kCare};
    static constexpr const char* kHomeTitles[shop::kHomeTabs] = {"HOME: BG (owned rooms)", "HOME: FURN (owned)",
                                                                 "HOME: ANYA DAY CARE"};
    const int tab = std::clamp(home_tab_, 0, shop::kHomeTabs - 1);
    lv_label_set_text(panel_title_, kHomeTitles[tab]);
    AddCatTabs(kHomeIcons, shop::kHomeTabs, tab, kActHomeTab);
    if (static_cast<shop::HomeTab>(tab) != shop::HomeTab::kCare) {
        BuildHomeGrid();
        return;
    }
    char buf[64];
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
    if (self != nullptr) self->tick_now_ = true;  // PR #55: one tick now, no 5 s of 8 fps
    auto* btn = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    uint32_t packed = static_cast<uint32_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    uint8_t action = static_cast<uint8_t>(packed >> 16);
    int arg = static_cast<int>(packed & 0xFFFF) - 1;
    // PR #58: a click that may chirp (EAT / SNACK / USE, or the grid's action
    // button) plays one sound after the engine answers: the chirp on success,
    // else the click. Before, the click (popup.ogg, 480 ms) went first and the
    // chirp queued behind it until its 400 ms TTL dropped it.
    const bool may_chirp = ClickMayChirp(action);
    if (!may_chirp) {
        self->PlaySfx(Sfx::kButton);
    }
    if (self->HandleVsAction(action, arg)) {
        return;  // VS rows (TRAIN / SPAR / ADVENTURE / COLOSSEUM and the runs)
    }
    if (action == kActShopCat) {
        self->shop_cat_ = std::clamp(arg, 0, shop::kCategories - 1);
        self->shop_sel_ = kSelNothing;
        self->panel_dirty_ = true;
        lv_obj_scroll_to_y(self->panel_list_, 0, LV_ANIM_OFF);
        return;  // rebuilt on the next Tick(), never inside this click (rule 24)
    }
    if (action == kActLoveSel) {
        self->love_sel_ = self->love_sel_ == arg ? -1 : arg;  // a second tap deselects
        self->love_scroll_bar_ = self->love_sel_ >= 0;
        self->panel_dirty_ = true;  // rebuilt on the next Tick(), never inside this click (rule 24)
        return;
    }
    if (action == kActShopSel) {
        self->shop_sel_ = arg - 8;
        self->panel_dirty_ = true;  // re-marks the slot + the action button on the next Tick()
        return;
    }
    if (action == kActShopGo) {
        if (!self->ShopGoAction(action, arg)) {
            self->PlaySfx(Sfx::kButton);
            return;
        }
        // Falls through to the engine with the concrete action (BUY / EAT / ...).
    }
    if (action == kActFeedTab || action == kActHomeTab) {
        if (action == kActFeedTab) {
            self->feed_tab_ = std::clamp(arg, 0, shop::kFeedTabs - 1);
        } else {
            self->home_tab_ = std::clamp(arg, 0, shop::kHomeTabs - 1);
        }
        self->shop_sel_ = kSelNothing;
        self->panel_dirty_ = true;
        lv_obj_scroll_to_y(self->panel_list_, 0, LV_ANIM_OFF);
        // Rebuilding from inside the clicked button's own event would delete
        // it mid-dispatch: the next Tick() rebuilds instead (rule 24).
        return;
    }
    const Result res = TamaGame::GetInstance().Do([action, arg](Engine& eng) -> Result {
        switch (action) {
            case kActFeed: return eng.Feed(arg);
            case kActSnack: return eng.Snack(arg);
            case kActCleanPoop: return eng.CleanPoop();
            case kActCleanRoom: return eng.Medicine();  // PR #59: MEDICINE
            case kActFarewell: return eng.Farewell();
            case kActPlay: return eng.Play();
            case kActExplore: return eng.Explore(arg);
            case kActOutingClaim: return eng.ClaimOuting();
            case kActOutingCancel: return eng.CancelOuting();
            case kActBuyFood: return eng.BuyFood(arg);
            case kActBuySnack: return eng.BuySnack(arg);
            case kActBuyFurn: return eng.BuyFurniture(arg);
            case kActBuyBg: return eng.BuyBackground(arg);
            case kActPlaceFurn: return eng.PlaceFurniture(arg);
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
    // PR #51: a successful EAT / SNACK / USE chirps (FEED was silent next to
    // TRAIN's hit / win sounds). Refusals keep the refuse shake, no chirp. The
    // owner's SFX gate still applies (StateAllowsSfx, music, clip, DND).
    if (FeedChirps(action, res.ok)) {
        self->PlaySfx(Sfx::kSparkle);
    } else if (may_chirp) {
        self->PlaySfx(Sfx::kButton);  // PR #58: the deferred click (refusal, BUY, SET, ...)
    }
    // The panel refreshes on the next Tick() from the new state.
}

void TamaPage::OnHabitatPressed(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (self == nullptr || indev == nullptr || self->habitat_img_ == nullptr) {
        return;
    }
    self->scene_touch_ms_ = lv_tick_get();  // PR #55: a scene touch (full rate for 5 s)
    self->tick_now_ = true;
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
    if (species != requested_species_) {
        cache.RequestSprites(0, choosing ? -1 : species);  // optional /sdcard/tama_sprites/ frame set
        requested_species_ = species;
    }
    if (species != asset_species_ || sick != asset_sick_ || accent != asset_accent_ || pet_filled_ != species) {
        if (choosing) {
            // The 7 eggs are pre-drawn in eggs_ (Build).
            pet_filled_ = species;
        } else if (cache.pet_state(species) != assets::LoadState::kLoading) {
            // /sdcard/tama/pet art is used sick or not (PR #37: sick no longer
            // bypasses SD art); it has no sick variant, so Render adds the
            // distress cue. The built-in art draws its own sick face, and
            // only once the SD sheet is confirmed missing (PR #46: never
            // while the card is still being read, so it can't flash up).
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
            pet_filled_ = species;
        }
        if (asset_species_ >= 0 && asset_species_ != species && !choosing) {
            flash_ticks_ = 16;  // evolution flash
        }
        asset_species_ = species;
        asset_sick_ = sick;
        asset_accent_ = accent;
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
    if (bg != asset_bg_ || room_filled_ != bg) {
        // An SD room still loading keeps the previous room (or a dark one on
        // the first draw); the built-in room only once the SD one is missing.
        const assets::LoadState rs =
            bg >= kBackgrounds ? assets::LoadState::kMissing : cache.background_state(bg);
        if (bg >= kBackgrounds) {
            art::DrawFestival(room_, kHabW, kHabH, bg - kBackgrounds + 1);
            room_filled_ = bg;
        } else if (const uint16_t* sd = cache.background(bg); sd != nullptr) {
            memcpy(room_, sd, static_cast<size_t>(kHabW) * kHabH * 2);
            room_filled_ = bg;
        } else if (rs == assets::LoadState::kMissing) {
            art::DrawBackground(room_, kHabW, kHabH, bg);
            room_filled_ = bg;
        } else if (room_filled_ < 0) {
            memset(room_, 0, static_cast<size_t>(kHabW) * kHabH * 2);  // dark until the SD room arrives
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
    Stage stg = StageOf(st_.local);
    {
        // Edge patrol (PR #38): idle at a wall -> face it, attack pose twice,
        // then walk back inward. Cosmetic only.
        const bool eligible = st_.sleep == 0 && st_.sick == 0 && !st_.choosing_egg && stg != Stage::kEgg &&
                              eat_ticks_ == 0 && hop_ticks_ == 0 && !flush_.active() && !refuse_.active() &&
                              !fight_shown() && !calm_;  // PR #55: no cosmetic loop while calm
        const bool arriving = eligible && motion_ == Motion::kIdle && patrol_.phase() == anim::EdgePatrol::Phase::kArmed &&
                              patrol_.AtWall(static_cast<int>(pet_x_));
        const int roll = arriving ? static_cast<int>(rnd(100)) : 0;  // vs anim::EdgePatrol::kAttackPercent
        if (patrol_.Update(static_cast<int>(pet_x_), motion_ == Motion::kIdle, eligible,
                           static_cast<int>(period_ms()), roll)) {
            const bool at_left = pet_x_ < kHabW / 2;
            const int half = (kRoamMax - kRoamMin) / 2;
            target_x_ = static_cast<float>(at_left ? kRoamMin + half + static_cast<int>(rnd(half))
                                                   : kRoamMin + static_cast<int>(rnd(half)));
            motion_ = Motion::kWalk;
            face_left_ = target_x_ < pet_x_;
            return;
        }
        if (patrol_.running() || refuse_.active()) {
            motion_ = Motion::kIdle;  // stand still for the attack / the head shake
            return;
        }
    }
    if (hop_ticks_ > 0 && st_.sleep == 0) {
        hop_ticks_--;
        return;
    }
    hop_ticks_ = st_.sleep != 0 ? 0 : hop_ticks_;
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
        // PR #39: every 2nd walk ends at the farther wall (edge patrol), the
        // others cross at least a third of the room (anim::RoamPicker).
        target_x_ = static_cast<float>(roam_.Next(static_cast<int>(pet_x_), kRoamMin, kRoamMax, rnd(0x7FFFFFFF)));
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

// "+N" coin cue: credits rising between two ticks (any source: steps, care,
// battles, purses). It floats up 16 px over 1.5 s; gains during a fight are
// held until the fight leaves the screen. Spending never shows.
void TamaPage::UpdateCoinCue() {
    if (coin_label_ == nullptr) return;
    if (!TamaGame::GetInstance().loaded() || st_.choosing_egg) {
        coin_init_ = false;  // a fresh / restored save is not "earned"
        return;
    }
    if (!coin_init_) {
        coin_init_ = true;
        coin_seen_ = st_.credits;
    }
    if (st_.credits > coin_seen_) {
        coin_pending_ += static_cast<int>(std::min<uint32_t>(st_.credits - coin_seen_, 99999));
    }
    coin_seen_ = st_.credits;
    constexpr int kCueMs = 1500;
    if (fight_shown()) {
        if (!lv_obj_has_flag(coin_label_, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(coin_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (coin_pending_ > 0) {
        coin_shown_ = (coin_ms_ > 0 ? coin_shown_ : 0) + coin_pending_;
        coin_pending_ = 0;
        coin_ms_ = kCueMs;
        char buf[24];
        snprintf(buf, sizeof(buf), "+%s%d", Money(), coin_shown_);
        lv_label_set_text(coin_label_, buf);
        lv_obj_remove_flag(coin_label_, LV_OBJ_FLAG_HIDDEN);
    }
    if (coin_ms_ <= 0) return;
    coin_ms_ -= static_cast<int>(period_ms());
    if (coin_ms_ <= 0) {
        lv_obj_add_flag(coin_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const int rise = (kCueMs - coin_ms_) * 16 / kCueMs;
    lv_obj_align(coin_label_, LV_ALIGN_TOP_RIGHT, -(640 - kHabW) - 44, 40 - rise);
}

void TamaPage::Render() {
    if (frame_ == nullptr || room_ == nullptr) {
        return;
    }
    memcpy(frame_, room_, static_cast<size_t>(kHabW) * kHabH * 2);
    if (festival_ != 0) {
        art::FestivalOverlay(frame_, kHabW, kHabH, festival_, ticks_);  // snow, fireworks, flames, bats
    }
    DrawFurnitureLayer();  // PR #42: part of the room, behind the pet and the poop
    // Poop piles along the right side; a flush washes them off to the right.
    const int piles = flush_.active() ? flush_.piles() : st_.poop;
    for (int i = 0; i < piles && !st_.choosing_egg; i++) {
        const int base = kHabW - 34 - i * 28;
        const int px = flush_.active() ? flush_.PileX(base, kHabW, 2 * art::kPoopSize) : base;
        art::Blit(frame_, kHabW, kHabH, poop_[(ticks_ / 4 + i) & 1], art::kPoopSize, art::kPoopSize, px,
                  art::kFloorY - 2 * art::kPoopSize + 3, 2, false);
    }
    if (st_.choosing_egg && st_.passed != 0) {
        DrawGrave();  // PR #59: until the goodbye
        return;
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
        DrawOutingBadge();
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
    } else if (refuse_.active()) {
        pose = TamaCache::kRefuse;  // SD refuse pose, else idle (the shake flips it)
    } else if (patrol_.attacking()) {
        pose = TamaCache::kAttack;  // SD attack pose, else idle + a lunge
        x += patrol_.lunge();
    } else if (st_.happy <= kAlertLow && motion_ != Motion::kWalk) {
        pose = TamaCache::kSad;
    }
    const uint16_t* sprite = PetFrame(pose, st_.sick ? static_cast<int>((ticks_ / 4) & 1) : frame);
    if (sprite == nullptr) {
        // PR #46: its SD art is still loading (no built-in flash): the room,
        // poop and badges only for now.
        RenderFlush();
        if (st_.lights_off) {
            art::NightTint(frame_, kHabW * kHabH);
            RelightFurniture();
        }
        DrawOutingBadge();
        return;
    }
    bool white = false;
    if (flash_ticks_ > 0) {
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
    bool flip = MirrorFor(face_left_, pet_art_left_);
    if (refuse_.active() || patrol_.running()) {
        // The head shake / edge patrol override the facing (PR #38).
        flip = MirrorFor(refuse_.active() ? refuse_.face_left() : patrol_.face_left(), pet_art_left_);
    }
    art::Blit(frame_, kHabW, kHabH, sprite, art::kSprite, art::kSprite, x, y, 2, flip);
    // PR #42: nothing is drawn on the pet's head (no wearables / accessories).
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
        RelightFurniture();
    }
    DrawOutingBadge();
}

void TamaPage::DrawFurnitureLayer() {
    const int piece = FurnFromStored(st_.wear_equipped);
    if (piece < 0 || furn_ == nullptr || furn_glow_ == nullptr) {
        return;
    }
    if (piece != furn_drawn_) {
        art::DrawFurniture(furn_, furn_glow_, piece);
        furn_drawn_ = piece;
    }
    art::Blit(frame_, kHabW, kHabH, furn_, art::kFurnW, art::kFurnH, art::kFurnX, art::kFurnY, art::kFurnScale,
              false);
}

// Lights off: the room is tinted to ~30 %. A lit pixel (flame, screen, bulb)
// is painted back at full colour only where the frame still shows the tinted
// furniture pixel, so the pet, poop or a bubble in front stays on top.
void TamaPage::RelightFurniture() {
    const int piece = FurnFromStored(st_.wear_equipped);
    if (piece < 0 || piece != furn_drawn_ || furn_glow_ == nullptr) {
        return;
    }
    for (int sy = 0; sy < art::kFurnH; sy++) {
        for (int sx = 0; sx < art::kFurnW; sx++) {
            const uint16_t g = furn_glow_[sy * art::kFurnW + sx];
            if (g == art::kKey) continue;
            uint16_t dim = furn_[sy * art::kFurnW + sx];
            art::NightTint(&dim, 1);
            for (int k = 0; k < art::kFurnScale * art::kFurnScale; k++) {
                const int px = art::kFurnX + sx * art::kFurnScale + k % art::kFurnScale;
                const int py = art::kFurnY + sy * art::kFurnScale + k / art::kFurnScale;
                if (px < 0 || py < 0 || px >= kHabW || py >= kHabH) continue;
                uint16_t& f = frame_[py * kHabW + px];
                if (f == dim) f = g;
            }
        }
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
        if (idle == nullptr && (cache.sprite_state(0, species) != assets::LoadState::kMissing ||
                                pet_filled_ != species)) {
            return;  // PR #46: SD art still loading, never the built-in sleeper first
        }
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
        RelightFurniture();  // PR #42: lamps / screens keep glowing, like the festival lights
        if (festival_ != 0) {
            // PR #39: the festival lights (tree ornaments + star, snow,
            // fireworks, lanterns...) glow through the night palette instead
            // of dimming to 30 %. The bed is at the left wall, clear of the tree.
            art::FestivalOverlay(frame_, kHabW, kHabH, festival_, ticks_);
        }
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

// PR #54: hop, evolution flash, eating, hearts, WC flush, refuse shake, wall
// attack, coin cue: these step per page tick, so they keep the 8 fps rate.
bool TamaPage::anim_busy() const {
    if (hop_ticks_ > 0 || flash_ticks_ > 0 || eat_ticks_ > 0 || coin_ms_ > 0 || motion_ == Motion::kHop ||
        flush_.active() || refuse_.active() || patrol_.running()) {
        return true;
    }
    for (const Heart& h : hearts_) {
        if (h.ttl > 0) return true;
    }
    return false;
}

void TamaPage::Tick() {
    if (page_ == nullptr || frame_ == nullptr) {
        return;
    }
    ticks_++;
    auto& game = TamaGame::GetInstance();
    st_ = game.Snapshot();
    UpdateSleepButton();
    // EXPLORE: when the trip's minute counter moved, so the card can show the
    // seconds in between (known after the first change seen).
    if (static_cast<int>(st_.explore_cd) != outing_cd_seen_) {
        outing_phase_known_ = outing_cd_seen_ >= 0 && st_.outing == static_cast<uint8_t>(outing::State::kAway);
        outing_cd_seen_ = st_.explore_cd;
        outing_cd_ms_ = lv_tick_get();
    }
    if (screen_ == Screen::kExplore) {
        UpdateOutingCard();
    }

    if (uint32_t seq = game.event_seq(); seq != seen_event_) {
        seen_event_ = seq;
        TamaGame::Event ev = game.LastEvent();
        ShowLog(ev.msg, ev.ok);
        if (!ev.ok && st_.sleep == 0 && !fight_shown() && !flush_.active()) {
            refuse_.Start(face_left_);  // head shake (PR #38); never while asleep / fighting / flushing
            patrol_.Cancel();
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
    // PR #55: counted here, not in Render(): a pet asleep, away or still
    // loading its art skips the sprite draw, and the flash then never ran
    // out (anim_busy() held 8 fps).
    if (flash_ticks_ > 0) {
        flash_ticks_--;
    }
    {
        // Body language runs on elapsed time. A long gap (tab hidden, screen
        // locked) or a battle / sleep / WC flush cancels it.
        const uint32_t now = lv_tick_get();
        const uint32_t gap = last_tick_ms_ == 0 ? period_ms() : lv_tick_diff(now, last_tick_ms_);
        last_tick_ms_ = now;
        if (gap > 1000 || fight_shown() || st_.sleep != 0 || flush_.active()) {
            refuse_.Cancel();
            patrol_.Cancel();
        }
        refuse_.Update(static_cast<int>(period_ms()));
    }
    UpdateCoinCue();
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
        // PR #49: real time, not page-timer calls. A late frame runs the
        // missed 40 ms steps (max 250 ms of catch-up), then renders once, so
        // the meter sweep, volleys and the 4 s timeout keep their speed at any
        // frame rate. Taps lock the meter at once (Flow::Tap, no step needed).
        const int steps = battle_clock_.Advance(static_cast<int64_t>(lv_tick_get()));
        for (int i = 0; i < steps && flow_.active(); i++) {
            TickBattle();
        }
    } else {
        battle_clock_.Reset();
    }
    UpdateOverlays();
    if (fight_shown()) {
        RenderBattle();
    } else {
        UpdateRoaming();
        Render();
    }
    // PR #48: invalidate only a changed frame (a hidden page / a woken screen
    // is redrawn whole by LVGL anyway). ~46k pixels hashed: well under 1 ms.
    if (habitat_img_ != nullptr &&
        habitat_gate_.Changed(audioguard::HashFrame(frame_, static_cast<size_t>(kHabW) * kHabH), false)) {
        lv_obj_invalidate(habitat_img_);
    }

    Engine eng = game.EngineCopy();
    bool alert = eng.alert();
    if (alert && !alert_seen_) {
        PlaySfx(Sfx::kAlert);  // the "!" just appeared
    }
    alert_seen_ = alert;
    if (alert_label_ != nullptr) {
        if (alert && framepolicy::BlinkOn(lv_tick_get()) && !fight_shown()) {  // never over the shot meter
            lv_obj_remove_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (lv_obj_t* icon = icons_[static_cast<int>(Screen::kAlert)]; icon != nullptr) {
        uint32_t c = alert && framepolicy::BlinkOn(lv_tick_get()) ? kRed : kCyan;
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

// EXPLORE badge (PR #41): a 12 x 12 map pin with a 2 px progress strip,
// cyan while away, blinking green when back. It sits under the light button
// (y 26..56, touch to 63) and above the poop piles (from y 85): clear of the
// log line, the wallet / "!", the coin cue and the meter (never drawn during
// a fight).
void TamaPage::DrawOutingBadge() {
    if (st_.choosing_egg || st_.outing == 0 || fight_shown() || frame_ == nullptr) {
        return;
    }
    const bool back = st_.outing == static_cast<uint8_t>(outing::State::kBack);
    if (back && framepolicy::BlinkOn(lv_tick_get())) {
        return;  // blink (PR #54: time-based, same 1 s rhythm at 8 or 2 fps)
    }
    constexpr int kX = kHabW - 27, kY = 67;
    const uint16_t ink = C565(back ? kGreen : kCyan);
    FillRect(frame_, kX - 2, kY - 2, 16, 20, C565(kBg));
    for (int y = 0; y < ui_icons::kGrid; y++) {
        for (int x = 0; x < ui_icons::kGrid; x++) {
            if (ui_icons::Ink(ui_icons::kExplore, x, y)) frame_[(kY + y) * kHabW + kX + x] = ink;
        }
    }
    const int pct = back ? 100 : outing::ProgressPercent(st_.explore_cd, st_.outing_steps);
    FillRect(frame_, kX - 1, kY + 13, 14, 2, C565(kDim));
    FillRect(frame_, kX - 1, kY + 13, 14 * pct / 100, 2, ink);
}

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
        const assets::LoadState state = cache.sprite_state(0, species);
        if (state == assets::LoadState::kReady) {
            const pose::Pick pick =
                pose::PickPetPose(cache.sprite_frames(0, species), sd_frame, fallback & 1, st_.sick != 0);
            if (pick.frame >= 0) {
                if (const uint16_t* sd = cache.sprite(0, species, pick.frame); sd != nullptr) {
                    pet_art_left_ = cache.sprite_faces_left(0, species);
                    pet_distress_ = pick.distress;
                    pet_from_frames_ = true;
                    if (held_ != nullptr) {  // kept for the next frame-set load (evolution)
                        memcpy(held_, sd, static_cast<size_t>(art::kSprite) * art::kSprite * 2);
                        held_ok_ = true;
                        held_left_ = pet_art_left_;
                    }
                    return sd;
                }
            }
        }
        // PR #46 (asset_state.h): while its frame set (or its /sdcard/tama/pet
        // sheet) is still being read, hold the last SD frame or draw nothing,
        // never the built-in art.
        const bool loading = state == assets::LoadState::kLoading || state == assets::LoadState::kUnloaded ||
                             pet_filled_ != species;
        if (loading) {
            switch (assets::Decide(assets::LoadState::kLoading, held_ok_)) {
                case assets::Show::kHold:
                    pet_art_left_ = held_left_;
                    pet_from_frames_ = true;
                    return held_;
                default:
                    return nullptr;
            }
        }
    }
    pet_art_left_ = false;  // built-in art faces right / front
    pet_distress_ = st_.sick != 0 && pet_from_sd_;  // /sdcard/tama/pet art has no sick face
    return pet_[fallback & 1];
}

// The first foe's frame: its SD set through the same pose chain as the pet
// (PR #40: angry for the one-time encounter beat, idle, attack, hurt,
// happy), else built-in.
const uint16_t* TamaPage::FoeFrame(int sd_frame, int fallback) const {
    auto& cache = TamaCache::GetInstance();
    const assets::LoadState state = cache.sprite_state(1, bfoe_);
    foe_art_left_ = cache.sprite_faces_left(1, bfoe_);
    if (state == assets::LoadState::kReady) {
        const pose::Pick pick = pose::PickPetPose(cache.sprite_frames(1, bfoe_), sd_frame, fallback & 1, false);
        if (pick.frame >= 0) {
            if (const uint16_t* sd = cache.sprite(1, bfoe_, pick.frame); sd != nullptr) {
                return sd;
            }
        }
    } else if (state != assets::LoadState::kMissing || bfoe_loaded_ != bfoe_) {
        return nullptr;  // PR #46: still loading -> not drawn yet (never the built-in art first)
    }
    foe_art_left_ = false;
    return foe_[fallback & 1];
}

// Encounter warm-up (PR #46): on the VS screen, ask for the likely next foe's
// frame set (a waiting wild foe, the current adventure wave / cup round) so
// the fight opens with its SD art already in PSRAM.
void TamaPage::WarmFoe() {
    if (flow_.active()) {
        return;  // the fight's own foe is in slot 1
    }
    const Engine probe = TamaGame::GetInstance().EngineCopy();
    int foe = probe.state().pending_foe >= 0 ? probe.state().pending_foe
              : probe.state().adv_area > 0   ? probe.adventure_foe()
              : probe.state().cup_active > 0 ? probe.cup_foe()
                                             : -1;
    if (foe >= 0) {
        TamaCache::GetInstance().RequestSprites(1, foe);  // no-op if slot 1 has it already
    }
}

// PR #60: the 2v2 ally / foe 2 fire their own shot / shot1 / shot2.bin too
// (TamaCache shot-only slots 2 / 3; no-op while the slot already has it).
void TamaPage::WarmTagShots() {
    auto& cache = TamaCache::GetInstance();
    cache.RequestSprites(TamaCache::kSlotAlly, bally_);
    cache.RequestSprites(TamaCache::kSlotFoe2, bfoe2_);
}

void TamaPage::LoadFoe(int foe, uint16_t* const dst[2], int& loaded) {
    if (foe < 0 || foe == loaded || dst[0] == nullptr) {
        return;
    }
    auto& cache = TamaCache::GetInstance();
    if (cache.pet_state(foe) == assets::LoadState::kLoading) {
        return;  // retried from RenderBattle once its /sdcard/tama/pet sheet is settled
    }
    loaded = foe;
    const int egg = foe / kLocalSpecies, local = foe % kLocalSpecies;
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
    if (!prompt_first) {
        run_serial_++;  // a new opponent line-up; CONTINUE keeps the run's encounters
    }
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
    WarmTagShots();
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
    {
        // PR #40: the one-time angry beat for a newly met opponent (its intro).
        const PetState& ps = probe.state();
        const int step = flow_.mode == vs::Mode::kAdventure ? ps.adv_area * 8 + ps.adv_wave
                         : flow_.mode == vs::Mode::kCup     ? ps.cup_active * 8 + ps.cup_round
                                                            : 0;
        encounter_.Meet(vs::EncounterKey(run_serial_, flow_.mode, step, bfoe_));
    }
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
        WarmTagShots();
        tag_.Start(probe.PetFighter(), probe.FoeFighter(bally_), probe.FoeFighter(bfoe_), probe.FoeFighter(bfoe2_),
                   seed, probe.cup_meter(1), probe.cup_meter(2));
        my_hp_view_ = tag_.team_hp;
        foe_hp_view_ = tag_.foe_hp;
        snprintf(buf, sizeof(buf), "TAG vs %s + %s!", TamaGame::GetInstance().NameOf(bfoe_), TamaGame::GetInstance().NameOf(bfoe2_));
    } else {
        const int foe_meter = bkind_ == BattleKind::kCup         ? probe.cup_meter(1)
                              : bkind_ == BattleKind::kAdventure ? probe.adventure_meter()
                                                                 : battle::kNeutralMeter;
        battle_.Start(probe.PetFighter(), probe.FoeFighter(bfoe_), seed, foe_meter);
        my_hp_view_ = battle_.me.hp;
        foe_hp_view_ = battle_.foe.hp;
        snprintf(buf, sizeof(buf), "VS %s! Tap to lock the meter", TamaGame::GetInstance().NameOf(bfoe_));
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
    if (shot > 0) {
        return;  // a DOUBLE's second projectile: the volley's damage landed with the first
    }
    dmg_ = v.damage;
    dmg_crit_ = v.crit;
    dmg_ttl_ = 16;
    dmg_x_ = flow_.mode == vs::Mode::kTrain && to == vs::kFoe1 ? kDummyX + 4 : ActorX(to) + 20;
    dmg_y_ = kPetY - 4;
    if (flow_.mode == vs::Mode::kTrain) {
        return;
    }
    if (to == vs::kPet || to == vs::kAlly) {
        my_hp_view_ = std::max(0, my_hp_view_ - v.damage);
    } else {
        foe_hp_view_ = std::max(0, foe_hp_view_ - v.damage);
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
        encounter_.Update(flow_.phase);
        panel_dirty_ = true;
        return;
    }
    const vs::Phase before = flow_.phase;
    flow_.Update(static_cast<int>(kBattleTickMs));
    encounter_.Update(flow_.phase);  // the angry beat ends with the intro (PR #40)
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
        // PR #40 (classic v-pet flow): angry only for the one-time encounter
        // beat (the intro against a newly met opponent), else idle; the
        // attack frame while its own shot flies, hurt on a hit / defeat,
        // happy on a win (sprite_pose.h BattleWant).
        const int pose = pose::BattleWant(flash_[actor] > 0, attacking, result, ph == vs::Phase::kBanner,
                                          won == mine, encounter_.showing(ph), anim);
        const int fallback = attacking ? 1 : anim;
        if (actor == vs::kPet) {
            spr = PetFrame(pose, fallback);
            art_left = pet_art_left_;
        } else {
            spr = FoeFrame(pose, fallback);
            art_left = foe_art_left_;
        }
    } else {
        // The 2v2 extras use the built-in art (it faces right / front), or
        // their /sdcard/tama/pet sheet once it is settled (PR #46).
        if (actor == vs::kAlly ? bally_loaded_ != bally_ : bfoe2_loaded_ != bfoe2_) {
            return;
        }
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
    // Foe sheets that were still loading when the fight was set up (PR #46).
    LoadFoe(bfoe_, foe_, bfoe_loaded_);
    LoadFoe(bfoe2_, foe2_, bfoe2_loaded_);
    LoadFoe(bally_, ally_, bally_loaded_);
    WarmTagShots();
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
        // Every attacker uses its folder's shot A (shot.bin / shot1.bin / the
        // pack shot) and B (shot2.bin) from its own cache slot (PR #60: the 2v2
        // ally and foe 2 too, slots 2 / 3), else the fx/shot_<ShotFor> icon,
        // else the procedural orb. SPAR / wild, ADVENTURE and COLOSSEUM alike.
        const int slot = vs::ShotSlotOf(v.from);
        const uint16_t* shot = TamaCache::GetInstance().shot(slot, who);
        // A DOUBLE's 2nd projectile uses shot2.bin (B) when there is one
        // (PR #52); SINGLE / CRITICAL and a missing B keep shot A.
        const uint16_t* shot_b = shot == nullptr ? nullptr : TamaCache::GetInstance().shot2(slot, who);
        for (int k = 0; k < v.shots; k++) {
            const int t = vt_ - k * vs::kStaggerTicks;
            if (t < 0 || t >= kShotTicks) {
                continue;
            }
            const int x = x0 + (tx - x0) * t / kShotTicks;
            const int y = kPetY + 30 - (k ? 6 : 0) - static_cast<int>(10.0f * std::sin(3.14159f * t / kShotTicks));
            const uint16_t* shot_art = vs::UsesShotB(v, k, shot_b != nullptr) ? shot_b : shot;
            if (shot_art != nullptr) {
                // SD projectile (16 x 16, drawn 2x, 3x on a CRITICAL): dark ink takes
                // the attacker's accent; a CRITICAL flickers white / hot pink.
                // Shot art points LEFT: mirrored only when it flies right
                // (sprite_facing.h ProjectileFlip), so the pet's shot and the
                // foe's both point at their target.
                const uint16_t ink = v.crit ? ((vt_ & 1) ? 0xFFFF : C565(0xFF2E97)) : C565(sp.accent);
                TintShot(shot_buf_, shot_art, ink, v.crit && (vt_ & 1));
                const int scale = v.crit ? 3 : 2;
                const int half = tama::kShotSize * scale / 2;
                art::Blit(frame_, kHabW, kHabH, shot_buf_, tama::kShotSize, tama::kShotSize, x - half, y - half, scale,
                          ProjectileFlip(kShotArtFacesLeft, tx - x0));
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
        // PR #39: three clearly coloured bands, each exactly the meters of its
        // outcome (vs::ZoneAtPx): SINGLE green (1 shot), DOUBLE cyan (2 shots),
        // CRITICAL hot pink (the big shot). The old SINGLE band was near-black,
        // so the cyan DOUBLE band read as the "first" bar.
        static constexpr uint32_t kBandLive[3] = {0x39FF14, 0x00F0FF, 0xFF2E97};
        static constexpr uint32_t kBandDim[3] = {0x1A6A0A, 0x00606A, 0x6A1040};
        for (int z = 0; z < 3; z++) {
            const auto zone = static_cast<battle::Zone>(z);
            const int x0 = vs::ZoneStartPx(zone, kGaugeW);
            const int x1 = z == 2 ? kGaugeW : vs::ZoneStartPx(static_cast<battle::Zone>(z + 1), kGaugeW);
            FillRect(frame_, kGaugeX + x0, kGaugeY, x1 - x0, kGaugeH, C565(live ? kBandLive[z] : kBandDim[z]));
            if (z > 0) {  // divider: a dark line through the bar, white ticks past the frame
                FillRect(frame_, kGaugeX + x0, kGaugeY, 1, kGaugeH, C565(0x05060F));
                FillRect(frame_, kGaugeX + x0, kGaugeY - 4, 1, 2, 0xFFFF);
                FillRect(frame_, kGaugeX + x0, kGaugeY + kGaugeH + 2, 1, 2, 0xFFFF);
            }
            // HP pips inside the band: one pip per HP a landed volley deals,
            // in a row: SINGLE 1, DOUBLE 2 (one roll, PR #41), CRITICAL 4.
            const int cx = kGaugeX + (x0 + x1) / 2, cy = kGaugeY + kGaugeH / 2;
            const uint16_t ink = C565(0x05060F);
            const int pips = battle::HitDamage(zone);
            for (int k = 0; k < pips; k++) {
                FillRect(frame_, cx - (pips * 4 - 2) / 2 + k * 4, cy - 1, 2, 2, ink);
            }
        }
        const int value = live || ph == vs::Phase::kMeter ? flow_.meter.value : flow_.meters[flow_.tag ? 1 : 0];
        const int mx = kGaugeX + vs::MarkerPx(value, kGaugeW);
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
        snprintf(buf, sizeof(buf), "vs %s + %s", TamaGame::GetInstance().NameOf(bfoe_), TamaGame::GetInstance().NameOf(bfoe2_));
    } else {
        snprintf(buf, sizeof(buf), "vs %s [%s]", TamaGame::GetInstance().NameOf(bfoe_), StageRoman(StageOf(bfoe_ % kLocalSpecies)));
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
        snprintf(buf, sizeof(buf), "Ally %s: %s %u vs %s %u%s", TamaGame::GetInstance().NameOf(bally_), AttrName(al.attr),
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
    AddText("Meter 1-49 SINGLE 1 HP, 50-84 DOUBLE 2 HP, 85+ CRITICAL 4 HP. No tap in 4 s locks it at 40.", kDim);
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
        snprintf(buf, sizeof(buf), "SPAR\tWILD %s!", TamaGame::GetInstance().NameOf(s.pending_foe));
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

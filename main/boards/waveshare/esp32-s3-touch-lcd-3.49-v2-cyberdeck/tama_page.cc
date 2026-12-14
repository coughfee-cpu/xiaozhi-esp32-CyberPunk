#include "tama_page.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include "tama_cache.h"
#include "tama_game.h"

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
constexpr int kBarY = 118;
constexpr int kIconW = 50;
constexpr int kIconH = 32;
constexpr int kPanelX = 404;
constexpr int kPanelW = 232;
constexpr int kRowW = 222;
constexpr int kPetPx = art::kSprite * 2;  // drawn 2x
constexpr int kPetY = art::kFloorY - kPetPx + 1;
constexpr int kRoamMin = 6;
constexpr int kRoamMax = kHabW - kPetPx - 6;
constexpr int kLogTicks = 28;  // 3.5 s
constexpr int kBedX = 24;      // the bed stands at the left wall
constexpr int kBedY = art::kFloorY - 2 * art::kBedH + 1;
constexpr int kBedPetX = kBedX + 6;

const char* const kIconNames[static_cast<int>(Screen::kCount)] = {
    "STAT", "FEED", "WC", "!", "EXPL", "ITEM", "LOVE", "CARE",
};
const char* const kScreenTitles[static_cast<int>(Screen::kCount)] = {
    "STATUS", "FEED", "TOILET", "ALERT", "EXPLORE", "ITEMS", "RELATIONS", "ANYA DAY CARE",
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

}  // namespace

bool TamaPage::AlertActive() { return TamaGame::GetInstance().EngineCopy().alert(); }

// ============================================================== build

void TamaPage::Build(lv_obj_t* page) {
    if (page == nullptr) {
        return;
    }
    page_ = page;
    const size_t hab = static_cast<size_t>(kHabW) * kHabH;
    const size_t spr = static_cast<size_t>(art::kSprite) * art::kSprite;
    frame_ = static_cast<uint16_t*>(heap_caps_calloc(hab, 2, MALLOC_CAP_SPIRAM));
    room_ = static_cast<uint16_t*>(heap_caps_calloc(hab, 2, MALLOC_CAP_SPIRAM));
    uint16_t* small = static_cast<uint16_t*>(heap_caps_calloc(
        spr * 5 + art::kPoopSize * art::kPoopSize * 2 + art::kIconSize * art::kIconSize * 3 +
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

    credits_label_ = lv_label_create(page);
    lv_obj_set_style_text_color(credits_label_, lv_color_hex(kYellow), 0);
    lv_obj_set_style_bg_color(credits_label_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(credits_label_, LV_OPA_70, 0);
    lv_obj_set_style_pad_hor(credits_label_, 3, 0);
    lv_obj_align(credits_label_, LV_ALIGN_TOP_RIGHT, -(640 - kHabW) - 36, 4);

    alert_label_ = lv_label_create(page);
    lv_label_set_text(alert_label_, " ! ");
    lv_obj_set_style_text_color(alert_label_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_color(alert_label_, lv_color_hex(kRed), 0);
    lv_obj_set_style_bg_opa(alert_label_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(alert_label_, 3, 0);
    lv_obj_set_pos(alert_label_, kHabW - 30, 4);
    lv_obj_add_flag(alert_label_, LV_OBJ_FLAG_HIDDEN);

    BuildIconBar(page);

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
        lv_obj_set_style_text_color(btn, lv_color_hex(kCyan), 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(kCyan), LV_STATE_CHECKED);
        lv_obj_set_style_text_color(btn, lv_color_hex(kBg), LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(btn, lv_color_hex(kMagenta), LV_STATE_PRESSED);
        // 48 x 32 visually, 48 x 44 to the finger.
        lv_obj_set_ext_click_area(btn, 6);
        lv_obj_t* label = lv_label_create(btn);
        lv_label_set_text(label, kIconNames[i]);
        lv_obj_center(label);
        lv_obj_set_user_data(btn, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(btn, OnIconClicked, LV_EVENT_CLICKED, this);
        icons_[i] = btn;
    }
}

void TamaPage::OnIconClicked(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    auto* btn = static_cast<lv_obj_t*>(lv_event_get_current_target(e));
    if (self == nullptr || btn == nullptr) {
        return;
    }
    int i = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    if (i >= 0 && i < static_cast<int>(Screen::kCount)) {
        self->ShowScreen(static_cast<Screen>(i));
    }
}

void TamaPage::ShowScreen(Screen screen) {
    screen_ = screen;
    for (int i = 0; i < static_cast<int>(Screen::kCount); i++) {
        if (icons_[i] == nullptr) {
            continue;
        }
        if (i == static_cast<int>(screen)) {
            lv_obj_add_state(icons_[i], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(icons_[i], LV_STATE_CHECKED);
        }
    }
    if (panel_list_ != nullptr) {
        lv_obj_scroll_to_y(panel_list_, 0, LV_ANIM_OFF);
    }
    panel_dirty_ = true;
    RebuildPanel();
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
    if (tab != nullptr) {
        info = lv_label_create(btn);
        lv_label_set_text(info, tab + 1);
        lv_obj_align(info, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_update_layout(info);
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
    int info_w = info != nullptr ? lv_obj_get_width(info) + 6 : 0;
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
    mix(static_cast<uint32_t>(screen_) | (item_shop_ ? 0x100u : 0u));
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
    if (st_.choosing_egg && screen_ != Screen::kLove && screen_ != Screen::kItem) {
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
    AddButton("Neon Bio-Egg\tBIO", kGreen, kActEgg, 0);
    AddButton("Chrome Core-Egg\tMECH", kCyan, kActEgg, 1);
    AddText("Each egg hatches into 12 forms. Care + steps decide who it becomes.", kDim);
}

void TamaPage::BuildStatus() {
    char buf[96];
    Stage stg = StageOf(st_.local);
    static const char* const kStageNames[] = {"EGG", "BABY", "TEEN", "ADULT"};
    snprintf(buf, sizeof(buf), "%s  [%s]", Species(st_.egg, st_.local).name,
             kStageNames[static_cast<int>(stg)]);
    lv_label_set_text(panel_title_, buf);
    snprintf(buf, sizeof(buf), "GEN %u   AGE %lud %luh", static_cast<unsigned>(st_.gen),
             static_cast<unsigned long>(st_.age_min / 1440), static_cast<unsigned long>(st_.age_min / 60 % 24));
    AddText(buf, kText);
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
        AddButton(st_.play_cd > 0 ? "PLAY\tresting" : "PLAY\t+1 HAP", kCyan, kActPlay, 0,
                  st_.play_cd == 0 && st_.sleep == 0);
    }
}

// LIGHTS ON / OFF row (WC + CARE screens).
void TamaPage::AddLightsButton() {
    const bool night = st_.sleep == static_cast<uint8_t>(Sleep::kNight);
    if (st_.lights_off) {
        AddButton("LIGHTS\tOFF", kDim, kActLights, 0);
    } else {
        AddButton(night ? "LIGHTS\tON  (bedtime!)" : "LIGHTS\tON", night ? kRed : kYellow, kActLights, 1);
    }
}

void TamaPage::BuildFeed() {
    char buf[80];
    lv_label_set_text(panel_title_, "FEED   (<3 = favourite)");
    const Favorite& fav = FavoriteOf(st_.egg, st_.local);
    for (int f = 0; f < kFoods; f++) {
        const FoodInfo& fi = kFoodTable[f];
        const char* heart = fav.meal == f ? "<3 " : "";
        if (fi.price == 0) {
            snprintf(buf, sizeof(buf), "%s%s\tFREE +%u", heart, fi.name, static_cast<unsigned>(fi.hunger));
        } else if (st_.food_inv[f] > 0) {
            snprintf(buf, sizeof(buf), "%s%s\tx%u +%u", heart, fi.name, static_cast<unsigned>(st_.food_inv[f]),
                     static_cast<unsigned>(fi.hunger));
        } else {
            snprintf(buf, sizeof(buf), "%s%s\t%s%u +%u", heart, fi.name, Money(), static_cast<unsigned>(fi.price),
                     static_cast<unsigned>(fi.hunger));
        }
        bool can = (fi.price == 0 || st_.food_inv[f] > 0 || st_.credits >= fi.price) && st_.sleep == 0;
        AddButton(buf, fav.meal == f ? kYellow : kGreen, kActFeed, f, can, f);
    }
    AddText("-- SNACKS (+HAP) --", kDim);
    for (int s = 0; s < kSnacks; s++) {
        const FoodInfo& fi = kSnackTable[s];
        const char* heart = fav.snack == s ? "<3 " : "";
        if (st_.snack_inv[s] > 0) {
            snprintf(buf, sizeof(buf), "%s%s\tx%u +%u", heart, fi.name, static_cast<unsigned>(st_.snack_inv[s]),
                     static_cast<unsigned>(fi.happy));
        } else {
            snprintf(buf, sizeof(buf), "%s%s\t%s%u +%u", heart, fi.name, Money(), static_cast<unsigned>(fi.price),
                     static_cast<unsigned>(fi.happy));
        }
        AddButton(buf, fav.snack == s ? kYellow : kMagenta, kActSnack, s,
                  (st_.snack_inv[s] > 0 || st_.credits >= fi.price) && st_.sleep == 0, kFoods + s);
    }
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
    if (stg != Stage::kAdult) {
        AddText("LOCKED", kRed);
        uint32_t len = stg == Stage::kEgg ? kEggMinutes : stg == Stage::kBaby ? kBabyMinutes : kTeenMinutes;
        uint32_t left = len > st_.stage_min ? len - st_.stage_min : 0;
        snprintf(buf, sizeof(buf), "Adults only. Next evolution in %luh %lum.", static_cast<unsigned long>(left / 60),
                 static_cast<unsigned long>(left % 60));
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

void TamaPage::BuildItem() {
    char buf[80];
    lv_label_set_text(panel_title_, item_shop_ ? "ITEMS: SHOP" : "ITEMS: BAG");
    AddButton(item_shop_ ? ">> open BAG" : ">> open SHOP", kYellow, kActItemMode, 0);
    snprintf(buf, sizeof(buf), "Wallet %s%lu", Money(), static_cast<unsigned long>(st_.credits));
    AddText(buf, kYellow);
    if (item_shop_) {
        for (int f = 1; f < kFoods; f++) {
            snprintf(buf, sizeof(buf), "%s\t%s%u", kFoodTable[f].name, Money(), static_cast<unsigned>(kFoodTable[f].price));
            AddButton(buf, kGreen, kActBuyFood, f, st_.credits >= kFoodTable[f].price, f);
        }
        for (int s = 0; s < kSnacks; s++) {
            snprintf(buf, sizeof(buf), "%s\t%s%u", kSnackTable[s].name, Money(),
                     static_cast<unsigned>(kSnackTable[s].price));
            AddButton(buf, kMagenta, kActBuySnack, s, st_.credits >= kSnackTable[s].price, kFoods + s);
        }
        AddText("-- WEARABLES --", kDim);
        for (int w = 0; w < kWearables; w++) {
            bool own = (st_.wear_owned >> w) & 1u;
            if (own) {
                snprintf(buf, sizeof(buf), "%s %s\tOWNED", kWearColorNames[w % 3], kWearKindNames[w / 3]);
            } else {
                snprintf(buf, sizeof(buf), "%s %s\t%s%u", kWearColorNames[w % 3], kWearKindNames[w / 3], Money(),
                         static_cast<unsigned>(WearPrice(w)));
            }
            AddButton(buf, WearColorOf(w), kActBuyWear, w, own || st_.credits >= WearPrice(w));
        }
        AddText("-- ROOMS --", kDim);
        for (int b = 0; b < kBackgrounds; b++) {
            bool own = (st_.bg_owned >> b) & 1u;
            if (own) {
                snprintf(buf, sizeof(buf), "%s\tOWNED", kBackgroundNames[b]);
            } else {
                snprintf(buf, sizeof(buf), "%s\t%s%u", kBackgroundNames[b], Money(),
                         static_cast<unsigned>(BackgroundPrice(b)));
            }
            AddButton(buf, kCyan, kActBuyBg, b, own || st_.credits >= BackgroundPrice(b));
        }
        return;
    }
    // Bag
    bool food = false;
    for (int f = 1; f < kFoods; f++) {
        if (st_.food_inv[f] > 0) {
            snprintf(buf, sizeof(buf), "Eat %s\tx%u", kFoodTable[f].name, static_cast<unsigned>(st_.food_inv[f]));
            AddButton(buf, kGreen, kActFeed, f, true, f);
            food = true;
        }
    }
    for (int s = 0; s < kSnacks; s++) {
        if (st_.snack_inv[s] > 0) {
            snprintf(buf, sizeof(buf), "Eat %s\tx%u", kSnackTable[s].name, static_cast<unsigned>(st_.snack_inv[s]));
            AddButton(buf, kMagenta, kActSnack, s, true, kFoods + s);
            food = true;
        }
    }
    if (!food) {
        AddText("No food stocked.", kDim);
    }
    AddText("-- WEAR (tap to equip) --", kDim);
    if (st_.wear_equipped >= 0) {
        AddButton("Take it off", kDim, kActEquipWear, -1);
    }
    bool any = false;
    for (int w = 0; w < kWearables; w++) {
        if ((st_.wear_owned >> w) & 1u) {
            snprintf(buf, sizeof(buf), "%s%s %s", st_.wear_equipped == w ? "> " : "", kWearColorNames[w % 3],
                     kWearKindNames[w / 3]);
            AddButton(buf, WearColorOf(w), kActEquipWear, w);
            any = true;
        }
    }
    if (!any) {
        AddText("No wearables yet: shop or explore.", kDim);
    }
    AddText("-- ROOMS --", kDim);
    for (int b = 0; b < kBackgrounds; b++) {
        if ((st_.bg_owned >> b) & 1u) {
            snprintf(buf, sizeof(buf), "%s%s", st_.bg_equipped == b ? "> " : "", kBackgroundNames[b]);
            AddButton(buf, kCyan, kActEquipBg, b);
        }
    }
}

void TamaPage::BuildLove() {
    char buf[80];
    lv_label_set_text(panel_title_, "RELATIONS");
    bool adult = !st_.choosing_egg && StageOf(st_.local) == Stage::kAdult;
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
    AddText("5/5 hearts + adult: mate for a GEN+1 egg with their accent.", kDim);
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
    uint32_t packed = static_cast<uint32_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn)));
    uint8_t action = static_cast<uint8_t>(packed >> 16);
    int arg = static_cast<int>(packed & 0xFFFF) - 1;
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
            default: return Result{};
        }
    });
    // The panel refreshes on the next Tick() from the new state.
}

void TamaPage::OnHabitatPressed(lv_event_t* e) {
    auto* self = static_cast<TamaPage*>(lv_event_get_user_data(e));
    lv_indev_t* indev = lv_indev_active();
    if (self == nullptr || indev == nullptr || self->habitat_img_ == nullptr || self->st_.choosing_egg) {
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
    if (self->chirp_) {
        self->chirp_();
    }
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
    log_until_tick_ = ticks_ + kLogTicks;
}

// ============================================================== animation

void TamaPage::LoadAssets() {
    auto& cache = TamaCache::GetInstance();
    if (!cache_seen_ && cache.ready()) {
        // The SD art finished loading: re-pick every asset from the cache.
        cache_seen_ = true;
        asset_species_ = -1;
        asset_wear_ = -2;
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
        if (choosing) {
            // Both eggs side by side: Neon in pet_[0..1], Chrome in wear_ / scratch_.
            art::DrawPet(pet_[0], 0, 0, 0, false, false, 0);
            art::DrawPet(pet_[1], 0, 0, 1, false, false, 0);
            art::DrawPet(wear_, 1, 0, 0, false, false, 0);
            art::DrawPet(scratch_, 1, 0, 1, false, false, 0);
        } else {
            const uint16_t* f0 = sick ? nullptr : cache.pet(st_.egg, st_.local, 0);
            const uint16_t* f1 = sick ? nullptr : cache.pet(st_.egg, st_.local, 1);
            if (f0 != nullptr && f1 != nullptr) {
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
        asset_wear_ = -2;  // re-anchor the wearable
    }
    int wear = choosing ? -1 : st_.wear_equipped;
    if (wear != asset_wear_ && !choosing) {
        if (wear >= 0) {
            const uint16_t* sd = cache.wear(wear);
            wear_from_sd_ = sd != nullptr;
            if (wear_from_sd_) {
                memcpy(wear_, sd, kSprBytes);
            } else {
                art::DrawWear(wear_, wear, art::PetAnchor(st_.egg, st_.local));
            }
        }
        asset_wear_ = wear;
    }
    int bg = st_.bg_equipped;
    if (bg != asset_bg_) {
        if (const uint16_t* sd = cache.background(bg); sd != nullptr) {
            memcpy(room_, sd, static_cast<size_t>(kHabW) * kHabH * 2);
        } else {
            art::DrawBackground(room_, kHabW, kHabH, bg);
        }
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

void TamaPage::Render() {
    if (frame_ == nullptr || room_ == nullptr) {
        return;
    }
    memcpy(frame_, room_, static_cast<size_t>(kHabW) * kHabH * 2);
    // Poop piles along the right side.
    for (int i = 0; i < st_.poop && !st_.choosing_egg; i++) {
        art::Blit(frame_, kHabW, kHabH, poop_[(ticks_ / 4 + i) & 1], art::kPoopSize, art::kPoopSize,
                  kHabW - 34 - i * 28, art::kFloorY - 2 * art::kPoopSize + 3, 2, false);
    }
    if (st_.choosing_egg) {
        int f = (ticks_ / 3) & 1;
        art::Blit(frame_, kHabW, kHabH, pet_[f], art::kSprite, art::kSprite, 86, kPetY, 2, false);
        art::Blit(frame_, kHabW, kHabH, f ? scratch_ : wear_, art::kSprite, art::kSprite, 250, kPetY, 2, false);
        return;
    }
    Stage stg = StageOf(st_.local);
    if (st_.sleep != 0 && stg != Stage::kEgg) {
        RenderSleeper(static_cast<int>(pet_x_), st_.sleep == static_cast<uint8_t>(Sleep::kNight));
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
    const uint16_t* sprite = pet_[frame];
    if (flash_ticks_ > 0) {
        flash_ticks_--;
        if (flash_ticks_ & 2) {
            Whiten(scratch_, pet_[frame], art::kSprite * art::kSprite);
            sprite = scratch_;
        }
    }
    art::Blit(frame_, kHabW, kHabH, sprite, art::kSprite, art::kSprite, x, y, 2, face_left_);
    if (st_.wear_equipped >= 0 && stg != Stage::kEgg && sprite != scratch_) {
        // SD wearables are drawn for the default head anchor: shift them onto this species' head.
        int wx = 0, wy = 0;
        if (wear_from_sd_) {
            art::Anchor a = art::PetAnchor(st_.egg, st_.local);
            wx = (face_left_ ? -(a.hx - art::kWearAnchor.hx) : (a.hx - art::kWearAnchor.hx)) * 2;
            wy = (a.hy - art::kWearAnchor.hy) * 2;
        }
        art::Blit(frame_, kHabW, kHabH, wear_, art::kSprite, art::kSprite, x + wx, y + wy + (frame ? 2 : 0), 2,
                  face_left_);
    }
    if (st_.sick) {
        art::Blit(frame_, kHabW, kHabH, sick_icon_, art::kIconSize, art::kIconSize, x + (face_left_ ? -8 : 52),
                  y - 6 + static_cast<int>((ticks_ / 4) & 1), 2, false);
    }
    if (eat_ticks_ > 0 && eat_icon_ >= 0 && eat_icon_ < kFoodIcons && food_ != nullptr &&
        !(eat_ticks_ < 5 && (eat_ticks_ & 1))) {
        const uint16_t* icon = food_ + static_cast<size_t>(art::kFoodSize) * art::kFoodSize * eat_icon_;
        int fx = face_left_ ? x - 2 * art::kFoodSize + 4 : x + kPetPx - 4;
        art::Blit(frame_, kHabW, kHabH, icon, art::kFoodSize, art::kFoodSize, fx,
                  art::kFloorY - 2 * art::kFoodSize + 1, 2, false);
    }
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
void TamaPage::RenderSleeper(int x, bool in_bed) {
    memcpy(sleep_pet_, pet_[0], static_cast<size_t>(art::kSprite) * art::kSprite * 2);
    const art::Anchor a = art::PetAnchor(st_.egg, st_.local);
    art::CloseEyes(sleep_pet_, a);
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
        art::Blit(frame_, kHabW, kHabH, sick_icon_, art::kIconSize, art::kIconSize, x + 52, y - 6, 2, false);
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

    if (uint32_t seq = game.event_seq(); seq != seen_event_) {
        seen_event_ = seq;
        TamaGame::Event ev = game.LastEvent();
        ShowLog(ev.msg, ev.ok);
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
    }
    if (st_.daycare_actions != seen_daycare_) {
        if (st_.daycare_actions > seen_daycare_ && log_until_tick_ <= ticks_) {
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
    if (log_label_ != nullptr && log_until_tick_ != 0 && ticks_ >= log_until_tick_) {
        log_until_tick_ = 0;
        lv_obj_add_flag(log_label_, LV_OBJ_FLAG_HIDDEN);
    }

    if (eat_ticks_ > 0) {
        eat_ticks_--;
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
    UpdateRoaming();
    Render();
    if (habitat_img_ != nullptr) {
        lv_obj_invalidate(habitat_img_);
    }

    Engine eng = game.EngineCopy();
    bool alert = eng.alert();
    if (alert_label_ != nullptr) {
        if (alert && (ticks_ & 4)) {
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

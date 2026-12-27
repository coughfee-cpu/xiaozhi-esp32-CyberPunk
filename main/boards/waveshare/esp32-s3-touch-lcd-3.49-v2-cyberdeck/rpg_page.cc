#include "rpg_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "rpg_cache.h"
#include "rpg_data.h"
#include "rpg_game.h"
#include "tama_data.h"

#define TAG "RpgPage"

namespace {

using namespace rpg;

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

// Panel geometry (x relative to the page): lane 0..429, panel 430..639.
constexpr int kPanelX = art::kLaneW;
constexpr int kHudX = kPanelX + 4, kHudW = 156, kHudH = 54;
constexpr int kMenuX = kHudX + kHudW + 2, kMenuW = 44;
constexpr int kBtnW = 100, kBtnH = 44;
constexpr int kBtnX[2] = {kPanelX + 4, kPanelX + 4 + kBtnW + 2};
constexpr int kBtnY[2] = {kHudH + 4, kHudH + 4 + kBtnH + 2};
static_assert(kMenuX + kMenuW <= 640 && kBtnX[1] + kBtnW <= 640, "panel fits 640 px");
static_assert(kBtnY[1] + kBtnH <= 150, "buttons fit the 150 px view");
constexpr int kEdgeTap = 56;  // lane edge zones that walk
constexpr int kBarW = 104;    // HUD bars
constexpr int kIconPx = art::kWeaponIcon * art::kWeaponIcon;
// Drawer.
constexpr int kDrawerListY = 34, kDrawerListH = 82, kDrawerBarY = 118;
constexpr int kTileW = 44, kTileH = 40;
constexpr int kTabW = 70;  // 5 tabs + the 46 px X fit the 430 px lane
static_assert(4 + 5 * (kTabW + 2) <= art::kLaneW - 50, "drawer tabs clear the close button");

void Plain(lv_obj_t* obj, uint32_t bg) {
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
}

// Rows / tiles inside the drawer list (rule 16's FastRow).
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

render::Img FromCache(const RpgCache::Image& c, int frame, int cell_w) {
    render::Img i;
    if (!c.ok()) return i;
    const int frames = std::max(1, c.w / cell_w);
    i.px = c.px + std::min(frame, frames - 1) * cell_w;
    i.w = cell_w;
    i.h = c.h;
    i.stride = c.w;
    i.faces_left = c.faces_left;
    return i;
}

void Composite(uint16_t* dst, const uint16_t* src, int n) {  // colour key -> panel colour
    const uint16_t panel = art::Rgb(kPanel);
    for (int i = 0; i < n; i++) dst[i] = src[i] == art::kKey ? panel : src[i];
}

}  // namespace

// ================================================================= build

lv_obj_t* RpgPage::MakeButton(lv_obj_t* parent, int x, int y, int w, int h, const char* text, uint32_t color) {
    lv_obj_t* b = lv_button_create(parent);
    Plain(b, kPanel);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, 4, 0);
    lv_obj_set_style_border_width(b, 2, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(kText), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1A2238), LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_center(l);
    return b;
}

void RpgPage::Build(lv_obj_t* parent) {
    page_ = parent;
    lv_obj_remove_flag(page_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(page_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(page_, LV_OBJ_FLAG_SCROLL_CHAIN);
    frame_ = static_cast<uint16_t*>(
        heap_caps_calloc(art::kLaneW * art::kLaneH, sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    pool_ = static_cast<uint16_t*>(heap_caps_calloc(render::kProceduralPixels, sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    icons_ = static_cast<uint16_t*>(heap_caps_calloc(kIconSlots * kIconPx, sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    if (frame_ == nullptr || pool_ == nullptr || icons_ == nullptr) {
        ESP_LOGE(TAG, "No PSRAM for the RPG lane");
        lv_obj_t* l = lv_label_create(page_);
        lv_label_set_text(l, "[ RPG ] needs PSRAM");
        lv_obj_center(l);
        return;
    }
    render::BuildProcedural(pool_, Zone::kNeonAlley, Job::kMerc, assets_);
    art_zone_ = 0;
    art_job_ = 0;
    fx_.Clear();
    BuildIcons();

    // Lane: one RGB565 image, the whole strip is a touch target.
    InitDsc(lane_dsc_, frame_, art::kLaneW, art::kLaneH);
    lane_ = lv_image_create(page_);
    lv_image_set_src(lane_, &lane_dsc_);
    lv_obj_set_pos(lane_, 0, 0);
    lv_obj_add_flag(lane_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(lane_, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_remove_flag(lane_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_remove_flag(lane_, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(lane_, OnLaneEvent, LV_EVENT_ALL, this);

    msg_ = lv_label_create(page_);
    lv_obj_set_style_bg_color(msg_, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(msg_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(msg_, 4, 0);
    lv_obj_set_style_text_color(msg_, lv_color_hex(kYellow), 0);
    lv_label_set_long_mode(msg_, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(msg_, art::kLaneW - 16);
    lv_obj_set_pos(msg_, 8, 2);
    lv_obj_add_flag(msg_, LV_OBJ_FLAG_HIDDEN);

    // HUD.
    lv_obj_t* panel = lv_obj_create(page_);
    Plain(panel, kBg);
    lv_obj_set_pos(panel, kPanelX, 0);
    lv_obj_set_size(panel, 640 - kPanelX, art::kLaneH);
    lv_obj_t* hud = lv_obj_create(page_);
    Plain(hud, kPanel);
    lv_obj_set_pos(hud, kHudX, 2);
    lv_obj_set_size(hud, kHudW, kHudH);
    lv_obj_set_style_radius(hud, 4, 0);
    lv_obj_set_style_border_width(hud, 1, 0);
    lv_obj_set_style_border_color(hud, lv_color_hex(kCyan), 0);
    zone_label_ = lv_label_create(hud);
    lv_obj_set_style_text_color(zone_label_, lv_color_hex(kCyan), 0);
    lv_label_set_long_mode(zone_label_, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(zone_label_, kHudW - 20);
    lv_obj_set_pos(zone_label_, 4, 0);
    buff_dot_ = lv_obj_create(hud);
    Plain(buff_dot_, kGreen);
    lv_obj_set_size(buff_dot_, 8, 8);
    lv_obj_set_style_radius(buff_dot_, 4, 0);
    lv_obj_set_pos(buff_dot_, kHudW - 12, 5);
    lv_obj_add_flag(buff_dot_, LV_OBJ_FLAG_HIDDEN);
    auto bar = [&](int y, uint32_t color, lv_obj_t** fill) {
        lv_obj_t* back = lv_obj_create(hud);
        Plain(back, 0x1A2238);
        lv_obj_set_pos(back, 4, y);
        lv_obj_set_size(back, kBarW, 6);
        *fill = lv_obj_create(back);
        Plain(*fill, color);
        lv_obj_set_pos(*fill, 0, 0);
        lv_obj_set_size(*fill, kBarW, 6);
    };
    bar(20, kRed, &hp_fill_);
    bar(46, kYellow, &exp_fill_);
    hp_label_ = lv_label_create(hud);
    lv_obj_set_style_text_color(hp_label_, lv_color_hex(kText), 0);
    lv_obj_set_pos(hp_label_, kBarW + 8, 13);
    lv_label_ = lv_label_create(hud);
    lv_obj_set_style_text_color(lv_label_, lv_color_hex(kYellow), 0);
    lv_obj_set_pos(lv_label_, kBarW + 8, 31);
    wallet_label_ = lv_label_create(hud);  // the shared [ TAMA ] wallet
    lv_obj_set_style_text_color(wallet_label_, lv_color_hex(kGreen), 0);
    lv_obj_set_pos(wallet_label_, 4, 27);
    {
        const lv_font_t* font = lv_obj_get_style_text_font(wallet_label_, LV_PART_MAIN);
        lv_font_glyph_dsc_t g;
        yen_ = font != nullptr && lv_font_get_glyph_dsc(font, &g, 0x00A5, 0);
    }
    lv_obj_t* menu = MakeButton(page_, kMenuX, 2, kMenuW, kHudH, "MENU", kMagenta);
    lv_obj_add_event_cb(menu, OnMenu, LV_EVENT_CLICKED, this);
    // Step-chest badge: a small overlay inside MENU (the hitbox stays the button's).
    chest_badge_ = lv_obj_create(menu);
    Plain(chest_badge_, kYellow);
    lv_obj_remove_flag(chest_badge_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(chest_badge_, 14, 14);
    lv_obj_set_style_radius(chest_badge_, 7, 0);
    lv_obj_align(chest_badge_, LV_ALIGN_TOP_RIGHT, -2, 2);
    chest_count_ = lv_label_create(chest_badge_);
    lv_obj_set_style_text_color(chest_count_, lv_color_hex(kBg), 0);
    lv_label_set_text(chest_count_, "1");
    lv_obj_center(chest_count_);
    lv_obj_add_flag(chest_badge_, LV_OBJ_FLAG_HIDDEN);

    // 4 thumb buttons, 2 x 2, 2 px apart: never overlapping hitboxes.
    static constexpr const char* kNames[4] = {"ATK", "SK1", "SK2", "DASH"};
    static constexpr uint32_t kColors[4] = {kRed, kCyan, kMagenta, kYellow};
    for (int i = 0; i < 4; i++) {
        btn_[i] = MakeButton(page_, kBtnX[i % 2], kBtnY[i / 2], kBtnW, kBtnH, kNames[i], kColors[i]);
        btn_label_[i] = lv_obj_get_child(btn_[i], 0);
        lv_obj_set_user_data(btn_[i], reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_add_event_cb(btn_[i], OnButton, LV_EVENT_PRESSED, this);
        if (i > 0) {
            lv_obj_t* back = lv_obj_create(btn_[i]);
            Plain(back, 0x1A2238);
            lv_obj_set_size(back, kBtnW - 12, 3);
            lv_obj_align(back, LV_ALIGN_BOTTOM_MID, 0, -4);
            lv_obj_remove_flag(back, LV_OBJ_FLAG_CLICKABLE);
            cd_fill_[i - 1] = lv_obj_create(back);
            Plain(cd_fill_[i - 1], kColors[i]);
            lv_obj_remove_flag(cd_fill_[i - 1], LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_pos(cd_fill_[i - 1], 0, 0);
            lv_obj_set_size(cd_fill_[i - 1], 0, 3);
        }
    }

    // Drawer (covers the lane while open).
    drawer_ = lv_obj_create(page_);
    Plain(drawer_, kPanel);
    lv_obj_set_pos(drawer_, 0, 0);
    lv_obj_set_size(drawer_, art::kLaneW, art::kLaneH);
    lv_obj_set_style_border_width(drawer_, 1, 0);
    lv_obj_set_style_border_color(drawer_, lv_color_hex(kMagenta), 0);
    lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
}

void RpgPage::BuildIcons() {
    // Slots: weapons 0..7, cyberware 8..11, plans 12..17, snacks 18..20, scrap 21.
    static_assert(kIconSlots == kWeaponKinds + kCyberKinds + kBlueprintKinds + kSnackKinds + 1, "icon slots");
    uint16_t* tmp = static_cast<uint16_t*>(heap_caps_malloc(kIconPx * 2, MALLOC_CAP_SPIRAM));
    if (tmp == nullptr) return;
    for (int s = 0; s < kIconSlots; s++) {
        int cat = 0, kind = 0;
        if (s < kWeaponKinds) {
            cat = static_cast<int>(LootCat::kWeapon), kind = s;
        } else if (s < kWeaponKinds + kCyberKinds) {
            cat = static_cast<int>(LootCat::kCyberware), kind = s - kWeaponKinds;
        } else if (s < kWeaponKinds + kCyberKinds + kBlueprintKinds) {
            cat = static_cast<int>(LootCat::kBlueprint), kind = s - kWeaponKinds - kCyberKinds;
        } else if (s < kIconSlots - 1) {
            cat = static_cast<int>(LootCat::kDataSnack), kind = s - kWeaponKinds - kCyberKinds - kBlueprintKinds;
        } else {
            cat = static_cast<int>(LootCat::kMaterial);
        }
        const RpgCache::Image& sd = RpgCache::GetInstance().ready() && s < kWeaponKinds
                                        ? RpgCache::GetInstance().weapon(s)
                                        : RpgCache::Image{};
        if (sd.ok()) {
            Composite(icons_ + s * kIconPx, sd.px, kIconPx);
        } else {
            art::DrawLootIcon(tmp, cat, kind);
            Composite(icons_ + s * kIconPx, tmp, kIconPx);
        }
        InitDsc(icon_dsc_[s], icons_ + s * kIconPx, art::kWeaponIcon, art::kWeaponIcon);
    }
    heap_caps_free(tmp);
}

const lv_image_dsc_t* RpgPage::IconFor(int cat, int kind) const {
    switch (static_cast<LootCat>(cat)) {
        case LootCat::kWeapon: return &icon_dsc_[kind % kWeaponKinds];
        case LootCat::kCyberware: return &icon_dsc_[kWeaponKinds + kind % kCyberKinds];
        case LootCat::kBlueprint: return &icon_dsc_[kWeaponKinds + kCyberKinds + kind % kBlueprintKinds];
        case LootCat::kDataSnack:
            return &icon_dsc_[kWeaponKinds + kCyberKinds + kBlueprintKinds + kind % kSnackKinds];
        default: return &icon_dsc_[kIconSlots - 1];
    }
}

// Swap in /sdcard/rpg_assets/ art once RpgCache has published it.
void RpgPage::ApplyCacheArt() {
    auto& c = RpgCache::GetInstance();
    for (int n = 0; n < kNpcKinds; n++) {
        if (!c.npc(n).ok()) continue;
        assets_.npc[n][0] = FromCache(c.npc(n), 0, art::kCell);
        assets_.npc[n][1] = FromCache(c.npc(n), 1, art::kCell);
    }
    if (c.bird().ok()) {
        for (int f = 0; f < 4; f++) assets_.bird[f] = FromCache(c.bird(), f < 2 ? f : 2, art::kCell);
    }
    for (int f = 0; f < art::kFxFrames; f++) {
        if (c.explosion(true).ok()) assets_.fx_blue[f] = FromCache(c.explosion(true), f, art::kFxCell);
        if (c.explosion(false).ok()) assets_.fx_org[f] = FromCache(c.explosion(false), f, art::kFxCell);
    }
    for (int k = 0; k < 4; k++) {
        if (c.projectile(k).ok()) assets_.proj[k] = FromCache(c.projectile(k), 0, art::kProjectile);
    }
    if (c.map(art_zone_).ok()) assets_.mid = FromCache(c.map(art_zone_), 0, c.map(art_zone_).w);
    for (int k = 0; k < kFoeKinds; k++) {
        if (!c.enemy(k).ok()) continue;
        for (int f = 0; f < 3; f++) assets_.foe[k][f] = FromCache(c.enemy(k), f, art::kCell);
    }
    ApplyHeroArt(art_job_);
    BuildIcons();
    if (drawer_open_) dirty_ = true;
}

// SD hero strip for a job (after every procedural RebuildHero).
void RpgPage::ApplyHeroArt(int job) {
    auto& c = RpgCache::GetInstance();
    if (!c.ready() || !c.hero(job).ok()) return;
    for (int p = 0; p < art::kHeroPoses; p++) assets_.hero[p] = FromCache(c.hero(job), p, art::kCell);
}

// ================================================================= input

void RpgPage::OnLaneEvent(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        self->held_dir_ = 0;
        return;
    }
    if (code != LV_EVENT_PRESSED) return;
    self->scene_touch_ms_ = lv_tick_get();  // PR #55: a scene touch (full rate for 5 s)
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t a;
    lv_obj_get_coords(self->lane_, &a);
    const int x = p.x - a.x1;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        if (x < kEdgeTap) {
            self->held_dir_ = -1;
            eng.Walk(-1);
        } else if (x >= art::kLaneW - kEdgeTap) {
            self->held_dir_ = 1;
            eng.Walk(1);
        } else {
            eng.TapLane(render::WorldX(eng, x));
        }
    });
}

void RpgPage::OnButton(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    const int i = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(e))));
    if (self->drawer_open_) return;
    self->scene_touch_ms_ = lv_tick_get();  // PR #55: ATK / SK / DASH count as scene touches
    static constexpr Input kInputs[4] = {Input::kAttack, Input::kSkill1, Input::kSkill2, Input::kDash};
    RpgGame::GetInstance().Run([&](Engine& eng) { eng.Press(kInputs[i & 3]); });
}

void RpgPage::OnMenu(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    if (self->sfx_) self->sfx_(Sfx::kButton);
    self->SetDrawer(!self->drawer_open_, self->tab_);
}

void RpgPage::SetDrawer(bool open, Tab tab) {
    drawer_open_ = open;
    tab_ = tab;
    sel_ = -1;
    held_dir_ = 0;
    if (open) {
        dirty_ = true;  // built on the next Tick, never inside this click
        RpgGame::GetInstance().Run([](Engine& eng) { eng.StopWalk(); });
    } else {
        lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
        last_us_ = 0;  // no catch-up for the paused time
        compose_.Kick();  // PR #55: the lane shows again on the next tick, even idle
    }
}

void RpgPage::OnDrawer(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    const uint32_t v =
        static_cast<uint32_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(e))));
    const uint8_t action = static_cast<uint8_t>(v >> 16);
    const int arg = static_cast<int>(v & 0xFFFF) - 1;
    if (self->sfx_) self->sfx_(Sfx::kButton);
    switch (action) {
        case kActTab:
            self->tab_ = static_cast<Tab>(arg);
            self->sel_ = -1;
            break;
        case kActClose:
            self->SetDrawer(false, self->tab_);
            return;
        case kActSel:
            self->sel_ = arg;
            break;
        case kActGo:
            RpgGame::GetInstance().Run([&](Engine& eng) {
                if (arg < 0 || arg >= kInvSlots) return;
                if (eng.save().inv[arg].cat == static_cast<uint8_t>(LootCat::kDataSnack)) {
                    eng.UseSnack(arg);
                    self->sel_ = -1;
                } else {
                    eng.Equip(arg);
                }
            });
            break;
        case kActSalvage:
            RpgGame::GetInstance().Run([](Engine& eng) { eng.SalvageAll(); });
            self->sel_ = -1;
            break;
        case kActZone: {
            bool ok = false;
            RpgGame::GetInstance().Run([&](Engine& eng) { ok = eng.Travel(static_cast<Zone>(arg)); });
            if (ok) {
                self->SetDrawer(false, self->tab_);
                return;
            }
            break;
        }
        case kActJob:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.SetJob(static_cast<Job>(arg)); });
            break;
        case kActCraft:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.Craft(arg); });
            if (arg >= 0 && arg < kInvSlots) {
                bool gone = false;
                RpgGame::GetInstance().Run([&](Engine& eng) { gone = eng.save().inv[arg].cat == kEmpty; });
                if (gone) self->sel_ = -1;  // a plan was built
            }
            break;
        case kActPromote:
            RpgGame::GetInstance().Run([](Engine& eng) { eng.Promote(); });
            break;
        case kActClaim:
            RpgGame::GetInstance().Run([](Engine& eng) { eng.ClaimChests(); });
            break;
        case kActTrain:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.SetTrainSlot(static_cast<LifeSkill>(arg)); });
            break;
        case kActCook:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.Cook(arg); });
            break;
        case kActSpot:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.PlaceSafehouse(arg, eng.NextSafehousePiece(arg)); });
            break;
        case kActRest:
            RpgGame::GetInstance().Run([](Engine& eng) { eng.Rest(); });
            break;
        default:
            break;
    }
    self->dirty_ = true;
}

// ================================================================= drawer

lv_obj_t* RpgPage::DrawerRow(const char* text, uint32_t color, uint8_t action, int arg, bool enabled) {
    lv_obj_t* row = lv_button_create(drawer_list_);
    FastRow(row);
    lv_obj_set_size(row, art::kLaneW - 16, 28);
    lv_obj_set_style_radius(row, 3, 0);
    lv_obj_set_style_bg_color(row, lv_color_hex(kBg), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    const uint32_t c = enabled ? color : kDim;
    lv_obj_set_style_border_color(row, lv_color_hex(c), 0);
    lv_obj_set_style_border_color(row, lv_color_hex(kText), LV_STATE_PRESSED);
    lv_obj_set_style_pad_hor(row, 6, 0);
    lv_obj_t* l = lv_label_create(row);
    lv_label_set_text(l, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(l, art::kLaneW - 32);
    lv_obj_set_style_text_color(l, lv_color_hex(c), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(kText), LV_STATE_PRESSED);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_user_data(row, reinterpret_cast<void*>(Pack(action, arg)));
    lv_obj_add_event_cb(row, OnDrawer, LV_EVENT_CLICKED, this);
    return row;
}

void RpgPage::RebuildDrawer() {
    lv_obj_clean(drawer_);
    lv_obj_remove_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
    static constexpr const char* kTabNames[kTabs] = {"GEAR", "ZONE", "JOB", "SKILL", "HOME"};
    int chests = 0;
    bool promote = false;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        chests = eng.chests_ready_count();
        promote = eng.CanPromote();
    });
    for (int t = 0; t < kTabs; t++) {
        const bool on = static_cast<int>(tab_) == t;
        lv_obj_t* b = MakeButton(drawer_, 4 + t * (kTabW + 2), 2, kTabW, 30, kTabNames[t], on ? kYellow : kDim);
        if (on) lv_obj_set_style_bg_color(b, lv_color_hex(0x1A2238), 0);
        lv_obj_set_user_data(b, reinterpret_cast<void*>(Pack(kActTab, t)));
        lv_obj_add_event_cb(b, OnDrawer, LV_EVENT_CLICKED, this);
        // Something to do there: a small dot (SKILL: chests, JOB: promotion).
        if ((t == static_cast<int>(Tab::kSkill) && chests > 0) || (t == static_cast<int>(Tab::kJob) && promote)) {
            lv_obj_t* dot = lv_obj_create(b);
            Plain(dot, kYellow);
            lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(dot, 6, 6);
            lv_obj_set_style_radius(dot, 3, 0);
            lv_obj_align(dot, LV_ALIGN_TOP_RIGHT, -3, 3);
        }
    }
    lv_obj_t* close = MakeButton(drawer_, art::kLaneW - 50, 2, 46, 30, "X", kRed);
    lv_obj_set_user_data(close, reinterpret_cast<void*>(Pack(kActClose, 0)));
    lv_obj_add_event_cb(close, OnDrawer, LV_EVENT_CLICKED, this);

    drawer_list_ = lv_obj_create(drawer_);
    Plain(drawer_list_, kPanel);
    lv_obj_set_pos(drawer_list_, 4, kDrawerListY);
    lv_obj_set_size(drawer_list_, art::kLaneW - 8, tab_ == Tab::kGear ? kDrawerListH : art::kLaneH - kDrawerListY - 2);
    lv_obj_add_flag(drawer_list_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(drawer_list_, LV_DIR_VER);
    lv_obj_remove_flag(drawer_list_, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_flex_flow(drawer_list_, tab_ == Tab::kGear ? LV_FLEX_FLOW_ROW_WRAP : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(drawer_list_, 2, 0);
    lv_obj_set_style_pad_column(drawer_list_, 2, 0);
    switch (tab_) {
        case Tab::kGear: BuildGear(); break;
        case Tab::kZone: BuildZone(); break;
        case Tab::kJob: BuildJob(); break;
        case Tab::kSkill: BuildSkill(); break;
        case Tab::kHome: BuildHome(); break;
    }
}

void RpgPage::BuildGear() {
    SaveData s;
    RpgGame::GetInstance().Run([&](Engine& eng) { s = eng.save(); });
    int count = 0;
    // Rarity descending, then slot order (the bag itself stays unsorted).
    for (int r = kRarities - 1; r >= 0; r--) {
        for (int i = 0; i < kInvSlots; i++) {
            const Item& it = s.inv[i];
            if (it.cat == kEmpty || it.rarity != r) continue;
            count++;
            lv_obj_t* tile = lv_button_create(drawer_list_);
            FastRow(tile);
            lv_obj_set_size(tile, kTileW, kTileH);
            lv_obj_set_style_radius(tile, 3, 0);
            lv_obj_set_style_bg_color(tile, lv_color_hex(kPanel), 0);
            lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
            const bool equipped = s.weapon == i || s.cyber == i;
            lv_obj_set_style_border_width(tile, sel_ == i ? 2 : 1, 0);
            lv_obj_set_style_border_color(tile, lv_color_hex(sel_ == i ? kText : kRarityColor[r]), 0);
            lv_obj_t* img = lv_image_create(tile);
            lv_image_set_src(img, IconFor(it.cat, it.kind));
            lv_obj_align(img, LV_ALIGN_TOP_MID, 0, 2);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t* strip = lv_obj_create(tile);  // rarity beam
            Plain(strip, equipped ? kYellow : kRarityColor[r]);
            lv_obj_remove_flag(strip, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(strip, equipped ? 30 : 20, 3);
            lv_obj_align(strip, LV_ALIGN_BOTTOM_MID, 0, -4);
            lv_obj_set_user_data(tile, reinterpret_cast<void*>(Pack(kActSel, i)));
            lv_obj_add_event_cb(tile, OnDrawer, LV_EVENT_CLICKED, this);
        }
    }
    if (count == 0) {
        lv_obj_t* l = lv_label_create(drawer_list_);
        lv_label_set_text(l, "Bag empty: patrol a zone for loot.");
        lv_obj_set_style_text_color(l, lv_color_hex(kDim), 0);
    }
    // Bottom bar: the selected item + its action, SALVAGE ALL.
    char text[64];
    if (sel_ >= 0 && sel_ < kInvSlots && s.inv[sel_].cat != kEmpty) {
        char name[40];
        ItemName(s.inv[sel_], name, sizeof(name));
        const Item& it = s.inv[sel_];
        const bool snack = it.cat == static_cast<uint8_t>(LootCat::kDataSnack);
        const bool gear = it.cat == static_cast<uint8_t>(LootCat::kWeapon) ||
                          it.cat == static_cast<uint8_t>(LootCat::kCyberware);
        const bool on = s.weapon == sel_ || s.cyber == sel_;
        snprintf(text, sizeof(text), "%s  %s", snack ? "GIVE ANYA" : on ? "UNEQUIP" : gear ? "EQUIP" : "KEEP", name);
        lv_obj_t* go = MakeButton(drawer_, 4, kDrawerBarY, 188, 30, text, gear || snack ? kCyan : kDim);
        lv_label_set_long_mode(lv_obj_get_child(go, 0), LV_LABEL_LONG_CLIP);
        lv_obj_set_width(lv_obj_get_child(go, 0), 176);
        if (gear || snack) {
            lv_obj_set_user_data(go, reinterpret_cast<void*>(Pack(kActGo, sel_)));
            lv_obj_add_event_cb(go, OnDrawer, LV_EVENT_CLICKED, this);
        }
        // Crafting / Tech-Modding: +1 power (scrap / chips) or build a plan.
        int cost = -1;
        bool chips = false;
        RpgGame::GetInstance().Run([&](Engine& eng) { cost = eng.CraftCost(sel_, &chips); });
        const bool plan = it.cat == static_cast<uint8_t>(LootCat::kBlueprint);
        if (cost >= 0) {
            snprintf(text, sizeof(text), "%s %d%s", plan ? "BUILD" : "+1", cost, chips ? "C" : "S");
        } else {
            snprintf(text, sizeof(text), "%s", plan ? "BUILT" : gear ? "MAXED" : "-");
        }
        lv_obj_t* craft = MakeButton(drawer_, 194, kDrawerBarY, 92, 30, text, cost >= 0 ? kGreen : kDim);
        if (cost >= 0) {
            lv_obj_set_user_data(craft, reinterpret_cast<void*>(Pack(kActCraft, sel_)));
            lv_obj_add_event_cb(craft, OnDrawer, LV_EVENT_CLICKED, this);
        }
    } else {
        snprintf(text, sizeof(text), "%d/%d  SCRAP %u  CHIP %u  PITY %d", count, kInvSlots, static_cast<unsigned>(s.scrap),
                 static_cast<unsigned>(s.chips), kRelicPity - s.pity);
        lv_obj_t* l = lv_label_create(drawer_);
        lv_label_set_text(l, text);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l, 276);
        lv_obj_set_style_text_color(l, lv_color_hex(kDim), 0);
        lv_obj_set_pos(l, 8, kDrawerBarY + 6);
    }
    lv_obj_t* salvage = MakeButton(drawer_, 288, kDrawerBarY, art::kLaneW - 292, 30, "SALVAGE ALL", kAmber);
    lv_obj_set_user_data(salvage, reinterpret_cast<void*>(Pack(kActSalvage, 0)));
    lv_obj_add_event_cb(salvage, OnDrawer, LV_EVENT_CLICKED, this);
}

void RpgPage::BuildZone() {
    char text[80], why[48];
    for (int z = 0; z < kZones; z++) {
        bool open = false, here = false;
        RpgGame::GetInstance().Run([&](Engine& eng) {
            open = eng.ZoneOpen(static_cast<Zone>(z));
            here = eng.zone() == static_cast<Zone>(z);
            eng.LockReason(static_cast<Zone>(z), why, sizeof(why));
        });
        const ZoneInfo& zi = kZoneTable[z];
        if (z == 0) {
            snprintf(text, sizeof(text), "%s%s  (hub)", here ? "> " : "", zi.name);
        } else if (open) {
            snprintf(text, sizeof(text), "%s%s  Lv %d-%d", here ? "> " : "", zi.name, zi.min_level, zi.max_level);
        } else {
            snprintf(text, sizeof(text), "LOCKED %s  (%s)", zi.name, why);
        }
        // Locked rows stay tappable: Travel() explains why in the lane log.
        DrawerRow(text, here ? kYellow : open ? kCyan : kDim, kActZone, z, open);
    }
}

void RpgPage::BuildJob() {
    int job = 0, tier = 0, level = 1, prestige = 0;
    bool combat = false, can = false;
    char why[32] = "";
    int tiers[kJobs] = {};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        job = static_cast<int>(eng.job());
        tier = eng.tier();
        level = eng.level();
        combat = eng.in_combat();
        can = eng.CanPromote(why, sizeof(why));
        prestige = eng.prestige_atk();
        for (int j = 0; j < kJobs; j++) tiers[j] = eng.tier_of(static_cast<Job>(j));
    });
    char text[96];
    const JobInfo& cur = kJobTable[job];
    // Promotion row first (also reached from Fixer Mama-V).
    if (tier + 1 < kTiers) {
        if (can) {
            snprintf(text, sizeof(text), "PROMOTE -> %s  (+%d HP +%d ATK, skills %s)", cur.tiers[tier + 1],
                     kTierHp[tier + 1] - kTierHp[tier], kTierAtk[tier + 1] - kTierAtk[tier], kTierSkillSuffix[tier + 1]);
        } else {
            snprintf(text, sizeof(text), "NEXT %s at Lv %d  (%s)", cur.tiers[tier + 1], kTierLevel[tier + 1],
                     why[0] ? why : "not yet");
        }
        DrawerRow(text, can ? kYellow : kDim, kActPromote, 0, can);
    } else {
        snprintf(text, sizeof(text), "%s: top tier  (trophy prestige +%d ATK)", cur.tiers[tier], prestige);
        DrawerRow(text, kGreen, 0, 0, false);
    }
    for (int j = 0; j < kJobs; j++) {
        const JobInfo& ji = kJobTable[j];
        snprintf(text, sizeof(text), "%sT%d %s  %s%s / %s%s", j == job ? "> " : "", tiers[j] + 1, ji.tiers[tiers[j]],
                 ji.skill[0].name, kTierSkillSuffix[tiers[j]], ji.skill[1].name, kTierSkillSuffix[tiers[j]]);
        DrawerRow(text, j == job ? kYellow : kCyan, kActJob, j, !combat);
    }
    (void)level;
}

void RpgPage::BuildSkill() {
    SaveData s;
    int chests = 0, lv[kLifeSkills] = {}, cook_ok[kRecipes] = {}, dash_trim = 0;
    uint8_t ready = 0;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        s = eng.save();
        chests = eng.chests_ready_count();
        ready = eng.chests_ready();
        for (int k = 0; k < kLifeSkills; k++) lv[k] = eng.life_level(static_cast<LifeSkill>(k));
        for (int r = 0; r < kRecipes; r++) cook_ok[r] = eng.CanCook(r) ? 1 : 0;
        dash_trim = kDashCooldownMs - eng.dash_cooldown_max();
    });
    char text[96];
    // Daily step chests (1k / 3k / 5k): claim row, or today's progress.
    if (chests > 0) {
        snprintf(text, sizeof(text), "CLAIM %d STEP CHEST%s  (%lu steps today)", chests, chests == 1 ? "" : "S",
                 static_cast<unsigned long>(s.last_rpg_steps));
    } else {
        char marks[3][16];
        for (int i = 0; i < kChests; i++) {
            const bool got = (s.chest_bits >> i) & 1;
            snprintf(marks[i], sizeof(marks[i]), "%dk%s", static_cast<int>(kChestSteps[i] / 1000),
                     got ? "+" : ((ready >> i) & 1) ? "!" : "-");
        }
        snprintf(text, sizeof(text), "CHESTS %s %s %s  (%lu steps today)", marks[0], marks[1], marks[2],
                 static_cast<unsigned long>(s.last_rpg_steps));
    }
    DrawerRow(text, chests > 0 ? kYellow : kDim, kActClaim, 0, chests > 0);
    snprintf(text, sizeof(text), "HERBS %u  CHIPS %u  SCRAP %u", static_cast<unsigned>(s.herbs),
             static_cast<unsigned>(s.chips), static_cast<unsigned>(s.scrap));
    DrawerRow(text, kGreen, 0, 0, false);
    // Life skills: tap one to make the pedometer train it (Athletics always trains).
    for (int k = 0; k < kLifeSkills; k++) {
        const bool train = k == s.train_slot;
        if (k == static_cast<int>(LifeSkill::kAthletics)) {
            snprintf(text, sizeof(text), "%s Lv %d  (steps: max HP, DASH -%d ms)", kLifeSkillNames[k], lv[k], dash_trim);
        } else {
            snprintf(text, sizeof(text), "%s%s Lv %d%s", train ? "> " : "", kLifeSkillNames[k], lv[k],
                     train ? "  [STEP TRAINING]" : "");
        }
        DrawerRow(text, train ? kYellow : kCyan, k == 0 ? 0 : kActTrain, k, k != 0);
    }
    // Cooking (Neon Alley): halal dishes straight into TAMA FEED.
    for (int r = 0; r < kRecipes; r++) {
        const Recipe& rc = kRecipeTable[r];
        const char* name = rc.snack ? tama::SnackInfo(rc.id).name : tama::MealInfo(rc.id).name;
        snprintf(text, sizeof(text), "COOK %s  %dH %dS  Cook Lv %d", name, rc.herbs, rc.scrap, rc.min_level);
        DrawerRow(text, cook_ok[r] ? kMagenta : kDim, kActCook, r, true);  // refusals explain in the log
    }
}

void RpgPage::BuildHome() {
    int8_t spot[kSafeSpots] = {kNoPiece, kNoPiece, kNoPiece};
    uint16_t avail = 0;
    int rest = 0, pieces = 0;
    bool hub = false;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        for (int i = 0; i < kSafeSpots; i++) spot[i] = eng.save().safehouse[i];
        avail = eng.furniture_available();
        rest = eng.rest_buff_ms();
        pieces = eng.safehouse_pieces();
        hub = eng.zone() == Zone::kNeonAlley && !eng.in_combat();
    });
    char text[96];
    int owned = 0;
    for (int p = 0; p < tama::kFurniture; p++) owned += (avail >> p) & 1;
    snprintf(text, sizeof(text), "SAFEHOUSE  %d FURN pieces (TAMA HOME + built plans)", owned);
    DrawerRow(text, kGreen, 0, 0, false);
    for (int i = 0; i < kSafeSpots; i++) {
        const int p = spot[i];
        snprintf(text, sizeof(text), "%s: %s  (tap: next)", kSafeSpotNames[i], p < 0 ? "empty" : tama::FurnName(p));
        lv_obj_t* row = DrawerRow(text, p < 0 ? kDim : kCyan, kActSpot, i, owned > 0);
        if (p >= 0) {  // the piece's own colour as a swatch
            lv_obj_t* sw = lv_obj_create(row);
            Plain(sw, tama::kFurnTable[p].color);
            lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(sw, 10, 10);
            lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
        }
    }
    if (rest > 0) {
        snprintf(text, sizeof(text), "RESTED  %d s left", rest / 1000);
    } else {
        snprintf(text, sizeof(text), "REST  HP full, +%d ATK for 3 min%s", kRestAtkPerPiece * pieces + 1,
                 hub ? "" : "  (Neon Alley)");
    }
    DrawerRow(text, hub && rest == 0 ? kYellow : kDim, kActRest, 0, hub);
}

// ================================================================= tick

void RpgPage::OnShown() { last_us_ = 0; }

void RpgPage::UpdateHud() {
    int hp = 0, max = 1, lv = 1, zone = 0, job = 0, buff = 0;
    uint32_t exp = 0;
    int cd[3] = {0, 0, 0}, cdmax[3] = {1, 1, kDashCooldownMs}, chests = 0, tier = 0;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        hp = eng.hp();
        max = std::max(1, eng.max_hp());
        lv = eng.level();
        exp = eng.save().exp;
        zone = static_cast<int>(eng.zone());
        job = static_cast<int>(eng.job());
        buff = eng.care_buff() ? 1 : 0;
        for (int i = 0; i < 2; i++) {
            cd[i] = eng.skill_cooldown(i);
            cdmax[i] = std::max(1, eng.skill_cooldown_max(i));
        }
        cd[2] = eng.dash_cooldown();
        cdmax[2] = std::max(1, eng.dash_cooldown_max());
        chests = eng.chests_ready_count();
        tier = eng.tier();
    });
    char buf[48];
    if (zone != hud_zone_) {
        hud_zone_ = zone;
        lv_label_set_text(zone_label_, kZoneTable[zone].name);
    }
    if (hp != hud_hp_ || max != hud_max_) {
        hud_hp_ = hp;
        hud_max_ = max;
        lv_obj_set_width(hp_fill_, std::clamp(hp * kBarW / max, 0, kBarW));
        lv_obj_set_style_bg_color(hp_fill_, lv_color_hex(hp * 4 <= max ? kAmber : kRed), 0);
        snprintf(buf, sizeof(buf), "%d", hp);
        lv_label_set_text(hp_label_, buf);
    }
    const int exp_px = static_cast<int>(std::min<uint32_t>(kBarW, exp * kBarW / std::max<uint32_t>(1, ExpToNext(lv))));
    if (lv != hud_lv_ || exp_px != hud_exp_) {
        hud_lv_ = lv;
        hud_exp_ = exp_px;
        lv_obj_set_width(exp_fill_, exp_px);
        snprintf(buf, sizeof(buf), "Lv%d", lv);
        lv_label_set_text(lv_label_, buf);
    }
    if (buff != hud_buff_) {
        hud_buff_ = buff;
        if (buff) {
            lv_obj_remove_flag(buff_dot_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(buff_dot_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (job * 4 + tier != hud_job_) {
        hud_job_ = job * 4 + tier;
        for (int i = 0; i < 2; i++) {
            // Short skill names fit 100 px; the first word + the tier mark.
            char name[16];
            snprintf(name, sizeof(name), "%s", kJobTable[job].skill[i].name);
            if (char* sp = strchr(name, ' ')) *sp = 0;
            char shown[20];
            snprintf(shown, sizeof(shown), "%s%s", name, kTierSkillSuffix[tier]);
            lv_label_set_text(btn_label_[1 + i], shown);
        }
    }
    if (chests != hud_chests_) {
        hud_chests_ = chests;
        if (chests > 0) {
            snprintf(buf, sizeof(buf), "%d", chests);
            lv_label_set_text(chest_count_, buf);
            lv_obj_remove_flag(chest_badge_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(chest_badge_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (wallet_ != hud_wallet_) {
        hud_wallet_ = wallet_;
        snprintf(buf, sizeof(buf), yen_ ? "\xC2\xA5%lu" : "%lu CR", static_cast<unsigned long>(wallet_));
        lv_label_set_text(wallet_label_, buf);
    }
    for (int i = 0; i < 3; i++) {
        const int w = cd[i] > 0 ? (kBtnW - 12) * cd[i] / cdmax[i] : 0;
        if (w != hud_cd_[i]) {
            hud_cd_[i] = w;
            lv_obj_set_width(cd_fill_[i], w);
        }
    }
}

void RpgPage::Tick() {
    if (frame_ == nullptr || !RpgGame::GetInstance().loaded()) return;
    if (!RpgCache::GetInstance().ready()) {
        // PR #46 (asset_state.h): the SD art is still loading. Hold a dark
        // lane rather than draw the procedural art and swap it a moment later.
        if (!loading_drawn_) {
            loading_drawn_ = true;
            const size_t px = static_cast<size_t>(art::kLaneW) * art::kLaneH;
            for (size_t i = 0; i < px; i++) frame_[i] = 0x0841;
            render::DrawText(frame_, art::kLaneW, art::kLaneH, art::kLaneW / 2 - 21, art::kLaneH / 2 - 3,
                             "LOADING", 0x07FF, 1);
            lv_obj_invalidate(lane_);
        }
        return;
    }
    tick_++;
    if (!cache_applied_ && RpgCache::GetInstance().ready()) {
        cache_applied_ = true;
        ApplyCacheArt();
    }
    const int64_t now = esp_timer_get_time();
    int ms = last_us_ == 0 ? static_cast<int>(kTickMs) : static_cast<int>((now - last_us_) / 1000);
    last_us_ = now;
    ms = std::clamp(ms, 0, 120);  // a long gap (tab hidden, lock) never fast-forwards a fight
    if (dirty_ && drawer_open_) {
        dirty_ = false;
        RebuildDrawer();
    }
    UiRequest req = UiRequest::kNone;
    int zone = 0, job = 0, tier = 0, wpn = -1, rar = 0;
    int8_t safe[3] = {kNoPiece, kNoPiece, kNoPiece};
    uint32_t accent = 0;
    uint32_t seq = 0;
    char msg[64] = {};
    bool walking = false;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        if (!drawer_open_) {
            if (held_dir_ != 0 && !eng.walking()) eng.Walk(held_dir_);
            eng.Update(static_cast<uint32_t>(ms));
        }
        Event ev;
        while (eng.TakeEvent(ev)) {
            fx_.OnEvent(ev, eng);
            if (!sfx_) continue;
            switch (ev.type) {
                case EventType::kHit: sfx_(Sfx::kHit); break;
                case EventType::kCrit: sfx_(Sfx::kCrit); break;
                case EventType::kHurt: sfx_(Sfx::kHurt); break;
                case EventType::kDodge: sfx_(Sfx::kDodge); break;
                case EventType::kCounter: sfx_(Sfx::kCounter); break;
                case EventType::kLoot: sfx_(Sfx::kLoot); break;
                case EventType::kLevelUp: sfx_(Sfx::kLevel); break;
                case EventType::kDefeat: sfx_(Sfx::kDefeat); break;
                case EventType::kWorld: sfx_(Sfx::kWorld); break;
                case EventType::kChest: sfx_(Sfx::kChest); break;
                case EventType::kPromote: sfx_(Sfx::kPromote); break;
                default: break;
            }
        }
        req = eng.TakeUiRequest();
        zone = static_cast<int>(eng.zone());
        job = static_cast<int>(eng.job());
        tier = eng.tier();
        wpn = eng.weapon_kind();
        rar = eng.weapon_rarity();
        const uint16_t avail = eng.furniture_available();
        for (int i = 0; i < 3; i++) {
            const int p = eng.save().safehouse[i];
            safe[i] = static_cast<int8_t>(p >= 0 && ((avail >> p) & 1) ? p : kNoPiece);
        }
        accent = eng.safehouse_accent();
        combat_ = eng.in_combat() && !drawer_open_;  // PR #49: wake word park (GAME)
        walking = eng.walking();
        seq = eng.message_seq();
        if (seq != msg_seq_) snprintf(msg, sizeof(msg), "%s", eng.message());
    });
    if (req != UiRequest::kNone && !drawer_open_) {
        SetDrawer(true, req == UiRequest::kZone    ? Tab::kZone
                        : req == UiRequest::kJob   ? Tab::kJob
                        : req == UiRequest::kHome  ? Tab::kHome
                        : req == UiRequest::kSkill ? Tab::kSkill
                                                   : Tab::kGear);
    }
    accent_ = accent;
    if (zone != art_zone_) {
        art_zone_ = zone;
        render::RebuildZone(pool_, static_cast<Zone>(zone), assets_);
        if (RpgCache::GetInstance().ready() && RpgCache::GetInstance().map(zone).ok()) {
            assets_.mid = FromCache(RpgCache::GetInstance().map(zone), 0, RpgCache::GetInstance().map(zone).w);
        }
    }
    if (job != art_job_ || tier != art_tier_ || wpn != art_wpn_ || rar != art_rar_) {
        art_job_ = job;
        art_tier_ = tier;
        art_wpn_ = wpn;
        art_rar_ = rar;
        render::RebuildHero(pool_, static_cast<Job>(job), tier, wpn, rar, assets_);
        ApplyHeroArt(job);
    }
    if (memcmp(safe, art_safe_, sizeof(safe)) != 0) {
        memcpy(art_safe_, safe, sizeof(safe));
        render::RebuildSafehouse(pool_, safe, assets_);
    }
    if (seq != msg_seq_) {
        msg_seq_ = seq;
        if (msg[0] != 0) {
            lv_label_set_text(msg_, msg);
            lv_obj_remove_flag(msg_, LV_OBJ_FLAG_HIDDEN);
            msg_until_us_ = now + 2500 * 1000;
        }
    }
    if (msg_until_us_ != 0 && now > msg_until_us_) {
        msg_until_us_ = 0;
        lv_obj_add_flag(msg_, LV_OBJ_FLAG_HIDDEN);
    }
    fx_.Tick(drawer_open_ ? 0 : ms);
    UpdateHud();
    // PR #54: idle lane (nothing moving, wake word listening, no scene touch
    // for 5 s) composed every 12th tick (~2 fps); the engine above still
    // stepped. PR #55: the reason it is off is kept for `UI frame`.
    idle_block_ = framepolicy::IdleBlockOf(wake_ok_, false, since_touch_ms_, combat_,
                                           walking || held_dir_ != 0 || fx_.Busy(), drawer_open_);
    if (drawer_open_) return;  // the drawer covers the lane: no need to compose
    if (!compose_.Due(idle_redraw())) return;
    RpgGame::GetInstance().Run([&](Engine& eng) { render::ComposeLane(frame_, eng, assets_, fx_, tick_); });
    // PR #48: FULL render redraws the whole screen per invalidation; skip a
    // lane frame identical to the last one.
    if (lane_gate_.Changed(audioguard::HashFrame(frame_, static_cast<size_t>(art::kLaneW) * art::kLaneH), false)) {
        lv_obj_invalidate(lane_);
    }
}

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
#include "rpg_index.h"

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
constexpr int kTabW = 80;  // 4 tabs + the 46 px X fit the 430 px lane
static_assert(4 + 4 * (kTabW + 2) <= art::kLaneW - 50, "drawer tabs clear the close button");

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
        ESP_LOGE(TAG, "No PSRAM for the RPG view");
        lv_obj_t* l = lv_label_create(page_);
        lv_label_set_text(l, "[ RPG ] needs PSRAM");
        lv_obj_center(l);
        return;
    }
    render::BuildProcedural(pool_, v2::kHubIndex, assets_);
    art_zone_ = v2::kHubIndex;
    art_cls_ = 0;
    art_tier_ = 0;
    art_wpn_ = kNoItem;
    fx_.Clear();
    BuildIcons();

    // View: one RGB565 image, the whole strip is a touch target.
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
    lv_obj_set_pos(msg_, 8, 14);
    lv_obj_remove_flag(msg_, LV_OBJ_FLAG_CLICKABLE);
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
    // Something to do in the drawer (AP to spend, advancement ready): a dot
    // inside MENU (the hitbox stays the button's).
    ap_badge_ = lv_obj_create(menu);
    Plain(ap_badge_, kYellow);
    lv_obj_remove_flag(ap_badge_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(ap_badge_, 10, 10);
    lv_obj_set_style_radius(ap_badge_, 5, 0);
    lv_obj_align(ap_badge_, LV_ALIGN_TOP_RIGHT, -3, 3);
    lv_obj_add_flag(ap_badge_, LV_OBJ_FLAG_HIDDEN);

    // 4 thumb buttons, 2 x 2, 2 px apart: never overlapping hitboxes.
    static constexpr const char* kNames[4] = {"ATK", "JUMP", "SKILL", "EVADE"};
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

    // Drawer (covers the view while open).
    drawer_ = lv_obj_create(page_);
    Plain(drawer_, kPanel);
    lv_obj_set_pos(drawer_, 0, 0);
    lv_obj_set_size(drawer_, art::kLaneW, art::kLaneH);
    lv_obj_set_style_border_width(drawer_, 1, 0);
    lv_obj_set_style_border_color(drawer_, lv_color_hex(kMagenta), 0);
    lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
}

// Drawer icons (procedural, on the panel colour): 4 weapon classes, HP / MP items.
void RpgPage::BuildIcons() {
    static constexpr int kWeaponArt[v2::kWeaponClasses] = {2, 1, 3, 6};
    uint16_t* tmp = static_cast<uint16_t*>(heap_caps_malloc(kIconPx * 2, MALLOC_CAP_SPIRAM));
    if (tmp == nullptr) return;
    for (int s = 0; s < kIconSlots; s++) {
        if (s < v2::kWeaponClasses) {
            art::DrawWeapon(tmp, kWeaponArt[s]);
        } else {
            art::DrawLootIcon(tmp, static_cast<int>(art::LootCat::kDataSnack), s - v2::kWeaponClasses);
        }
        Composite(icons_ + s * kIconPx, tmp, kIconPx);
        InitDsc(icon_dsc_[s], icons_ + s * kIconPx, art::kWeaponIcon, art::kWeaponIcon);
    }
    heap_caps_free(tmp);
}

const lv_image_dsc_t* RpgPage::IconFor(uint16_t key) const {
    const v2::ItemId id = v2::ItemFromKey(key);
    if (v2::IsWeapon(id.cls)) return &icon_dsc_[static_cast<int>(id.cls)];
    return &icon_dsc_[v2::kWeaponClasses + (RestoresMp(id.num) ? 1 : 0)];
}

// SD art from RpgCache for this frame (caller holds RpgCache::Hold()).
// Rule 35: a sprite still loading keeps the one already shown (held in
// assets_), a missing one falls back to procedural art.
void RpgPage::FillSdArt(const Engine& eng) {
    // Audit fix (no dangling pointers): every SD image is fetched again here,
    // right before ComposeLane and under the same RpgCache::Hold(). Nothing
    // keeps a pixel pointer from an earlier compose; only the PATH of the
    // image drawn last is kept (held_*), and SpriteHeld draws it while the
    // new one loads only if it is still resident (rpg::cache::SlotTable::
    // Resolve). Mob / NPC holds are dropped on a zone change: another
    // region's art never stands in for this one's.
    auto& c = RpgCache::GetInstance();
    auto take = [](const RpgCache::Image& i) {
        render::Img r;
        if (!i.ok()) return r;
        r.px = i.px;
        r.w = i.w;
        r.h = i.h;
        r.stride = i.w;
        r.faces_left = i.faces_left;
        return r;
    };
    char path[v2::kPathMax];
    RpgCache::Image img;
    if (eng.zone() != held_zone_) {
        held_zone_ = eng.zone();
        for (auto& h : held_mob_) h[0] = 0;
        for (auto& h : held_npc_) h[0] = 0;
    }
    // Hero: the first candidate that isn't missing (Novice fallbacks in order).
    bool hero_found = false;
    for (int n = 0; index::HeroCandidate(eng.cls(), eng.tier(), n, path, sizeof(path)); n++) {
        if (c.Sprite(path, true, nullptr) != assets::LoadState::kMissing) {
            hero_found = true;
            break;
        }
    }
    if (!hero_found) held_hero_[0] = 0;
    assets_.sd_hero = hero_found && c.SpriteHeld(path, true, held_hero_, sizeof(held_hero_), &img) ? take(img)
                                                                                                    : render::Img{};
    // Weapon icon (only drawn with an SD hero; the procedural hero holds its own).
    const uint16_t w = eng.save().weapon;
    if (w == kNoItem || !v2::ItemPath(v2::ItemFromKey(w), path, sizeof(path))) {
        held_weapon_[0] = 0;
        assets_.sd_weapon = render::Img{};
    } else {
        assets_.sd_weapon =
            c.SpriteHeld(path, true, held_weapon_, sizeof(held_weapon_), &img) ? take(img) : render::Img{};
    }
    const int region = eng.zone_def().region_id;
    for (int k = 0; k < kMobsPerRegion; k++) {
        if (region < 1 || !index::MobSpritePath(region, k + 1, path, sizeof(path))) {
            held_mob_[k][0] = 0;
            assets_.sd_mob[k] = render::Img{};
            continue;
        }
        assets_.sd_mob[k] =
            c.SpriteHeld(path, false, held_mob_[k], sizeof(held_mob_[k]), &img) ? take(img) : render::Img{};
    }
    for (int r = 0; r < kNpcRoles; r++) {
        bool here = false;
        for (int i = 0; i < kMaxNpcSpots; i++) here = here || (eng.npc(i).active && eng.npc(i).role == r);
        if (!here || !index::NpcSpritePath(r, path, sizeof(path))) {
            held_npc_[r][0] = 0;
            assets_.sd_npc[r] = render::Img{};
            continue;
        }
        assets_.sd_npc[r] =
            c.SpriteHeld(path, false, held_npc_[r], sizeof(held_npc_[r]), &img) ? take(img) : render::Img{};
    }
    const assets::LoadState ms = c.Map(eng.zone(), &img);
    assets_.sd_map = ms == assets::LoadState::kReady ? take(img) : render::Img{};
}

// ================================================================= input

void RpgPage::ApplyHold() {
    uint8_t bits = 0;
    if (held_dir_ < 0) bits |= kHoldLeft;
    if (held_dir_ > 0) bits |= kHoldRight;
    if (held_vert_ < 0) bits |= kHoldUp;
    if (held_vert_ > 0) bits |= kHoldDown;
    RpgGame::GetInstance().Run([&](Engine& eng) { eng.SetHold(bits); });
}

void RpgPage::OnLaneEvent(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        self->held_dir_ = 0;
        self->held_vert_ = 0;
        self->ApplyHold();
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
    const int x = p.x - a.x1, y = p.y - a.y1;
    if (x < kEdgeTap) {
        self->held_dir_ = -1;
    } else if (x >= art::kLaneW - kEdgeTap) {
        self->held_dir_ = 1;
    } else if (y < art::kLaneH / 2) {
        self->held_vert_ = -1;  // up: climb, talk, take a portal
        RpgGame::GetInstance().Run([](Engine& eng) { eng.PressButton(Press::kInteract); });
    } else {
        self->held_vert_ = 1;   // down: climb down, DOWN + JUMP drops through
    }
    self->ApplyHold();
}

void RpgPage::OnButton(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    const int i = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(e))));
    if (self->drawer_open_) return;
    self->scene_touch_ms_ = lv_tick_get();  // PR #55: ATK / JUMP / SKILL / EVADE count as scene touches
    static constexpr Press kPresses[4] = {Press::kAttack, Press::kJump, Press::kSkill, Press::kEvade};
    RpgGame::GetInstance().Run([&](Engine& eng) { eng.PressButton(kPresses[i & 3]); });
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
    held_vert_ = 0;
    ApplyHold();
    if (open) {
        dirty_ = true;  // built on the next Tick, never inside this click
    } else {
        lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
        last_us_ = 0;  // no catch-up for the paused time
        compose_.Kick();  // PR #55: the view shows again on the next tick, even idle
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
        case kActGo: {
            bool gone = false;
            RpgGame::GetInstance().Run([&](Engine& eng) {
                eng.Equip(arg);
                gone = arg < 0 || arg >= kInvSlots || eng.save().inv[arg].key == kNoItem;
            });
            if (gone) self->sel_ = -1;
            break;
        }
        case kActGive: {
            bool gone = false;
            RpgGame::GetInstance().Run([&](Engine& eng) {
                eng.GiveAnya(arg);
                gone = arg < 0 || arg >= kInvSlots || eng.save().inv[arg].key == kNoItem;
            });
            if (gone) self->sel_ = -1;
            break;
        }
        case kActUnequip:
            RpgGame::GetInstance().Run([](Engine& eng) { eng.Unequip(); });
            break;
        case kActSalvage:
            RpgGame::GetInstance().Run([](Engine& eng) { eng.SalvageAll(); });
            self->sel_ = -1;
            break;
        case kActZone: {
            bool ok = false;
            RpgGame::GetInstance().Run([&](Engine& eng) { ok = eng.Travel(arg); });
            if (ok) {
                self->SetDrawer(false, self->tab_);
                return;
            }
            break;
        }
        case kActAdvance:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.Advance(static_cast<PlayerClass>(arg)); });
            break;
        case kActStat:
            RpgGame::GetInstance().Run([&](Engine& eng) { eng.AddStat(static_cast<Stat>(arg)); });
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
    if (action != 0) {
        lv_obj_set_user_data(row, reinterpret_cast<void*>(Pack(action, arg)));
        lv_obj_add_event_cb(row, OnDrawer, LV_EVENT_CLICKED, this);
    }
    return row;
}

void RpgPage::RebuildDrawer() {
    lv_obj_clean(drawer_);
    lv_obj_remove_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
    static constexpr const char* kTabNames[kTabs] = {"GEAR", "ZONE", "JOB", "STATS"};
    bool advance = false;
    int ap = 0;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        for (int c = 1; c < kPlayerClasses && !advance; c++) {
            advance = eng.CanAdvance(static_cast<PlayerClass>(c)) == AdvanceWhy::kOk;
        }
        ap = eng.save().ap;
    });
    for (int t = 0; t < kTabs; t++) {
        const bool on = static_cast<int>(tab_) == t;
        lv_obj_t* b = MakeButton(drawer_, 4 + t * (kTabW + 2), 2, kTabW, 30, kTabNames[t], on ? kYellow : kDim);
        if (on) lv_obj_set_style_bg_color(b, lv_color_hex(0x1A2238), 0);
        lv_obj_set_user_data(b, reinterpret_cast<void*>(Pack(kActTab, t)));
        lv_obj_add_event_cb(b, OnDrawer, LV_EVENT_CLICKED, this);
        // Something to do there: a small dot (JOB: advancement, STATS: AP).
        if ((t == static_cast<int>(Tab::kJob) && advance) || (t == static_cast<int>(Tab::kStats) && ap > 0)) {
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
        case Tab::kStats: BuildStats(); break;
    }
}

void RpgPage::BuildGear() {
    SaveData s;
    EquipWhy why[kInvSlots] = {};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        s = eng.save();
        for (int i = 0; i < kInvSlots; i++) why[i] = eng.CanEquipSlot(i);
    });
    int count = 0;
    // Rarity descending, then slot order (the bag itself stays unsorted).
    char text[64];
    for (int r = v2::kRarities - 1; r >= 0; r--) {
        for (int i = 0; i < kInvSlots; i++) {
            const InvSlot& it = s.inv[i];
            if (it.key == kNoItem) continue;
            const v2::ItemId id = v2::ItemFromKey(it.key);
            if (static_cast<int>(v2::RarityOfNum(id.num)) != r) continue;
            count++;
            lv_obj_t* tile = lv_button_create(drawer_list_);
            FastRow(tile);
            lv_obj_set_size(tile, kTileW, kTileH);
            lv_obj_set_style_radius(tile, 3, 0);
            lv_obj_set_style_bg_color(tile, lv_color_hex(kPanel), 0);
            lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(tile, sel_ == i ? 2 : 1, 0);
            lv_obj_set_style_border_color(tile, lv_color_hex(sel_ == i ? kText : kRarityColor[r]), 0);
            lv_obj_t* img = lv_image_create(tile);
            lv_image_set_src(img, IconFor(it.key));
            lv_obj_align(img, LV_ALIGN_TOP_MID, 0, 2);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            if (!v2::IsWeapon(id.cls) && it.count > 1) {
                lv_obj_t* n = lv_label_create(tile);
                snprintf(text, sizeof(text), "%u", static_cast<unsigned>(it.count));
                lv_label_set_text(n, text);
                lv_obj_set_style_text_color(n, lv_color_hex(kText), 0);
                lv_obj_align(n, LV_ALIGN_BOTTOM_RIGHT, -2, 0);
                lv_obj_remove_flag(n, LV_OBJ_FLAG_CLICKABLE);
            }
            lv_obj_t* strip = lv_obj_create(tile);  // rarity beam (grey: this character can't use it)
            Plain(strip, why[i] == EquipWhy::kOk ? kRarityColor[r] : kDim);
            lv_obj_remove_flag(strip, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(strip, 20, 3);
            lv_obj_align(strip, LV_ALIGN_BOTTOM_MID, 0, -4);
            lv_obj_set_user_data(tile, reinterpret_cast<void*>(Pack(kActSel, i)));
            lv_obj_add_event_cb(tile, OnDrawer, LV_EVENT_CLICKED, this);
        }
    }
    if (count == 0) {
        lv_obj_t* l = lv_label_create(drawer_list_);
        lv_label_set_text(l, "Bag empty: hunt on a map for loot.");
        lv_obj_set_style_text_color(l, lv_color_hex(kDim), 0);
    }
    // Bottom bar: the selected item + its actions, or the hand + SALVAGE ALL.
    char name[40];
    if (sel_ >= 0 && sel_ < kInvSlots && s.inv[sel_].key != kNoItem) {
        const bool weapon = v2::IsWeapon(v2::ItemFromKey(s.inv[sel_].key).cls);
        const bool ok = why[sel_] == EquipWhy::kOk;
        ItemName(s.inv[sel_].key, name, sizeof(name));
        snprintf(text, sizeof(text), "%s  %s", weapon ? (ok ? "EQUIP" : "LOCKED") : "USE", name);
        lv_obj_t* go = MakeButton(drawer_, 4, kDrawerBarY, weapon ? 280 : 188, 30, text, ok ? kCyan : kDim);
        lv_label_set_long_mode(lv_obj_get_child(go, 0), LV_LABEL_LONG_CLIP);
        lv_obj_set_width(lv_obj_get_child(go, 0), weapon ? 268 : 176);
        // A locked weapon stays tappable: Equip() names the rule in the log.
        lv_obj_set_user_data(go, reinterpret_cast<void*>(Pack(kActGo, sel_)));
        lv_obj_add_event_cb(go, OnDrawer, LV_EVENT_CLICKED, this);
        if (!weapon) {
            lv_obj_t* give = MakeButton(drawer_, 194, kDrawerBarY, 92, 30, "GIVE ANYA", kMagenta);
            lv_obj_set_user_data(give, reinterpret_cast<void*>(Pack(kActGive, sel_)));
            lv_obj_add_event_cb(give, OnDrawer, LV_EVENT_CLICKED, this);
        }
    } else if (s.weapon != kNoItem) {
        ItemName(s.weapon, name, sizeof(name));
        snprintf(text, sizeof(text), "UNEQUIP  %s", name);
        lv_obj_t* un = MakeButton(drawer_, 4, kDrawerBarY, 280, 30, text, kYellow);
        lv_label_set_long_mode(lv_obj_get_child(un, 0), LV_LABEL_LONG_CLIP);
        lv_obj_set_width(lv_obj_get_child(un, 0), 268);
        lv_obj_set_user_data(un, reinterpret_cast<void*>(Pack(kActUnequip, 0)));
        lv_obj_add_event_cb(un, OnDrawer, LV_EVENT_CLICKED, this);
    } else {
        snprintf(text, sizeof(text), "%d/%d  SCRAP %u  (unarmed)", count, kInvSlots, static_cast<unsigned>(s.scrap));
        lv_obj_t* l = lv_label_create(drawer_);
        lv_label_set_text(l, text);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l, 276);
        lv_obj_set_style_text_color(l, lv_color_hex(kDim), 0);
        lv_obj_set_pos(l, 8, kDrawerBarY + 6);
    }
    lv_obj_t* salvage = MakeButton(drawer_, 288, kDrawerBarY, art::kLaneW - 292, 30, "SALVAGE", kAmber);
    lv_obj_set_user_data(salvage, reinterpret_cast<void*>(Pack(kActSalvage, 0)));
    lv_obj_add_event_cb(salvage, OnDrawer, LV_EVENT_CLICKED, this);
}

void RpgPage::BuildZone() {
    char text[80], why[48];
    int here = 0;
    bool open[v2::kZones] = {};
    char reasons[v2::kZones][24] = {};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        here = eng.zone();
        for (int z = 0; z < v2::kZones; z++) {
            open[z] = eng.CanTravel(z, why, sizeof(why));
            snprintf(reasons[z], sizeof(reasons[z]), "%.23s", why);
        }
    });
    for (int z = 0; z < v2::kZones; z++) {
        const v2::MapZoneDef& zd = v2::kZoneDefs[z];
        if (z == here) {
            snprintf(text, sizeof(text), "> %s  (you are here)", zd.name);
        } else if (zd.is_safe_zone) {
            snprintf(text, sizeof(text), "%s  (safe)%s%.23s", zd.name, open[z] ? "" : "  ", open[z] ? "" : reasons[z]);
        } else {
            snprintf(text, sizeof(text), "%s  Lv %d-%d%s%.23s", zd.name, zd.min_lvl, zd.max_lvl, open[z] ? "" : "  ",
                     open[z] ? "" : reasons[z]);
        }
        // Closed rows stay tappable: Travel() explains why in the log.
        DrawerRow(text, z == here ? kYellow : zd.is_safe_zone ? kGreen : kCyan, z == here ? 0 : kActZone, z, open[z]);
    }
}

void RpgPage::BuildJob() {
    int tier = 0, level = 1, cls = 0;
    AdvanceWhy why[kPlayerClasses] = {};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        tier = eng.tier();
        level = eng.level();
        cls = static_cast<int>(eng.cls());
        for (int c = 0; c < kPlayerClasses; c++) why[c] = eng.CanAdvance(static_cast<PlayerClass>(c));
    });
    char text[96];
    const ClassInfo& cur = kClassTable[cls];
    snprintf(text, sizeof(text), "%s  Lv %d  (tier %d/3, main stat %s)", cur.titles[tier], level, tier,
             kStatNames[static_cast<int>(cur.main)]);
    DrawerRow(text, kYellow, 0, 0, true);
    if (tier >= kJobTiers - 1) {
        DrawerRow("Top tier reached", kGreen, 0, 0, false);
        return;
    }
    if (tier == 0) {
        for (int c = 1; c < kPlayerClasses; c++) {
            const ClassInfo& ci = kClassTable[c];
            const bool ok = why[c] == AdvanceWhy::kOk;
            snprintf(text, sizeof(text), "ADVANCE -> %s (%s)%s%s", ci.titles[1], kStatNames[static_cast<int>(ci.main)],
                     ok ? "" : "  ", ok ? "" : AdvanceWhyText(why[c]));
            DrawerRow(text, ok ? kYellow : kDim, kActAdvance, c, ok);
        }
    } else {
        const bool ok = why[cls] == AdvanceWhy::kOk;
        snprintf(text, sizeof(text), "ADVANCE -> %s at Lv %d%s%s", cur.titles[tier + 1], kTierLevel[tier + 1],
                 ok ? "" : "  ", ok ? "" : AdvanceWhyText(why[cls]));
        DrawerRow(text, ok ? kYellow : kDim, kActAdvance, cls, ok);
    }
}

void RpgPage::BuildStats() {
    int base[kStats] = {}, total[kStats] = {}, ap = 0, hp = 0, mhp = 0, mp = 0, mmp = 0, atk = 0, crit = 0;
    bool safe = false;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        for (int i = 0; i < kStats; i++) {
            base[i] = eng.base_stat(static_cast<Stat>(i));
            total[i] = eng.stat(static_cast<Stat>(i));
        }
        ap = eng.save().ap;
        hp = eng.hp();
        mhp = eng.max_hp();
        mp = eng.mp();
        mmp = eng.max_mp();
        atk = eng.atk();
        crit = eng.crit_pct();
        safe = eng.in_safe_zone();
    });
    char text[80];
    snprintf(text, sizeof(text), "AP %d   HP %d/%d  MP %d/%d  ATK %d  CRIT %d%%", ap, hp, mhp, mp, mmp, atk, crit);
    DrawerRow(text, kYellow, 0, 0, true);
    for (int i = 0; i < kStats; i++) {
        if (total[i] != base[i]) {
            snprintf(text, sizeof(text), "%s %d (+%d class)%s", kStatNames[i], base[i], total[i] - base[i],
                     ap > 0 ? "   + 1 AP" : "");
        } else {
            snprintf(text, sizeof(text), "%s %d%s", kStatNames[i], base[i], ap > 0 ? "   + 1 AP" : "");
        }
        DrawerRow(text, ap > 0 ? kCyan : kDim, kActStat, i, ap > 0);
    }
    DrawerRow(safe ? "REST  (HP and MP full)" : "REST  (in a safe zone)", safe ? kGreen : kDim, kActRest, 0, safe);
}

// ================================================================= tick

void RpgPage::OnShown() { last_us_ = 0; }

void RpgPage::UpdateHud() {
    int hp = 0, max = 1, lv = 1, zone = 0, cls = 0, buff = 0, badge = 0;
    uint32_t exp = 0;
    int cd[3] = {0, 0, 0}, cdmax[3] = {1, 1, kEvadeCooldownMs};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        hp = eng.hp();
        max = std::max(1, eng.max_hp());
        lv = eng.level();
        exp = eng.save().exp;
        zone = eng.zone();
        cls = static_cast<int>(eng.cls()) * 4 + eng.tier();
        buff = eng.care_buff() ? 1 : 0;
        cd[1] = eng.skill_cooldown();
        cdmax[1] = std::max(1, static_cast<int>(ClassOf(eng.cls()).skill.cooldown_ms));
        cd[2] = eng.evade_cooldown();
        bool adv = false;
        for (int c = 1; c < kPlayerClasses && !adv; c++) {
            adv = eng.CanAdvance(static_cast<PlayerClass>(c)) == AdvanceWhy::kOk;
        }
        badge = eng.save().ap > 0 || adv ? 1 : 0;
    });
    char buf[48];
    if (zone != hud_zone_) {
        hud_zone_ = zone;
        lv_label_set_text(zone_label_, v2::kZoneDefs[zone].name);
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
    if (cls != hud_cls_) {
        hud_cls_ = cls;
        // The first word of the class skill fits 100 px.
        char name[16];
        snprintf(name, sizeof(name), "%.15s", ClassOf(static_cast<PlayerClass>(cls / 4)).skill.name);
        if (char* sp = strchr(name, ' ')) *sp = 0;
        lv_label_set_text(btn_label_[2], name);
    }
    if (badge != hud_badge_) {
        hud_badge_ = badge;
        if (badge) {
            lv_obj_remove_flag(ap_badge_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(ap_badge_, LV_OBJ_FLAG_HIDDEN);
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
        // PR #46 (asset_state.h): Tier 1 SD art is still loading. Hold a dark
        // view rather than draw the procedural art and swap it a moment later.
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
    const int64_t now = esp_timer_get_time();
    int ms = last_us_ == 0 ? static_cast<int>(kTickMs) : static_cast<int>((now - last_us_) / 1000);
    last_us_ = now;
    ms = std::clamp(ms, 0, 120);  // a long gap (tab hidden, lock) never fast-forwards a fight
    if (dirty_ && drawer_open_) {
        dirty_ = false;
        RebuildDrawer();
    }
    UiRequest req = UiRequest::kNone;
    int zone = 0, cls = 0, tier = 0, wpn = kNoItem;
    uint32_t accent = 0;
    uint32_t seq = 0;
    char msg[64] = {};
    bool walking = false;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        if (!drawer_open_) eng.Update(static_cast<uint32_t>(ms));
        Event ev;
        while (eng.TakeEvent(ev)) {
            fx_.OnEvent(ev, eng);
            if (!sfx_) continue;
            switch (ev.type) {
                case EventType::kHit: sfx_(Sfx::kHit); break;
                case EventType::kCrit: sfx_(Sfx::kCrit); break;
                case EventType::kHurt: sfx_(Sfx::kHurt); break;
                case EventType::kDodge: sfx_(Sfx::kDodge); break;
                case EventType::kLoot: sfx_(Sfx::kLoot); break;
                case EventType::kLevelUp: sfx_(Sfx::kLevel); break;
                case EventType::kDefeat: sfx_(Sfx::kDefeat); break;
                case EventType::kZone: sfx_(Sfx::kWorld); break;
                case EventType::kAdvance: sfx_(Sfx::kPromote); break;
                case EventType::kBagFull: sfx_(Sfx::kButton); break;
                default: break;
            }
        }
        req = eng.TakeUiRequest();
        zone = eng.zone();
        cls = static_cast<int>(eng.cls());
        tier = eng.tier();
        wpn = eng.save().weapon;
        accent = eng.safehouse_accent();
        combat_ = eng.in_combat() && !drawer_open_;  // PR #49: wake word park (GAME)
        walking = eng.walking() || !eng.on_ground();
        seq = eng.message_seq();
        if (seq != msg_seq_) snprintf(msg, sizeof(msg), "%s", eng.message());
    });
    if (req != UiRequest::kNone && !drawer_open_) {
        SetDrawer(true, req == UiRequest::kZone    ? Tab::kZone
                        : req == UiRequest::kJob   ? Tab::kJob
                        : req == UiRequest::kStats ? Tab::kStats
                                                   : Tab::kGear);
    }
    accent_ = accent;
    if (zone != art_zone_) {
        art_zone_ = zone;
        render::RebuildZone(pool_, zone, assets_);
    }
    if (cls != art_cls_ || tier != art_tier_ || wpn != art_wpn_) {
        art_cls_ = cls;
        art_tier_ = tier;
        art_wpn_ = wpn;
        render::RebuildHero(pool_, static_cast<PlayerClass>(cls), tier, static_cast<uint16_t>(wpn), assets_);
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
    // PR #54: idle view (nothing moving, wake word listening, no scene touch
    // for 5 s) composed every 12th tick (~2 fps); the engine above still
    // stepped. PR #55: the reason it is off is kept for `UI frame`.
    idle_block_ = framepolicy::IdleBlockOf(wake_ok_, false, since_touch_ms_, combat_,
                                           walking || held_dir_ != 0 || held_vert_ != 0 || fx_.Busy(), drawer_open_);
    if (drawer_open_) return;  // the drawer covers the view: no need to compose
    if (!compose_.Due(idle_redraw())) return;
    {
        auto hold = RpgCache::GetInstance().Hold();  // SD pixels stay put while composing
        RpgGame::GetInstance().Run([&](Engine& eng) {
            FillSdArt(eng);
            render::ComposeLane(frame_, eng, assets_, fx_, tick_);
        });
    }
    // PR #48: FULL render redraws the whole screen per invalidation; skip a
    // view frame identical to the last one.
    if (lane_gate_.Changed(audioguard::HashFrame(frame_, static_cast<size_t>(art::kLaneW) * art::kLaneH), false)) {
        lv_obj_invalidate(lane_);
    }
}

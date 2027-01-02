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
#include "rpg_sprite_cache.h"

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

// PR C: the view is the whole 640 x 150 page; the controls are drawn into it
// (rpg_controls.h layout, rpg_render.h ComposeHud) and hit-tested here.
static_assert(art::kLaneW == controls::kViewW && art::kLaneH == controls::kViewH, "view = controls layout");
static_assert(index::kMapSpriteBudget <= cache::kBudgetBytes, "per-map sprites fit the sprite cache");
constexpr int kIconPx = art::kWeaponIcon * art::kWeaponIcon;
// Drawer.
constexpr int kDrawerListY = 34, kDrawerListH = 82, kDrawerBarY = 118;
constexpr int kTileW = 44, kTileH = 40;
constexpr int kTabW = 94;  // PR D: 6 tabs + the 46 px X across the 640 px view
static_assert(4 + 6 * (kTabW + 2) <= art::kLaneW - 50, "drawer tabs clear the close button");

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
    swing_buf_ = static_cast<uint16_t*>(heap_caps_malloc(render::kSwingPixels * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    kit_px_ = static_cast<uint16_t*>(heap_caps_malloc(3 * 34 * 34 * sizeof(uint16_t), MALLOC_CAP_SPIRAM));  // PR D
    if (frame_ == nullptr || pool_ == nullptr || icons_ == nullptr || swing_buf_ == nullptr) {
        ESP_LOGE(TAG, "No PSRAM for the RPG view");
        lv_obj_t* l = lv_label_create(page_);
        lv_label_set_text(l, "[ RPG ] needs PSRAM");
        lv_obj_center(l);
        return;
    }
    render::BuildProcedural(pool_, v2::kHubIndex, assets_);
    swing_.Attach(swing_buf_);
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
    lv_obj_set_width(msg_, 400);
    lv_obj_set_pos(msg_, 120, 16);  // top centre, clear of the corners' text
    lv_obj_remove_flag(msg_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(msg_, LV_OBJ_FLAG_HIDDEN);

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
    // PR D: the UI kit (never evicted, immutable once published: pointing at
    // it each compose is safe without a hold).
    if (c.ui_done()) {
        for (int k = 0; k < uikit::kCount; k++) {
            const RpgCache::Image* u = c.Ui(k);
            assets_.kit[k] = u != nullptr ? take(*u) : render::Img{};
        }
    }
    char path[v2::kPathMax];
    RpgCache::Image img;
    if (eng.zone() != held_zone_) {
        held_zone_ = eng.zone();
        for (auto& h : held_mob_) h[0] = 0;
        for (auto& h : held_npc_) h[0] = 0;
        for (auto& l : npc_logged_) l = 0;
    }
    // Hero. PR #77: a weaponless 8-frame motion strip wins over a single-frame
    // class tier file (index::PickHeroCandidate); one still loading is held.
    index::HeroCand cand[index::kMaxHeroCandidates];
    int n_cand = 0;
    for (; n_cand < index::kMaxHeroCandidates &&
           index::HeroCandidate(eng.cls(), eng.tier(), eng.level(), n_cand, path, sizeof(path));
         n_cand++) {
        cand[n_cand].state = c.Sprite(path, true, &img);
        if (cand[n_cand].state == assets::LoadState::kReady && img.ok()) {
            cand[n_cand].frames = index::FramesOf(img.w, img.h);
        }
    }
    const int pick = index::PickHeroCandidate(cand, n_cand);
    char hero_path[v2::kPathMax] = {};
    if (pick >= 0) index::HeroCandidate(eng.cls(), eng.tier(), eng.level(), pick, hero_path, sizeof(hero_path));
    if (pick < 0) held_hero_[0] = 0;
    assets_.sd_hero = pick >= 0 && c.SpriteHeld(hero_path, true, held_hero_, sizeof(held_hero_), &img)
                          ? take(img)
                          : render::Img{};
    // Weapon: the SD icon (else the procedural one) turned into the 4 swing
    // frames of render::WeaponSwing, rebuilt only when the equipped item or
    // its source changes. The frames are the page's own PSRAM copy, so no
    // cache pointer outlives this compose.
    const uint16_t w = eng.save().weapon;
    const v2::ItemId wid = v2::ItemFromKey(w);
    const bool armed = w != kNoItem && v2::ItemValid(wid) && v2::IsWeapon(wid.cls);
    if (!armed || !v2::ItemPath(wid, path, sizeof(path))) {
        held_weapon_[0] = 0;
        assets_.sd_weapon = render::Img{};
        swing_.Clear();  // unarmed: the overlay hides this frame
    } else {
        assets_.sd_weapon =
            c.SpriteHeld(path, true, held_weapon_, sizeof(held_weapon_), &img) ? take(img) : render::Img{};
        const assets::LoadState ws = c.Sprite(path, true, nullptr);
        render::SwingKey key;
        key.item = w;
        if (assets_.sd_weapon.ok() && ws == assets::LoadState::kReady) {
            key.source = render::kSwingSd;
            key.w = static_cast<uint8_t>(std::min(assets_.sd_weapon.w, 255));
            key.h = static_cast<uint8_t>(std::min(assets_.sd_weapon.h, 255));
            if (swing_.Needs(key)) swing_.Build(assets_.sd_weapon, key);
        } else if (ws == assets::LoadState::kMissing) {
            key.source = render::kSwingProcedural;
            if (swing_.Needs(key)) swing_.Build(assets_.proc_weapon, key);
        } else if (swing_.key().item != w) {
            swing_.Clear();  // a new weapon still loading: nothing rather than the old one
        }
    }
    for (int f = 0; f < render::kSwingFrames; f++) assets_.swing[f] = swing_.Frame(f);
    // PR #77: one `UI diag: RPG hero` line when the strip / weapon / overlay changes.
    {
        const int overlay = !armed                                          ? 0
                            : swing_.key().item == w && swing_.Frame(0).ok() ? (swing_.key().source == render::kSwingSd ? 1 : 2)
                                                                            : 3;
        const int hero_state = pick < 0 ? static_cast<int>(assets::LoadState::kMissing)
                                        : static_cast<int>(cand[pick].state);
        LogHero(eng, hero_path, hero_state, armed ? path : "", overlay);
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
        assets_.npc_wait[r] = false;
        if (!here || !index::NpcSpritePath(r, path, sizeof(path))) {
            held_npc_[r][0] = 0;
            assets_.sd_npc[r] = render::Img{};
            continue;
        }
        if (c.SpriteHeld(path, false, held_npc_[r], sizeof(held_npc_[r]), &img)) {
            assets_.sd_npc[r] = take(img);
            continue;
        }
        assets_.sd_npc[r] = render::Img{};
        // PR #74 (rule 35): an NPC whose file may still load is drawn as
        // nothing, never as the built-in figure swapped a moment later; only a
        // confirmed missing / bad file (or no card) falls back, and says so.
        const assets::LoadState st = c.StateOf(path);
        assets_.npc_wait[r] = st != assets::LoadState::kMissing;
        if (st == assets::LoadState::kMissing) LogNpcFallback(r, 1);
    }
    // PR C: the backdrop holds dark while the zone's map streams in (at most
    // render::MapFade::kHoldMaxMs), then the map fades in; missing = procedural.
    const assets::LoadState ms = c.Map(eng.zone(), &img);
    assets_.sd_map = ms == assets::LoadState::kReady ? take(img) : render::Img{};
    assets_.backdrop =
        map_fade_.Pick(ms == assets::LoadState::kReady, ms == assets::LoadState::kMissing, c.MapFound());
    assets_.dim = map_fade_.Dim();
}

// ================================================================= input

// PR C: every touch on the view goes through controls::Mapper (hit test,
// capture, D-pad sectors, hold / tap rules); this sends its output to the
// engine right away and again on every tick (a held ATTACK keeps swinging).
void RpgPage::ApplyInput() {
    if (drawer_open_) {
        input_.Cancel();
        RpgGame::GetInstance().Run([](Engine& eng) { eng.SetHold(0); });
        return;
    }
    const uint8_t hold = input_.HoldAt(lv_tick_get());
    const uint8_t presses = input_.TakePresses();
    const int potion = input_.TakePotion();
    const bool menu = input_.TakeMenu();
    const bool quest = input_.TakeQuest();
    RpgGame::GetInstance().Run([&](Engine& eng) {
        eng.SetHold(hold);
        for (int b = 0; b < 8; b++) {
            if (presses & (1u << b)) eng.PressButton(static_cast<Press>(b));
        }
        if (potion != 0) {
            const int slot = eng.QuickPotion(potion == 2);
            if (slot < 0) {
                potion_fail_ = true;  // UseItem() explains its own refusals (HP full, ...)
            } else {
                eng.UseItem(slot);
            }
        }
    });
    if (potion != 0 && sfx_) sfx_(Sfx::kButton);
    if (menu) {
        if (sfx_) sfx_(Sfx::kButton);
        SetDrawer(true, tab_);
    } else if (quest) {
        // PR D: the tracker pill opens the quest log (ACTIVE when anything is
        // in progress, else AVAILABLE).
        if (sfx_) sfx_(Sfx::kButton);
        int active = 0;
        RpgGame::GetInstance().Run([&](Engine& eng) { active = eng.active_quests(); });
        quest_view_ = active > 0 ? QuestView::kActive : QuestView::kAvailable;
        quest_sel_ = -1;
        SetDrawer(true, Tab::kQuest);
    }
}

void RpgPage::OnLaneEvent(lv_event_t* e) {
    auto* self = static_cast<RpgPage*>(lv_event_get_user_data(e));
    if (self->drawer_open_) return;
    const lv_event_code_t code = lv_event_get_code(e);
    const uint32_t now = lv_tick_get();
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        self->input_.Up(now);
        self->ApplyInput();  // the engine's hold is 0 before its next step
        // PR #75: compose on the next LVGL pass, not the next 40 ms tick, so the
        // D-pad skin and the stopped hero show right after the lift.
        if (self->timer_ != nullptr) lv_timer_ready(self->timer_);
        return;
    }
    if (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING) return;
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    lv_area_t a;
    lv_obj_get_coords(self->lane_, &a);
    const int x = p.x - a.x1, y = p.y - a.y1;
    if (code == LV_EVENT_PRESSED) {
        self->input_.Down(x, y, now);
        // PR #55: a scene touch (full rate for 5 s); MENU waits for its release.
        // PR D: the quest tracker pill waits for its release too.
        if (self->input_.active() != controls::Control::kMenu) {
            if (self->input_.active() != controls::Control::kQuest) self->scene_touch_ms_ = now;
        }
    } else {
        self->input_.Move(x, y, now);
    }
    self->ApplyInput();
}

void RpgPage::SetDrawer(bool open, Tab tab) {
    if (open != drawer_open_) backdrop_done_ = false;  // dim + window once per opening
    drawer_open_ = open;
    tab_ = tab;
    sel_ = -1;
    skill_sel_ = -1;
    if (tab != Tab::kQuest) quest_role_ = -1;
    input_.Cancel();  // pause gating only while the drawer is actually open
    RpgGame::GetInstance().Run([](Engine& eng) { eng.SetHold(0); });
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
    auto run = [](auto&& fn) { RpgGame::GetInstance().Run(fn); };
    switch (action) {
        case kActTab:
            self->tab_ = static_cast<Tab>(arg);
            self->sel_ = -1;
            self->skill_sel_ = -1;
            if (self->tab_ != Tab::kQuest) self->quest_role_ = -1;
            break;
        case kActClose:
            self->SetDrawer(false, self->tab_);
            return;
        case kActSel:
            self->sel_ = arg;
            break;
        case kActGo: {
            bool gone = false;
            run([&](Engine& eng) {
                eng.Equip(arg);
                gone = arg < 0 || arg >= kInvSlots || eng.save().inv[arg].key == kNoItem;
            });
            if (gone) self->sel_ = -1;
            break;
        }
        case kActGive: {
            bool gone = false;
            run([&](Engine& eng) {
                eng.GiveAnya(arg);
                gone = arg < 0 || arg >= kInvSlots || eng.save().inv[arg].key == kNoItem;
            });
            if (gone) self->sel_ = -1;
            break;
        }
        case kActUnequip: run([](Engine& eng) { eng.Unequip(); }); break;
        case kActSalvage:
            run([](Engine& eng) { eng.SalvageAll(); });
            self->sel_ = -1;
            break;
        case kActZone: {
            bool ok = false;
            run([&](Engine& eng) { ok = eng.Travel(arg); });
            if (ok) {
                self->SetDrawer(false, self->tab_);
                return;
            }
            break;
        }
        case kActAdvance: run([&](Engine& eng) { eng.Advance(static_cast<PlayerClass>(arg)); }); break;
        case kActStat: run([&](Engine& eng) { eng.AddStat(static_cast<Stat>(arg)); }); break;
        case kActRest: run([](Engine& eng) { eng.Rest(); }); break;
        // ---- PR D
        case kActClassSel: self->class_sel_ = arg; break;
        case kActQuestSel: self->quest_sel_ = self->quest_sel_ == arg ? -1 : arg; break;
        case kActQuestFilter:
            self->quest_view_ = static_cast<QuestView>(arg);
            self->quest_sel_ = -1;
            break;
        case kActShowAll: self->quest_role_ = -1; break;
        case kActQuestAccept: run([&](Engine& eng) { eng.AcceptQuest(arg); }); break;
        case kActQuestTurnIn:
            run([&](Engine& eng) {
                if (eng.TurnInQuest(arg)) self->quest_sel_ = -1;
            });
            break;
        case kActQuestAbandon:
            run([&](Engine& eng) { eng.AbandonQuest(arg); });
            self->quest_sel_ = -1;
            break;
        case kActQuestTrack:
            run([&](Engine& eng) { eng.TrackQuest(eng.tracked_quest() == arg ? -1 : arg); });
            break;
        case kActQuestGo: {
            // The CLASS checklist's quest row: accept / turn in here, else show it in the log.
            progress::QState st = progress::QState::kLocked;
            run([&](Engine& eng) {
                st = eng.QuestState(arg);
                if (st == progress::QState::kAvailable) {
                    eng.AcceptQuest(arg);
                } else if (st == progress::QState::kReady) {
                    eng.TurnInQuest(arg);
                }
            });
            if (st != progress::QState::kAvailable && st != progress::QState::kReady) {
                self->tab_ = Tab::kQuest;
                self->quest_role_ = -1;
                self->quest_sel_ = arg;
                self->quest_view_ = st == progress::QState::kDone ? QuestView::kDone
                                    : st == progress::QState::kActive ? QuestView::kActive
                                                                      : QuestView::kAvailable;
            }
            break;
        }
        case kActSkillSel: self->skill_sel_ = self->skill_sel_ == arg ? -1 : arg; break;
        case kActSkillLearn: run([&](Engine& eng) { eng.LearnSkill(arg); }); break;
        case kActSkillEquip: run([&](Engine& eng) { eng.EquipSkill(arg); }); break;
        case kActSkillReset:
            run([](Engine& eng) { eng.ResetSkills(); });
            self->skill_sel_ = -1;
            break;
        case kActResetAp: run([](Engine& eng) { eng.ResetAp(); }); break;
        default: break;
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

// A button in the drawer's bottom bar (y kDrawerBarY, 30 px tall).
lv_obj_t* RpgPage::BarButton(int x, int w, const char* text, uint32_t color, uint8_t action, int arg, bool enabled) {
    lv_obj_t* b = MakeButton(drawer_, x, kDrawerBarY, w, 30, text, enabled ? color : kDim);
    lv_label_set_long_mode(lv_obj_get_child(b, 0), LV_LABEL_LONG_CLIP);
    lv_obj_set_width(lv_obj_get_child(b, 0), w - 10);
    lv_obj_set_style_text_align(lv_obj_get_child(b, 0), LV_TEXT_ALIGN_CENTER, 0);
    // Refused actions stay tappable: the engine names the reason in the log.
    lv_obj_set_user_data(b, reinterpret_cast<void*>(Pack(action, arg)));
    lv_obj_add_event_cb(b, OnDrawer, LV_EVENT_CLICKED, this);
    return b;
}

// PR D: the UI kit's skill frames (padlock / circuit / gold), composited once
// onto the row colour like the drawer icons (plain RGB565, no key in LVGL).
void RpgPage::BuildKitFrames() {
    if (kit_frames_ || kit_px_ == nullptr || !RpgCache::GetInstance().ui_done()) return;
    kit_frames_ = true;
    static constexpr uikit::Id kIds[3] = {uikit::kFrameLock, uikit::kFrameCircuit, uikit::kFrameGold};
    constexpr int kS = 34;
    const uint16_t bg = art::Rgb(kBg);
    for (int f = 0; f < 3; f++) {
        uint16_t* dst = kit_px_ + f * kS * kS;
        for (int i = 0; i < kS * kS; i++) dst[i] = bg;
        const RpgCache::Image* img = RpgCache::GetInstance().Ui(kIds[f]);
        if (img == nullptr) {
            kit_dsc_[f].data = nullptr;
            continue;
        }
        const int ox = (kS - img->w) / 2, oy = (kS - img->h) / 2;
        for (int y = 0; y < img->h; y++) {
            for (int x = 0; x < img->w; x++) {
                const uint16_t v = img->px[y * img->w + x];
                if (v != art::kKey) dst[(oy + y) * kS + ox + x] = v;
            }
        }
        InitDsc(kit_dsc_[f], dst, kS, kS);
    }
}

// PR D: the UI kit window (9-slice) over a dimmed view, into frame_, behind
// the drawer's widgets (the drawer is transparent then). Only on a rebuild:
// the view isn't composed while the drawer is open, so nothing redraws it.
void RpgPage::DrawDrawerBackdrop() {
    const RpgCache::Image* win = RpgCache::GetInstance().Ui(uikit::kWindow);
    const bool kit = win != nullptr && frame_ != nullptr;
    lv_obj_set_style_bg_opa(drawer_, kit ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    // Once per opening: Tick doesn't compose while the drawer is open, so the
    // dimmed view + window stay; redrawing on each tab tap would dim it again.
    if (!kit || backdrop_done_) return;
    backdrop_done_ = true;
    const size_t n = static_cast<size_t>(art::kLaneW) * art::kLaneH;
    for (size_t i = 0; i < n; i++) frame_[i] = static_cast<uint16_t>((frame_[i] >> 2) & 0x39E7);  // ~1/4 brightness
    render::Img img;
    img.px = win->px;
    img.w = win->w;
    img.h = win->h;
    img.stride = win->w;
    render::DrawNineSlice(frame_, art::kLaneW, art::kLaneH, img, uikit::kWindowCorner, 0, 0, art::kLaneW, art::kLaneH,
                          uikit::kWindowCrestHalf);
    lv_obj_invalidate(lane_);
}

void RpgPage::RebuildDrawer() {
    lv_obj_clean(drawer_);
    lv_obj_remove_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
    DrawDrawerBackdrop();
    BuildKitFrames();
    // Display order: CLASS, STATS, SKILL, QUEST, GEAR, ZONE.
    static constexpr Tab kOrder[kTabs] = {Tab::kJob, Tab::kStats, Tab::kSkill, Tab::kQuest, Tab::kGear, Tab::kZone};
    static constexpr const char* kNames[kTabs] = {"CLASS", "STATS", "SKILL", "QUEST", "GEAR", "ZONE"};
    bool dot[kTabs] = {};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        for (int c = 1; c < kPlayerClasses && !dot[0]; c++) {
            dot[0] = eng.CanAdvance(static_cast<PlayerClass>(c)) == AdvanceWhy::kOk;
        }
        dot[1] = eng.save().ap > 0;
        for (int n = 0; n < progress::kNodes && !dot[2]; n++) dot[2] = eng.CanLearnSkill(n) == progress::LearnWhy::kOk;
        for (int q = 0; q < progress::kQuestCount && !dot[3]; q++) dot[3] = eng.QuestState(q) == progress::QState::kReady;
    });
    for (int i = 0; i < kTabs; i++) {
        const Tab t = kOrder[i];
        const bool on = tab_ == t;
        lv_obj_t* b = MakeButton(drawer_, 4 + i * (kTabW + 2), 2, kTabW, 30, kNames[i], on ? kYellow : kDim);
        if (on) lv_obj_set_style_bg_color(b, lv_color_hex(0x1A2238), 0);
        lv_obj_set_user_data(b, reinterpret_cast<void*>(Pack(kActTab, static_cast<int>(t))));
        lv_obj_add_event_cb(b, OnDrawer, LV_EVENT_CLICKED, this);
        if (dot[i]) {  // something to do there
            lv_obj_t* d = lv_obj_create(b);
            Plain(d, i == 3 ? kCyan : kYellow);
            lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(d, 6, 6);
            lv_obj_set_style_radius(d, 3, 0);
            lv_obj_align(d, LV_ALIGN_TOP_RIGHT, -3, 3);
        }
    }
    lv_obj_t* close = MakeButton(drawer_, art::kLaneW - 50, 2, 46, 30, "X", kRed);
    lv_obj_set_user_data(close, reinterpret_cast<void*>(Pack(kActClose, 0)));
    lv_obj_add_event_cb(close, OnDrawer, LV_EVENT_CLICKED, this);

    const bool bar = tab_ == Tab::kGear || tab_ == Tab::kSkill || tab_ == Tab::kQuest;
    drawer_list_ = lv_obj_create(drawer_);
    Plain(drawer_list_, kPanel);
    if (RpgCache::GetInstance().Ui(uikit::kWindow) != nullptr) lv_obj_set_style_bg_opa(drawer_list_, LV_OPA_TRANSP, 0);
    lv_obj_set_pos(drawer_list_, 4, kDrawerListY);
    lv_obj_set_size(drawer_list_, art::kLaneW - 8, bar ? kDrawerListH : art::kLaneH - kDrawerListY - 2);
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
        case Tab::kSkill: BuildSkill(); break;
        case Tab::kQuest: BuildQuest(); break;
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
    char text[128];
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
        // PR D weapon card: base ATK, archetype scaling, reach / range, or the
        // exact lock in red.
        const progress::WeaponInfo wi = progress::WeaponInfoOf(v2::ItemFromKey(s.inv[sel_].key));
        if (!weapon) {
            snprintf(text, sizeof(text), "USE  %s", name);
        } else if (ok) {
            snprintf(text, sizeof(text), "EQUIP %s  ATK %d  %s +%d%%  %s %d", name, wi.base_atk,
                     kStatNames[static_cast<int>(wi.scale_stat)], wi.scale_pct, wi.ranged ? "RANGE" : "REACH", wi.range);
        } else if (why[sel_] == EquipWhy::kLevel || why[sel_] == EquipWhy::kJobTier) {
            snprintf(text, sizeof(text), "LOCKED: Lv %d, job tier %d  %s", wi.level, wi.job_tier, name);
        } else {
            snprintf(text, sizeof(text), "LOCKED: %s  %s", EquipWhyText(why[sel_]), name);
        }
        lv_obj_t* go = MakeButton(drawer_, 4, kDrawerBarY, weapon ? 400 : 188, 30, text,
                                  ok ? kCyan : weapon ? kRed : kDim);
        lv_label_set_long_mode(lv_obj_get_child(go, 0), LV_LABEL_LONG_CLIP);
        lv_obj_set_width(lv_obj_get_child(go, 0), weapon ? 388 : 176);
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
        lv_obj_t* un = MakeButton(drawer_, 4, kDrawerBarY, 400, 30, text, kYellow);
        lv_label_set_long_mode(lv_obj_get_child(un, 0), LV_LABEL_LONG_CLIP);
        lv_obj_set_width(lv_obj_get_child(un, 0), 388);
        lv_obj_set_user_data(un, reinterpret_cast<void*>(Pack(kActUnequip, 0)));
        lv_obj_add_event_cb(un, OnDrawer, LV_EVENT_CLICKED, this);
    } else {
        snprintf(text, sizeof(text), "%d/%d  SCRAP %u  (unarmed)", count, kInvSlots, static_cast<unsigned>(s.scrap));
        lv_obj_t* l = lv_label_create(drawer_);
        lv_label_set_text(l, text);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l, 396);
        lv_obj_set_style_text_color(l, lv_color_hex(kDim), 0);
        lv_obj_set_pos(l, 8, kDrawerBarY + 6);
    }
    lv_obj_t* salvage = MakeButton(drawer_, 408, kDrawerBarY, art::kLaneW - 412, 30, "SALVAGE", kAmber);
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

// PR D: the CLASS tab. A live checklist of everything the next job tier needs
// (level, place, class stats, the class quest), each row jumping to where it
// is fixed; ADVANCE lights up when all are met. Tier 0 picks the class first.
void RpgPage::BuildJob() {
    int tier = 0, level = 1, cls = 0;
    AdvanceChecklist k;
    int active_adv = 0;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        tier = eng.tier();
        level = eng.level();
        cls = static_cast<int>(eng.cls());
        if (tier == 0) {
            // A tier-1 class quest already active / done picks the class shown.
            for (int c = 1; c < kPlayerClasses; c++) {
                const progress::QState st = eng.QuestState(progress::AdvanceQuestOf(c, 1));
                if (st == progress::QState::kActive || st == progress::QState::kReady || st == progress::QState::kDone) {
                    active_adv = c;
                }
            }
        }
        if (tier == 0 && class_sel_ == 0 && active_adv != 0) class_sel_ = active_adv;
        k = eng.Checklist(tier == 0 ? static_cast<PlayerClass>(class_sel_) : eng.cls());
    });
    char text[120];
    const ClassInfo& cur = kClassTable[cls];
    if (tier >= kJobTiers - 1) {
        snprintf(text, sizeof(text), "%s  Lv %d  (job tier 3/3: top tier reached)", cur.titles[tier], level);
        DrawerRow(text, kGreen, 0, 0, true);
        return;
    }
    snprintf(text, sizeof(text), "%s  Lv %d  ->  job tier %d", cur.titles[tier], level, tier + 1);
    DrawerRow(text, kYellow, 0, 0, true);
    if (tier == 0) {
        // Class picker: 4 buttons in one row (each >= 44 px wide).
        lv_obj_t* rowc = lv_obj_create(drawer_list_);
        Plain(rowc, kPanel);
        lv_obj_set_style_bg_opa(rowc, LV_OPA_TRANSP, 0);
        lv_obj_set_size(rowc, art::kLaneW - 16, 30);
        for (int c = 1; c < kPlayerClasses; c++) {
            const ClassInfo& ci = kClassTable[c];
            snprintf(text, sizeof(text), "%s (%s)", ci.titles[1], kStatNames[static_cast<int>(ci.main)]);
            const bool locked = active_adv != 0 && active_adv != c;  // one path only
            lv_obj_t* b = MakeButton(rowc, (c - 1) * 154, 0, 150, 30, text,
                                     class_sel_ == c ? kYellow : locked ? kDim : kCyan);
            if (class_sel_ == c) lv_obj_set_style_bg_color(b, lv_color_hex(0x1A2238), 0);
            lv_obj_set_user_data(b, reinterpret_cast<void*>(Pack(kActClassSel, c)));
            lv_obj_add_event_cb(b, OnDrawer, LV_EVENT_CLICKED, this);
        }
        if (class_sel_ == 0) {
            DrawerRow("Pick a class above to see what it needs", kDim, 0, 0, false);
            return;
        }
    }
    const char* target = kClassTable[static_cast<int>(k.cls)].titles[k.tier_next];
    // Level.
    if (k.level >= k.level_need) {
        snprintf(text, sizeof(text), "[OK] Level %d/%d", k.level, k.level_need);
    } else {
        snprintf(text, sizeof(text), "[  ] Level %d/%d  (need +%d Lv)", k.level, k.level_need, k.level_need - k.level);
    }
    DrawerRow(text, k.level >= k.level_need ? kGreen : kAmber, 0, 0, true);
    // Place.
    if (k.zone_ok) {
        snprintf(text, sizeof(text), "[OK] %s", k.hub_only ? "In Neon Crossroads" : "In a safe zone");
    } else {
        snprintf(text, sizeof(text), "[  ] %s  (ZONE tab)",
                 k.hub_only ? "Go to Neon Crossroads (Class Trainer)" : "Go to a safe zone: hub or a camp");
    }
    DrawerRow(text, k.zone_ok ? kGreen : kAmber, k.zone_ok ? 0 : kActTab, static_cast<int>(Tab::kZone), true);
    // Stats: tap = STATS tab.
    auto stat_row = [&](Stat st, int val, int need) {
        if (need <= 0) return;
        const bool ok = val >= need;
        if (ok) {
            snprintf(text, sizeof(text), "[OK] %s %d/%d", kStatNames[static_cast<int>(st)], val, need);
        } else {
            snprintf(text, sizeof(text), "[  ] %s %d/%d  (need +%d AP)  > STATS", kStatNames[static_cast<int>(st)], val,
                     need, need - val);
        }
        DrawerRow(text, ok ? kGreen : kRed, ok ? 0 : kActTab, static_cast<int>(Tab::kStats), true);
    };
    stat_row(k.primary, k.primary_val, k.primary_need);
    stat_row(k.secondary, k.secondary_val, k.secondary_need);
    // The class quest: tap accepts / turns in, else opens it in the log.
    if (k.quest >= 0) {
        const progress::QuestDef& d = progress::kQuests[k.quest];
        const char* giver = kNpcRoleTable[d.giver].name;
        const char* where = v2::kZoneDefs[d.zone].name;
        uint32_t color = kDim;
        switch (k.quest_state) {
            case progress::QState::kAvailable:
                snprintf(text, sizeof(text), "[ ! ] %s: available  (%s, %s)  > ACCEPT", d.title, giver, where);
                color = kYellow;
                break;
            case progress::QState::kActive:
                snprintf(text, sizeof(text), "[...] %s: in progress %d/%d", d.title, k.quest_prog, k.quest_count);
                color = kAmber;
                break;
            case progress::QState::kReady:
                snprintf(text, sizeof(text), "[ ? ] %s: ready to turn in  (%s, %s)", d.title, giver, where);
                color = kCyan;
                break;
            case progress::QState::kDone:
                snprintf(text, sizeof(text), "[OK] %s: done", d.title);
                color = kGreen;
                break;
            default:
                snprintf(text, sizeof(text), "[  ] %s: from Lv %d", d.title, d.min_level);
                break;
        }
        DrawerRow(text, color, kActQuestGo, k.quest, true);
    }
    const bool ok = k.why == AdvanceWhy::kOk;
    snprintf(text, sizeof(text), "ADVANCE -> %s%s%s", target, ok ? "" : "  -  ", ok ? "" : AdvanceWhyText(k.why));
    DrawerRow(text, ok ? kYellow : kDim, kActAdvance, static_cast<int>(k.cls), ok);
}

// PR D: AP with the live effect of one point and the distance to the next
// advancement's stat needs; RESET AP (first one free).
void RpgPage::BuildStats() {
    int base[kStats] = {}, total[kStats] = {}, ap = 0, hp = 0, mhp = 0, mp = 0, mmp = 0, atk = 0, crit = 0, def = 0;
    int respec = 0, spent = 0, scrap = 0;
    bool safe = false;
    AdvanceChecklist k;
    Stat main = Stat::kStr;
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
        def = eng.defense();
        safe = eng.in_safe_zone();
        respec = eng.respec_cost();
        spent = eng.ap_spent();
        scrap = eng.save().scrap;
        main = ClassOf(eng.tier() == 0 && class_sel_ > 0 ? static_cast<PlayerClass>(class_sel_) : eng.cls()).main;
        k = eng.Checklist(eng.tier() == 0 ? static_cast<PlayerClass>(class_sel_) : eng.cls());
    });
    char text[120];
    snprintf(text, sizeof(text), "AP %d   HP %d/%d  MP %d/%d  ATK %d  DEF %d  CRIT %d%%", ap, hp, mhp, mp, mmp, atk,
             def, crit);
    DrawerRow(text, kYellow, 0, 0, true);
    static constexpr const char* kEffect[kStats] = {"+1: HP +2", "+1: DEF +1 per 6", "+1: MP +3", "+1: CRIT +1% per 5"};
    for (int i = 0; i < kStats; i++) {
        const Stat st = static_cast<Stat>(i);
        char need[64] = {};
        const int want = k.tier_next > 0 && k.cls != PlayerClass::kNovice
                             ? (st == k.primary ? k.primary_need : st == k.secondary ? k.secondary_need : 0)
                             : 0;
        if (want > 0) {
            if (total[i] >= want) {
                snprintf(need, sizeof(need), "  |  tier %d: %d OK", k.tier_next, want);
            } else {
                snprintf(need, sizeof(need), "  |  tier %d needs %d (+%d)", k.tier_next, want, want - total[i]);
            }
        }
        snprintf(text, sizeof(text), "%s %d%s   %s%s%s%s", kStatNames[i], total[i],
                 total[i] != base[i] ? "*" : "", kEffect[i], st == main ? ", ATK +1.5" : "", need,
                 ap > 0 ? "   [+1 AP]" : "");
        const uint32_t color = want > 0 && total[i] < want ? kAmber : kCyan;
        DrawerRow(text, ap > 0 ? color : kDim, kActStat, i, ap > 0);
    }
    if (respec == 0) {
        snprintf(text, sizeof(text), "RESET AP  (free once: +%d AP back)", spent);
    } else {
        snprintf(text, sizeof(text), "RESET AP  (%d scrap, you have %d: +%d AP back)", respec, scrap, spent);
    }
    DrawerRow(text, kMagenta, kActResetAp, 0, spent > 0 && scrap >= respec);
    DrawerRow(safe ? "REST  (HP and MP full)" : "REST  (in a safe zone)", safe ? kGreen : kDim, kActRest, 0, safe);
}

// PR D: the SP skill tree (Novice + the class's tier 1-3 actives / passives).
// Frames follow the UI kit: padlock = locked, gold = unlocked / learned, cyan
// circuit = on the SKILL button. Bottom bar: LEARN / EQUIP / RESET.
void RpgPage::BuildSkill() {
    int sp = 0, equipped = 0, nodes = progress::kNoviceNodes, tier = 0;
    int rank[progress::kNodes] = {};
    progress::LearnWhy why[progress::kNodes] = {};
    PlayerClass cls = PlayerClass::kNovice;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        sp = eng.save().sp;
        cls = eng.cls();
        tier = eng.tier();
        nodes = cls == PlayerClass::kNovice ? progress::kNoviceNodes : progress::kNodes;
        equipped = eng.active_skill_node();
        for (int n = 0; n < nodes; n++) {
            rank[n] = eng.SkillRank(n);
            why[n] = eng.CanLearnSkill(n);
        }
    });
    char text[120];
    const progress::SkillNode* eq = progress::NodeOf(cls, equipped);
    snprintf(text, sizeof(text), "SP %d   SKILL button: %s", sp, eq != nullptr ? eq->name : "-");
    DrawerRow(text, kYellow, 0, 0, true);
    for (int n = 0; n < nodes; n++) {
        const progress::SkillNode* node = progress::NodeOf(cls, n);
        const bool locked = rank[n] == 0 && why[n] != progress::LearnWhy::kOk && why[n] != progress::LearnWhy::kNoSp;
        const bool on = n == equipped;
        char detail[64];
        if (node->kind == progress::NodeKind::kActive) {
            const SkillInfo si = progress::SkillAt(progress::Block{}, cls, tier, n);
            snprintf(detail, sizeof(detail), "%u MP  %u.%us  %u%%%s", si.mp, si.cooldown_ms / 1000,
                     (si.cooldown_ms % 1000) / 100, node->mult_pct * (100 + progress::kRankMultPct * (std::max(rank[n], 1) - 1)) / 100,
                     node->aoe ? " AoE" : "");
        } else {
            static constexpr const char* kPassive[] = {"", "HP", "MP", "ATK", "CRIT", "DEF", "SKILL CD -", "EVADE CD -"};
            const bool pct = node->passive != progress::Passive::kCritPts && node->passive != progress::Passive::kDefPts;
            snprintf(detail, sizeof(detail), "%s +%d%s / rank", kPassive[static_cast<int>(node->passive)], node->per_rank,
                     pct ? "%" : "");
        }
        if (locked) {
            const progress::SkillNode* pre = node->prereq >= 0 ? progress::NodeOf(cls, node->prereq) : nullptr;
            snprintf(text, sizeof(text), "LOCKED  %s  (tier %d, Lv %d%s%s)  %s", node->name, node->tier, node->level,
                     pre != nullptr ? ", needs " : "", pre != nullptr ? pre->name : "", detail);
        } else {
            snprintf(text, sizeof(text), "%s%s  R%d/%d  %s  %s", on ? "[SKILL] " : "", node->name, rank[n],
                     progress::kMaxRank, node->kind == progress::NodeKind::kActive ? "active" : "passive", detail);
        }
        const uint32_t color = locked ? kDim : on ? kCyan : kYellow;
        lv_obj_t* row = DrawerRow(text, color, kActSkillSel, n, true);
        if (skill_sel_ == n) lv_obj_set_style_border_width(row, 2, 0);
        // UI kit frame at the left (the label moves right of it).
        const int f = locked ? 0 : on ? 1 : 2;
        if (kit_frames_ && kit_dsc_[f].data != nullptr) {
            lv_obj_set_height(row, 36);
            lv_obj_t* img = lv_image_create(row);
            lv_image_set_src(img, &kit_dsc_[f]);
            lv_obj_align(img, LV_ALIGN_LEFT_MID, -4, 0);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t* l = lv_obj_get_child(row, 0);
            lv_obj_set_width(l, art::kLaneW - 72);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 36, 0);
        }
    }
    const int s = skill_sel_;
    const progress::SkillNode* sn = s >= 0 && s < nodes ? progress::NodeOf(cls, s) : nullptr;
    if (sn != nullptr) {
        const bool can = why[s] == progress::LearnWhy::kOk;
        snprintf(text, sizeof(text), "LEARN %s (1 SP)", sn->name);
        BarButton(4, 300, text, kYellow, kActSkillLearn, s, can);
        if (sn->kind == progress::NodeKind::kActive) {
            BarButton(308, 160, s == equipped ? "ON SKILL" : "SET ON SKILL", kCyan, kActSkillEquip, s,
                      rank[s] >= 1 && s != equipped);
        }
    } else {
        lv_obj_t* l = lv_label_create(drawer_);
        lv_label_set_text(l, "Tap a skill to learn or set it");
        lv_obj_set_style_text_color(l, lv_color_hex(kDim), 0);
        lv_obj_set_pos(l, 8, kDrawerBarY + 6);
    }
    BarButton(472, art::kLaneW - 476, "RESET SKILLS", kMagenta, kActSkillReset, 0, true);
}

// PR D: the quest log. ACTIVE / AVAILABLE / DONE views, rows with the marker,
// title, progress and giver; the selected row shows the objective and the
// rewards; TRACK / ACCEPT / TURN IN / ABANDON in the bottom bar. Opened from an
// NPC it lists that NPC's quests first (SHOW ALL clears the filter).
void RpgPage::BuildQuest() {
    progress::QState st[progress::kQuestCount] = {};
    int prog[progress::kQuestCount] = {};
    int tracked = -1, zone = 0, level = 1, active = 0;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        for (int q = 0; q < progress::kQuestCount; q++) {
            st[q] = eng.QuestState(q);
            prog[q] = eng.QuestProgress(q);
        }
        tracked = eng.tracked_quest();
        zone = eng.zone();
        level = eng.level();
        active = eng.active_quests();
    });
    char text[208];
    if (quest_role_ >= 0) {
        snprintf(text, sizeof(text), "%s's quests in %s   (tap: SHOW ALL)", kNpcRoleTable[quest_role_].name,
                 v2::kZoneDefs[zone].name);
        DrawerRow(text, kMagenta, kActShowAll, 0, true);
    }
    auto in_view = [&](int q) {
        if (quest_role_ >= 0) {
            return progress::kQuests[q].giver == quest_role_ && progress::kQuests[q].zone == zone &&
                   st[q] != progress::QState::kLocked && st[q] != progress::QState::kDone;
        }
        switch (quest_view_) {
            case QuestView::kActive: return st[q] == progress::QState::kActive || st[q] == progress::QState::kReady;
            case QuestView::kAvailable:
                // Available now, plus locked ones within 5 levels (greyed, with the reason).
                return st[q] == progress::QState::kAvailable ||
                       (st[q] == progress::QState::kLocked && progress::kQuests[q].min_level <= level + 5 &&
                        progress::kQuests[q].min_level > level &&
                        (progress::kQuests[q].prereq < 0 || st[progress::kQuests[q].prereq] == progress::QState::kDone));
            case QuestView::kDone: return st[q] == progress::QState::kDone;
        }
        return false;
    };
    int shown = 0;
    // Ready first, then the rest in catalog order.
    for (int pass = 0; pass < 2; pass++) {
        for (int q = 0; q < progress::kQuestCount; q++) {
            if (!in_view(q) || (pass == 0) != (st[q] == progress::QState::kReady)) continue;
            shown++;
            const progress::QuestDef& d = progress::kQuests[q];
            const char* mark = st[q] == progress::QState::kReady       ? "?"
                               : st[q] == progress::QState::kAvailable ? "!"
                               : st[q] == progress::QState::kActive    ? "..."
                               : st[q] == progress::QState::kDone      ? "OK"
                                                                       : "Lv";
            char right[24];
            if (st[q] == progress::QState::kLocked) {
                snprintf(right, sizeof(right), "from Lv %d", d.min_level);
            } else if (st[q] == progress::QState::kDone) {
                snprintf(right, sizeof(right), "done");
            } else {
                snprintf(right, sizeof(right), "%d/%u", prog[q], d.count);
            }
            snprintf(text, sizeof(text), "%s %s%s  [%s]  %s  -  %s, %s", mark, q == tracked ? "> " : "", d.title,
                     progress::kQuestKindNames[static_cast<int>(d.kind)], right, kNpcRoleTable[d.giver].name,
                     v2::kZoneDefs[d.zone].name);
            const uint32_t color = st[q] == progress::QState::kReady       ? kCyan
                                   : st[q] == progress::QState::kAvailable ? kYellow
                                   : st[q] == progress::QState::kActive    ? kText
                                   : st[q] == progress::QState::kDone      ? kGreen
                                                                           : kDim;
            lv_obj_t* row = DrawerRow(text, color, kActQuestSel, q, st[q] != progress::QState::kLocked);
            if (quest_sel_ == q) {
                lv_obj_set_style_border_width(row, 2, 0);
                // Detail row: objective, gold progress bar, rewards.
                char obj[72];
                progress::ObjectiveText(q, obj, sizeof(obj));
                char reward[112];
                const unsigned long exp = static_cast<unsigned long>(progress::RewardExp(q));
                if (d.item_num > 0) {
                    char item[32];
                    ItemName(static_cast<uint16_t>(v2::ItemKey(v2::ItemId{v2::ItemClass::kConsumable, d.item_num})),
                             item, sizeof(item));
                    snprintf(reward, sizeof(reward), "+%lu EXP  %u scrap  %ux %s  %u CR", exp, d.scrap, d.item_count,
                             item, d.coins);
                } else {
                    snprintf(reward, sizeof(reward), "+%lu EXP  %u scrap  %u CR", exp, d.scrap, d.coins);
                }
                snprintf(text, sizeof(text), "   %s   |   %s", obj, reward);
                lv_obj_t* det = DrawerRow(text, kText, 0, 0, true);
                lv_obj_set_style_border_width(det, 0, 0);
                if (d.count > 1 && st[q] != progress::QState::kLocked) {
                    lv_obj_t* bar = lv_obj_create(det);
                    Plain(bar, 0x3A2E10);
                    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_set_size(bar, art::kLaneW - 40, 3);
                    lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, 0, 2);
                    lv_obj_t* fill = lv_obj_create(bar);
                    Plain(fill, 0xF9A825);
                    lv_obj_remove_flag(fill, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_set_size(fill, (art::kLaneW - 40) * std::min<int>(prog[q], d.count) / d.count, 3);
                }
            }
        }
    }
    if (shown == 0) {
        const char* empty = quest_role_ >= 0                          ? "Nothing new here right now"
                            : quest_view_ == QuestView::kActive    ? "No active quests: see AVAILABLE (! over NPCs)"
                            : quest_view_ == QuestView::kAvailable ? "Nothing available yet: level up or finish a quest"
                                                                   : "No quests done yet";
        DrawerRow(empty, kDim, 0, 0, false);
    }
    // Bottom bar: the three views (left), the selected quest's actions (right).
    static constexpr const char* kViews[3] = {"ACTIVE", "AVAIL", "DONE"};
    for (int v = 0; v < 3; v++) {
        snprintf(text, sizeof(text), v == 0 ? "%s %d/4" : "%s", kViews[v], active);
        lv_obj_t* b = BarButton(4 + v * 86, 84, text, quest_role_ < 0 && static_cast<int>(quest_view_) == v ? kYellow : kDim,
                                kActQuestFilter, v, true);
        if (quest_role_ < 0 && static_cast<int>(quest_view_) == v) lv_obj_set_style_bg_color(b, lv_color_hex(0x1A2238), 0);
    }
    const int q = quest_sel_;
    if (q >= 0 && q < progress::kQuestCount) {
        switch (st[q]) {
            case progress::QState::kAvailable: BarButton(266, 370, "ACCEPT", kYellow, kActQuestAccept, q, active < 4); break;
            case progress::QState::kReady:
                BarButton(266, 250, "TURN IN", kCyan, kActQuestTurnIn, q, zone == progress::kQuests[q].zone);
                BarButton(520, 116, "ABANDON", kRed, kActQuestAbandon, q, true);
                break;
            case progress::QState::kActive:
                BarButton(266, 250, q == tracked ? "UNTRACK" : "TRACK", kCyan, kActQuestTrack, q, true);
                BarButton(520, 116, "ABANDON", kRed, kActQuestAbandon, q, true);
                break;
            default: break;
        }
    }
}

// ================================================================= tick

void RpgPage::OnShown() {
    last_us_ = 0;
    // PR #72: a finger still "down" from before the tab was left (the release
    // went to another view) must not keep walking on return.
    input_.Cancel();
    RpgGame::GetInstance().Run([](Engine& eng) { eng.SetHold(0); });
}

// PR #72: the release that ends a press can be lost (the finger left the
// panel during a slow frame, the event went elsewhere). If LVGL's pointer
// reads released while the mapper still holds a control, release it here.
//
// PR #75: with a slow frame (render 45 ms, tick gap 140 ms) the touch timer may
// not have run since the finger lifted, so the engine would step the whole
// catch-up with the old hold ("the direction feels stuck"). While a D-pad
// direction is held, read the panel once right before the step
// (lv_indev_read: the release event, if any, reaches OnLaneEvent now).
void RpgPage::ReleaseIfLifted(uint32_t now) {
    if (input_.active() == controls::Control::kNone) return;
    for (lv_indev_t* i = lv_indev_get_next(nullptr); i != nullptr; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) != LV_INDEV_TYPE_POINTER) continue;
        if (input_.active() == controls::Control::kDpad) {
            lv_indev_read(i);
            if (input_.active() == controls::Control::kNone) {
                fresh_releases_++;
                return;
            }
        }
        if (lv_indev_get_state(i) == LV_INDEV_STATE_RELEASED) {
            input_.Up(now);
            stuck_releases_++;
        }
        return;
    }
}

// PR #74: which source moved the hero while no direction was held. Summed for
// `UI frame`; a line is logged (at most every 2 s) whenever anything but a
// jump / ledge carry did it, so the board log names the source at once.
void RpgPage::AddIdleMotion(const MoveStats& m) {
    auto add = [](uint16_t& a, uint16_t b) { a = static_cast<uint16_t>(a + b); };
    add(move_stats_.idle_carry, m.idle_carry);
    add(move_stats_.idle_knock, m.idle_knock);
    add(move_stats_.idle_evade, m.idle_evade);
    add(move_stats_.idle_other, m.idle_other);
    add(move_stats_.knock_steps, m.knock_steps);
    if (m.idle_carry + m.idle_knock + m.idle_evade + m.idle_other != 0) move_stats_.last_idle_vx = m.last_idle_vx;
    const uint32_t now = lv_tick_get();
    if (m.idle_other + m.idle_knock + m.idle_evade == 0 || now - idle_log_ms_ < 2000) return;
    idle_log_ms_ = now;
    const char* src = m.idle_other  ? "other"
                      : m.idle_knock ? "knockback"
                                     : "evade";
    ESP_LOGI(TAG, "RPG move: vx %d px/s with no direction held (source %s; carry %u knock %u evade %u other %u)",
             m.last_idle_vx, src, unsigned(m.idle_carry), unsigned(m.idle_knock), unsigned(m.idle_evade),
             unsigned(m.idle_other));
}

// PR #74: once per NPC role per zone, when its SD art is missing / bad (the
// cache's own "UI diag: RPG asset ..." line names the files it tried).
void RpgPage::LogNpcFallback(int role, int state) {
    if (role < 0 || role >= kNpcRoles || npc_logged_[role] == state) return;
    npc_logged_[role] = static_cast<int8_t>(state);
    ESP_LOGI(TAG, "UI diag: RPG asset npc_%s (%s) -> built-in NPC art (file missing or rejected, see the "
                  "cache line above; alias npc_%s= or npcs/n_%03d.bin)",
             kNpcRoleTable[role].key, kNpcRoleTable[role].name, kNpcRoleTable[role].key, role + 1);
}

// PR #77: at most one line every 2 s. Raw = LVGL's pointer (screen px) and
// its state; lane = the mapper's last sample (view px).
void RpgPage::LogHold(const char* why, int zone, uint32_t now) {
    if (now - hold_log_ms_ < 2000 && hold_log_ms_ != 0) return;
    hold_log_ms_ = now == 0 ? 1 : now;
    lv_point_t p = {0, 0};
    bool pressed = false;
    for (lv_indev_t* i = lv_indev_get_next(nullptr); i != nullptr; i = lv_indev_get_next(i)) {
        if (lv_indev_get_type(i) != LV_INDEV_TYPE_POINTER) continue;
        lv_indev_get_point(i, &p);
        pressed = lv_indev_get_state(i) == LV_INDEV_STATE_PRESSED;
        break;
    }
    const controls::Dir d = input_.dir();
    const char* dn = d == controls::Dir::kLeft    ? "LEFT"
                     : d == controls::Dir::kRight ? "RIGHT"
                     : d == controls::Dir::kUp    ? "UP"
                     : d == controls::Dir::kDown  ? "DOWN"
                                                  : "none";
    const int z = std::clamp(zone, 0, v2::kZones - 1);
    ESP_LOGI(TAG, "RPG hold: %s: dpad_dir %s, raw x %d y %d %s, lane x %d y %d, held %u ms, zone %s (%s)", why, dn,
             static_cast<int>(p.x), static_cast<int>(p.y), pressed ? "pressed" : "released", input_.last_x(),
             input_.last_y(), static_cast<unsigned>(input_.HeldFor(now)), v2::kZoneDefs[z].id, v2::kZoneDefs[z].name);
}

// PR #77: which hero strip is drawn and whether the weapon overlay is on it.
// Logged once per change (strip file / frames, class look, weapon, overlay);
// nothing while the hero or the weapon is still loading.
void RpgPage::LogHero(const Engine& eng, const char* hero_path, int hero_state, const char* weapon_path,
                      int overlay) {
    const auto hs = static_cast<assets::LoadState>(hero_state);
    if (hs == assets::LoadState::kLoading || hs == assets::LoadState::kUnloaded || overlay == 3) return;
    const int frames = assets_.sd_hero.ok() ? index::FramesOf(assets_.sd_hero.w, assets_.sd_hero.h) : 0;
    uint32_t sig = 2166136261u;
    auto mix = [&sig](uint32_t v) { sig = (sig ^ v) * 16777619u; };
    for (const char* q = hero_path; q != nullptr && *q; q++) mix(static_cast<uint8_t>(*q));
    mix(static_cast<uint32_t>(frames));
    mix(eng.save().weapon);
    mix(static_cast<uint32_t>(overlay));
    mix(static_cast<uint32_t>(hero_state));
    if (sig == hero_diag_sig_) return;
    hero_diag_sig_ = sig;
    hero_frames_ = frames;
    auto rel = [](const char* full) {
        const char* r = full != nullptr ? strstr(full, "rpg_assets/") : nullptr;
        return r != nullptr ? r + 11 : (full != nullptr && full[0] != 0 ? full : "-");
    };
    char strip[72];
    if (!assets_.sd_hero.ok()) {
        snprintf(strip, sizeof(strip), "%s missing -> built-in hero", hero_path[0] ? rel(hero_path) : "none");
    } else if (frames >= index::kHeroStripFrames) {
        snprintf(strip, sizeof(strip), "%s %d frames %dx%d (motion strip)", rel(hero_path), frames,
                 assets_.sd_hero.h, assets_.sd_hero.h);
    } else {
        snprintf(strip, sizeof(strip), "%s single %dx%d (tier art, weapon may be painted in)", rel(hero_path),
                 assets_.sd_hero.w, assets_.sd_hero.h);
    }
    const char* ov = overlay == 0 ? "skipped (unarmed)" : overlay == 1 ? "ok (sd icon)" : "ok (built-in icon)";
    char wpn[40];
    if (overlay == 0) {
        snprintf(wpn, sizeof(wpn), "none");
    } else {
        snprintf(wpn, sizeof(wpn), "%u %s%s", static_cast<unsigned>(eng.save().weapon), rel(weapon_path),
                 overlay == 2 ? " (missing)" : "");
    }
    ESP_LOGI(TAG, "UI diag: RPG hero: strip %s, Lv %d %s tier %d%s, weapon %s, overlay %s", strip, eng.level(),
             ClassOf(eng.cls()).titles[std::clamp(eng.tier(), 0, kJobTiers - 1)], eng.tier(),
             index::NoviceLook(eng.cls(), eng.tier(), eng.level()) ? " (novice look)" : "", wpn, ov);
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
    const uint32_t now_ms = lv_tick_get();
    int ms = last_us_ == 0 ? static_cast<int>(kTickMs) : static_cast<int>((now - last_us_) / 1000);
    last_us_ = now;
    ms = std::clamp(ms, 0, 120);  // a long gap (tab hidden, lock) never fast-forwards a fight
    if (dirty_ && drawer_open_) {
        dirty_ = false;
        RebuildDrawer();
    }
    ReleaseIfLifted(now_ms);
    if (input_.active() == controls::Control::kDpad &&
        (input_.dir() == controls::Dir::kLeft || input_.dir() == controls::Dir::kRight)) {
        if (input_.last_x() >= controls::kDpadHit.x + controls::kDpadHit.w) {
            LogHold("slide-out past the pad", art_zone_, now_ms);
        } else if (input_.HeldFor(now_ms) > controls::kLongHoldMs) {
            LogHold("held > 1.5 s", art_zone_, now_ms);
        }
    }
    ApplyInput();  // a held direction / ATTACK reaches every step
    if (input_.active() == controls::Control::kNone && input_.HoldAt(now_ms) != 0) {
        move_stats_.idle_tap = static_cast<uint16_t>(move_stats_.idle_tap + 1);  // PR #74: short-tap walk
    }
    UiRequest req = UiRequest::kNone;
    int zone = 0, cls = 0, tier = 0, wpn = kNoItem;
    uint32_t accent = 0;
    uint32_t seq = 0;
    char msg[64] = {};
    bool walking = false;
    render::HudState hud;
    bool zone_changed = false;
    profile_.CountTick();
    const int64_t t_upd = esp_timer_get_time();
    RpgGame::GetInstance().Run([&](Engine& eng) {
        if (!drawer_open_) eng.Update(static_cast<uint32_t>(ms));
        Event ev;
        while (eng.TakeEvent(ev)) {
            fx_.OnEvent(ev, eng);
            if (ev.type == EventType::kZone) zone_changed = true;
            if (!sfx_) continue;
            switch (ev.type) {
                case EventType::kHit: sfx_(Sfx::kHit); break;
                case EventType::kShot: sfx_(Sfx::kButton); break;  // PR #73: the shot leaves the hand
                case EventType::kCrit: sfx_(Sfx::kCrit); break;
                case EventType::kHurt: sfx_(Sfx::kHurt); break;
                case EventType::kDodge: sfx_(Sfx::kDodge); break;
                case EventType::kLoot: sfx_(Sfx::kLoot); break;
                case EventType::kLevelUp: sfx_(Sfx::kLevel); break;
                case EventType::kDefeat: sfx_(Sfx::kDefeat); break;
                case EventType::kZone: sfx_(Sfx::kWorld); break;  // (zone_changed set above)
                case EventType::kAdvance: sfx_(Sfx::kPromote); break;
                case EventType::kBagFull: sfx_(Sfx::kButton); break;
                case EventType::kQuest: sfx_(ev.b == 3 ? Sfx::kLevel : ev.b == 2 ? Sfx::kLoot : Sfx::kButton); break;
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
        walking = eng.walking() || !eng.on_ground() || eng.shots_active() > 0;
        {
            const MoveStats m = eng.TakeMoveStats();
            move_stats_.left_steps = static_cast<uint16_t>(move_stats_.left_steps + m.left_steps);
            move_stats_.right_steps = static_cast<uint16_t>(move_stats_.right_steps + m.right_steps);
            move_stats_.turns = static_cast<uint16_t>(move_stats_.turns + m.turns);
            move_stats_.vx_against = static_cast<uint16_t>(move_stats_.vx_against + m.vx_against);
            move_stats_.screen_against = static_cast<uint16_t>(move_stats_.screen_against + m.screen_against);
            move_stats_.carried_jumps = static_cast<uint16_t>(move_stats_.carried_jumps + m.carried_jumps);
            AddIdleMotion(m);
        }
        seq = eng.message_seq();
        if (seq != msg_seq_) snprintf(msg, sizeof(msg), "%s", eng.message());
        // HUD values (drawn into the view by render::ComposeHud).
        hud.zone_name = eng.zone_def().name;
        hud.level = eng.level();
        hud.hp = eng.hp();
        hud.max_hp = std::max(1, eng.max_hp());
        hud.mp = eng.mp();
        hud.max_mp = std::max(1, eng.max_mp());
        hud.exp = eng.save().exp;
        hud.exp_next = std::max<uint32_t>(1, ExpToNext(eng.level()));
        hud.buff = eng.care_buff();
        bool adv = false;
        for (int c = 1; c < kPlayerClasses && !adv; c++) adv = eng.CanAdvance(static_cast<PlayerClass>(c)) == AdvanceWhy::kOk;
        hud.badge = eng.save().ap > 0 || adv;
        const SkillInfo sk = eng.active_skill();  // PR D: the equipped tree skill
        hud.skill_cd = eng.skill_cooldown();
        hud.skill_cd_max = std::max(1, static_cast<int>(sk.cooldown_ms));
        hud.skill_mp = sk.mp;
        hud.evade_cd = eng.evade_cooldown();
        hud.evade_cd_max = std::max(1, eng.evade_cooldown_max());
        // PR D quest tracker pill.
        const int tq = eng.tracked_quest();
        if (tq >= 0) {
            hud.quest_title = progress::kQuests[tq].title;
            hud.quest_prog = eng.QuestProgress(tq);
            hud.quest_count = progress::kQuests[tq].count;
            hud.quest_ready = eng.QuestState(tq) == progress::QState::kReady;
        }
        for (int q = 0; q < progress::kQuestCount; q++) {
            hud.quests_new += eng.QuestState(q) == progress::QState::kAvailable ? 1 : 0;
        }
        hud.hp_pots = eng.PotionCount(false);
        hud.mp_pots = eng.PotionCount(true);
        hud.airborne = !eng.on_ground() && !eng.climbing();
        hud.double_jump = eng.double_jump_unlocked();
    });
    profile_.Add(rpg::profile::kUpdate, esp_timer_get_time() - t_upd);
    hud.wallet = wallet_;
    if (req != UiRequest::kNone && !drawer_open_) {
        int role = -1;
        RpgGame::GetInstance().Run([&](Engine& eng) { role = eng.talk_role(); });
        SetDrawer(true, req == UiRequest::kZone    ? Tab::kZone
                        : req == UiRequest::kJob   ? Tab::kJob
                        : req == UiRequest::kStats ? Tab::kStats
                        : req == UiRequest::kSkill ? Tab::kSkill
                        : req == UiRequest::kQuest ? Tab::kQuest
                                                   : Tab::kGear);
        if (req == UiRequest::kQuest) {  // PR D: that NPC's quests first
            quest_role_ = role;
            quest_sel_ = -1;
        }
    }
    accent_ = accent;
    // PR #77: a map change ends the touch that led there (a thumb held through
    // the portal / the dark map load no longer walks on the new map: lift and
    // press again). The engine dropped its hold in EnterZone too.
    if (zone_changed) {
        if (input_.dir() != controls::Dir::kNone) LogHold("held across map change", zone, now_ms);
        input_.Cancel();
        RpgGame::GetInstance().Run([](Engine& eng) { eng.SetHold(0); });
        if (timer_ != nullptr) lv_timer_ready(timer_);
    }
    if (zone != art_zone_) {
        art_zone_ = zone;
        render::RebuildZone(pool_, zone, assets_);
    }
    if (cls != art_cls_ || tier != art_tier_) {
        art_cls_ = cls;
        art_tier_ = tier;
        render::RebuildHero(pool_, static_cast<PlayerClass>(cls), tier, assets_);
    }
    if (wpn != art_wpn_) {
        art_wpn_ = wpn;
        render::RebuildWeapon(pool_, static_cast<uint16_t>(wpn), assets_);
    }
    if (seq != msg_seq_) {
        msg_seq_ = seq;
        if (msg[0] != 0) {
            lv_label_set_text(msg_, msg);
            lv_obj_remove_flag(msg_, LV_OBJ_FLAG_HIDDEN);
            msg_until_us_ = now + 2500 * 1000;
        }
    }
    if (potion_fail_) {
        potion_fail_ = false;
        lv_label_set_text(msg_, "No potion of that kind in the bag");
        lv_obj_remove_flag(msg_, LV_OBJ_FLAG_HIDDEN);
        msg_until_us_ = now + 2500 * 1000;
    }
    if (msg_until_us_ != 0 && now > msg_until_us_) {
        msg_until_us_ = 0;
        lv_obj_add_flag(msg_, LV_OBJ_FLAG_HIDDEN);
    }
    fx_.Tick(drawer_open_ ? 0 : ms);
    map_fade_.Begin(zone);
    map_fade_.Advance(drawer_open_ ? 0 : ms);
    // Pressed skins: held controls + the kFlashMs echo of a quick tap.
    for (int c = 1; c < controls::kControls; c++) {
        if (input_.Pressed(static_cast<controls::Control>(c), now_ms)) {
            hud.pressed = static_cast<uint16_t>(hud.pressed | render::PressedBit(static_cast<controls::Control>(c)));
        }
    }
    hud.dir = input_.dir();
    const bool flashing = hud.pressed != 0;
    // PR #54: idle view (nothing moving, wake word listening, no scene touch
    // for 5 s) composed every 12th tick (~2 fps); the engine above still
    // stepped. PR #55: the reason it is off is kept for `UI frame`.
    const bool animating = walking || input_.HoldAt(now_ms) != 0 || input_.attack_held() || flashing ||
                           fx_.Busy() || map_fade_.Dim() > 0;
    idle_block_ = framepolicy::IdleBlockOf(wake_ok_, false, since_touch_ms_, combat_, animating, drawer_open_);
    still_ticks_ = (animating || combat_) ? 0 : std::min(still_ticks_ + 1, 1000);
    if (drawer_open_) return;  // the drawer covers the view: no need to compose
    if (!compose_.Due(idle_redraw())) return;
    const int64_t t_lane = esp_timer_get_time();
    {
        auto hold = RpgCache::GetInstance().Hold();  // SD pixels stay put while composing
        RpgGame::GetInstance().Run([&](Engine& eng) {
            FillSdArt(eng);
            render::ComposeLane(frame_, eng, assets_, fx_, tick_);
        });
    }
    const int64_t t_hud = esp_timer_get_time();
    profile_.Add(rpg::profile::kLane, t_hud - t_lane);
    render::ComposeHud(frame_, hud, assets_);
    const int64_t t_hash = esp_timer_get_time();
    profile_.Add(rpg::profile::kHud, t_hash - t_hud);
    // PR #48: FULL render redraws the whole screen per invalidation; skip a
    // view frame identical to the last one. PR #72 / #73: only worth hashing
    // (a 192 KB PSRAM read) in the idle throttle or after 1 s standing still.
    // PR #74: HashPolicy backs off while a "still" view keeps changing.
    if (!hash_policy_.Want(idle_redraw(), still_ticks_)) {
        profile_.CountHashSkip();
        lane_gate_.Reset();  // the next still frame is compared afresh
        lv_obj_invalidate(lane_);
        return;
    }
    const bool changed =
        lane_gate_.Changed(audioguard::HashFrame(frame_, static_cast<size_t>(art::kLaneW) * art::kLaneH), false);
    profile_.Add(rpg::profile::kHash, esp_timer_get_time() - t_hash);
    hash_policy_.Result(idle_redraw(), changed);
    if (changed) {
        lv_obj_invalidate(lane_);
    } else {
        profile_.CountHashSame();
    }
}

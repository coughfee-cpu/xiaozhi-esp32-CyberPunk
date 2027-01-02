#include "rpg_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "rpg_cache.h"
#include "rpg_data.h"
#include "rpg_drawer_layout.h"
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


}  // namespace

// ================================================================= build

lv_obj_t* RpgPage::MakeButton(lv_obj_t* parent, int x, int y, int w, int h, const char* text, uint32_t color) {
    lv_obj_t* b = lv_button_create(parent);
    Plain(b, kPanel);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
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
    hud_px_ = static_cast<uint16_t*>(heap_caps_malloc(kHudKitPixels * sizeof(uint16_t), MALLOC_CAP_SPIRAM));  // PR D.1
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
    // PR D.1: transparent: its picture is the canvas in frame_ (ComposeDrawerCanvas).
    drawer_ = lv_obj_create(page_);
    Plain(drawer_, kPanel);
    lv_obj_set_style_bg_opa(drawer_, LV_OPA_TRANSP, 0);
    lv_obj_set_pos(drawer_, 0, 0);
    lv_obj_set_size(drawer_, art::kLaneW, art::kLaneH);
    lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
}

// Built-in item icons (procedural, colour-keyed): 4 weapon classes, HP / MP
// items. PR D.1: drawn on the drawer canvas only for a file the card lacks.
void RpgPage::BuildIcons() {
    static constexpr int kWeaponArt[v2::kWeaponClasses] = {2, 1, 3, 6};
    for (int s = 0; s < kIconSlots; s++) {
        uint16_t* dst = icons_ + s * kIconPx;
        if (s < v2::kWeaponClasses) {
            art::DrawWeapon(dst, kWeaponArt[s]);
        } else {
            art::DrawLootIcon(dst, static_cast<int>(art::LootCat::kDataSnack), s - v2::kWeaponClasses);
        }
    }
}

render::Img RpgPage::ProcIcon(uint16_t key) const {
    const v2::ItemId id = v2::ItemFromKey(key);
    const int s = v2::IsWeapon(id.cls) ? static_cast<int>(id.cls) : v2::kWeaponClasses + (RestoresMp(id.num) ? 1 : 0);
    render::Img r;
    r.px = icons_ + s * kIconPx;
    r.w = r.h = r.stride = art::kWeaponIcon;
    return r;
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
    if (open != drawer_open_) RpgGame::GetInstance().SetDrawerOpen(open);  // PR D.1: close flushes a held save
    drawer_sig_ = 0;  // D.2: opening (or reopening) always builds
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
            self->gear_page_ = 0;
            self->skill_page_ = 0;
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
        case kActGearPage:
            self->gear_page_++;  // wraps in BuildGear (ClampPage / NextPage)
            self->sel_ = -1;
            break;
        case kActSkillPage:
            self->skill_page_++;
            self->skill_sel_ = -1;
            break;
        default: break;
    }
    // PR D.1: drawer saves wait for 2.5 s without a tap (or the drawer closing).
    RpgGame::GetInstance().NoteDrawerAction();
    self->dirty_ = true;
}

// ================================================================= drawer
//
// PR D.1: the drawer is a canvas. Every fixed piece of chrome (the kit window,
// steel buttons / tabs / cards, the GEAR grid + slots, banners, tab icons,
// item sprites, kit frames) is drawn into frame_ by ComposeDrawerCanvas once
// per rebuild (tab / page / selection change) and whenever a pending item
// sprite arrives. The LVGL widgets on top are transparent hit areas + labels:
// no radius, no fill, a 1 px border only on scrolling rows, a border only in
// the pressed state on buttons. Tick doesn't compose the view while the
// drawer is open, so an idle drawer sends no frames.

void RpgPage::AddChrome(CKind kind, int x, int y, int w, int h, render::Chrome state, uint16_t color, uint16_t arg) {
    if (chrome_n_ >= kMaxChrome) return;
    ChromeBox& c = chrome_[chrome_n_++];
    c.x = static_cast<int16_t>(x);
    c.y = static_cast<int16_t>(y);
    c.w = static_cast<int16_t>(w);
    c.h = static_cast<int16_t>(h);
    c.kind = kind;
    c.state = state;
    c.color = color;
    c.arg = arg;
}

// A label straight on the drawer (no container), clipped to `w`.
lv_obj_t* RpgPage::CanvasLabel(int x, int y, int w, const char* text, uint32_t color) {
    lv_obj_t* l = lv_label_create(drawer_);
    lv_label_set_text(l, text);
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

// A transparent hit area (pressed: a 2 px border) on the drawer.
lv_obj_t* RpgPage::HitArea(int x, int y, int w, int h, uint8_t action, int arg) {
    lv_obj_t* b = lv_button_create(drawer_);
    lv_obj_remove_style_all(b);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_anim_duration(b, 0, 0);
    lv_obj_set_style_border_width(b, 2, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(b, lv_color_hex(kText), LV_STATE_PRESSED);
    lv_obj_add_flag(b, LV_OBJ_FLAG_PRESS_LOCK);
    if (action != 0) {
        lv_obj_set_user_data(b, reinterpret_cast<void*>(Pack(action, arg)));
        lv_obj_add_event_cb(b, OnDrawer, LV_EVENT_CLICKED, this);
    }
    return b;
}

lv_obj_t* RpgPage::CanvasButton(int x, int y, int w, int h, const char* text, uint32_t color, uint8_t action, int arg,
                                render::Chrome state, uint32_t edge) {
    AddChrome(CKind::kSteel, x, y, w, h, state, edge != 0 ? art::Rgb(edge) : 0);
    lv_obj_t* b = HitArea(x, y, w, h, action, arg);
    if (text != nullptr && text[0] != 0) {
        lv_obj_t* l = lv_label_create(b);
        lv_label_set_text(l, text);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l, w - 10);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
        lv_obj_center(l);
    }
    return b;
}

// A row of a scrolling list (ZONE / CLASS / STATS / QUEST): transparent over
// the canvas inset, 1 px border, no radius (cheap in FULL render mode).
lv_obj_t* RpgPage::DrawerRow(const char* text, uint32_t color, uint8_t action, int arg, bool enabled) {
    lv_obj_t* row = lv_button_create(drawer_list_);
    FastRow(row);
    lv_obj_set_size(row, art::kLaneW - 16, 28);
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
    // Refused actions stay tappable: the engine names the reason in the log.
    return CanvasButton(x, kDrawerBarY, w, 30, text, enabled ? color : kDim, action, arg,
                        enabled ? render::Chrome::kNormal : render::Chrome::kDisabled, enabled ? color : 0);
}

namespace {
render::Img KitImg(int id) {
    render::Img r;
    const RpgCache::Image* u = RpgCache::GetInstance().Ui(id);
    if (u == nullptr || !u->ok()) return r;
    r.px = u->px;
    r.w = u->w;
    r.h = u->h;
    r.stride = u->w;
    return r;
}
}  // namespace

// PR D.1: the kit pieces the HUD and the drawer draw scaled, built once into
// hud_px_ (box filter: no nearest-neighbour dropouts). A piece that already
// fits is used as is (no copy). Missing pieces stay empty: the drawn art.
void RpgPage::BuildHudKit() {
    if (hud_kit_done_ || hud_px_ == nullptr || !RpgCache::GetInstance().ui_done()) return;
    hud_kit_done_ = true;
    int used = 0;
    auto fit = [&](const render::Img& src, int max_w, int max_h) {
        render::Img out;
        if (!src.ok()) return out;
        if (src.w <= max_w && src.h <= max_h) return src;
        int dw = 0, dh = 0;
        render::FitSize(src.w, src.h, max_w, max_h, &dw, &dh);
        if (dw <= 0 || used + dw * dh > kHudKitPixels) return out;
        out = render::ScaleBox(src, hud_px_ + used, dw, dh);
        used += dw * dh;
        return out;
    };
    auto scaled = [&](const render::Img& src, int dw, int dh) {
        render::Img out;
        if (!src.ok() || used + dw * dh > kHudKitPixels) return out;
        out = render::ScaleBox(src, hud_px_ + used, dw, dh);
        used += dw * dh;
        return out;
    };
    // Quick bar: SKILL gears, HP potion, MP potion (red -> blue), MENU bag.
    static constexpr uikit::Id kSlotKit[controls::kSlots] = {uikit::kBtnGears, uikit::kBtnPotion, uikit::kBtnPotion,
                                                              uikit::kBtnBag};
    for (int i = 0; i < controls::kSlots; i++) {
        const controls::Rect area = controls::SlotIconArea(controls::SlotSkin(i));
        const render::Img src = KitImg(kSlotKit[i]);
        int dw = 0, dh = 0;
        render::FitSize(src.w, src.h, area.w, area.h, &dw, &dh);
        assets_.hud_slot[i] = src.ok() ? scaled(src, dw, dh) : render::Img{};
        if (i == 2 && assets_.hud_slot[i].ok()) {
            render::SwapRedBlue(const_cast<uint16_t*>(assets_.hud_slot[i].px), dw * dh);
        }
    }
    const controls::Rect act[3] = {controls::InnerOf(controls::kJumpSkin, true),
                                   controls::InnerOf(controls::kEvadeSkin, true),
                                   controls::InnerOf(controls::kAttackSkin, true)};
    static constexpr uikit::Id kActKit[3] = {uikit::kBtnJump, uikit::kBtnEvade, uikit::kBtnSword};
    for (int i = 0; i < 3; i++) assets_.hud_act[i] = fit(KitImg(kActKit[i]), act[i].w, act[i].h);
    static constexpr uikit::Id kBars[3] = {uikit::kBarHp, uikit::kBarMp, uikit::kBarXp};
    for (int i = 0; i < 3; i++) {
        const render::Img src = KitImg(kBars[i]);
        const int w = controls::kBars.w, h = controls::kBars.h / 3;
        if (!src.ok() || used + 2 * w * h > kHudKitPixels) continue;
        render::BuildBar(src, hud_px_ + used, hud_px_ + used + w * h, w, h, &assets_.bar_full[i], &assets_.bar_empty[i]);
        used += 2 * w * h;
    }
    assets_.wallet_coin = scaled(KitImg(uikit::kCoin), 8, 8);
    static constexpr uikit::Id kTabKit[kTabs] = {uikit::kBtnShield, uikit::kBtnHeart, uikit::kBtnGears,
                                                 uikit::kBtnScroll, uikit::kBtnSword,  uikit::kBtnJump};
    for (int i = 0; i < kTabs; i++) tab_icon_[i] = scaled(KitImg(kTabKit[i]), 18, 18);
    static constexpr uikit::Id kReward[3] = {uikit::kCoin, uikit::kPouch, uikit::kStar};
    for (int i = 0; i < 3; i++) reward_icon_[i] = scaled(KitImg(kReward[i]), 12, 12);
    ESP_LOGI(TAG, "UI diag: RPG hud kit %s, %d px pre-scaled (of %d)",
             assets_.bar_full[0].ok() ? "bars + icons" : "icons only (no bar art)", used, kHudKitPixels);
}

// The whole drawer picture into frame_: the kit window (9-slice, cached once
// in win_px_), then the chrome list in order. Item sprites come from RpgCache
// under its Hold; one still loading leaves its slot empty (rule 35: never the
// built-in icon for a moment) and drawer_pending_ asks Tick to redo it.
void RpgPage::ComposeDrawerCanvas() {
    if (frame_ == nullptr) return;
    const size_t n = static_cast<size_t>(art::kLaneW) * art::kLaneH;
    const render::Img win = KitImg(uikit::kWindow);
    if (win.ok() && win_px_ == nullptr) {
        win_px_ = static_cast<uint16_t*>(heap_caps_malloc(n * sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    }
    if (win.ok() && win_px_ != nullptr) {
        if (!win_ready_) {
            win_ready_ = true;
            for (size_t i = 0; i < n; i++) win_px_[i] = art::Rgb(kPanel);
            render::DrawNineSlice(win_px_, art::kLaneW, art::kLaneH, win, uikit::kWindowCorner, 0, 0, art::kLaneW,
                                  art::kLaneH, uikit::kWindowCrestHalf);
        }
        memcpy(frame_, win_px_, n * sizeof(uint16_t));
    } else {
        for (size_t i = 0; i < n; i++) frame_[i] = art::Rgb(kPanel);
        render::OutlineRect(frame_, 0, 0, art::kLaneW, art::kLaneH, 1, art::Rgb(kMagenta));
    }
    const render::Img steel = KitImg(uikit::kSteelPanel);
    const render::Img grid = KitImg(uikit::kGridPanel);
    const render::Img banner = KitImg(uikit::kBanner);
    static constexpr uikit::Id kFrames[3] = {uikit::kFrameLock, uikit::kFrameCircuit, uikit::kFrameGold};
    drawer_pending_ = false;
    int sd = 0, builtin = 0, loading = 0;
    auto& cache = RpgCache::GetInstance();
    auto hold = cache.Hold();
    for (int i = 0; i < chrome_n_; i++) {
        const ChromeBox& c = chrome_[i];
        const controls::Rect r{c.x, c.y, c.w, c.h};
        switch (c.kind) {
            case CKind::kSteel: render::DrawSteel(frame_, steel, c.x, c.y, c.w, c.h, c.state, c.color); break;
            case CKind::kInset: render::DarkenRect(frame_, c.x, c.y, c.w, c.h, 1); break;
            case CKind::kGrid: render::DrawGridFrame(frame_, grid, c.x, c.y, c.w, c.h); break;
            case CKind::kSlot: render::DrawSlot(frame_, grid, c.x, c.y, c.state, c.color); break;
            case CKind::kBanner: render::DrawBanner(frame_, banner, c.x, c.y, c.w); break;
            case CKind::kTabIcon:
                if (c.arg < kTabs) render::BlitCentered(frame_, tab_icon_[c.arg], r);
                break;
            case CKind::kKitIcon:
                if (c.arg < 3) {
                    render::BlitCentered(frame_, KitImg(kFrames[c.arg]), r);
                } else if (c.arg >= 10 && c.arg < 13) {
                    render::BlitCentered(frame_, reward_icon_[c.arg - 10], r);
                }
                break;
            case CKind::kDot: render::FillRect(frame_, c.x, c.y, c.w, c.h, c.color); break;
            case CKind::kItem:
            case CKind::kItemBig: {
                const int scale = c.kind == CKind::kItemBig ? 2 : 1;
                char path[v2::kPathMax];
                const v2::ItemId id = v2::ItemFromKey(c.arg);
                RpgCache::Image img;
                const assets::LoadState st = v2::ItemValid(id) && v2::ItemPath(id, path, sizeof(path))
                                                 ? cache.Sprite(path, false, &img)
                                                 : assets::LoadState::kMissing;
                render::Img art_img;
                if (st == assets::LoadState::kReady && img.ok()) {
                    art_img.px = img.px;
                    art_img.w = img.w;
                    art_img.h = img.h;
                    art_img.stride = img.w;
                    sd += scale == 1 ? 1 : 0;
                } else if (st == assets::LoadState::kMissing) {
                    art_img = ProcIcon(c.arg);
                    builtin += scale == 1 ? 1 : 0;
                } else {
                    loading++;
                    drawer_pending_ = true;
                    break;
                }
                if (!art_img.ok()) break;
                // Integer scale only, centred; an oversized icon is centred + clipped by Blit.
                const int s = std::max(1, std::min({scale, c.w / std::max(1, art_img.w), c.h / std::max(1, art_img.h)}));
                render::Blit(frame_, art::kLaneW, art::kLaneH, art_img, c.x + (c.w - art_img.w * s) / 2,
                             c.y + (c.h - art_img.h * s) / 2, s, false);
                break;
            }
        }
    }
    hold.unlock();
    if (tab_ == Tab::kGear) {
        // `UI diag: RPG items sd N built-in M loading L` once per change.
        const uint32_t sig = static_cast<uint32_t>(sd) | static_cast<uint32_t>(builtin) << 8 |
                             static_cast<uint32_t>(loading) << 16 | 1u << 24;
        if (sig != items_diag_sig_ && loading == 0) {
            items_diag_sig_ = sig;
            ESP_LOGI(TAG, "UI diag: RPG items: %d from SD (items/w_*.bin), %d built-in (missing on the card)", sd,
                     builtin);
        }
    }
    lv_obj_invalidate(lane_);
}

// D.2: the page state + engine values + save bytes the drawer prints.
uint32_t RpgPage::DrawerSigNow() {
    drawer::DrawerView v;
    v.tab = static_cast<int>(tab_);
    v.gear_page = gear_page_;
    v.sel = sel_;
    v.skill_page = skill_page_;
    v.skill_sel = skill_sel_;
    v.class_sel = class_sel_;
    v.quest_sel = quest_sel_;
    v.quest_role = quest_role_;
    uint32_t sig = 0;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        const int live[] = {eng.hp(), eng.max_hp(), eng.mp(), eng.max_mp(), eng.level(), eng.atk(),
                            static_cast<int>(eng.cls()), eng.tier(), static_cast<int>(wallet_)};
        const SaveData& sd = eng.save();
        sig = drawer::DrawerSignature(v, live, static_cast<int>(sizeof(live) / sizeof(live[0])),
                                      reinterpret_cast<const uint8_t*>(&sd), sizeof(sd));
    });
    return sig;
}

void RpgPage::RebuildDrawer() {
    const int64_t t0 = esp_timer_get_time();
    drawer_built_ = true;
    // D.2: build while hidden: deleting and creating ~50 widgets sent one
    // invalidation request each (431-486 per rebuild in the PR #80 log); a
    // hidden parent sends none, and showing it again invalidates once.
    lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clean(drawer_);
    chrome_n_ = 0;
    drawer_list_ = nullptr;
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
        const int x = 4 + i * (kTabW + 2);
        lv_obj_t* b = CanvasButton(x, drawer::kTabY, kTabW, drawer::kTabH, nullptr, 0, kActTab, static_cast<int>(t),
                                   on ? render::Chrome::kActive : render::Chrome::kNormal, on ? kYellow : 0);
        const bool icon = tab_icon_[i].ok();
        if (icon) AddChrome(CKind::kTabIcon, x + 4, drawer::kTabY + 6, 18, 18, render::Chrome::kNormal, 0,
                            static_cast<uint16_t>(i));
        lv_obj_t* l = lv_label_create(b);
        lv_label_set_text(l, kNames[i]);
        lv_obj_set_style_text_color(l, lv_color_hex(on ? kYellow : kDim), 0);
        lv_obj_align(l, icon ? LV_ALIGN_LEFT_MID : LV_ALIGN_CENTER, icon ? 26 : 0, 0);
        if (dot[i]) AddChrome(CKind::kDot, x + kTabW - 10, drawer::kTabY + 5, 5, 5, render::Chrome::kNormal,
                              art::Rgb(i == 3 ? kCyan : kYellow));
    }
    CanvasButton(art::kLaneW - 50, drawer::kTabY, 46, drawer::kTabH, "X", kRed, kActClose, 0, render::Chrome::kNormal,
                 kRed);
    if (tab_ != Tab::kGear && tab_ != Tab::kSkill) {
        // Scrolling list over a darkened inset of the window.
        const int list_h = tab_ == Tab::kQuest && quest_sel_ >= 0 ? drawer::kQuestDetail.y - kDrawerListY - 2 : kDrawerListH;
        AddChrome(CKind::kInset, 4, kDrawerListY, art::kLaneW - 8, list_h);
        drawer_list_ = lv_obj_create(drawer_);
        Plain(drawer_list_, kPanel);
        lv_obj_set_style_bg_opa(drawer_list_, LV_OPA_TRANSP, 0);
        lv_obj_set_pos(drawer_list_, 4, kDrawerListY);
        lv_obj_set_size(drawer_list_, art::kLaneW - 8, list_h);
        lv_obj_add_flag(drawer_list_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(drawer_list_, LV_DIR_VER);
        lv_obj_remove_flag(drawer_list_, LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_set_flex_flow(drawer_list_, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(drawer_list_, 2, 0);
    }
    switch (tab_) {
        case Tab::kGear: BuildGear(); break;
        case Tab::kZone: BuildZone(); break;
        case Tab::kJob: BuildJob(); break;
        case Tab::kStats: BuildStats(); break;
        case Tab::kSkill: BuildSkill(); break;
        case Tab::kQuest: BuildQuest(); break;
    }
    if (tab_ == Tab::kZone || tab_ == Tab::kJob || tab_ == Tab::kStats) {
        // Bottom row: the red banner with the tab's title + a short summary.
        char text[96] = {};
        int ap = 0, sp = 0, level = 1;
        const char* where = "";
        const char* title = "";
        RpgGame::GetInstance().Run([&](Engine& eng) {
            ap = eng.save().ap;
            sp = eng.save().sp;
            level = eng.level();
            where = eng.zone_def().name;
            title = kClassTable[static_cast<int>(eng.cls())].titles[eng.tier()];
        });
        AddChrome(CKind::kBanner, 4, kDrawerBarY + 6, 150, 18);
        lv_obj_t* bl = CanvasLabel(4, kDrawerBarY + 7, 150, tab_ == Tab::kZone ? "METRO" : tab_ == Tab::kJob ? "CLASS" : "STATS",
                                   kText);
        lv_obj_set_style_text_align(bl, LV_TEXT_ALIGN_CENTER, 0);
        if (tab_ == Tab::kStats) {
            AddChrome(CKind::kKitIcon, 162, kDrawerBarY + 9, 12, 12, render::Chrome::kNormal, 0, 12);  // star
            snprintf(text, sizeof(text), "AP %d   SP %d   Lv %d", ap, sp, level);
        } else if (tab_ == Tab::kZone) {
            snprintf(text, sizeof(text), "You are in %s", where);
        } else {
            snprintf(text, sizeof(text), "%s  Lv %d", title, level);
        }
        CanvasLabel(178, kDrawerBarY + 7, art::kLaneW - 186, text, kYellow);
    }
    lv_obj_remove_flag(drawer_, LV_OBJ_FLAG_HIDDEN);  // one invalidation for the whole tree
    lv_obj_update_layout(drawer_);  // flex / label layout here, not inside the next render
    ComposeDrawerCanvas();
    drawer_build_us_ = static_cast<int>(esp_timer_get_time() - t0);
}

// PR D.1 GEAR: a 4 x 3 grid of kit slots with the real items/w_*.bin sprites
// (built-in icons only for a file the card doesn't have), 12 a page with a
// pager, and a steel detail card with the 2x sprite, stats and actions.
void RpgPage::BuildGear() {
    SaveData s;
    EquipWhy why[kInvSlots] = {};
    RpgGame::GetInstance().Run([&](Engine& eng) {
        s = eng.save();
        for (int i = 0; i < kInvSlots; i++) why[i] = eng.CanEquipSlot(i);
    });
    // Rarity descending, then slot order (the bag itself stays unsorted).
    int order[kInvSlots];
    const int count = drawer::SortBag(s, order);
    const int pages = drawer::GearPages(count);
    gear_page_ = drawer::ClampPage(gear_page_, pages);
    AddChrome(CKind::kGrid, drawer::kGridFrame.x, drawer::kGridFrame.y, drawer::kGridFrame.w, drawer::kGridFrame.h);
    char text[128];
    for (int k = 0; k < drawer::kGearPerPage; k++) {
        const controls::Rect r = drawer::GearSlot(k);
        const int idx = gear_page_ * drawer::kGearPerPage + k;
        if (idx >= count) {
            AddChrome(CKind::kSlot, r.x, r.y, r.w, r.h);
            continue;
        }
        const int i = order[idx];
        const InvSlot& it = s.inv[i];
        const v2::ItemId id = v2::ItemFromKey(it.key);
        const int rar = static_cast<int>(v2::RarityOfNum(id.num));
        AddChrome(CKind::kSlot, r.x, r.y, r.w, r.h,
                  sel_ == i                                ? render::Chrome::kSelected
                  : why[i] != EquipWhy::kOk && v2::IsWeapon(id.cls) ? render::Chrome::kDisabled
                                                           : render::Chrome::kNormal,
                  art::Rgb(kRarityColor[rar]));
        AddChrome(CKind::kItem, r.x + 4, r.y + 3, 28, 28, render::Chrome::kNormal, 0, it.key);
        lv_obj_t* hit = HitArea(r.x, r.y, r.w, r.h, kActSel, i);
        if (!v2::IsWeapon(id.cls) && it.count > 1) {
            lv_obj_t* cnt = lv_label_create(hit);
            snprintf(text, sizeof(text), "%u", static_cast<unsigned>(it.count));
            lv_label_set_text(cnt, text);
            lv_obj_set_style_text_color(cnt, lv_color_hex(kText), 0);
            lv_obj_align(cnt, LV_ALIGN_BOTTOM_RIGHT, -2, 1);
        }
    }
    if (pages > 1) {
        snprintf(text, sizeof(text), "%d/%d\n>", gear_page_ + 1, pages);
        CanvasButton(drawer::kGearPager.x, drawer::kGearPager.y, drawer::kGearPager.w, drawer::kGearPager.h, text, kCyan,
                     kActGearPage, 0, render::Chrome::kNormal, kCyan);
    }
    // Detail card: the selected item, else the equipped weapon / the bag summary.
    const controls::Rect& card = drawer::kGearCard;
    AddChrome(CKind::kSteel, card.x, card.y, card.w, card.h, render::Chrome::kPlate, 0);
    const bool have_sel = sel_ >= 0 && sel_ < kInvSlots && s.inv[sel_].key != kNoItem;
    const uint16_t shown = have_sel ? s.inv[sel_].key : s.weapon;
    const int tx = drawer::kGearBig.x + drawer::kGearBig.w + 12, tw = card.x + card.w - 10 - tx;
    char name[40];
    AddChrome(CKind::kBanner, tx - 4, card.y + 6, std::min(tw + 4, 260), 18);
    if (shown != kNoItem) {
        AddChrome(CKind::kItemBig, drawer::kGearBig.x, drawer::kGearBig.y, drawer::kGearBig.w, drawer::kGearBig.h,
                  render::Chrome::kNormal, 0, shown);
        ItemName(shown, name, sizeof(name));
        CanvasLabel(tx, card.y + 7, std::min(tw, 252), name, kText);
        const v2::ItemId sid = v2::ItemFromKey(shown);
        if (v2::IsWeapon(sid.cls)) {
            const progress::WeaponInfo wi = progress::WeaponInfoOf(sid);
            snprintf(text, sizeof(text), "ATK %d   %s +%d%%   %s %d", wi.base_atk,
                     kStatNames[static_cast<int>(wi.scale_stat)], wi.scale_pct, wi.ranged ? "RANGE" : "REACH", wi.range);
            CanvasLabel(tx, card.y + 30, tw, text, kCyan);
            const EquipWhy w = have_sel ? why[sel_] : EquipWhy::kOk;
            if (!have_sel) {
                snprintf(text, sizeof(text), "In your hand");
            } else if (w == EquipWhy::kOk) {
                snprintf(text, sizeof(text), "Lv %d, job tier %d: you can equip it", wi.level, wi.job_tier);
            } else if (w == EquipWhy::kLevel || w == EquipWhy::kJobTier) {
                snprintf(text, sizeof(text), "LOCKED: needs Lv %d, job tier %d", wi.level, wi.job_tier);
            } else {
                snprintf(text, sizeof(text), "LOCKED: %s", EquipWhyText(w));
            }
            CanvasLabel(tx, card.y + 52, tw, text, have_sel && w != EquipWhy::kOk ? kRed : kGreen);
        } else {
            snprintf(text, sizeof(text), "x%u   %s", static_cast<unsigned>(have_sel ? s.inv[sel_].count : 1),
                     RestoresMp(sid.num) ? "restores MP" : "restores HP");
            CanvasLabel(tx, card.y + 30, tw, text, kCyan);
            CanvasLabel(tx, card.y + 52, tw, "GIVE ANYA: a data-snack for her", kMagenta);
        }
    } else {
        CanvasLabel(tx, card.y + 7, std::min(tw, 252), "Unarmed", kText);
        CanvasLabel(tx, card.y + 30, tw, count == 0 ? "Bag empty: hunt on a map for loot." : "Tap an item in the grid",
                    kDim);
    }
    // Bag + scrap line with the pouch icon.
    AddChrome(CKind::kKitIcon, card.x + card.w - 110, card.y + card.h - 16, 12, 12, render::Chrome::kNormal, 0, 11);
    snprintf(text, sizeof(text), "%d/%d  %u", count, kInvSlots, static_cast<unsigned>(s.scrap));
    CanvasLabel(card.x + card.w - 94, card.y + card.h - 19, 86, text, kAmber);
    // Actions.
    if (have_sel) {
        const bool weapon = v2::IsWeapon(v2::ItemFromKey(s.inv[sel_].key).cls);
        const bool ok = why[sel_] == EquipWhy::kOk;
        // A locked weapon stays tappable: Equip() names the rule in the log.
        CanvasButton(drawer::kGearGo.x, drawer::kGearGo.y, drawer::kGearGo.w, drawer::kGearGo.h,
                     weapon ? (ok ? "EQUIP" : "LOCKED") : "USE", ok ? kCyan : weapon ? kRed : kDim, kActGo, sel_,
                     ok ? render::Chrome::kNormal : render::Chrome::kDisabled, ok ? kCyan : kRed);
        if (!weapon) {
            CanvasButton(drawer::kGearGive.x, drawer::kGearGive.y, drawer::kGearGive.w, drawer::kGearGive.h, "GIVE ANYA",
                         kMagenta, kActGive, sel_, render::Chrome::kNormal, kMagenta);
        }
    } else if (s.weapon != kNoItem) {
        CanvasButton(drawer::kGearGo.x, drawer::kGearGo.y, drawer::kGearGo.w, drawer::kGearGo.h, "UNEQUIP", kYellow,
                     kActUnequip, 0, render::Chrome::kNormal, kYellow);
    }
    CanvasButton(drawer::kGearSalvage.x, drawer::kGearSalvage.y, drawer::kGearSalvage.w, drawer::kGearSalvage.h,
                 "SALVAGE", kAmber, kActSalvage, 0, render::Chrome::kNormal, kAmber);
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

// PR D.1 SKILL: 4 node cells a page (2 x 2, each 40 px with its kit frame and
// two text lines: nothing is clipped), a pager, and LEARN / bind / RESET in
// the bar. The bind button names its state: SET ON SKILL (binds at once: the
// SKILL slot + header follow), EQUIPPED (tap again: back to the innate skill),
// LEARN FIRST (rank 0), PASSIVE (always on). RESET SKILLS refunds every SP.
void RpgPage::BuildSkill() {
    int sp = 0, equipped = 0, nodes = progress::kNoviceNodes, tier = 0;
    int rank[progress::kNodes] = {};
    progress::LearnWhy why[progress::kNodes] = {};
    progress::BindState bind[progress::kNodes] = {};
    progress::Block blk;
    PlayerClass cls = PlayerClass::kNovice;
    RpgGame::GetInstance().Run([&](Engine& eng) {
        sp = eng.save().sp;
        cls = eng.cls();
        tier = eng.tier();
        blk = eng.progress();
        nodes = cls == PlayerClass::kNovice ? progress::kNoviceNodes : progress::kNodes;
        equipped = eng.active_skill_node();
        for (int n = 0; n < nodes; n++) {
            rank[n] = eng.SkillRank(n);
            why[n] = eng.CanLearnSkill(n);
            bind[n] = progress::BindStateOf(blk, cls, tier, n);
        }
    });
    const int pages = drawer::SkillPages(nodes);
    skill_page_ = drawer::ClampPage(skill_page_, pages);
    char text[120], detail[64];
    for (int k = 0; k < drawer::kSkillPerPage; k++) {
        const int n = skill_page_ * drawer::kSkillPerPage + k;
        if (n >= nodes) break;
        const controls::Rect r = drawer::SkillCell(k);
        const progress::SkillNode* node = progress::NodeOf(cls, n);
        if (node == nullptr) continue;
        const bool locked = rank[n] == 0 && why[n] != progress::LearnWhy::kOk && why[n] != progress::LearnWhy::kNoSp;
        const bool on = n == equipped;
        const uint32_t color = locked ? kDim : on ? kCyan : kYellow;
        AddChrome(CKind::kSteel, r.x, r.y, r.w, r.h,
                  skill_sel_ == n ? render::Chrome::kSelected
                  : on            ? render::Chrome::kEquipped
                  : locked        ? render::Chrome::kDisabled
                                  : render::Chrome::kNormal,
                  art::Rgb(skill_sel_ == n ? kText : color));
        AddChrome(CKind::kKitIcon, r.x + 3, r.y + (r.h - drawer::kSkillFrame) / 2, drawer::kSkillFrame,
                  drawer::kSkillFrame, render::Chrome::kNormal, 0, static_cast<uint16_t>(locked ? 0 : on ? 1 : 2));
        lv_obj_t* hit = HitArea(r.x, r.y, r.w, r.h, kActSkillSel, n);
        if (node->kind == progress::NodeKind::kActive) {
            const SkillInfo si = progress::SkillAt(progress::Block{}, cls, tier, n);
            snprintf(detail, sizeof(detail), "%u MP  %u.%us  %u%%%s", si.mp, si.cooldown_ms / 1000,
                     (si.cooldown_ms % 1000) / 100,
                     node->mult_pct * (100 + progress::kRankMultPct * (std::max(rank[n], 1) - 1)) / 100,
                     node->aoe ? " AoE" : "");
        } else {
            static constexpr const char* kPassive[] = {"", "HP", "MP", "ATK", "CRIT", "DEF", "SKILL CD -", "EVADE CD -"};
            const bool pct = node->passive != progress::Passive::kCritPts && node->passive != progress::Passive::kDefPts;
            snprintf(detail, sizeof(detail), "passive %s +%d%s / rank", kPassive[static_cast<int>(node->passive)],
                     node->per_rank, pct ? "%" : "");
        }
        snprintf(text, sizeof(text), "%s%s  R%d/%d", on ? "[SKILL] " : "", node->name, rank[n], progress::kMaxRank);
        lv_obj_t* l1 = lv_label_create(hit);
        lv_label_set_text(l1, text);
        lv_label_set_long_mode(l1, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l1, r.w - drawer::kSkillFrame - 12);
        lv_obj_set_style_text_color(l1, lv_color_hex(color), 0);
        lv_obj_set_pos(l1, drawer::kSkillFrame + 8, 2);
        if (locked) {
            const progress::SkillNode* pre = node->prereq >= 0 ? progress::NodeOf(cls, node->prereq) : nullptr;
            snprintf(text, sizeof(text), "tier %d, Lv %d%s%s", node->tier, node->level, pre != nullptr ? ", needs " : "",
                     pre != nullptr ? pre->name : "");
        } else {
            snprintf(text, sizeof(text), "%s", detail);
        }
        lv_obj_t* l2 = lv_label_create(hit);
        lv_label_set_text(l2, text);
        lv_label_set_long_mode(l2, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(l2, r.w - drawer::kSkillFrame - 12);
        lv_obj_set_style_text_color(l2, lv_color_hex(locked ? kDim : kText), 0);
        lv_obj_set_pos(l2, drawer::kSkillFrame + 8, r.h / 2);
    }
    if (pages > 1) {
        snprintf(text, sizeof(text), "%d/%d\n>", skill_page_ + 1, pages);
        CanvasButton(drawer::kSkillPager.x, drawer::kSkillPager.y, drawer::kSkillPager.w, drawer::kSkillPager.h, text,
                     kCyan, kActSkillPage, 0, render::Chrome::kNormal, kCyan);
    }
    const int s = skill_sel_;
    const progress::SkillNode* sn = s >= 0 && s < nodes ? progress::NodeOf(cls, s) : nullptr;
    if (sn != nullptr) {
        const bool can = why[s] == progress::LearnWhy::kOk;
        snprintf(text, sizeof(text), "LEARN %s (1 SP)", sn->name);
        BarButton(drawer::kSkillLearn.x, drawer::kSkillLearn.w, text, kYellow, kActSkillLearn, s, can);
        const uint32_t bc = progress::BindLit(bind[s]) ? kCyan : kDim;
        CanvasButton(drawer::kSkillBind.x, drawer::kSkillBind.y, drawer::kSkillBind.w, drawer::kSkillBind.h,
                     progress::BindLabel(bind[s], progress::CanUnbind(blk, cls, tier, s)), bc, kActSkillEquip, s,
                     bind[s] == progress::BindState::kEquipped ? render::Chrome::kEquipped
                     : bc == kCyan                              ? render::Chrome::kNormal
                                                                : render::Chrome::kDisabled,
                     bc);
    } else {
        const progress::SkillNode* eq = progress::NodeOf(cls, equipped);
        snprintf(text, sizeof(text), "SP %d   SKILL: %s   (tap a skill)", sp, eq != nullptr ? eq->name : "-");
        CanvasLabel(8, kDrawerBarY + 7, drawer::kSkillReset.x - 16, text, kYellow);
    }
    BarButton(drawer::kSkillReset.x, drawer::kSkillReset.w, "RESET SKILLS", kMagenta, kActSkillReset, 0, true);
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
            if (quest_sel_ == q) lv_obj_set_style_border_width(row, 2, 0);
        }
    }
    if (shown == 0) {
        const char* empty = quest_role_ >= 0                          ? "Nothing new here right now"
                            : quest_view_ == QuestView::kActive    ? "No active quests: see AVAILABLE (! over NPCs)"
                            : quest_view_ == QuestView::kAvailable ? "Nothing available yet: level up or finish a quest"
                                                                   : "No quests done yet";
        DrawerRow(empty, kDim, 0, 0, false);
    }
    // PR D.1: the selected quest's objective + rewards in a fixed steel strip
    // under the list, with the kit's star (EXP), pouch (scrap / items) and
    // coin (CR) icons; the gold bar shows the progress.
    if (quest_sel_ >= 0 && quest_sel_ < progress::kQuestCount) {
        const int qs = quest_sel_;
        const progress::QuestDef& d = progress::kQuests[qs];
        const controls::Rect& r = drawer::kQuestDetail;
        AddChrome(CKind::kSteel, r.x, r.y, r.w, r.h, render::Chrome::kPlate, 0);
        char obj[72];
        progress::ObjectiveText(qs, obj, sizeof(obj));
        CanvasLabel(r.x + 8, r.y + 6, 300, obj, kText);
        int x = r.x + 316;
        const int iy = r.y + (r.h - 12) / 2;
        auto reward = [&](int icon, const char* t, uint32_t c) {
            AddChrome(CKind::kKitIcon, x, iy, 12, 12, render::Chrome::kNormal, 0, static_cast<uint16_t>(icon));
            CanvasLabel(x + 14, r.y + 6, 86, t, c);
            x += 104;
        };
        char t1[24], t2[32], t3[16];
        snprintf(t1, sizeof(t1), "%lu EXP", static_cast<unsigned long>(progress::RewardExp(qs)));
        if (d.item_num > 0) {
            snprintf(t2, sizeof(t2), "%u + %ux item", d.scrap, d.item_count);
        } else {
            snprintf(t2, sizeof(t2), "%u scrap", d.scrap);
        }
        snprintf(t3, sizeof(t3), "%u CR", d.coins);
        reward(12, t1, kYellow);
        reward(11, t2, kAmber);
        reward(10, t3, kGreen);
        if (d.count > 1 && st[qs] != progress::QState::kLocked) {
            const int bw = 300 * std::min<int>(prog[qs], d.count) / d.count;
            AddChrome(CKind::kDot, r.x + 8, r.y + r.h - 6, 300, 2, render::Chrome::kNormal, art::Rgb(0x3A2E10));
            if (bw > 0) AddChrome(CKind::kDot, r.x + 8, r.y + r.h - 6, bw, 2, render::Chrome::kNormal, art::Rgb(0xF9A825));
        }
    }
    // Bottom bar: the three views (left), the selected quest's actions (right).
    static constexpr const char* kViews[3] = {"ACTIVE", "AVAIL", "DONE"};
    for (int v = 0; v < 3; v++) {
        snprintf(text, sizeof(text), v == 0 ? "%s %d/4" : "%s", kViews[v], active);
        const bool on = quest_role_ < 0 && static_cast<int>(quest_view_) == v;
        CanvasButton(4 + v * 86, kDrawerBarY, 84, 30, text, on ? kYellow : kDim, kActQuestFilter, v,
                     on ? render::Chrome::kActive : render::Chrome::kNormal, on ? kYellow : 0);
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

void RpgPage::ShowBanner(const char* text, int64_t now_us) {
    snprintf(banner_text_, sizeof(banner_text_), "%s", text);
    banner_until_us_ = now_us + 1800 * 1000;
}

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
    // PR D.1: 1-bit RPGS mask applied as the magenta key; holes = key pixels
    // enclosed inside the idle frame's outline (0 after a solid re-slice).
    char alpha[64] = "-";
    if (assets_.sd_hero.ok()) {
        const int fw = frames > 0 ? assets_.sd_hero.w / frames : assets_.sd_hero.w;
        const int stride = assets_.sd_hero.stride > 0 ? assets_.sd_hero.stride : assets_.sd_hero.w;
        const cache::AlphaStats st =
            cache::FrameAlpha(assets_.sd_hero.px, stride, 0, fw, assets_.sd_hero.h, art::kKey);
        snprintf(alpha, sizeof(alpha), "1-bit mask, f0 opaque %d px, holes %d%s", st.opaque, st.holes,
                 st.holes > 8 ? " (re-slice)" : "");
    }
    const char* ov = overlay == 0 ? "skipped (unarmed)" : overlay == 1 ? "ok (sd icon)" : "ok (built-in icon)";
    char wpn[40];
    if (overlay == 0) {
        snprintf(wpn, sizeof(wpn), "none");
    } else {
        snprintf(wpn, sizeof(wpn), "%u %s%s", static_cast<unsigned>(eng.save().weapon), rel(weapon_path),
                 overlay == 2 ? " (missing)" : "");
    }
    ESP_LOGI(TAG, "UI diag: RPG hero: strip %s, alpha %s, Lv %d %s tier %d%s, weapon %s, overlay %s", strip, alpha,
             eng.level(), ClassOf(eng.cls()).titles[std::clamp(eng.tier(), 0, kJobTiers - 1)], eng.tier(),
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
    BuildHudKit();  // PR D.1: once, after the UI kit is in PSRAM
    if (dirty_ && drawer_open_) {
        dirty_ = false;
        // D.2: only when what the drawer shows changed (DrawerSignature).
        const uint32_t sig = DrawerSigNow();
        if (sig != drawer_sig_) {
            drawer_sig_ = sig;
            RebuildDrawer();
        } else {
            drawer_skips_++;
        }
    } else if (drawer_open_ && drawer_pending_ && tick_ % 5 == 0) {
        ComposeDrawerCanvas();  // an item sprite was still loading: redraw the canvas only (no widgets)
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
            // PR D.1: the kit ribbon banner over the view for the big moments.
            if (ev.type == EventType::kLevelUp) ShowBanner("LEVEL UP", now);
            if (ev.type == EventType::kAdvance) ShowBanner("CLASS ADVANCED", now);
            if (ev.type == EventType::kQuest && ev.b == 3) ShowBanner("QUEST COMPLETE", now);
            if (!sfx_) continue;
            switch (ev.type) {
                case EventType::kHit: sfx_(Sfx::kHit); break;
                case EventType::kShot: sfx_(Sfx::kButton); break;  // PR #73: the shot leaves the hand
                case EventType::kSkill: sfx_(ev.a == kSkillEvCast ? Sfx::kCounter : Sfx::kButton); break;  // D.2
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
    if (banner_until_us_ != 0 && now > banner_until_us_) banner_until_us_ = 0;
    hud.banner = banner_until_us_ != 0 ? banner_text_ : nullptr;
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
                           banner_until_us_ != 0 ||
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

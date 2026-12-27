#ifndef CYBERDECK_RPG_PAGE_H
#define CYBERDECK_RPG_PAGE_H

#include <lvgl.h>

#include <cstdint>
#include <functional>
#include <utility>

#include "audio_guard.h"
#include "frame_policy.h"
#include "rpg_render.h"

// [ RPG ] tab (Phase 4A): side-scrolling lane on the left (kLaneW x 150,
// composed into a PSRAM RGB565 image on the page timer) and a 210 px control
// panel on the right: HUD (zone, HP, Lv / EXP, shared wallet, care-buff dot),
// a MENU drawer button (step-chest badge) and 4 thumb buttons (ATK, SK1, SK2, DASH; 100 x 44,
// never overlapping, no gesture bubble / scroll chain). The drawer (GEAR /
// ZONE / JOB / SKILL / HOME, Phase 4B) covers the lane and pauses the simulation; it is rebuilt from
// Tick() via dirty_, never inside the tapped row (CLAUDE.md rule 24).
// Everything runs on the LVGL task; the engine is reached through RpgGame::Run
// and no flash / SD I/O ever happens here (art comes from RpgCache in PSRAM).
class RpgPage {
public:
    // PR #49: real-time combat on the lane (frame_policy.h GameRealtime).
    bool in_combat() const { return combat_; }
    // PR #54: the display allows the idle throttle (wake word listening, no
    // touch for 5 s); the page adds its own conditions (no combat, not
    // walking, no held direction, no effects, drawer closed).
    // PR #55: wake_ok = the wake word listens (running, not parked); since =
    // ms since the last scene touch (scene_touch_ms()). The page adds combat,
    // walking, held edge, effects and the drawer, and keeps the reason.
    void SetIdleInputs(bool wake_ok, uint32_t since_scene_touch_ms) {
        wake_ok_ = wake_ok;
        since_touch_ms_ = since_scene_touch_ms;
    }
    bool idle_redraw() const { return idle_block_ == framepolicy::IdleBlock::kNone; }
    framepolicy::IdleBlock idle_block() const { return idle_block_; }
    // PR #55: last lane press or thumb button (lv_tick ms); MENU and drawer
    // rows don't count (they never start 5 s of 25 fps composing).
    uint32_t scene_touch_ms() const { return scene_touch_ms_; }
    enum class Sfx : uint8_t { kButton, kHit, kCrit, kHurt, kDodge, kCounter, kLoot, kLevel, kDefeat, kWorld, kChest,
                               kPromote };
    static constexpr uint32_t kTickMs = 40;  // 25 FPS lane

    void Build(lv_obj_t* parent);
    void Tick();  // page timer (paused unless the tab is shown and the screen is awake)
    void OnShown();  // tab switched to RPG: resets the frame clock (no catch-up burst)
    void SetSfx(std::function<void(Sfx)> sfx) { sfx_ = std::move(sfx); }
    // Shared wallet for the HUD (TamaGame::Credits, polled by the display).
    void SetWallet(uint32_t credits) { wallet_ = credits; }
    // Safehouse theme colour (0: none) for the ANYA HUD accent (Phase 4B).
    uint32_t accent() const { return accent_; }

private:
    enum class Tab : uint8_t { kGear, kZone, kJob, kSkill, kHome };
    static constexpr int kTabs = 5;
    enum Action : uint8_t {
        kActTab = 1, kActClose, kActSel, kActGo, kActSalvage, kActZone, kActJob,
        kActCraft, kActPromote, kActClaim, kActTrain, kActCook, kActSpot, kActRest
    };

    static void OnLaneEvent(lv_event_t* e);
    static void OnButton(lv_event_t* e);
    static void OnMenu(lv_event_t* e);
    static void OnDrawer(lv_event_t* e);

    lv_obj_t* MakeButton(lv_obj_t* parent, int x, int y, int w, int h, const char* text, uint32_t color);
    void BuildIcons();
    void ApplyCacheArt();
    void RebuildDrawer();
    void BuildGear();
    void BuildZone();
    void BuildJob();
    void BuildSkill();
    void BuildHome();
    void ApplyHeroArt(int job);
    lv_obj_t* DrawerRow(const char* text, uint32_t color, uint8_t action, int arg, bool enabled);
    void UpdateHud();
    void SetDrawer(bool open, Tab tab);
    const lv_image_dsc_t* IconFor(int cat, int kind) const;

    lv_obj_t* page_ = nullptr;
    lv_obj_t* lane_ = nullptr;
    lv_obj_t* msg_ = nullptr;
    lv_obj_t* zone_label_ = nullptr;
    lv_obj_t* hp_fill_ = nullptr;
    lv_obj_t* hp_label_ = nullptr;
    lv_obj_t* exp_fill_ = nullptr;
    lv_obj_t* lv_label_ = nullptr;
    lv_obj_t* wallet_label_ = nullptr;
    lv_obj_t* buff_dot_ = nullptr;
    lv_obj_t* btn_[4] = {};
    lv_obj_t* btn_label_[4] = {};
    lv_obj_t* cd_fill_[3] = {};  // SK1, SK2, DASH cooldown bars
    lv_obj_t* drawer_ = nullptr;
    lv_obj_t* drawer_list_ = nullptr;
    lv_obj_t* chest_badge_ = nullptr;  // on MENU: step chests ready (not clickable)
    lv_obj_t* chest_count_ = nullptr;

    uint16_t* frame_ = nullptr;     // kLaneW x kLaneH (PSRAM)
    bool wake_ok_ = false;
    uint32_t since_touch_ms_ = 0;
    uint32_t scene_touch_ms_ = 0;
    framepolicy::IdleBlock idle_block_ = framepolicy::IdleBlock::kParked;
    framepolicy::ComposeThrottle compose_;  // PR #54: idle lane composed at ~2 fps
    audioguard::RedrawGate lane_gate_;  // PR #48: an unchanged lane frame isn't invalidated
    uint16_t* pool_ = nullptr;      // procedural art (PSRAM)
    uint16_t* icons_ = nullptr;     // drawer icons on the panel colour (PSRAM)
    lv_image_dsc_t lane_dsc_{};
    static constexpr int kIconSlots = 8 + 4 + 6 + 3 + 1;  // weapons, cyberware, plans, snacks, scrap
    lv_image_dsc_t icon_dsc_[kIconSlots]{};
    rpg::render::LaneAssets assets_{};
    rpg::render::FxList fx_{};

    std::function<void(Sfx)> sfx_;
    uint32_t wallet_ = 0;
    uint32_t tick_ = 0;
    int64_t last_us_ = 0;
    int held_dir_ = 0;          // finger held on a lane edge: keep walking
    bool drawer_open_ = false;
    bool combat_ = false;  // last Tick: lane combat on screen (drawer closed)
    bool dirty_ = false;
    bool loading_drawn_ = false;  // PR #46: dark LOADING lane until RpgCache is ready
    bool cache_applied_ = false;
    bool yen_ = false;          // the theme font has the yen glyph
    uint32_t hud_wallet_ = UINT32_MAX;
    Tab tab_ = Tab::kGear;
    int sel_ = -1;               // GEAR: selected inventory slot
    int art_zone_ = -1, art_job_ = -1, art_tier_ = -1, art_wpn_ = -2, art_rar_ = -1;
    int8_t art_safe_[3] = {-2, -2, -2};
    uint32_t accent_ = 0;
    int hud_chests_ = -1;
    uint32_t msg_seq_ = 0;
    int64_t msg_until_us_ = 0;
    // HUD cache (labels only change when the value does).
    int hud_hp_ = -1, hud_max_ = -1, hud_lv_ = -1, hud_exp_ = -1, hud_zone_ = -1;
    int hud_buff_ = -1, hud_cd_[3] = {-1, -1, -1}, hud_job_ = -1;
};

#endif  // CYBERDECK_RPG_PAGE_H

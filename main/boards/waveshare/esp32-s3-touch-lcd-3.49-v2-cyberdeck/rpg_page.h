#ifndef CYBERDECK_RPG_PAGE_H
#define CYBERDECK_RPG_PAGE_H

#include <lvgl.h>

#include <cstdint>
#include <functional>
#include <utility>

#include "audio_guard.h"
#include "frame_policy.h"
#include "rpg_controls.h"
#include "rpg_profile.h"
#include "rpg_render.h"

// [ RPG ] tab (RPG v2; PR C view + controls, PR D redesigns the drawer): one
// 640 x 150 PSRAM RGB565 image composed on the page timer: the platformer
// world (render::ComposeLane) with the HUD and touch controls drawn over its
// bottom band (render::ComposeHud, layout and input rules in rpg_controls.h:
// D-pad with hold-to-walk, JUMP / EVADE / ATTACK, quick bar SKILL / HP / MP /
// MENU, all >= 44 px hit boxes, none overlapping). The drawer (GEAR / ZONE / JOB /
// STATS) covers the view and pauses the simulation; it is rebuilt from
// Tick() via dirty_, never inside the tapped row (CLAUDE.md rule 24).
// Everything runs on the LVGL task; the engine is reached through RpgGame::Run
// and no flash / SD I/O ever happens here (art comes from RpgCache in PSRAM).
class RpgPage {
public:
    // PR #49: real-time combat on the lane (frame_policy.h GameRealtime).
    bool in_combat() const { return combat_; }
    int fx_live() const { return fx_.Live(); }               // PR #76 render spike diag
    int particles_live() const { return fx_.parts.Live(); }
    // PR D.1 render spike diag: the drawer is open / was rebuilt since the last ask.
    bool drawer_open() const { return drawer_open_; }
    bool TakeDrawerBuilt() {
        const bool b = drawer_built_;
        drawer_built_ = false;
        return b;
    }
    int drawer_build_ms() const { return drawer_build_us_ / 1000; }  // D.2: last rebuild (widgets + layout)
    int TakeDrawerSkips() {  // D.2: taps that changed nothing (no rebuild)
        const int n = drawer_skips_;
        drawer_skips_ = 0;
        return n;
    }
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
    rpg::MoveStats TakeMoveStats() {  // PR #73: UI frame movement counters
        const rpg::MoveStats m = move_stats_;
        move_stats_ = rpg::MoveStats{};
        return m;
    }
    framepolicy::IdleBlock idle_block() const { return idle_block_; }
    // PR #55: last lane press or thumb button (lv_tick ms); MENU and drawer
    // rows don't count (they never start 5 s of 25 fps composing).
    uint32_t scene_touch_ms() const { return scene_touch_ms_; }
    enum class Sfx : uint8_t { kButton, kHit, kCrit, kHurt, kDodge, kCounter, kLoot, kLevel, kDefeat, kWorld, kChest,
                               kPromote };
    static constexpr uint32_t kTickMs = 40;  // 25 FPS lane

    void Build(lv_obj_t* parent);
    void Tick();  // page timer (paused unless the tab is shown and the screen is awake)
    void OnShown();  // tab switched to RPG: resets the frame clock (no catch-up burst), releases input
    int stuck_releases() const { return stuck_releases_; }  // PR #72: lost releases recovered
    // PR #75: the page timer, so a lift composes at once (no wait for the next 40 ms tick).
    void SetTimer(lv_timer_t* t) { timer_ = t; }
    int fresh_releases() const { return fresh_releases_; }  // PR #75: lifts caught by the pre-step read
    rpg::profile::TickProfile& profile() { return profile_; }  // PR #72: UI frame stage times (LVGL task)
    void SetSfx(std::function<void(Sfx)> sfx) { sfx_ = std::move(sfx); }
    // Shared wallet for the HUD (TamaGame::Credits, polled by the display).
    void SetWallet(uint32_t credits) { wallet_ = credits; }
    // ANYA HUD accent (the advanced class colour, 0 for a Novice).
    uint32_t accent() const { return accent_; }

private:
    // PR D: CLASS (advancement checklist), STATS (AP), SKILL (SP tree),
    // QUEST (log), GEAR, ZONE. kJob keeps its value for UiRequest::kJob.
    enum class Tab : uint8_t { kGear, kZone, kJob, kStats, kSkill, kQuest };
    static constexpr int kTabs = 6;
    enum Action : uint8_t {
        kActTab = 1, kActClose, kActSel, kActGo, kActGive, kActUnequip, kActSalvage, kActZone, kActAdvance,
        kActStat, kActRest,
        // PR D
        kActClassSel, kActQuestSel, kActQuestFilter, kActQuestAccept, kActQuestTurnIn, kActQuestAbandon,
        kActQuestTrack, kActQuestGo, kActSkillSel, kActSkillLearn, kActSkillEquip, kActSkillReset, kActResetAp,
        kActShowAll,
        // PR D.1
        kActGearPage, kActSkillPage
    };
    // PR D.1 drawer canvas: every piece of drawer chrome is drawn into frame_
    // (the view image under the drawer; Tick doesn't compose while it is open)
    // once per rebuild by ComposeDrawerCanvas; the LVGL widgets on top are
    // transparent hit areas + labels only.
    enum class CKind : uint8_t { kSteel, kGrid, kSlot, kBanner, kTabIcon, kKitIcon, kItem, kItemBig, kDot, kInset };
    struct ChromeBox {
        int16_t x = 0, y = 0, w = 0, h = 0;
        CKind kind = CKind::kSteel;
        rpg::render::Chrome state = rpg::render::Chrome::kNormal;
        uint16_t color = 0;   // edge / rarity / dot colour (RGB565, 0 = none)
        uint16_t arg = 0;     // tab icon index, kit id or item key
    };
    static constexpr int kMaxChrome = 64;
    enum class QuestView : uint8_t { kActive = 0, kAvailable, kDone };

    static void OnLaneEvent(lv_event_t* e);
    static void OnDrawer(lv_event_t* e);

    lv_obj_t* MakeButton(lv_obj_t* parent, int x, int y, int w, int h, const char* text, uint32_t color);
    void BuildIcons();
    void FillSdArt(const rpg::Engine& eng);
    void RebuildDrawer();
    uint32_t DrawerSigNow();
    void BuildGear();
    void BuildZone();
    void BuildJob();    // PR D: the CLASS tab (advancement checklist)
    void BuildStats();
    void BuildSkill();
    void BuildQuest();
    lv_obj_t* BarButton(int x, int w, const char* text, uint32_t color, uint8_t action, int arg, bool enabled);
    // PR D.1: a fixed drawer button: steel chrome on the canvas + a transparent
    // LVGL hit area with its label (no bg / radius drawn by LVGL).
    lv_obj_t* CanvasButton(int x, int y, int w, int h, const char* text, uint32_t color, uint8_t action, int arg,
                           rpg::render::Chrome state, uint32_t edge);
    lv_obj_t* CanvasLabel(int x, int y, int w, const char* text, uint32_t color);
    lv_obj_t* HitArea(int x, int y, int w, int h, uint8_t action, int arg);
    void AddChrome(CKind kind, int x, int y, int w, int h, rpg::render::Chrome state = rpg::render::Chrome::kNormal,
                   uint16_t color = 0, uint16_t arg = 0);
    void ComposeDrawerCanvas();  // window + chrome + item sprites into frame_
    void ShowBanner(const char* text, int64_t now_us);
    void BuildHudKit();          // pre-scale the kit icons / bars once (hud_px_)
    rpg::render::Img ProcIcon(uint16_t key) const;  // built-in item icon (keyed)
    lv_obj_t* DrawerRow(const char* text, uint32_t color, uint8_t action, int arg, bool enabled);
    void SetDrawer(bool open, Tab tab);
    void ApplyInput();
    void ReleaseIfLifted(uint32_t now);
    void AddIdleMotion(const rpg::MoveStats& m);
    void LogNpcFallback(int role, int state);

    lv_obj_t* page_ = nullptr;
    lv_obj_t* lane_ = nullptr;
    lv_obj_t* msg_ = nullptr;
    lv_obj_t* drawer_ = nullptr;
    lv_obj_t* drawer_list_ = nullptr;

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
    static constexpr int kIconSlots = 4 + 2;  // 4 weapon classes, HP + MP consumables (kKey transparent)
    // PR D.1: pre-scaled kit pieces (BuildHudKit, once after the kit loads).
    static constexpr int kHudKitPixels = 16384;
    uint16_t* hud_px_ = nullptr;
    bool hud_kit_done_ = false;
    rpg::render::Img tab_icon_[6];   // CLASS shield, STATS heart, SKILL gears, QUEST scroll, GEAR bag, ZONE boot
    rpg::render::Img reward_icon_[3];  // coin, pouch, star at 12 px
    ChromeBox chrome_[kMaxChrome];
    int chrome_n_ = 0;
    bool drawer_pending_ = false;    // an item sprite on the canvas is still loading
    uint32_t items_diag_sig_ = 0;    // the last `UI diag: RPG items` line
    int gear_page_ = 0;              // GEAR: 12 items per page
    int skill_page_ = 0;             // SKILL: 4 nodes per page
    bool drawer_built_ = false;      // PR D.1: a RebuildDrawer since TakeDrawerBuilt
    uint32_t drawer_sig_ = 0;        // D.2: DrawerSignature of the built drawer (0 = rebuild)
    int drawer_skips_ = 0;           // D.2: dirty ticks whose signature didn't change
    int drawer_build_us_ = 0;        // D.2: the last RebuildDrawer, widgets + layout + canvas
    char banner_text_[24] = {};      // PR D.1: LEVEL UP / CLASS ADVANCED / QUEST COMPLETE
    int64_t banner_until_us_ = 0;
    uint16_t* win_px_ = nullptr;     // the kit window 9-slice, cached once (192,000 B PSRAM)
    bool win_ready_ = false;
    rpg::render::LaneAssets assets_{};
    rpg::render::FxList fx_{};

    rpg::MoveStats move_stats_;   // PR #73: summed from the engine each tick
    rpg::profile::HashPolicy hash_policy_;  // PR #74
    int still_ticks_ = 0;         // PR #73: ticks in a row with nothing moving
    std::function<void(Sfx)> sfx_;
    uint32_t wallet_ = 0;
    uint32_t tick_ = 0;
    int64_t last_us_ = 0;
    rpg::controls::Mapper input_;   // PR C: touch -> holds / presses (rpg_controls.h)
    rpg::render::WeaponSwing swing_;  // the equipped weapon's 4 swing frames
    uint16_t* swing_buf_ = nullptr;   // their pixels (PSRAM, render::kSwingPixels)
    int stuck_releases_ = 0;
    int fresh_releases_ = 0;      // PR #75
    lv_timer_t* timer_ = nullptr;  // PR #75
    uint32_t idle_log_ms_ = 0;    // PR #74: last "RPG move" log
    int8_t npc_logged_[rpg::kNpcRoles] = {};  // PR #74: fallback state logged per role this zone
    // PR #77: `RPG hold:` diagnostic (a direction held past the pad, across a
    // map change, or for > 1.5 s) and the `UI diag: RPG hero` line.
    uint32_t hold_log_ms_ = 0;
    uint32_t hero_diag_sig_ = 0;  // what the last RPG hero line described
    int hero_frames_ = 0;         // frames of the SD hero drawn last (0 = built-in)
    void LogHold(const char* why, int zone, uint32_t now);
    void LogHero(const rpg::Engine& eng, const char* hero_path, int hero_state, const char* weapon_path,
                 int overlay);
    rpg::profile::TickProfile profile_;
    rpg::render::MapFade map_fade_;   // dark hold <= 300 ms while a map streams in
    bool potion_fail_ = false;
    bool drawer_open_ = false;
    bool combat_ = false;  // last Tick: lane combat on screen (drawer closed)
    bool dirty_ = false;
    bool loading_drawn_ = false;  // PR #46: dark LOADING lane until RpgCache is ready
    Tab tab_ = Tab::kGear;
    int sel_ = -1;               // GEAR: selected inventory slot
    // PR D drawer state.
    int class_sel_ = 0;          // CLASS tab at tier 0: the class being checked (0 = none yet)
    int quest_sel_ = -1;         // QUEST: selected quest id
    int skill_sel_ = -1;         // SKILL: selected node
    int quest_role_ = -1;        // QUEST: opened from this NPC role (-1 = all)
    QuestView quest_view_ = QuestView::kActive;
    int art_zone_ = -1, art_cls_ = -1, art_tier_ = -1, art_wpn_ = -2;
    // Audit fix: paths (never pointers) of the SD images drawn last; see FillSdArt.
    char held_hero_[rpg::v2::kPathMax] = {};
    char held_weapon_[rpg::v2::kPathMax] = {};
    char held_mob_[rpg::kMobsPerRegion][rpg::v2::kPathMax] = {};
    char held_npc_[rpg::kNpcRoles][rpg::v2::kPathMax] = {};
    int held_zone_ = -1;
    uint32_t accent_ = 0;
    uint32_t msg_seq_ = 0;
    int64_t msg_until_us_ = 0;
};

#endif  // CYBERDECK_RPG_PAGE_H

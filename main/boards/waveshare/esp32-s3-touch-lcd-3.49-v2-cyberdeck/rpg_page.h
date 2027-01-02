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
        kActShowAll
    };
    enum class QuestView : uint8_t { kActive = 0, kAvailable, kDone };

    static void OnLaneEvent(lv_event_t* e);
    static void OnDrawer(lv_event_t* e);

    lv_obj_t* MakeButton(lv_obj_t* parent, int x, int y, int w, int h, const char* text, uint32_t color);
    void BuildIcons();
    void FillSdArt(const rpg::Engine& eng);
    void RebuildDrawer();
    void BuildGear();
    void BuildZone();
    void BuildJob();    // PR D: the CLASS tab (advancement checklist)
    void BuildStats();
    void BuildSkill();
    void BuildQuest();
    void BuildKitFrames();  // PR D: UI kit skill frames on the row colour (once)
    void DrawDrawerBackdrop();  // PR D: the UI kit window into frame_ behind the drawer
    lv_obj_t* BarButton(int x, int w, const char* text, uint32_t color, uint8_t action, int arg, bool enabled);
    lv_obj_t* DrawerRow(const char* text, uint32_t color, uint8_t action, int arg, bool enabled);
    void SetDrawer(bool open, Tab tab);
    void ApplyInput();
    void ReleaseIfLifted(uint32_t now);
    void AddIdleMotion(const rpg::MoveStats& m);
    void LogNpcFallback(int role, int state);
    const lv_image_dsc_t* IconFor(uint16_t key) const;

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
    static constexpr int kIconSlots = 4 + 2;  // 4 weapon classes, HP + MP consumables
    lv_image_dsc_t icon_dsc_[kIconSlots]{};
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
    bool backdrop_done_ = false; // PR D: drawer backdrop drawn for this opening
    bool kit_frames_ = false;    // skill frames composited (BuildKitFrames)
    uint16_t* kit_px_ = nullptr; // 3 x 34 x 34 RGB565 on the row colour (PSRAM)
    lv_image_dsc_t kit_dsc_[3]{};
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

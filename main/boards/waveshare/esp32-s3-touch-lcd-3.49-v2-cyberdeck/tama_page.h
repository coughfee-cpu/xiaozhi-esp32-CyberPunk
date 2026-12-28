#ifndef CYBERDECK_TAMA_PAGE_H
#define CYBERDECK_TAMA_PAGE_H

#include "frame_policy.h"
#include <cstdint>
#include <functional>

#include <lvgl.h>

#include "audio_guard.h"
#include "tama_art.h"
#include "tama_battle.h"
#include "tama_engine.h"
#include "tama_anim.h"
#include "tama_flush.h"
#include "tama_shop.h"
#include "tama_vs_flow.h"
#include "ui_icons.h"

// [ TAMA ] tab (640 x 150 viewport):
//   habitat 400 x 116 (room, furniture, roaming pet, poop, alerts) | screen panel 232 x 150
//   9 x 44 pixel-icon bar: status, feed, toilet, alert, explore, items, love,
//   day care, battle (ui_icons.h); a light / WAKE icon button sits in the
//   habitat's top-right corner (bulb: lights off, moon: lights on, sun: WAKE)
// The habitat is composited in software into a PSRAM RGB565 buffer at 8 FPS
// (game logic stays in TamaGame's one-minute ticks; this is only animation).
// VS (PR #36): TRAIN, SPAR, ADVENTURE (Areas 1-7) and COLOSSEUM (1v1 + 2v2
// cups). A fight takes over the habitat with the tap-to-lock shot meter
// (tama_vs_flow.h: Flow, a timer-driven state machine that never waits for
// input) and runs at 25 FPS (period_ms()); results go through TamaGame.
// Build() and Tick() run in the LVGL task with the display lock held. They never
// read the SD card: /sdcard/tama/ art comes from TamaCache (PSRAM, loaded by a
// background task after the card mounts).
class TamaPage {
public:
    static constexpr uint32_t kTickMs = 125;       // 8 FPS pixel-art animation
    static constexpr uint32_t kBattleTickMs = 40;  // 25 FPS while the gauge sweeps
    // The owner re-times the page timer to this after every Tick().
    // PR #54: 500 ms while idle-throttled (frame_policy.h IdleRedraw).
    // PR #55: the owner sets the throttle state first, so timers inside the
    // page (coin cue, log line, patrol) count the real tick length.
    uint32_t period_ms() const {
        return framepolicy::TamaPeriodMs(fight_shown(), idle_redraw_, kTickMs, kBattleTickMs);
    }
    void SetIdleRedraw(bool on) { idle_redraw_ = on; }
    // PR #55: calm (wake word listening, no habitat touch for 5 s): the
    // cosmetic wall patrol doesn't start, so the idle habitat stays at 2 fps.
    void SetCalm(bool on) { calm_ = on; }
    // PR #55: last habitat press (lv_tick ms); menu rows / icons don't count.
    uint32_t scene_touch_ms() const { return scene_touch_ms_; }
    // PR #55: a row / icon / light button was tapped: run one tick now (the
    // panel rebuild, the action's events), whatever the period.
    bool TakeTickNow() {
        const bool t = tick_now_;
        tick_now_ = false;
        return t;
    }
    // PR #54: something on the habitat moves on its own (full 8 fps needed).
    bool anim_busy() const;
    // PR #49: a fight is on the VS screen (wake word GAME park).
    bool fight_on_screen() const { return fight_shown(); }
    // PR #48: habitat frames not invalidated because they matched the last one.
    uint32_t habitat_skipped() const { return habitat_gate_.skipped(); }

    void Build(lv_obj_t* page);
    void Tick();
    // Sound effects. The owner decides whether the speaker is free
    // (cyberdeck::StateAllowsSfx, no music / clip, DND off) and which sound
    // each one is. Called in the LVGL task; must not block.
    enum class Sfx : uint8_t { kPet, kButton, kAlert, kHit, kWin, kLose, kFlush, kSparkle };
    void SetSfx(std::function<void(Sfx)> sfx) { sfx_ = std::move(sfx); }
    // Status-bar hint for the TAMA tab: the pet needs care (cheap, any task).
    static bool AlertActive();
    // True while a sub-menu list is scrolling (drag or throw): the owner pauses
    // the habitat timer then. `hook` runs (LVGL task) whenever it changes.
    bool scrolling() const { return scrolling_; }
    void SetScrollHook(std::function<void()> hook) { scroll_hook_ = std::move(hook); }
    // Safety net for a missed LV_EVENT_SCROLL_END (e.g. the list was rebuilt
    // mid-throw); cheap, called from the owner's UI tick while TAMA is shown.
    void PollScroll();

private:
    enum class Motion : uint8_t { kIdle, kWalk, kHop };
    enum class VsView : uint8_t { kMenu, kAdventure, kColosseum };

    void BuildIconBar(lv_obj_t* page);
    void BuildSleepButton(lv_obj_t* page);
    void UpdateSleepButton();
    lv_image_dsc_t* IconDsc(ui_icons::Icon icon, uint32_t rgb);
    void ShowScreen(tama::Screen screen);
    void RebuildPanel();
    void BuildStatus();
    void BuildFeed();
    void BuildToilet();
    void BuildAlert();
    void BuildExplore();
    // EXPLORE outing (PR #41): live MM:SS / step bars on the panel, the
    // habitat's map-pin badge.
    void UpdateOutingCard();
    void DrawOutingBadge();
    lv_obj_t* AddBar(lv_obj_t* parent, int x, int y, int w, uint32_t color);  // returns the fill
    void BuildItem();
    void BuildLove();
    void BuildCare();
    void BuildEggChoice();
    void BuildFarewell();  // PR #59 "return to egg"
    void DrawGrave();
    void BuildBattle();
    void BuildVsMenu();
    void BuildAdventure();
    void BuildColosseum();
    void BuildFight();
    void AddShopTabs();
    void BuildShopShelf();
    void BuildHomeGrid();
    // Icon grids (PR #38 SHOP; PR #40 FEED and HOME): a row of category tabs,
    // item tiles, the action button for the selected tile.
    struct ShopSlot {
        int16_t id;      // item id, or kSelAuto / kSelNone
        uint8_t flags;   // kSlot*
        char text[12];   // price or count under the icon
    };
    enum : uint8_t { kSlotSeason = 1, kSlotEquipped = 4, kSlotDim = 8 };
    static constexpr int kSelNothing = -100;                  // nothing selected
    static constexpr int kSelAuto = tama::shop::kHomeAuto;    // HOME > BG: AUTO
    static constexpr int kSelNone = tama::shop::kHomeNone;    // HOME > FURN: empty room
    // Which grid the open screen shows: ITEM = SHOP (for sale), FEED = the
    // stocked consumables, CARE = HOME (owned rooms / accessories + ANYA CARE).
    enum class GridView : uint8_t { kShop, kFeed, kHome };
    GridView grid_view() const;
    tama::shop::Category GridCat() const;
    void AddCatTabs(const ui_icons::Icon* icons, int n, int active, uint8_t action);
    void AddItemGrid(const ShopSlot* slots, int n);
    void AddShopAction();
    bool ShopGoAction(uint8_t& action, int& arg) const;
    lv_image_dsc_t* ItemDsc(tama::shop::Category c, int id);
    lv_image_dsc_t* ThumbDsc(int cell);
    void RenderFlush();
    int SkullX(int x) const;
    // Battles / training (render-side state; results go through TamaGame).
    // `prompt_first`: show the FIGHT / EXIT prompt before the battle.
    void StartVs(tama::vs::Mode mode, tama::BattleKind kind, int foe, int foe2, bool prompt_first);
    void SetupFight();        // fighters + meters from the engine, then the intro
    void PreparePrompt();     // next wave / round foes from the engine
    bool HandleVsAction(uint8_t action, int arg);
    void TickBattle();
    void PlayImpact(int volley, int shot);
    void RenderBattle();
    void RenderBanner();
    void DrawActor(int actor, int x, int y, int anim);
    int ActorX(int actor) const;
    void OnBattleTap();
    // Keeps the log / credits / alert labels off the shot meter (rule 26).
    void UpdateOverlays();
    void FinishBattle(bool forfeit);
    void LoadFoe(int foe, uint16_t* const dst[2], int& loaded);
    void WarmTagShots();  // PR #60: 2v2 ally / foe 2 shots into cache slots 2 / 3
    // The fight owns the habitat only while the VS screen is shown (PR #37).
    // Leaving VS mid-fight pauses it (meter, volleys and the 4 s timeout
    // freeze) and the habitat shows the room again; a result / banner still
    // finishes off-screen, and a prompt reached there stops the flow (the run
    // waits in the engine: CONTINUE). Before, the shot meter and HP bars kept
    // drawing over STAT and the other screens.
    bool fight_shown() const { return flow_.active() && screen_ == tama::Screen::kBattle; }
    const uint16_t* PetFrame(int sd_frame, int fallback) const;
    const uint16_t* FoeFrame(int sd_frame, int fallback) const;
    // Set by PetFrame / FoeFrame: the frame they returned faces left.
    mutable bool pet_art_left_ = false;
    mutable bool foe_art_left_ = false;
    // Set by PetFrame: the frame came from an SD frame set, or is a healthy
    // frame of a sick pet (distress tint + wobble).
    mutable bool pet_from_frames_ = false;
    mutable bool pet_distress_ = false;
    lv_obj_t* AddText(const char* text, uint32_t color);
    // `icon`: food icon index (tama::kFoodIcons) shown at the left, -1 none.
    lv_obj_t* AddButton(const char* text, uint32_t color, uint8_t action, int arg, bool enabled = true,
                        int icon = -1);
    lv_obj_t* AddBar(const char* label, int value, int max, uint32_t color);
    void AddLightsButton();
    uint32_t PanelSignature() const;

    void LoadAssets();
    void BuildFoodIcons();
    void SetScrolling(bool scrolling);
    void UpdateRoaming();
    void Render();
    void RenderSleeper(int x, bool in_bed);
    // PR #42: the placed furniture piece, behind the pet (DrawFurnitureLayer),
    // and its lit pixels again after the night tint where nothing covers them.
    void DrawFurnitureLayer();
    void RelightFurniture();
    void ShowLog(const char* text, bool ok);
    const char* Money() const { return yen_glyph_ ? "\xC2\xA5" : "CR "; }
    // 44 px grid tiles (PR #42): "¥120" fits, "CR 120" does not, so a font
    // without the yen glyph shows the bare number (the title has the wallet).
    const char* TileMoney() const { return yen_glyph_ ? "\xC2\xA5" : ""; }

    static void OnIconClicked(lv_event_t* e);
    static void OnSleepClicked(lv_event_t* e);
    static void OnRowClicked(lv_event_t* e);
    static void OnHabitatPressed(lv_event_t* e);
    static void OnListScroll(lv_event_t* e);
    void SpawnHearts(int count);

    lv_obj_t* page_ = nullptr;
    lv_obj_t* habitat_img_ = nullptr;
    lv_obj_t* log_label_ = nullptr;
    lv_obj_t* alert_label_ = nullptr;
    lv_obj_t* credits_label_ = nullptr;
    lv_obj_t* panel_title_ = nullptr;
    lv_obj_t* panel_list_ = nullptr;
    lv_obj_t* icons_[static_cast<int>(tama::Screen::kCount)] = {};
    lv_obj_t* icon_imgs_[static_cast<int>(tama::Screen::kCount)] = {};
    lv_obj_t* sleep_btn_ = nullptr;  // habitat light / WAKE button
    lv_obj_t* sleep_img_ = nullptr;
    int sleep_mode_ = -1;            // shown: 0 lights on, 1 lights off, 2 asleep (WAKE), 3 hidden
    // Pixel icons rendered once (PSRAM ARGB8888, 24 x 24), one per (icon, colour).
    static constexpr int kIconScale = 2;
    static constexpr int kIconPx = ui_icons::kGrid * kIconScale;
    static constexpr int kIconSlots = 40;
    struct IconSlot {
        uint8_t icon;
        uint32_t rgb;
        lv_image_dsc_t dsc;
    };
    IconSlot icon_slots_[kIconSlots] = {};
    int icon_slot_count_ = 0;
    uint32_t* icon_px_ = nullptr;
    lv_image_dsc_t habitat_dsc_ = {};

    // PSRAM buffers
    uint16_t* frame_ = nullptr;      // 400 x 116 composited frame
    // PR #48: FULL render redraws the whole screen for any invalidation, so an
    // unchanged habitat frame (pet standing still, asleep) is not invalidated.
    audioguard::RedrawGate habitat_gate_;
    uint16_t* room_ = nullptr;       // 400 x 116 background cache
    uint16_t* pet_[2] = {};          // 32 x 32 frames
    uint16_t* furn_ = nullptr;       // kFurnW x kFurnH placed furniture (PR #42)
    uint16_t* furn_glow_ = nullptr;  // kFurnW x kFurnH: its lit pixels (kKey elsewhere)
    uint16_t* scratch_ = nullptr;    // 32 x 32 (white flash)
    uint16_t* eggs_ = nullptr;       // kEggTypes x 2 frames x 32 x 32 (egg choice)
    uint16_t* foe_[2] = {};          // 32 x 32 built-in foe frames
    uint16_t* foe_flash_ = nullptr;  // 32 x 32 (foe hit flash)
    uint16_t* foe2_[2] = {};         // 32 x 32 built-in frames: the 2nd foe (2v2)
    uint16_t* ally_[2] = {};         // 32 x 32 built-in frames: the CPU ally (2v2)
    uint16_t shot_buf_[tama::kShotSize * tama::kShotSize] = {};  // tinted SD projectile
    uint16_t* poop_[2] = {};         // 12 x 12
    uint16_t* sick_icon_ = nullptr;  // 10 x 10
    uint16_t* heart_icon_ = nullptr; // 10 x 10
    uint16_t* zzz_icon_ = nullptr;   // 10 x 10
    uint16_t* bed_ = nullptr;        // kBedW x kBedH
    uint16_t* sleep_pet_ = nullptr;  // 32 x 32: frame 0 with closed eyes
    uint16_t* food_ = nullptr;       // kFoodIcons x 20 x 20 (kKey transparent, habitat)
    uint8_t* food_ui_ = nullptr;     // kFoodIcons x RGB565 copies on kBg for the menu rows
    lv_image_dsc_t food_dsc_[tama::kFoodIcons] = {};

    tama::PetState st_ = {};
    tama::Screen screen_ = tama::Screen::kStatus;
    int feed_tab_ = 0;               // FEED: FOOD / SNACK / SUPP (shop::kFeedTab)
    int home_tab_ = static_cast<int>(tama::shop::HomeTab::kCare);  // HOME: BG / FURN / ANYA CARE
    int love_sel_ = -1;              // RELATIONS: selected character (-1 none)
    bool love_scroll_bar_ = false;   // after a selection: scroll the MATE bar into view
    lv_obj_t* love_bar_ = nullptr;   // the MATE bar (rebuilt with the panel)
    // RELATIONS heart pips: 10 x 10 RGB565 on kBg, [0] filled, [1] empty.
    uint16_t love_heart_px_[2][tama::art::kIconSize * tama::art::kIconSize] = {};
    lv_image_dsc_t love_heart_dsc_[2] = {};
    bool love_hearts_ready_ = false;
    const lv_image_dsc_t* LoveHeart(bool full);
    int shop_sel_ = kSelNothing;     // selected grid slot's item id (EXPLORE: the place)
    lv_obj_t* outing_time_lbl_ = nullptr;   // EXPLORE card (rebuilt with the panel)
    lv_obj_t* outing_time_fill_ = nullptr;
    lv_obj_t* outing_step_lbl_ = nullptr;
    lv_obj_t* outing_step_fill_ = nullptr;
    int outing_cd_seen_ = -1;      // explore_cd last seen (for the seconds between minute ticks)
    bool outing_phase_known_ = false;
    uint32_t outing_cd_ms_ = 0;    // lv_tick when explore_cd last changed
    // Item thumbnails on kBg (RGB565, PSRAM): rooms 36 x 24, furniture 32 x 26
    // (its own art at 1x, never on a head; the cell holds 36 x 24 = 864 px).
    static constexpr int kThumbW = 36, kThumbH = 24;
    static_assert(tama::art::kFurnW * tama::art::kFurnH <= kThumbW * kThumbH, "furniture thumb fits a cell");
    static constexpr int kThumbCells = tama::kRooms + tama::kFurniture;
    uint16_t* thumb_px_ = nullptr;
    bool thumb_ready_[kThumbCells] = {};
    lv_image_dsc_t thumb_dsc_[kThumbCells] = {};
    int shop_cat_ = static_cast<int>(tama::shop::Category::kFood);  // ITEM category tab
    int32_t today_ = 0;              // local yyyymmdd, 0 unknown (refreshed every 64 ticks)
    int festival_ = 0;               // festival of the room shown (0: an ordinary room)
    bool yen_glyph_ = false;
    uint32_t panel_sig_ = 0;
    bool panel_dirty_ = true;
    bool idle_redraw_ = false;     // PR #54/#55: 500 ms period right now
    bool calm_ = false;            // PR #55: no wall patrol while calm
    bool tick_now_ = false;        // PR #55: a menu tap wants one tick now
    uint32_t scene_touch_ms_ = 0;  // PR #55: last habitat press
    uint32_t seen_event_ = 0;
    uint32_t seen_daycare_ = 0;
    int log_left_ms_ = 0;

    // Loaded asset keys (-1: none yet)
    int asset_species_ = -1;
    int furn_drawn_ = -2;            // piece in furn_ / furn_glow_ (-1 none)
    int asset_bg_ = -1;
    bool asset_accent_ = false;
    bool asset_sick_ = false;
    bool pet_from_sd_ = false;       // pet_[] came from /sdcard/tama/pet (no sick variant)
    // PR #46 (asset_state.h): pet_[] is filled only once the /sdcard/tama/pet
    // sheet is settled (ready or missing), never with built-in art while the
    // card is still being read. -1: not filled yet.
    int pet_filled_ = -1;
    int requested_species_ = -3;     // slot 0 frame set asked for (-1 none)
    int room_filled_ = -1;           // room_ holds this room (-1: blank, still loading)
    uint16_t* held_ = nullptr;       // last SD pet frame drawn (held while the next set loads)
    mutable bool held_ok_ = false;
    mutable bool held_left_ = false;
    void WarmFoe();
    bool cache_seen_ = false;        // TamaCache (SD art in PSRAM) was ready at the last load
    bool scrolling_ = false;
    std::function<void()> scroll_hook_;

    // Animation (render-side only)
    uint32_t ticks_ = 0;
    Motion motion_ = Motion::kIdle;
    float pet_x_ = 168.0f;
    float target_x_ = 168.0f;
    bool face_left_ = false;
    int motion_ticks_ = 10;
    int hop_ticks_ = 0;
    int flash_ticks_ = 0;
    bool big_hop_ = false;           // favourite food: higher jumps
    int eat_icon_ = -1;              // food shown next to the pet
    int eat_ticks_ = 0;
    struct Heart {
        int16_t x, y;                // habitat pixels
        int8_t ttl;                  // ticks left (0: free)
        int8_t drift;
    };
    Heart hearts_[6] = {};
    tama::anim::RefuseShake refuse_;  // a refused action: head shake (PR #38)
    tama::anim::EdgePatrol patrol_;   // wall arrival: face it, attack pose x2 (PR #38)
    tama::anim::RoamPicker roam_;     // next walk target: every 2nd a wall (PR #39)
    uint32_t last_tick_ms_ = 0;       // a long gap (tab hidden / locked) cancels both
    // Floating "+N" coin cue (PR #38): any rise of the credits snapshot.
    lv_obj_t* coin_label_ = nullptr;
    bool coin_init_ = false;
    uint32_t coin_seen_ = 0;          // credits at the last tick
    int coin_pending_ = 0;            // earned during a fight: shown after it
    int coin_shown_ = 0;
    int coin_ms_ = 0;                 // cue time left
    void UpdateCoinCue();
    tama::FlushAnim flush_;          // WC flush (PR #37)
    uint32_t rng_ = 0x1234567u;

    // Battle / training view (PR #36: tama_vs_flow.h drives the phases)
    tama::vs::Flow flow_;
    // PR #49: fight steps from elapsed ms (fixed 40 ms steps, <= 250 ms catch-up).
    framepolicy::FixedStepClock battle_clock_{kBattleTickMs, 250};
    tama::vs::EncounterBeat encounter_;  // angry once per opponent (PR #40)
    uint32_t run_serial_ = 0;            // bumped by a fresh fight / run, not CONTINUE
    VsView vs_view_ = VsView::kMenu;
    tama::BattleKind bkind_ = tama::BattleKind::kWild;
    tama::battle::Battle battle_;
    tama::battle::TagBattle tag_;
    tama::vs::RoundPlan plan_;
    int vol_ = 0, vt_ = 0;    // volley being played, ticks into it
    bool round_over_ = false;
    int bfoe_ = -1;           // species index (foe 1)
    int bfoe2_ = -1;          // foe 2 (2v2), -1 none
    int bally_ = -1;          // CPU ally (2v2), -1 none
    int bfoe_loaded_ = -1;    // foe_ frames drawn for
    int bfoe2_loaded_ = -1, bally_loaded_ = -1;
    int train_hits_ = 0;
    int my_hp_view_ = 0, foe_hp_view_ = 0;  // 1v1 HP, or the 2v2 team pools
    int flash_[4] = {}, dodge_[4] = {};     // per vs::Actor
    int dmg_ = 0, dmg_ttl_ = 0, dmg_x_ = 0, dmg_y_ = 0;
    bool dmg_crit_ = false;
    bool recorded_ = false;
    int run_area_ = 0;        // adventure area of the battle being played
    int banner_trophy_ = 0;   // banner: trophy id (cup), 0 = area cleared
    int banner_area_ = 0;
    std::function<void(Sfx)> sfx_;
    void PlaySfx(Sfx sfx) {
        if (sfx_) {
            sfx_(sfx);
        }
    }
    bool alert_seen_ = false;
    bool rebuild_queued_ = false;  // ShowScreen's panel rebuild is pending (lv_async_call)  // alert rising edge -> Sfx::kAlert
};

#endif  // CYBERDECK_TAMA_PAGE_H

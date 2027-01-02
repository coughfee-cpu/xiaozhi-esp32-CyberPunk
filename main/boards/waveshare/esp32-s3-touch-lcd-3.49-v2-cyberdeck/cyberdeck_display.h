#ifndef CYBERDECK_DISPLAY_H
#define CYBERDECK_DISPLAY_H

#include "frame_policy.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

#include "anya_sprite.h"
#include "config.h"
#include "lock_gesture.h"
#include "lcd_display.h"
#include "mp3_page.h"
#include "rpg_page.h"
#include "tama_page.h"

class CyberdeckBacklight;
class BatteryMonitor;

// Board hooks the [ SET ] tab needs but which live outside the UI.
struct CyberdeckHooks {
    std::function<void(bool)> on_wifi_toggle;
    std::function<void(bool)> on_bt_toggle;
};

// 640 x 172 landscape Cyberdeck shell on the AXS15231B (portrait panel,
// software-rotated). Replaces the stock LcdDisplay layout with:
//   - a persistent 640 x 22 top status bar: "< HUB" sign + view title (PR #64;
//     the old [ ANYA | TAMA | RPG | MP3 | SET ] tabs with CYBERDECK_HUB_UI 0),
//     DND badge, Wi-Fi/BT, battery icon, board temperature, clock, steps
//   - a 640 x 150 viewport: the CITY HUB (five building hitboxes) or one page per tab
//   - screen lock (auto-timeout / PWR): backlight off, LVGL paused; unlock with
//     PWR or a double tap (both taps swallowed), see EnterSleep()
class CyberdeckDisplay : public LcdDisplay {
public:
    // kTabHub (PR #64) is the CITY HUB view: not a page, so every
    // `active_tab_ == kTabX` check reads false on it and its timers pause.
    enum Tab : uint8_t { kTabAnya = 0, kTabTama, kTabRpg, kTabMp3, kTabSet, kTabCount, kTabHub = kTabCount };
    static const char* TabName(Tab tab);

    CyberdeckDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                     CyberdeckBacklight* backlight, BatteryMonitor* battery,
                     CyberdeckHooks hooks);
    ~CyberdeckDisplay();

    // Display overrides
    void SetupUI() override;
    bool SetEmotion(const char* emotion) override;
    void SetChatMessage(const char* role, const char* content) override;
    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    using LcdDisplay::ShowNotification;
    void RemoveChatMessage(const char* role, const char* content) override;
    void ClearChatMessages() override;
    void SetTheme(Theme* theme) override;
    void SetHideSubtitle(bool hide) override;
    void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    void SetPowerSaveMode(bool on) override;
    void UpdateStatusBar(bool update_all = false) override;

    // Thread-safe helpers (take the LVGL lock).
    void WakeScreen(const char* source = "wake call");
    // Boot: the screen starts unlocked; the backlight comes on at the saved
    // brightness (10..100 %, never 0) right after the first frame reaches the
    // panel, or after LCD_BOOT_BACKLIGHT_MS if no frame came. Independent of
    // the lock / wake state. Called once by the board constructor.
    void StartBootBacklight();
    // PWR click: lock now (backlight off, LVGL paused, light sleep
    // allowed). The saved brightness is untouched; PWR, a double tap or (with
    // LOCK VOICE WAKE on) the wake word wakes it again.
    void LockScreen();
    // Automatic events (battery, boredom, dizzy, listening): restart the
    // auto-timeout of an awake screen. Never wakes a locked one.
    void NudgeScreen();
    // Settings changed outside the UI (microSD restore): re-apply the
    // brightness and refresh the SET tab on the next UI check. Any task.
    void ReapplySettings() { reapply_settings_.store(true); }
    // Set and persist the user brightness (10..100 %) from [ SET ] or MCP, apply it
    // unless the screen is asleep, and refresh the slider.
    void SetUserBrightness(int percent);
    void ShowAnyaLine(const char* text);
    void ShowHearts();
    // Short status-line reaction (3 s) next to the AFF / mood readout.
    void ShowReaction(const char* text);
    void PlayHenshinAnimation();
    void ShowTab(Tab tab);

    Tab active_tab() const { return active_tab_; }
    lv_display_t* lvgl_display() const { return display_; }
    bool screen_asleep() const { return asleep_; }

private:
    // Panel flush (FULL mode, 2 PSRAM frames; a flush task rotates into 2 DMA chunks)
    static bool FlushReadyCallback(esp_lcd_panel_io_handle_t panel_io,
                                   esp_lcd_panel_io_event_data_t* edata, void* user_ctx);
    static void FlushCallback(lv_display_t* drv, const lv_area_t* area, uint8_t* color_map);
    static void FlushWaitCallback(lv_display_t* drv);
    static void OnRefrStart(lv_event_t* e);
    static void OnInvalidateArea(lv_event_t* e);  // PR #76

public:
    // PR #49 UI diag: the touch read callback (LVGL task) reports each read,
    // and every LVGL timer callback reports its run time.
    static void NoteTouchRead();
    static void NoteTimer(framepolicy::TimerId id, int64_t start_us);

private:

    void BuildStatusBar(lv_obj_t* screen);
    void BuildAnyaPage(lv_obj_t* page);
    void BuildSetPage(lv_obj_t* page);
    void RefreshSettingsWidgets();
    void UpdateBatteryWidgets();
    void UpdateTempAndSteps();  // LVGL lock held
    void ApplyThemeFonts();
    void OnUiTick();       // 100 ms, LVGL task
    void OnSleepCheck();   // 500 ms, LVGL task
    void OnMp3Tick();      // 66 ms (15 FPS cap), LVGL task
    void OnTamaTick();     // 125 ms (8 FPS; 40 ms during a TAMA battle), LVGL task
    void OnRpgTick();      // 40 ms (25 FPS lane), LVGL task
    // Run the MP3 / visualizer and TAMA habitat timers only while their tab is
    // shown and the screen is awake (LVGL lock held).
    void UpdateMp3TimerLocked();
    void UpdateTamaTimerLocked();
    // [ RPG ] lane timer: runs only while the RPG tab is shown and the screen
    // is awake (called from UpdateMp3TimerLocked, like the TAMA timer).
    void UpdateRpgTimerLocked();
    // Touch pressed or a scroll in progress (LVGL task); also stored in ui_busy_.
    bool RefreshUiBusyLocked();
    // Apply a volume off the LVGL task (coalesced); `commit` also saves it.
    void SyncVolumeFromCodec();  // PR #75: SET slider + cfg copy follow the codec
    void QueueVolume(int value, bool commit);
    void EnterSleep(const char* reason);
    void ExitSleepLocked(const char* source = "?");
    void CheckWakeBacklight();  // fallback + first-frame latency log (UI tick, 100 ms)
    void SetSubtitle(const char* text, uint32_t color);  // LVGL lock held
    void AutoScrollSubtitle();                            // LVGL lock held

    static void OnTabClicked(lv_event_t* e);
    static void OnPortraitEvent(lv_event_t* e);
    static void OnTalkClicked(lv_event_t* e);
    static void OnBatteryChipClicked(lv_event_t* e);
    static void OnBrightnessEvent(lv_event_t* e);
    static void OnVolumeEvent(lv_event_t* e);
    static void OnTimeoutClicked(lv_event_t* e);
    static void OnHubBuildingClicked(lv_event_t* e);
    static void OnHubBackClicked(lv_event_t* e);
    void BuildHubPage(lv_obj_t* page);
    void BuildHubBackButton();
    static void InitRibbonDsc(lv_image_dsc_t* dsc, const uint16_t* px);
    lv_obj_t* MakeRibbon(lv_obj_t* parent, const lv_image_dsc_t* dsc);
    void UpdateHubBackLocked(bool game_live);
    void UpdateHubAlertLocked(bool alert);
    static void OnSwitchChanged(lv_event_t* e);
    static void OnWakeCatcherPressed(lv_event_t* e);

    CyberdeckBacklight* backlight_;
    BatteryMonitor* battery_;
    CyberdeckHooks hooks_;
    AnyaSprite sprite_;
    Mp3Page mp3_page_;
    TamaPage tama_page_;
    RpgPage rpg_page_;
    int64_t last_mp3_tick_us_ = 0;

    Tab active_tab_ = kTabAnya;
    lv_obj_t* tab_buttons_[kTabCount] = {};
    lv_obj_t* pages_[kTabCount] = {};

    // CITY HUB (PR #64, hub_layout.h / hub_art.h)
    lv_obj_t* hub_page_ = nullptr;
    uint16_t* hub_px_ = nullptr;        // 640 x 150 RGB565, PSRAM, expanded once
    lv_image_dsc_t hub_dsc_ = {};
    lv_obj_t* hub_title_ = nullptr;     // top bar: red "HUB" ribbon banner (hub only)
    lv_obj_t* hub_back_ = nullptr;      // invisible back hitbox (tab views)
    lv_obj_t* hub_back_sign_ = nullptr; // "< HUB" ribbon inside the top bar
    lv_image_dsc_t ribbon_hub_dsc_ = {};    // hub_ribbon.h: headers only, pixels (label baked in) in flash
    lv_image_dsc_t ribbon_back_dsc_ = {};   // "< HUB"
    lv_image_dsc_t ribbon_alert_dsc_ = {};  // "< HUB" in yellow while TAMA needs care
    lv_obj_t* hub_view_title_ = nullptr;
    lv_obj_t* hub_alert_ = nullptr;     // TAMA "!" over the pet house (hub)
    int hub_back_h_ = -1;
    bool hub_alert_on_ = false;

    // Status bar extras
    lv_obj_t* dnd_badge_ = nullptr;
    lv_obj_t* bt_label_ = nullptr;
    lv_obj_t* temp_label_ = nullptr;   // QMI8658 die temperature (battery % is on the ANYA card)
    lv_obj_t* steps_label_ = nullptr;
    int32_t shown_temp_ = 0x7FFFFFFF;
    int shown_steps_ = -1;
    bool degree_glyph_ = false;        // text font has U+00B0

    // ANYA page
    lv_obj_t* portrait_panel_ = nullptr;
    lv_obj_t* focus_badge_ = nullptr;
    lv_obj_t* anya_hud_ = nullptr;       // ANYA HUD frame: border = the RPG Safehouse theme (Phase 4B)
    uint32_t anya_accent_ = 0xFFFFFFFF;
    lv_obj_t* anya_status_label_ = nullptr;
    lv_obj_t* affection_bar_ = nullptr;
    lv_obj_t* affection_label_ = nullptr;
    std::atomic<bool> reapply_settings_{false};
    lv_obj_t* mood_label_ = nullptr;
    int64_t mood_changed_us_ = 0;          // last mood badge change (dwell)      // status badge (no bar)
    lv_obj_t* chat_scroll_ = nullptr;     // subtitle box: wraps, auto-scrolls
    char reaction_text_[48] = {};
    std::atomic<int64_t> reaction_until_us_{0};
    lv_obj_t* battery_chip_label_ = nullptr;
    bool battery_chip_detailed_ = false;

    // SET page
    lv_obj_t* brightness_slider_ = nullptr;
    lv_obj_t* brightness_label_ = nullptr;
    lv_obj_t* volume_slider_ = nullptr;
    lv_obj_t* volume_label_ = nullptr;
    lv_obj_t* timeout_buttons_[4] = {};
    lv_obj_t* wifi_switch_ = nullptr;
    lv_obj_t* bt_switch_ = nullptr;
    lv_obj_t* dnd_switch_ = nullptr;
    lv_obj_t* lock_voice_switch_ = nullptr;
    lv_obj_t* set_battery_label_ = nullptr;

    // Sleep / wake
    lv_obj_t* wake_catcher_ = nullptr;
    DoubleTapDetector unlock_tap_{LOCK_DOUBLE_TAP_MS * 1000LL, LOCK_DOUBLE_TAP_PX,
                                  LOCK_TAP_DEBOUNCE_MS * 1000LL, LOCK_TAP_MAX_HOLD_MS * 1000LL};
    std::atomic<bool> asleep_{false};
    bool touch_paused_ = false;  // deep standby: touch read timer stopped (PR #46, LVGL task)
    bool was_in_chat_ = false;  // OnSleepCheck: last state was listening / speaking
    bool system_message_shown_ = false;  // an alert is in the subtitle box
    lv_timer_t* ui_timer_ = nullptr;
    lv_timer_t* sleep_timer_ = nullptr;
    lv_timer_t* mp3_timer_ = nullptr;
    lv_timer_t* tama_timer_ = nullptr;
    bool tama_timer_running_ = true;  // lv_timer_create() starts it running
    uint32_t tama_period_ms_ = TamaPage::kTickMs;
    lv_timer_t* rpg_timer_ = nullptr;
    bool rpg_timer_running_ = true;
    lv_draw_buf_t draw_bufs_[2] = {};
    std::atomic<bool> ui_busy_{false};             // read by UpdateStatusBar (main task)
    std::atomic<bool> status_deferred_{false};
    std::atomic<bool> status_deferred_all_{false};
    bool temp_steps_due_ = false;
    int64_t last_volume_preview_us_ = 0;
    uint32_t volume_gen_seen_ = 0;  // CyberdeckAudioCodec::volume_gen() last applied
    std::atomic<int> pending_volume_{70};
    std::atomic<bool> pending_volume_commit_{false};
    std::atomic<bool> volume_apply_queued_{false};
    bool tama_tab_alert_ = false;  // TAMA tab label shows the pet's alert

    // Portrait animation state
    int64_t next_blink_us_ = 0;
    int64_t blink_until_us_ = 0;
    int64_t speech_until_us_ = 0;
    uint32_t ui_ticks_ = 0;
    bool last_low_battery_ = false;

    // PR #48 UI diagnostics (LVGL task): frames flushed, the UI tick's worst
    // late interval, logged (on the main task) on a tab switch and every 30 s.
    void LogUiDiag(const char* reason);
    // PR #49: tick gaps are measured between two awake ticks only (Reset on
    // lock and wake: the first post-wake diag no longer reports the lock).
    framepolicy::TickGapTracker tick_gap_;
    framepolicy::SpikeLimiter spike_;
    framepolicy::RenderSpikeGate render_spike_;  // PR #76
    void ResetUiDiagWindow();
    void LogUiSpike(uint32_t gap);
    void LogRenderSpike();  // PR #76
    // TAMA fight / RPG combat on screen -> CyberdeckPower (wake word GAME park).
    void UpdateGameRealtime();
    // PR #54: idle redraw throttle (frame_policy.h IdleRedraw): the wake word
    // listens and no touch for 5 s. UpdateTamaPeriod() re-times the TAMA timer
    // (40 / 125 / 500 ms) and fires it at once when the rate goes back up.
    bool WakeWordListening() const;  // PR #55: running and not parked by the board
    void UpdateTamaPeriod();
    bool tama_idle_redraw_ = false;
    framepolicy::IdleBlock tama_idle_block_ = framepolicy::IdleBlock::kParked;  // PR #55
    int64_t diag_window_us_ = 0;
    uint32_t diag_frames_ = 0;
    uint32_t anya_skipped_ticks_ = 0;
};

#endif  // CYBERDECK_DISPLAY_H

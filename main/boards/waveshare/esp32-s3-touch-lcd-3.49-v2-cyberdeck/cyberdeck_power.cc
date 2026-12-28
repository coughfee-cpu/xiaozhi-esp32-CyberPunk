#include "cyberdeck_power.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>

#include "application.h"
#include "board.h"
#include "config.h"
#include "display.h"
#include "cyberdeck_settings.h"
#include "frame_policy.h"
#include "lock_power.h"
#include "music_player.h"
#include "sd_voice.h"

#define TAG "CyberdeckPower"

namespace {
constexpr int64_t kAwakeReleaseDelayUs = 1000 * 1000;  // after the backlight fade-out
constexpr int64_t kParkRetryUs = 2000 * 1000;           // re-park if something restarted it
constexpr int64_t kPowerDownRetryUs = 2000 * 1000;      // codec close retry while locked
// esp_pm_dump_locks() after locking: once the awake lock is gone, after the
// codecs closed, once when everything should be quiet, and (PR #50) once in
// steady state after deep standby (10 min) with the light-sleep share.
constexpr int64_t kDumpAtUs[] = {3LL * 1000 * 1000, 10LL * 1000 * 1000, 60LL * 1000 * 1000,
                                 600LL * 1000 * 1000};
constexpr int kDumpCount = sizeof(kDumpAtUs) / sizeof(kDumpAtUs[0]);

// PR #50: light sleep counter. The exit callback runs in the IDLE task right
// after each automatic light sleep, scheduler stopped: it only adds to words in
// DRAM (no allocation, no lock, no logging), and is itself in IRAM.
DRAM_ATTR lockpwr::SleepAccum g_sleep;
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
esp_err_t IRAM_ATTR OnLightSleepExit(int64_t slept_us, void* /*arg*/) {
    g_sleep.Add(slept_us);
    return ESP_OK;
}
#endif

// PR #50: the last lock's summary in RTC no-init RAM (kept across esp_restart,
// lost on a power cut), sealed with a check word.
static_assert(sizeof(lockpwr::LockSummary) % 4 == 0, "LockSummary must be whole words");
RTC_NOINIT_ATTR uint32_t g_last_lock_words[sizeof(lockpwr::LockSummary) / 4];
bool LoadLastLock(lockpwr::LockSummary& out) {
    memcpy(&out, g_last_lock_words, sizeof(out));
    return lockpwr::LockSummaryValid(out);
}
}  // namespace

void CyberdeckPower::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initialized_) {
        return;
    }
    initialized_ = true;
#if CONFIG_PM_ENABLE
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "deck_awake", &awake_lock_);
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "deck_audio", &audio_cpu_lock_);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "deck_audio_nls", &audio_nls_lock_);
    // Take the awake lock before DFS starts, so the UI never runs slower.
    ApplyLocksLocked(esp_timer_get_time());

    esp_pm_config_t cfg = {};
    cfg.max_freq_mhz = PM_MAX_CPU_FREQ_MHZ;
    cfg.min_freq_mhz = PM_MIN_CPU_FREQ_MHZ;
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    cfg.light_sleep_enable = true;
#else
    cfg.light_sleep_enable = false;
#endif
    esp_err_t err = esp_pm_configure(&cfg);
    // PR #47: always log the result (the PR #46 log never said whether DFS /
    // light sleep were actually configured).
    ESP_LOGI(TAG, "esp_pm_configure(%d..%d MHz, light_sleep %d) -> %s (tickless idle %s, idle before sleep %d ticks)",
             PM_MIN_CPU_FREQ_MHZ, PM_MAX_CPU_FREQ_MHZ, cfg.light_sleep_enable ? 1 : 0, esp_err_to_name(err),
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
             "on", CONFIG_FREERTOS_IDLE_TIME_BEFORE_SLEEP
#else
             "off", 0
#endif
    );
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure failed: no DFS / light sleep while locked");
        return;
    }
    esp_pm_config_t now_cfg = {};
    if (esp_pm_get_configuration(&now_cfg) == ESP_OK) {
        ESP_LOGI(TAG, "Power management active: %d..%d MHz, light sleep %s", now_cfg.min_freq_mhz,
                 now_cfg.max_freq_mhz, now_cfg.light_sleep_enable ? "on" : "off");
    }
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
    // PR #50: count every automatic light sleep (exit callback only).
    esp_pm_sleep_cbs_register_config_t cbs = {};
    cbs.exit_cb = OnLightSleepExit;
    const esp_err_t cb_err = esp_pm_light_sleep_register_cbs(&cbs);
    sleep_counter_ = cb_err == ESP_OK;
    ESP_LOGI(TAG, "Light sleep counter: %s", sleep_counter_ ? "on" : esp_err_to_name(cb_err));
#else
    ESP_LOGW(TAG, "Light sleep counter: off (CONFIG_PM_LIGHT_SLEEP_CALLBACKS not set)");
#endif
#else
    ESP_LOGW(TAG, "CONFIG_PM_ENABLE is off: the screen lock cannot light-sleep");
#endif
}

void CyberdeckPower::SetProbes(Probes probes) {
    std::lock_guard<std::mutex> lock(mutex_);
    probes_ = std::move(probes);
}

void CyberdeckPower::BatteryNow(lockpwr::BatteryMark& mark) {
    mark = lockpwr::BatteryMark{};
    if (probes_.battery) {
        probes_.battery(mark);
    }
}

void CyberdeckPower::SetScreenAwake(bool awake, const char* source) {
    bool enable_backlight = false;
    const int64_t now = esp_timer_get_time();
    lockpwr::WakeSnapshot snap;
    bool had_lock = false;
    // Captured BEFORE anything is restored (PR #47): the PR #46 "Power wake"
    // line read the state after the wake had already raised EXIO1 and cleared
    // the deep-standby flag, so it always said "enable high, touch 100 Hz".
    const uint32_t duty_before = probes_.backlight_duty ? probes_.backlight_duty() : 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (awake == screen_awake_) {
            return;
        }
        if (awake) {
            snap.lock_start_ms = lock_us_ / 1000;
            snap.wake_ms = now / 1000;
            snap.lock_source = lock_source_;
            snap.wake_source = source != nullptr ? source : "?";
            snap.deep_standby = touch_stop_.load();
            snap.deep_standby_entered_ms = deep_standby_since_us_ / 1000;
            snap.touch_poll_hz = lockpwr::TouchPollHz(false, touch_stop_.load(), LOCK_TOUCH_READ_MS, LVGL_TOUCH_READ_MS);
            snap.bl_enable_low = bl_enable_off_;
            snap.bl_duty = duty_before;
            had_lock = have_lock_mark_;
        } else {
            lock_us_ = now;
            sleep_at_lock_ = SleepNow();
            lock_source_ = source != nullptr ? source : "?";
            deep_standby_since_us_ = 0;
            i2s_verified_ = false;
        }
        screen_awake_ = awake;
        asleep_since_us_ = awake ? 0 : now;
        bool listening = !awake && CyberdeckSettings::GetInstance().Get().lock_voice_wake;
        locked_listening_ = listening;
        next_dump_ = 0;
        ApplyLocksLocked(now);  // waking: full clock before the backlight comes back
        // lock_power.h PlanWake: awake lock, then the backlight enable (EXIO1)
        // before any frame or fade. PlanLock drops it after the fade (Update).
        enable_backlight = awake && bl_enable_off_;
        bl_enable_off_ = false;
        bl_enable_pending_ = !awake;
        touch_stop_ = false;
    }
    if (enable_backlight && probes_.backlight_enable) {
        probes_.backlight_enable(true);
    }
    // PR #48: awake = the output stays open with the input (no TX re-slot under
    // a running RX); locked = both close again (rule 20, PR #47 I2S release).
    if (probes_.keep_output) {
        probes_.keep_output(awake);
    }
    lockpwr::BatteryMark mark;
    BatteryNow(mark);
    // Every log line goes to the main task: this runs on the LVGL task (or the
    // PWR timer under the LVGL lock), and UART / USB console writes there held
    // up the wake frame.
    auto& app = Application::GetInstance();
    if (!awake) {
        lock_mark_ = mark;
        have_lock_mark_ = true;
        {
            std::lock_guard<std::mutex> lock(audit_mutex_);
            CaptureTasks(audit_start_, audit_start_clock_);
        }
        char line[160];
        snprintf(line, sizeof(line), "Battery lock: %d mV (raw %d) %d %% [curve %d %%] usb %s, lock_start_ms %lld by %s",
                 mark.mv, mark.raw_mv, mark.pct, mark.curve_pct, lockpwr::UsbTextOf(mark),
                 static_cast<long long>(now / 1000), lock_source_);
        std::string text(line);
        app.Schedule([this, text]() {
            ESP_LOGI(TAG, "%s", text.c_str());
            LogSnapshot("lock");
        });
        // Radios: Wi-Fi OFF in [ SET ] must mean esp_wifi stopped (idempotent).
        if (probes_.radio_off && !CyberdeckSettings::GetInstance().Get().wifi_enabled) {
            app.Schedule([this]() {
                if (probes_.radio_off) probes_.radio_off();
            });
        }
    } else {
        char snap_line[320];
        lockpwr::FormatWakeSnapshot(snap_line, sizeof(snap_line), snap);
        std::string text(snap_line);
        if (had_lock) {
            const int64_t secs = (now - lock_us_) / 1000000;
            char line[256];
            lockpwr::FormatBatteryWake(line, sizeof(line), lock_mark_, mark, lock_us_ / 1000000, secs);
            const lockpwr::DrainEstimate est = lockpwr::EstimateDrain(lock_mark_, mark, secs);
            wake_mark_ = mark;
            have_wake_mark_ = true;
            last_lock_s_ = secs;
            last_lock_ma_ = est.ma;
            last_drain_why_ = est.why;
            char ma[96];
            if (est.why == lockpwr::Drain::kOk) {
                snprintf(ma, sizeof(ma), "Locked drain estimate: ~%d mA (1000 mAh cell, curve %%)", est.ma);
            } else {
                snprintf(ma, sizeof(ma), "Locked drain estimate: none (%s)", lockpwr::DrainWhy(est.why));
            }
            text += "\n";
            text += line;
            text += "\n";
            text += ma;
            BuildWakeSummary(text, mark, est, secs, now);
            have_lock_mark_ = false;  // a missed lock edge can never reuse this start
        } else {
            text += "\n(no lock mark: battery delta skipped)";
            text += "\nWake banner: skipped (";
            text += lockpwr::WakeBannerSkip(false, 0);
            text += ")";
        }
        app.Schedule([this, text]() {
            ESP_LOGI(TAG, "%s", text.c_str());
            LogSnapshot("wake (restored)");
        });
    }
    ScheduleWifiPowerSave();
    Update();
}

void CyberdeckPower::CaptureTasks(std::vector<lockpwr::TaskRow>& rows, uint32_t& clock_us) {
    rows.clear();
    clock_us = 0;
    UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    auto* st = static_cast<TaskStatus_t*>(heap_caps_malloc(sizeof(TaskStatus_t) * cap, MALLOC_CAP_DEFAULT));
    if (st == nullptr) {
        return;
    }
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t n = uxTaskGetSystemState(st, cap, &total);
    rows.resize(n);
    for (UBaseType_t i = 0; i < n; i++) {
        lockpwr::TaskRow& r = rows[i];
        r.id = static_cast<uint32_t>(st[i].xTaskNumber);
        r.run = static_cast<uint32_t>(st[i].ulRunTimeCounter);
        const BaseType_t core = xTaskGetCoreID(st[i].xHandle);
        r.core = core == tskNO_AFFINITY ? -1 : static_cast<int8_t>(core);
        r.prio = static_cast<uint8_t>(st[i].uxCurrentPriority);
        switch (st[i].eCurrentState) {
            case eRunning: r.state = 'X'; break;
            case eReady: r.state = 'R'; break;
            case eBlocked: r.state = 'B'; break;
            case eSuspended: r.state = 'S'; break;
            case eDeleted: r.state = 'D'; break;
            default: r.state = '?'; break;
        }
        strncpy(r.name, st[i].pcTaskName != nullptr ? st[i].pcTaskName : "?", sizeof(r.name) - 1);
        r.name[sizeof(r.name) - 1] = '\0';
    }
    clock_us = static_cast<uint32_t>(total);
    heap_caps_free(st);
}

// Main task only: CPU per task since the lock, top 10, and each core's busy
// share (1000 - its IDLE task). "rtosN Active = 1" in esp_pm_dump_locks is
// whatever core runs the dump itself, so the dump names its own core.
void CyberdeckPower::LogTaskAudit(const char* tag) {
    std::vector<lockpwr::TaskRow> now_rows;
    uint32_t now_clock = 0;
    CaptureTasks(now_rows, now_clock);
    lockpwr::TaskDelta top[10];
    int n = 0;
    uint32_t elapsed = 0;
    {
        std::lock_guard<std::mutex> lock(audit_mutex_);
        elapsed = now_clock - audit_start_clock_;
        // Rank all of them first so both IDLE tasks are found, then print the top.
        std::vector<lockpwr::TaskDelta> all(now_rows.size() + 1);
        const int count = lockpwr::RankTaskDeltas(audit_start_.data(), static_cast<int>(audit_start_.size()),
                                                  now_rows.data(), static_cast<int>(now_rows.size()), elapsed,
                                                  all.data(), static_cast<int>(all.size()));
        char busy[2][32];  // worst case "%d.%d %%" for any int (-Wformat-truncation)
        for (int core = 0; core < 2; core++) {
            const int b = lockpwr::CoreBusyPerMille(all.data(), count, core);
            if (b < 0) {
                snprintf(busy[core], sizeof(busy[core]), "?");
            } else {
                snprintf(busy[core], sizeof(busy[core]), "%d.%d %%", b / 10, b % 10);
            }
        }
        ESP_LOGI(TAG, "Task audit (%s, %" PRIu32 " ms since lock, dump on core %d): core0 busy %s, core1 busy %s",
                 tag, elapsed / 1000, static_cast<int>(xPortGetCoreID()), busy[0], busy[1]);
        for (int i = 0; i < count; i++) {
            if (all[i].row != nullptr && strncmp(all[i].row->name, "IDLE", 4) == 0) {
                continue;  // reported as the core busy share above
            }
            if (n < 10) top[n++] = all[i];
        }
        for (int i = 0; i < n; i++) {
            const lockpwr::TaskRow* r = top[i].row;
            ESP_LOGI(TAG, "  %-15s core %2d state %c  %6" PRIu32 " ms  %d.%d %%", r->name, static_cast<int>(r->core),
                     r->state, top[i].run / 1000, top[i].per_mille / 10, top[i].per_mille % 10);
        }
    }
}

void CyberdeckPower::ScheduleDump(int64_t locked_for_us, const char* tag) {
    Application::GetInstance().Schedule([this, locked_for_us, tag]() {
        LogLockState(locked_for_us);
        LogSnapshot(tag);
        LogTaskAudit(tag);
    });
}

void CyberdeckPower::LogSnapshot(const char* tag) {
    auto* codec = Board::GetInstance().GetAudioCodec();
    lockpwr::BatteryMark mark;
    BatteryNow(mark);
    bool awake_held, audio_held, bl_off, touch_stop;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        awake_held = awake_held_;
        audio_held = audio_held_;
        bl_off = bl_enable_off_;
        touch_stop = touch_stop_.load();
    }
    ESP_LOGI(TAG,
             "Power %s: battery %d mV (raw %d) %d %%, wifi %s, ble %s, i2s in %s out %s channels %s, imu %s, "
             "bl duty %u enable %s, lcd %s, touch %s, deck_awake %s, deck_audio %s, amp %s",
             tag, mark.mv, mark.raw_mv, mark.pct, probes_.wifi ? probes_.wifi() : "?",
#if defined(CONFIG_BT_ENABLED) && CONFIG_BT_ENABLED
             CyberdeckSettings::GetInstance().Get().bt_enabled ? "on" : "off",
#else
             "not compiled",
#endif
             codec != nullptr && codec->input_enabled() ? "on" : "off",
             codec != nullptr && codec->output_enabled() ? "on" : "off", probes_.i2s_state ? probes_.i2s_state() : "?",
             probes_.imu ? probes_.imu() : "?", static_cast<unsigned>(probes_.backlight_duty ? probes_.backlight_duty() : 0), bl_off ? "low" : "high",
             LCD_SLEEP_ON_LOCK && !screen_awake_ ? "sleep (SLPIN)" : "on (no frames while locked)",
             touch_stop ? "stopped (PWR wakes)" : screen_awake_ ? "100 Hz" : "12.5 Hz",
             awake_held ? "HELD" : "free", audio_held ? "HELD" : "free", probes_.amp ? probes_.amp() : "?");
}

cJSON* CyberdeckPower::StatusJson() {
    auto* codec = Board::GetInstance().GetAudioCodec();
    lockpwr::BatteryMark mark;
    BatteryNow(mark);
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "battery_mv", mark.mv);
    cJSON_AddNumberToObject(o, "battery_raw_mv", mark.raw_mv);
    cJSON_AddNumberToObject(o, "battery_percent", mark.pct);
    cJSON_AddBoolToObject(o, "usb_charging", mark.charging);
    cJSON_AddStringToObject(o, "usb", lockpwr::UsbTextOf(mark));
    cJSON_AddStringToObject(o, "wifi_state", probes_.wifi ? probes_.wifi() : "unknown");
#if defined(CONFIG_BT_ENABLED) && CONFIG_BT_ENABLED
    cJSON_AddStringToObject(o, "ble_state", CyberdeckSettings::GetInstance().Get().bt_enabled ? "on" : "off");
#else
    cJSON_AddStringToObject(o, "ble_state", "not compiled");
#endif
    cJSON_AddBoolToObject(o, "i2s_active", codec != nullptr && (codec->input_enabled() || codec->output_enabled()));
    cJSON_AddStringToObject(o, "i2s_channels", probes_.i2s_state ? probes_.i2s_state() : "unknown");
    cJSON_AddStringToObject(o, "imu_mode", probes_.imu ? probes_.imu() : "unknown");
    cJSON_AddNumberToObject(o, "lcd_bl_duty", probes_.backlight_duty ? probes_.backlight_duty() : 0);
    std::lock_guard<std::mutex> lock(mutex_);
    cJSON_AddBoolToObject(o, "lcd_bl_enable", !bl_enable_off_);
    cJSON_AddStringToObject(o, "lcd_sleep_state",
                            LCD_SLEEP_ON_LOCK && !screen_awake_ ? "sleep" : screen_awake_ ? "on" : "on, no frames");
    cJSON_AddBoolToObject(o, "screen_locked", !screen_awake_);
    cJSON_AddBoolToObject(o, "touch_polling", !touch_stop_.load());
    cJSON_AddBoolToObject(o, "deck_awake_lock", awake_held_);
    cJSON_AddBoolToObject(o, "deck_audio_lock", audio_held_);
    cJSON_AddBoolToObject(o, "mic_parked", mic_parked_.load());
    char why[32];
    cJSON_AddStringToObject(o, "park_reasons", framepolicy::ParkText(park_reasons_.load(), why, sizeof(why)));
    cJSON_AddBoolToObject(o, "game_realtime", game_realtime_.load());
    cJSON_AddBoolToObject(o, "tapping", tapping_.load());
    cJSON_AddBoolToObject(o, "deep_standby", !screen_awake_ && touch_stop_.load());
    if (have_lock_mark_) {
        cJSON_AddNumberToObject(o, "lock_battery_mv", lock_mark_.mv);
        cJSON_AddNumberToObject(o, "lock_battery_raw_mv", lock_mark_.raw_mv);
        cJSON_AddNumberToObject(o, "lock_battery_percent", lock_mark_.pct);
        cJSON_AddStringToObject(o, "lock_source", lock_source_);
    }
    cJSON_AddStringToObject(o, "speaker_amp", probes_.amp ? probes_.amp() : "unknown");
    cJSON_AddBoolToObject(o, "light_sleep_counter", sleep_counter_);
    if (sleep_counter_ && !screen_awake_) {
        const lockpwr::SleepMark m = SleepNow();
        cJSON_AddNumberToObject(o, "light_sleep_permille_this_lock",
                                lockpwr::SleepPermille(m.ms - sleep_at_lock_.ms, (esp_timer_get_time() - lock_us_) / 1000));
    }
    lockpwr::LockSummary last;
    if (LoadLastLock(last)) {
        cJSON* l = cJSON_CreateObject();
        cJSON_AddNumberToObject(l, "seconds", last.locked_s);
        cJSON_AddNumberToObject(l, "raw_mv_delta", last.dmv);
        cJSON_AddNumberToObject(l, "ema_mv_delta", last.ema_dmv);
        cJSON_AddNumberToObject(l, "curve_percent_delta", last.dpct);
        // PR #53: no estimate = null + a reason (-1 used to read as "-1 mA").
        if (last.ma >= 0) {
            cJSON_AddNumberToObject(l, "estimated_ma", last.ma);
        } else {
            cJSON_AddNullToObject(l, "estimated_ma");
        }
        cJSON_AddStringToObject(l, "estimated_ma_reason", lockpwr::MaReason(last.ma));
        if (last.sleep_permille >= 0) {
            cJSON_AddNumberToObject(l, "light_sleep_permille", last.sleep_permille);
        } else {
            cJSON_AddNullToObject(l, "light_sleep_permille");
            cJSON_AddStringToObject(l, "light_sleep_reason", lockpwr::SleepReason(last.sleep_permille));
        }
        cJSON_AddBoolToObject(l, "usb_at_lock", (last.usb & lockpwr::kUsbAtLock) != 0);
        cJSON_AddBoolToObject(l, "usb_at_wake", (last.usb & lockpwr::kUsbAtWake) != 0);
        cJSON_AddNumberToObject(l, "steps", last.steps);
        cJSON_AddNumberToObject(l, "step_buffer_drains", last.drains);
        cJSON_AddNumberToObject(l, "fifo_full", last.fifo_full);
        cJSON_AddNumberToObject(l, "fifo_late", last.fifo_late);
        cJSON_AddNumberToObject(l, "max_gap_ms", last.max_gap_ms);
        cJSON_AddItemToObject(o, "last_lock", l);
    }
    if (have_wake_mark_) {
        cJSON_AddNumberToObject(o, "last_wake_battery_mv", wake_mark_.mv);
        cJSON_AddNumberToObject(o, "last_wake_battery_raw_mv", wake_mark_.raw_mv);
        cJSON_AddNumberToObject(o, "last_lock_seconds", static_cast<double>(last_lock_s_));
        cJSON_AddNumberToObject(o, "last_lock_estimated_ma", last_lock_ma_);
        cJSON_AddStringToObject(o, "last_lock_estimate", lockpwr::DrainWhy(last_drain_why_));
    }
    return o;
}

void CyberdeckPower::ScheduleWifiPowerSave() {
    // Re-apply the idle level; CyberdeckBoard::SetPowerSaveLevel() turns it into
    // MIN_MODEM while locked with LOCK VOICE WAKE on (MAX_MODEM otherwise). In
    // any other state the application manages the level itself.
    Application::GetInstance().Schedule([]() {
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() == kDeviceStateIdle) {
            Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::LOW_POWER);
        }
    });
}

void CyberdeckPower::Update() {
    auto& app = Application::GetInstance();
    DeviceState state = app.GetDeviceState();
    auto& music = MusicPlayer::GetInstance();
    bool music_audible = music.state() == MusicPlayer::State::kPlaying && !music.held();
    bool voice_session = state == kDeviceStateConnecting || state == kDeviceStateListening ||
                         state == kDeviceStateSpeaking;
    bool wake_word = app.GetAudioService().IsWakeWordRunning();
    const CyberdeckConfig cfg = CyberdeckSettings::GetInstance().Get();
    bool lock_voice = cfg.lock_voice_wake;
    const bool net_up = NetworkUp();
    bool clip = SdVoice::GetInstance().IsPlaying();
    // "starting": Wi-Fi off at boot keeps the app there (CLAUDE.md known gap);
    // no session can run, so it powers down like idle.
    bool quiet_state = state == kDeviceStateIdle || state == kDeviceStateStarting;
    auto* codec = Board::GetInstance().GetAudioCodec();
    bool codec_open = codec != nullptr && (codec->input_enabled() || codec->output_enabled());
    int64_t now = esp_timer_get_time();

    // Online audio: modem sleep (beacon-interval wake-ups) starved the TCP
    // stream and live radio broke up. Keep Wi-Fi at PS_NONE while a stream
    // plays (held for voice chat included: the fetch task keeps reading);
    // the idle level comes back once it stops or pauses.
    const bool net = music.streaming() && music.state() == MusicPlayer::State::kPlaying;
    if (net_streaming_.exchange(net) != net) {
        ESP_LOGI(TAG, "Online stream %s: Wi-Fi power save %s", net ? "playing" : "stopped",
                 net ? "off" : "back to the idle level");
        ScheduleWifiPowerSave();
    }

    bool park = false;
    bool unpark = false;
    bool power_down = false;
    int64_t locked_for = 0;
    bool dump = false;
    bool standby_dump = false;
    int64_t standby_locked_for = 0;
    bool verify_i2s = false;
    bool drop_backlight = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        audio_active_ = music_audible || voice_session || clip || (!screen_awake_ && wake_word);
        ApplyLocksLocked(now);

        // PR #49: parked while locked (LOCK VOICE WAKE off), offline (nothing
        // can answer the wake word), or during a real-time game screen (GAME
        // VOICE WAKE off). Only ever changed in idle (never mid-session); the
        // codec is not touched, the speaker stays open while awake.
        framepolicy::WakeInputs in;
        in.screen_awake = screen_awake_;
        in.lock_voice = lock_voice;
        in.wifi_on = cfg.wifi_enabled;
        in.net_up = net_up;
        in.game_realtime = game_realtime_.load();
        in.game_voice = cfg.game_voice_wake;
        in.tapping = tapping_.load();
        const uint8_t reasons = framepolicy::ParkReasons(in);
        const bool idle = state == kDeviceStateIdle;
        const uint8_t old_reasons = park_reasons_.exchange(reasons);
        switch (framepolicy::DecidePark(reasons, mic_parked_, idle, music_audible)) {
            case framepolicy::ParkAction::kPark: {
                mic_parked_ = true;
                if (wake_word) {
                    last_park_request_us_ = now;
                    park = true;
                }
                char why[32];
                ESP_LOGI(TAG, "Wake word parked (%s): no MultiNet inference, codec untouched",
                         framepolicy::ParkText(reasons, why, sizeof(why)));
                break;
            }
            case framepolicy::ParkAction::kRestore:
                mic_parked_ = false;
                unpark = true;
                ESP_LOGI(TAG, "Wake word restored");
                break;
            case framepolicy::ParkAction::kNone:
                if (mic_parked_ && reasons != old_reasons && reasons != 0) {
                    char why[32];
                    ESP_LOGI(TAG, "Wake word still parked (%s)", framepolicy::ParkText(reasons, why, sizeof(why)));
                }
                break;
        }
        // Parked, but something (music restore, the app returning to idle)
        // restarted it: stop it again.
        if (mic_parked_ && reasons != 0 && idle && wake_word && now - last_park_request_us_ >= kParkRetryUs) {
            last_park_request_us_ = now;
            park = true;
        }
        // Locked and nothing uses audio: close both codecs now rather than after
        // AudioService's 15 s power timer, so the I2S PM lock goes away.
        if (!screen_awake_ && (!lock_voice || !in.wifi_on || !in.net_up) && quiet_state && !wake_word &&
            !music_audible &&
            music.state() != MusicPlayer::State::kPlaying && !clip && codec_open &&
            now - last_power_down_us_ >= kPowerDownRetryUs) {
            last_power_down_us_ = now;
            power_down = true;
        }
        // Deep standby (lock_power.h): touch polling stops after a long quiet lock.
        const bool stop = !screen_awake_ &&
                          (LCD_SLEEP_ON_LOCK ||
                           lockpwr::DeepStandby((now - asleep_since_us_) / 1000, audio_active_, LOCK_DEEP_STANDBY_S));
        if (touch_stop_.exchange(stop) != stop && stop) {
            deep_standby_since_us_ = now;
            standby_dump = true;
            standby_locked_for = now - asleep_since_us_;
        }
        // Both codecs closed while locked: make sure no I2S channel (and its
        // "i2s_driver" PM lock) is left enabled, once per lock.
        if (!screen_awake_ && !codec_open && !i2s_verified_ && probes_.i2s_ensure_idle) {
            i2s_verified_ = true;
            verify_i2s = true;
        }
        // Backlight enable (EXIO1) off once the fade is over (awake lock gone).
        if (LOCK_BACKLIGHT_ENABLE_OFF && !screen_awake_ && bl_enable_pending_ && !awake_held_) {
            bl_enable_pending_ = false;
            bl_enable_off_ = true;
            drop_backlight = true;
        }
        if (!screen_awake_ && next_dump_ < kDumpCount &&
            now - asleep_since_us_ >= kDumpAtUs[next_dump_]) {
            locked_for = now - asleep_since_us_;
            dump = true;
            while (next_dump_ < kDumpCount && now - asleep_since_us_ >= kDumpAtUs[next_dump_]) {
                next_dump_++;
            }
        }
    }
    if (drop_backlight && probes_.backlight_enable) {
        probes_.backlight_enable(false);
    }
    // Dumps run on the main task (PR #47): from here (the LVGL task, core 1)
    // the dump itself was what esp_pm_dump_locks showed as "rtos1 Active = 1".
    if (dump) {
        ScheduleDump(locked_for, "locked");
    }
    if (standby_dump) {
        ESP_LOGI(TAG, "Deep standby: touch polling stops, PWR wakes");
        ScheduleDump(standby_locked_for, "deep standby");
    }
    if (verify_i2s) {
        app.Schedule([this]() {
            if (probes_.i2s_ensure_idle) probes_.i2s_ensure_idle();
        });
    }
    if (power_down) {
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (a.GetAudioService().PowerDownIdleAudio()) {
                ESP_LOGI(TAG, "Screen locked: closing ES7210 + ES8311 (I2S off)");
            }
        });
    }
    if (park) {
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (CyberdeckPower::GetInstance().mic_parked() &&
                a.GetDeviceState() == kDeviceStateIdle && a.GetAudioService().IsWakeWordRunning()) {
                a.GetAudioService().EnableWakeWordDetection(false);
            }
        });
    } else if (unpark) {
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (!CyberdeckPower::GetInstance().mic_parked() &&
                a.GetDeviceState() == kDeviceStateIdle && !a.GetAudioService().IsWakeWordRunning()) {
                a.GetAudioService().EnableWakeWordDetection(true);  // reopens the ES7210
            }
        });
    }
}

bool CyberdeckPower::NetworkUp() {
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == nullptr || !esp_netif_is_netif_up(netif)) {
        return false;
    }
    esp_netif_ip_info_t ip = {};
    return esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0;
}

void CyberdeckPower::SetGameRealtime(bool on) {
    if (game_realtime_.exchange(on) != on) {
        Update();  // park / restore the wake word now, not at the next 500 ms check
    }
}

void CyberdeckPower::SetTapping(bool on) {
    if (tapping_.exchange(on) != on) {
        Update();  // park at once (the tap's own sound needs core 0); restore after the quiet window
    }
}

void CyberdeckPower::AwakeTaskLine(char* out, size_t len, int n, int core0_n) {
    if (len == 0) {
        return;
    }
    out[0] = '\0';
    std::vector<lockpwr::TaskRow> rows;
    uint32_t clock = 0;
    CaptureTasks(rows, clock);
    if (awake_audit_.empty() || clock - awake_audit_clock_ == 0) {
        awake_audit_ = std::move(rows);
        awake_audit_clock_ = clock;
        snprintf(out, len, "tasks: baseline");
        return;
    }
    const uint32_t elapsed = clock - awake_audit_clock_;
    std::vector<lockpwr::TaskDelta> all(rows.size() + 1);
    const int count = lockpwr::RankTaskDeltas(awake_audit_.data(), static_cast<int>(awake_audit_.size()), rows.data(),
                                              static_cast<int>(rows.size()), elapsed, all.data(),
                                              static_cast<int>(all.size()));
    const int b0 = lockpwr::CoreBusyPerMille(all.data(), count, 0);
    const int b1 = lockpwr::CoreBusyPerMille(all.data(), count, 1);
    int pos = snprintf(out, len, "cpu0 %d.%d%% cpu1 %d.%d%% |", b0 < 0 ? 0 : b0 / 10, b0 < 0 ? 0 : b0 % 10,
                       b1 < 0 ? 0 : b1 / 10, b1 < 0 ? 0 : b1 % 10);
    int shown = 0;
    for (int i = 0; i < count && shown < n && pos > 0 && static_cast<size_t>(pos) < len; i++) {
        const lockpwr::TaskRow* r = all[i].row;
        if (r == nullptr || strncmp(r->name, "IDLE", 4) == 0) {
            continue;
        }
        pos += snprintf(out + pos, len - static_cast<size_t>(pos), "%s %s c%d p%u %d.%d%%", shown == 0 ? "" : ",",
                        r->name, static_cast<int>(r->core), static_cast<unsigned>(r->prio), all[i].per_mille / 10,
                        all[i].per_mille % 10);
        shown++;
    }
    // PR #58: the busiest core 0 tasks (audio, Wi-Fi, lcd_flush, sfx, opus ...).
    int shown0 = 0;
    for (int i = 0; i < count && shown0 < core0_n && pos > 0 && static_cast<size_t>(pos) < len; i++) {
        const lockpwr::TaskRow* r = all[i].row;
        if (r == nullptr || r->core != 0 || strncmp(r->name, "IDLE", 4) == 0) {
            continue;
        }
        pos += snprintf(out + pos, len - static_cast<size_t>(pos), "%s %s p%u %d.%d%%", shown0 == 0 ? " | core0:" : ",",
                        r->name, static_cast<unsigned>(r->prio), all[i].per_mille / 10, all[i].per_mille % 10);
        shown0++;
    }
    awake_audit_ = std::move(rows);
    awake_audit_clock_ = clock;
}

void CyberdeckPower::ApplyLocksLocked(int64_t now_us) {
#if CONFIG_PM_ENABLE
    bool want_awake = screen_awake_ || now_us - asleep_since_us_ < kAwakeReleaseDelayUs;
    if (awake_lock_ != nullptr && want_awake != awake_held_) {
        if (want_awake) {
            esp_pm_lock_acquire(awake_lock_);
        } else {
            esp_pm_lock_release(awake_lock_);
        }
        awake_held_ = want_awake;
    }
    if (audio_cpu_lock_ != nullptr && audio_nls_lock_ != nullptr && audio_active_ != audio_held_) {
        if (audio_active_) {
            esp_pm_lock_acquire(audio_cpu_lock_);
            esp_pm_lock_acquire(audio_nls_lock_);
        } else {
            esp_pm_lock_release(audio_nls_lock_);
            esp_pm_lock_release(audio_cpu_lock_);
        }
        audio_held_ = audio_active_;
    }
#else
    (void)now_us;
#endif
}

void CyberdeckPower::LogLockState(int64_t locked_for_us) {
    auto& app = Application::GetInstance();
    auto* codec = Board::GetInstance().GetAudioCodec();
    bool awake_held;
    bool audio_held;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        awake_held = awake_held_;
        audio_held = audio_held_;
    }
    ESP_LOGI(TAG,
             "Locked %lld s (dump on core %d: its own rtos%d lock reads Active = 1): state %d, wake word %s, "
             "mic in %s, speaker out %s, deck_awake %s, deck_audio %s, music %s",
             static_cast<long long>(locked_for_us / 1000000), static_cast<int>(xPortGetCoreID()),
             static_cast<int>(xPortGetCoreID()), static_cast<int>(app.GetDeviceState()),
             app.GetAudioService().IsWakeWordRunning() ? "on" : "off",
             codec != nullptr && codec->input_enabled() ? "OPEN" : "closed",
             codec != nullptr && codec->output_enabled() ? "OPEN" : "closed",
             awake_held ? "HELD" : "free", audio_held ? "HELD" : "free",
             MusicPlayer::GetInstance().state() == MusicPlayer::State::kPlaying ? "playing" : "off");
    {
        char sleep_line[160];
        char fifo_line[200];
        FormatLockLines(sleep_line, sizeof(sleep_line), fifo_line, sizeof(fifo_line), locked_for_us / 1000, SleepNow(),
                        nullptr);
        ESP_LOGI(TAG, "Locked %lld s: %s, speaker amp %s", static_cast<long long>(locked_for_us / 1000000),
                 sleep_line, probes_.amp ? probes_.amp() : "?");
        ESP_LOGI(TAG, "Locked %lld s: %s", static_cast<long long>(locked_for_us / 1000000), fifo_line);
    }
#if CONFIG_PM_ENABLE
    // Every PM lock in the system (Wi-Fi, I2S, SPI, ...), with its holder count.
    esp_pm_dump_locks(stdout);
#endif
}

lockpwr::SleepMark CyberdeckPower::SleepNow() {
    lockpwr::SleepMark m;
    m.attempts = g_sleep.attempts;
    m.entries = g_sleep.entries;
    m.ms = g_sleep.ms;
    return m;
}

void CyberdeckPower::FormatLockLines(char* sleep_line, size_t sleep_len, char* fifo_line, size_t fifo_len,
                                     int64_t locked_ms, lockpwr::SleepMark now_mark, int64_t* steps_out,
                                     uint32_t* drains_out, lockpwr::FifoStats* fifo_out) {
    if (sleep_counter_) {
        lockpwr::FormatSleep(sleep_line, sleep_len, sleep_at_lock_, now_mark, locked_ms);
    } else {
        snprintf(sleep_line, sleep_len, "light sleep counter off");
    }
    lockpwr::FifoStats f;
    int64_t steps = 0;
    bool fifo = false;
    if (probes_.lock_steps) {
        probes_.lock_steps(f, steps, fifo);
    }
    if (fifo) {
        lockpwr::FormatFifo(fifo_line, fifo_len, f, locked_ms, LOCK_FIFO_DRAIN_MS, lockpwr::kLockFifoSamples, steps);
    } else {
        snprintf(fifo_line, fifo_len, "steps +%lld (20 Hz software steps, no FIFO)", static_cast<long long>(steps));
    }
    if (steps_out != nullptr) {
        *steps_out = steps;
    }
    if (drains_out != nullptr) {
        *drains_out = fifo ? f.drains : 0;
    }
    if (fifo_out != nullptr) {
        *fifo_out = fifo ? f : lockpwr::FifoStats();
    }
}

// PR #50: the wake's sleep / step lines, the RTC summary and (locks of 10 min or
// more) a short notice on the screen. Off the caller's frame (noinline).
void CyberdeckPower::BuildWakeSummary(std::string& text, const lockpwr::BatteryMark& mark,
                                      const lockpwr::DrainEstimate& est, int64_t secs, int64_t now) {
    const int64_t locked_ms = (now - lock_us_) / 1000;
    const lockpwr::SleepMark sleep_now = SleepNow();
    char sleep_line[160];
    char fifo_line[200];
    int64_t steps = 0;
    uint32_t drains = 0;
    lockpwr::FifoStats fifo;
    FormatLockLines(sleep_line, sizeof(sleep_line), fifo_line, sizeof(fifo_line), locked_ms, sleep_now, &steps,
                    &drains, &fifo);
    text += "\nLock summary: ";
    text += sleep_line;
    text += "\nLock summary: ";
    text += fifo_line;

    lockpwr::LockSummary sum;
    sum.locked_s = static_cast<uint32_t>(secs > 0 ? secs : 0);
    sum.dmv = mark.raw_mv - lock_mark_.raw_mv;
    sum.dpct = static_cast<int16_t>(mark.curve_pct - lock_mark_.curve_pct);
    sum.ma = lockpwr::PackMa(est);  // PR #53: < 0 keeps the reason (JSON: null + reason)
    sum.sleep_permille = static_cast<int16_t>(
        sleep_counter_ ? lockpwr::SleepPermille(sleep_now.ms - sleep_at_lock_.ms, locked_ms) : -1);
    sum.steps = static_cast<uint32_t>(steps > 0 ? steps : 0);
    sum.drains = static_cast<uint16_t>(drains > 0xFFFF ? 0xFFFF : drains);
    // PR #53: the smoothed mV delta (the one curve_percent_delta comes from),
    // USB at either end, and the step FIFO health for battery-only runs.
    sum.ema_dmv = lockpwr::Clamp16(static_cast<int64_t>(mark.mv) - lock_mark_.mv);
    sum.usb = lockpwr::UsbFlags(lock_mark_, mark);
    sum.fifo_full = lockpwr::ClampU16(fifo.full);
    sum.fifo_late = lockpwr::ClampU16(fifo.late);
    sum.max_gap_ms = lockpwr::ClampU16(fifo.max_gap_ms);
    lockpwr::SealLockSummary(sum);
    memcpy(g_last_lock_words, &sum, sizeof(sum));
    const char* skip = lockpwr::WakeBannerSkip(true, secs);
    if (skip == nullptr) {
        char notice[112];
        lockpwr::FormatLockNotice(notice, sizeof(notice), sum);
        text += "\n";
        text += notice;
        std::string shown(notice);
        Application::GetInstance().Schedule([shown]() {
            auto* display = Board::GetInstance().GetDisplay();
            if (display != nullptr) {
                display->ShowNotification(shown, 5000);
                ESP_LOGI(TAG, "Wake banner: shown (%s)", shown.c_str());
            } else {
                ESP_LOGI(TAG, "Wake banner: skipped (no display)");
            }
        });
    } else {
        char line[96];
        snprintf(line, sizeof(line), "\nWake banner: skipped (%s, locked %lld s)", skip, static_cast<long long>(secs));
        text += line;
    }
}

#include "cyberdeck_power.h"

#include <cstdio>

#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "board.h"
#include "config.h"
#include "cyberdeck_settings.h"
#include "lock_power.h"
#include "music_player.h"
#include "sd_voice.h"

#define TAG "CyberdeckPower"

namespace {
constexpr int64_t kAwakeReleaseDelayUs = 1000 * 1000;  // after the backlight fade-out
constexpr int64_t kParkRetryUs = 2000 * 1000;           // re-park if something restarted it
constexpr int64_t kPowerDownRetryUs = 2000 * 1000;      // codec close retry while locked
// esp_pm_dump_locks() after locking: once the awake lock is gone, after the
// codecs closed, and once more when everything should be quiet.
constexpr int64_t kDumpAtUs[] = {3LL * 1000 * 1000, 20LL * 1000 * 1000, 60LL * 1000 * 1000};
constexpr int kDumpCount = sizeof(kDumpAtUs) / sizeof(kDumpAtUs[0]);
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
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_pm_configure failed (%s): no DFS / light sleep", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "Power management: %d..%d MHz, light sleep %s", PM_MIN_CPU_FREQ_MHZ,
             PM_MAX_CPU_FREQ_MHZ, cfg.light_sleep_enable ? "on" : "off");
#else
    ESP_LOGW(TAG, "CONFIG_PM_ENABLE is off: the screen lock cannot light-sleep");
#endif
}

void CyberdeckPower::SetProbes(Probes probes) {
    std::lock_guard<std::mutex> lock(mutex_);
    probes_ = std::move(probes);
}

void CyberdeckPower::BatteryNow(int& mv, int& pct) {
    mv = 0;
    pct = -1;
    if (probes_.battery) {
        probes_.battery(mv, pct);
    }
}

void CyberdeckPower::SetScreenAwake(bool awake) {
    bool enable_backlight = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (awake == screen_awake_) {
            return;
        }
        screen_awake_ = awake;
        int64_t now = esp_timer_get_time();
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
    int mv = 0, pct = -1;
    BatteryNow(mv, pct);
    char line[112];
    const int64_t now = esp_timer_get_time();
    if (!awake) {
        lock_mv_ = mv;
        lock_pct_ = pct;
        lock_us_ = now;
        lockpwr::FormatBatteryLine(line, sizeof(line), "lock", mv, pct, false, 0, 0, 0);
        ESP_LOGI(TAG, "%s", line);
        LogSnapshot("lock");
        // Radios: Wi-Fi OFF in [ SET ] must mean esp_wifi stopped (idempotent).
        if (probes_.radio_off && !CyberdeckSettings::GetInstance().Get().wifi_enabled) {
            Application::GetInstance().Schedule([this]() {
                if (probes_.radio_off) probes_.radio_off();
            });
        }
    } else if (lock_pct_ >= 0) {
        const int64_t secs = (now - lock_us_) / 1000000;
        lockpwr::FormatBatteryLine(line, sizeof(line), "wake", mv, pct, true, lock_mv_, lock_pct_, secs);
        wake_mv_ = mv;
        wake_pct_ = pct;
        last_lock_s_ = secs;
        last_lock_ma_ = lockpwr::EstimateMilliAmps(lock_pct_ - pct, secs);
        ESP_LOGI(TAG, "%s%s", line, last_lock_ma_ > 0 ? "" : " (too short to estimate mA)");
        if (last_lock_ma_ > 0) {
            ESP_LOGI(TAG, "Locked drain estimate: ~%d mA (1000 mAh cell, %% curve)", last_lock_ma_);
        }
        LogSnapshot("wake");
    }
    ScheduleWifiPowerSave();
    Update();
}

void CyberdeckPower::LogSnapshot(const char* tag) {
    auto* codec = Board::GetInstance().GetAudioCodec();
    int mv = 0, pct = -1;
    BatteryNow(mv, pct);
    bool awake_held, audio_held, bl_off, touch_stop;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        awake_held = awake_held_;
        audio_held = audio_held_;
        bl_off = bl_enable_off_;
        touch_stop = touch_stop_.load();
    }
    ESP_LOGI(TAG,
             "Power %s: battery %d mV %d %%, wifi %s, ble %s, i2s in %s out %s, imu %s, bl duty %u enable %s, "
             "lcd %s, touch %s, deck_awake %s, deck_audio %s",
             tag, mv, pct, probes_.wifi ? probes_.wifi() : "?",
#if defined(CONFIG_BT_ENABLED) && CONFIG_BT_ENABLED
             CyberdeckSettings::GetInstance().Get().bt_enabled ? "on" : "off",
#else
             "not compiled",
#endif
             codec != nullptr && codec->input_enabled() ? "on" : "off",
             codec != nullptr && codec->output_enabled() ? "on" : "off", probes_.imu ? probes_.imu() : "?",
             static_cast<unsigned>(probes_.backlight_duty ? probes_.backlight_duty() : 0), bl_off ? "low" : "high",
             LCD_SLEEP_ON_LOCK && !screen_awake_ ? "sleep (SLPIN)" : "on (no frames while locked)",
             touch_stop ? "stopped (PWR wakes)" : screen_awake_ ? "100 Hz" : "12.5 Hz",
             awake_held ? "HELD" : "free", audio_held ? "HELD" : "free");
}

cJSON* CyberdeckPower::StatusJson() {
    auto* codec = Board::GetInstance().GetAudioCodec();
    int mv = 0, pct = -1;
    BatteryNow(mv, pct);
    cJSON* o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "battery_mv", mv);
    cJSON_AddNumberToObject(o, "battery_percent", pct);
    cJSON_AddStringToObject(o, "wifi_state", probes_.wifi ? probes_.wifi() : "unknown");
#if defined(CONFIG_BT_ENABLED) && CONFIG_BT_ENABLED
    cJSON_AddStringToObject(o, "ble_state", CyberdeckSettings::GetInstance().Get().bt_enabled ? "on" : "off");
#else
    cJSON_AddStringToObject(o, "ble_state", "not compiled");
#endif
    cJSON_AddBoolToObject(o, "i2s_active", codec != nullptr && (codec->input_enabled() || codec->output_enabled()));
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
    if (lock_pct_ >= 0) {
        cJSON_AddNumberToObject(o, "lock_battery_mv", lock_mv_);
        cJSON_AddNumberToObject(o, "lock_battery_percent", lock_pct_);
    }
    if (wake_pct_ >= 0) {
        cJSON_AddNumberToObject(o, "last_wake_battery_mv", wake_mv_);
        cJSON_AddNumberToObject(o, "last_lock_seconds", static_cast<double>(last_lock_s_));
        cJSON_AddNumberToObject(o, "last_lock_estimated_ma", last_lock_ma_);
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
    bool lock_voice = CyberdeckSettings::GetInstance().Get().lock_voice_wake;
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
    bool drop_backlight = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        audio_active_ = music_audible || voice_session || clip || (!screen_awake_ && wake_word);
        ApplyLocksLocked(now);

        bool want_park = !screen_awake_ && !lock_voice && state == kDeviceStateIdle;
        if (want_park) {
            if (!mic_parked_) {
                mic_parked_ = true;
                ESP_LOGI(TAG, "Screen locked: wake word + ES7210 off (LOCK VOICE WAKE is OFF)");
            }
            // Something (music restore, the app returning to idle) restarted it.
            if (wake_word && now - last_park_request_us_ >= kParkRetryUs) {
                last_park_request_us_ = now;
                park = true;
            }
        } else if (mic_parked_ && (screen_awake_ || lock_voice) && state == kDeviceStateIdle &&
                   !music_audible) {
            // Music keeps it paused (MusicPlayer's own rule) until it stops.
            mic_parked_ = false;
            unpark = true;
            ESP_LOGI(TAG, "Wake word restored");
        }
        // Locked and nothing uses audio: close both codecs now rather than after
        // AudioService's 15 s power timer, so the I2S PM lock goes away.
        if (!screen_awake_ && !lock_voice && quiet_state && !wake_word && !music_audible &&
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
            ESP_LOGI(TAG, "Deep standby: touch polling stops, PWR wakes");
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
    if (dump) {
        LogLockState(locked_for);
        LogSnapshot("locked");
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
             "Locked %lld s: state %d, wake word %s, mic in %s, speaker out %s, deck_awake %s, "
             "deck_audio %s, music %s",
             static_cast<long long>(locked_for_us / 1000000), static_cast<int>(app.GetDeviceState()),
             app.GetAudioService().IsWakeWordRunning() ? "on" : "off",
             codec != nullptr && codec->input_enabled() ? "OPEN" : "closed",
             codec != nullptr && codec->output_enabled() ? "OPEN" : "closed",
             awake_held ? "HELD" : "free", audio_held ? "HELD" : "free",
             MusicPlayer::GetInstance().state() == MusicPlayer::State::kPlaying ? "playing" : "off");
#if CONFIG_PM_ENABLE
    // Every PM lock in the system (Wi-Fi, I2S, SPI, ...), with its holder count.
    esp_pm_dump_locks(stdout);
#endif
}

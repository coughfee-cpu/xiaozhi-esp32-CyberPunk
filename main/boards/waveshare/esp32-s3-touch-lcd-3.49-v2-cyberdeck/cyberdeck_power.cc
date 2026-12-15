#include "cyberdeck_power.h"

#include <cstdio>

#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "board.h"
#include "config.h"
#include "cyberdeck_settings.h"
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

void CyberdeckPower::SetScreenAwake(bool awake) {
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
    }
    ScheduleWifiPowerSave();
    Update();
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
        if (!screen_awake_ && next_dump_ < kDumpCount &&
            now - asleep_since_us_ >= kDumpAtUs[next_dump_]) {
            locked_for = now - asleep_since_us_;
            dump = true;
            while (next_dump_ < kDumpCount && now - asleep_since_us_ >= kDumpAtUs[next_dump_]) {
                next_dump_++;
            }
        }
    }
    if (dump) {
        LogLockState(locked_for);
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

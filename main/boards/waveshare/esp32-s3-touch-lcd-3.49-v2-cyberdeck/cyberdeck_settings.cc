#include "cyberdeck_settings.h"

#include <algorithm>

#include <esp_log.h>
#include <esp_system.h>
#include <nvs.h>

#include "save_mirror.h"
#include "settings.h"

#define TAG "CyberdeckSettings"

namespace {
constexpr const char* kKeyTimeout = "timeout_s";
constexpr const char* kKeyBrightness = "brightness";
constexpr const char* kKeyVolume = "volume";
constexpr const char* kKeyWifi = "wifi_on";
constexpr const char* kKeyBt = "bt_on";
constexpr const char* kKeyDnd = "dnd";
constexpr const char* kKeyMp3Repeat = "mp3_repeat";
constexpr const char* kKeyMp3Viz = "mp3_viz";
constexpr const char* kKeyAffection = "affection";
constexpr const char* kKeyLockVoice = "lock_voice";
constexpr const char* kKeyGameVoice = "game_voice";  // PR #49
constexpr const char* kKeyMusicApi = "music_api";
constexpr const char* kKeyMusicApiType = "music_api_t";
constexpr const char* kKeyMusicSource = "music_src";

int32_t NormalizeTimeout(int32_t seconds) {
    for (int32_t choice : CyberdeckSettings::kTimeoutChoices) {
        if (choice == seconds) {
            return seconds;
        }
    }
    return 30;
}
}  // namespace

void CyberdeckSettings::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    {
        nvs_handle_t h;
        const esp_err_t err = nvs_open(kNamespace, NVS_READONLY, &h);
        nvs_was_empty_ = err == ESP_ERR_NVS_NOT_FOUND;
        if (err == ESP_OK) {
            nvs_close(h);
        }
        if (nvs_was_empty_) {
            ESP_LOGI(TAG, "NVS %s is empty (first boot or a full flash)", kNamespace);
        }
    }
    Settings settings(kNamespace, false);
    affection_ = std::clamp<int32_t>(settings.GetInt(kKeyAffection, 50), 0, 100);
    cfg_.screen_timeout_s = NormalizeTimeout(settings.GetInt(kKeyTimeout, 30));
    cfg_.brightness = std::clamp<int32_t>(settings.GetInt(kKeyBrightness, 75), 10, 100);
    cfg_.volume = std::clamp<int32_t>(settings.GetInt(kKeyVolume, 70), 0, 100);
    cfg_.wifi_enabled = settings.GetBool(kKeyWifi, true);
    cfg_.bt_enabled = settings.GetBool(kKeyBt, false);
    cfg_.dnd = settings.GetBool(kKeyDnd, false);
    cfg_.mp3_repeat = std::clamp<int32_t>(settings.GetInt(kKeyMp3Repeat, 0), 0, 2);
    cfg_.mp3_viz = std::clamp<int32_t>(settings.GetInt(kKeyMp3Viz, 0), 0, 2);
    cfg_.lock_voice_wake = settings.GetBool(kKeyLockVoice, false);
    cfg_.game_voice_wake = settings.GetBool(kKeyGameVoice, false);
    cfg_.music_api_url = settings.GetString(kKeyMusicApi, "");
    cfg_.music_api_type = settings.GetString(kKeyMusicApiType, "auto");
    cfg_.music_source = settings.GetString(kKeyMusicSource, "netease");
}

CyberdeckConfig CyberdeckSettings::Get() {
    std::lock_guard<std::mutex> lock(mutex_);
    return cfg_;
}

void CyberdeckSettings::SetScreenTimeout(int32_t seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.screen_timeout_s = NormalizeTimeout(seconds);
    MarkDirtyLocked(kDirtyTimeout);
}

void CyberdeckSettings::SetBrightness(int32_t percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.brightness = std::clamp<int32_t>(percent, 10, 100);
    MarkDirtyLocked(kDirtyBrightness);
}

void CyberdeckSettings::SetVolume(int32_t percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.volume = std::clamp<int32_t>(percent, 0, 100);
    MarkDirtyLocked(kDirtyVolume);
}

void CyberdeckSettings::SetWifiEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.wifi_enabled = enabled;
    MarkDirtyLocked(kDirtyWifi);
}

void CyberdeckSettings::SetBtEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.bt_enabled = enabled;
    MarkDirtyLocked(kDirtyBt);
}

void CyberdeckSettings::SetDnd(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.dnd = enabled;
    MarkDirtyLocked(kDirtyDnd);
}

void CyberdeckSettings::SetMp3Repeat(int32_t mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.mp3_repeat = std::clamp<int32_t>(mode, 0, 2);
    MarkDirtyLocked(kDirtyMp3Repeat);
}

void CyberdeckSettings::SetMp3Viz(int32_t mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.mp3_viz = std::clamp<int32_t>(mode, 0, 2);
    MarkDirtyLocked(kDirtyMp3Viz);
}

void CyberdeckSettings::SetLockVoiceWake(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.lock_voice_wake = enabled;
    MarkDirtyLocked(kDirtyLockVoice);
}

void CyberdeckSettings::SetGameVoiceWake(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.game_voice_wake = enabled;
    MarkDirtyLocked(kDirtyGameVoice);
}

void CyberdeckSettings::SetMusicApi(const std::string& url, const std::string& type,
                                    const std::string& source) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.music_api_url = url;
    cfg_.music_api_type = type.empty() ? "auto" : type;
    cfg_.music_source = source.empty() ? "netease" : source;
    MarkDirtyLocked(kDirtyMusicApi);
}

void CyberdeckSettings::SetAffection(int32_t value) {
    std::lock_guard<std::mutex> lock(mutex_);
    affection_ = std::clamp<int32_t>(value, 0, 100);
    MarkDirtyLocked(kDirtyAffection);
}

int32_t CyberdeckSettings::affection() {
    std::lock_guard<std::mutex> lock(mutex_);
    return affection_;
}

void CyberdeckSettings::ApplyMirror(int brightness, int volume, int timeout_s, int dnd, int lock_voice,
                                    int mp3_repeat, int mp3_viz, int affection) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (brightness >= 0) {
            cfg_.brightness = std::clamp<int32_t>(brightness, 10, 100);
            dirty_ |= kDirtyBrightness;
        }
        if (volume >= 0) {
            cfg_.volume = std::clamp<int32_t>(volume, 0, 100);
            dirty_ |= kDirtyVolume;
        }
        if (timeout_s >= 0) {
            cfg_.screen_timeout_s = NormalizeTimeout(timeout_s);
            dirty_ |= kDirtyTimeout;
        }
        if (dnd >= 0) {
            cfg_.dnd = dnd != 0;
            dirty_ |= kDirtyDnd;
        }
        if (lock_voice >= 0) {
            cfg_.lock_voice_wake = lock_voice != 0;
            dirty_ |= kDirtyLockVoice;
        }
        if (mp3_repeat >= 0) {
            cfg_.mp3_repeat = std::clamp<int32_t>(mp3_repeat, 0, 2);
            dirty_ |= kDirtyMp3Repeat;
        }
        if (mp3_viz >= 0) {
            cfg_.mp3_viz = std::clamp<int32_t>(mp3_viz, 0, 2);
            dirty_ |= kDirtyMp3Viz;
        }
        if (affection >= 0) {
            affection_ = std::clamp<int32_t>(affection, 0, 100);
            dirty_ |= kDirtyAffection;
        }
    }
    FlushNow();  // before AnyaBehaviorManager reads "affection" from NVS
}

void CyberdeckSettings::MarkDirtyLocked(uint32_t bits) {
    dirty_ |= bits;
    if (save_timer_ == nullptr) {
        esp_timer_create_args_t args = {};
        args.callback = OnSaveTimer;
        args.arg = this;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "cfg_save";
        if (esp_timer_create(&args, &save_timer_) != ESP_OK) {
            save_timer_ = nullptr;
            ESP_LOGW(TAG, "No save timer: settings are written on the next change");
            return;
        }
        // esp_restart() (OTA, Wi-Fi setup, reboot tool) must not drop a pending write.
        esp_register_shutdown_handler([]() { CyberdeckSettings::GetInstance().FlushNow(); });
    }
    // Restart the debounce: a drag or a run of taps ends in one write.
    esp_timer_stop(save_timer_);  // ESP_ERR_INVALID_STATE when idle: fine
    esp_timer_start_once(save_timer_, static_cast<uint64_t>(kSaveDebounceMs) * 1000);
}

void CyberdeckSettings::OnSaveTimer(void* arg) {
    static_cast<CyberdeckSettings*>(arg)->FlushNow();
}

void CyberdeckSettings::FlushNow() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (dirty_ == 0) {
        return;
    }
    if (save_timer_ != nullptr) {
        esp_timer_stop(save_timer_);
    }
    const int64_t t0 = esp_timer_get_time();  // PR #76 render-spike diag
    {
        Settings settings(kNamespace, true);  // one nvs_commit for every key below
        if (dirty_ & kDirtyTimeout) settings.SetInt(kKeyTimeout, cfg_.screen_timeout_s);
        if (dirty_ & kDirtyBrightness) settings.SetInt(kKeyBrightness, cfg_.brightness);
        if (dirty_ & kDirtyVolume) settings.SetInt(kKeyVolume, cfg_.volume);
        if (dirty_ & kDirtyWifi) settings.SetBool(kKeyWifi, cfg_.wifi_enabled);
        if (dirty_ & kDirtyBt) settings.SetBool(kKeyBt, cfg_.bt_enabled);
        if (dirty_ & kDirtyDnd) settings.SetBool(kKeyDnd, cfg_.dnd);
        if (dirty_ & kDirtyMp3Repeat) settings.SetInt(kKeyMp3Repeat, cfg_.mp3_repeat);
        if (dirty_ & kDirtyMp3Viz) settings.SetInt(kKeyMp3Viz, cfg_.mp3_viz);
        if (dirty_ & kDirtyAffection) settings.SetInt(kKeyAffection, affection_);
        if (dirty_ & kDirtyLockVoice) settings.SetBool(kKeyLockVoice, cfg_.lock_voice_wake);
        if (dirty_ & kDirtyGameVoice) settings.SetBool(kKeyGameVoice, cfg_.game_voice_wake);
        if (dirty_ & kDirtyMusicApi) {
            settings.SetString(kKeyMusicApi, cfg_.music_api_url);
            settings.SetString(kKeyMusicApiType, cfg_.music_api_type);
            settings.SetString(kKeyMusicSource, cfg_.music_source);
        }
    }  // Settings commits here
    SaveMirror::GetInstance().NoteFlashWrite("settings", t0, esp_timer_get_time());
    dirty_ = 0;
    SaveMirror::GetInstance().RequestSettings();  // /sdcard/save/settings.txt (writer task)
}

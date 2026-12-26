#ifndef CYBERDECK_SETTINGS_H
#define CYBERDECK_SETTINGS_H

#include <cstdint>
#include <mutex>
#include <string>

#include <esp_timer.h>

// Persistent [ SET ] tab configuration, stored in NVS namespace "cyberdeck_cfg".
// NVS keys are persistent API: do not rename them without a migration.
//
// Setters update the in-memory value at once and are safe to call from LVGL
// callbacks: the NVS write (a flash erase can stall both cores for
// milliseconds) is coalesced and done 500 ms after the last change, on the
// esp_timer task, in one commit. FlushNow() writes immediately (power-off).
struct CyberdeckConfig {
    int32_t screen_timeout_s = 30;  // 15 / 30 / 60, 0 = never
    int32_t brightness = 75;        // 10..100 %
    int32_t volume = 70;            // 0..100 %
    bool wifi_enabled = true;
    bool bt_enabled = false;
    bool dnd = false;
    int32_t mp3_repeat = 0;  // 0 = OFF, 1 = ALL, 2 = ONE
    int32_t mp3_viz = 0;     // Visualizer::Mode
    // Wake word while the screen is locked. OFF (default): the ES7210 and the
    // wake-word engine stop while locked so the chip can light-sleep.
    bool lock_voice_wake = false;
    // PR #49: wake word during a real-time TAMA fight / RPG combat. OFF
    // (default): parked there (frame_policy.h kParkGame), never mid-session.
    bool game_voice_wake = false;
    // Online music search (self.audio.play_music): a user-hosted API.
    // Empty URL = not configured. Type: auto / netease / meting / gd / xiaozhi
    // (stream_util::MusicApi). Source: netease / tencent / kugou / kuwo / baidu.
    std::string music_api_url;
    std::string music_api_type = "auto";
    std::string music_source = "netease";
};

class CyberdeckSettings {
public:
    static CyberdeckSettings& GetInstance() {
        static CyberdeckSettings instance;
        return instance;
    }

    static constexpr const char* kNamespace = "cyberdeck_cfg";
    static constexpr int32_t kTimeoutChoices[] = {15, 30, 60, 0};

    void Load();
    CyberdeckConfig Get();

    void SetScreenTimeout(int32_t seconds);
    void SetBrightness(int32_t percent);
    void SetVolume(int32_t percent);
    void SetWifiEnabled(bool enabled);
    void SetBtEnabled(bool enabled);
    void SetDnd(bool enabled);
    void SetMp3Repeat(int32_t mode);
    void SetMp3Viz(int32_t mode);
    void SetLockVoiceWake(bool enabled);
    void SetGameVoiceWake(bool enabled);
    void SetMusicApi(const std::string& url, const std::string& type, const std::string& source);
    // ANYA affection (0..100). The value lives in AnyaBehaviorManager; this only
    // persists it (key "affection") through the same debounced writer.
    void SetAffection(int32_t value);

    void FlushNow();

    // The cyberdeck_cfg namespace didn't exist at Load() (first boot, or a
    // full-chip flash wiped NVS): SaveMirror may restore from /sdcard/save/.
    bool nvs_was_empty() const { return nvs_was_empty_; }
    int32_t affection();
    // MicroSD mirror restore: applies every valid field (-1 = keep) and writes
    // NVS at once (the caller re-applies brightness / volume to the hardware).
    void ApplyMirror(int brightness, int volume, int timeout_s, int dnd, int lock_voice, int mp3_repeat,
                     int mp3_viz, int affection);

    static constexpr int kSaveDebounceMs = 500;

private:
    enum Dirty : uint32_t {
        kDirtyTimeout = 1u << 0,
        kDirtyBrightness = 1u << 1,
        kDirtyVolume = 1u << 2,
        kDirtyWifi = 1u << 3,
        kDirtyBt = 1u << 4,
        kDirtyDnd = 1u << 5,
        kDirtyMp3Repeat = 1u << 6,
        kDirtyMp3Viz = 1u << 7,
        kDirtyAffection = 1u << 8,
        kDirtyLockVoice = 1u << 9,
        kDirtyMusicApi = 1u << 10,
        kDirtyGameVoice = 1u << 11,
    };

    CyberdeckSettings() = default;
    void MarkDirtyLocked(uint32_t bits);
    static void OnSaveTimer(void* arg);

    std::mutex mutex_;
    CyberdeckConfig cfg_;
    int32_t affection_ = 50;
    uint32_t dirty_ = 0;
    bool nvs_was_empty_ = false;
    esp_timer_handle_t save_timer_ = nullptr;
};

#endif  // CYBERDECK_SETTINGS_H

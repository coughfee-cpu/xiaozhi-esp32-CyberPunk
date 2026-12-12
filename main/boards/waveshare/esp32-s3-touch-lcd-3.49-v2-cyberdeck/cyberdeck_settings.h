#ifndef CYBERDECK_SETTINGS_H
#define CYBERDECK_SETTINGS_H

#include <cstdint>
#include <mutex>

// Persistent [ SET ] tab configuration, stored in NVS namespace "cyberdeck_cfg".
// NVS keys are persistent API: do not rename them without a migration.
struct CyberdeckConfig {
    int32_t screen_timeout_s = 30;  // 15 / 30 / 60, 0 = never
    int32_t brightness = 75;        // 10..100 %
    int32_t volume = 70;            // 0..100 %
    bool wifi_enabled = true;
    bool bt_enabled = false;
    bool dnd = false;
    int32_t mp3_repeat = 0;  // 0 = OFF, 1 = ALL, 2 = ONE
    int32_t mp3_viz = 0;     // Visualizer::Mode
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

private:
    CyberdeckSettings() = default;
    std::mutex mutex_;
    CyberdeckConfig cfg_;
};

#endif  // CYBERDECK_SETTINGS_H

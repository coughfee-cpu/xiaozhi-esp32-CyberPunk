#include "cyberdeck_settings.h"

#include <algorithm>

#include "settings.h"

namespace {
constexpr const char* kKeyTimeout = "timeout_s";
constexpr const char* kKeyBrightness = "brightness";
constexpr const char* kKeyVolume = "volume";
constexpr const char* kKeyWifi = "wifi_on";
constexpr const char* kKeyBt = "bt_on";
constexpr const char* kKeyDnd = "dnd";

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
    Settings settings(kNamespace, false);
    cfg_.screen_timeout_s = NormalizeTimeout(settings.GetInt(kKeyTimeout, 30));
    cfg_.brightness = std::clamp<int32_t>(settings.GetInt(kKeyBrightness, 75), 10, 100);
    cfg_.volume = std::clamp<int32_t>(settings.GetInt(kKeyVolume, 70), 0, 100);
    cfg_.wifi_enabled = settings.GetBool(kKeyWifi, true);
    cfg_.bt_enabled = settings.GetBool(kKeyBt, false);
    cfg_.dnd = settings.GetBool(kKeyDnd, false);
}

CyberdeckConfig CyberdeckSettings::Get() {
    std::lock_guard<std::mutex> lock(mutex_);
    return cfg_;
}

void CyberdeckSettings::SetScreenTimeout(int32_t seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.screen_timeout_s = NormalizeTimeout(seconds);
    Settings(kNamespace, true).SetInt(kKeyTimeout, cfg_.screen_timeout_s);
}

void CyberdeckSettings::SetBrightness(int32_t percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.brightness = std::clamp<int32_t>(percent, 10, 100);
    Settings(kNamespace, true).SetInt(kKeyBrightness, cfg_.brightness);
}

void CyberdeckSettings::SetVolume(int32_t percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.volume = std::clamp<int32_t>(percent, 0, 100);
    Settings(kNamespace, true).SetInt(kKeyVolume, cfg_.volume);
}

void CyberdeckSettings::SetWifiEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.wifi_enabled = enabled;
    Settings(kNamespace, true).SetBool(kKeyWifi, enabled);
}

void CyberdeckSettings::SetBtEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.bt_enabled = enabled;
    Settings(kNamespace, true).SetBool(kKeyBt, enabled);
}

void CyberdeckSettings::SetDnd(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    cfg_.dnd = enabled;
    Settings(kNamespace, true).SetBool(kKeyDnd, enabled);
}

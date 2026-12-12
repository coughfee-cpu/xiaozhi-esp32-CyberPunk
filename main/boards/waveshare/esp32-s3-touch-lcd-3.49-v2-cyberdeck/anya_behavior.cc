#include "anya_behavior.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <wifi_manager.h>

#include "application.h"
#include "battery_monitor.h"
#include "config.h"
#include "cyberdeck_display.h"
#include "cyberdeck_settings.h"
#include "deck_sensors.h"
#include "sd_voice.h"
#include "settings.h"

#define TAG "AnyaBehavior"

namespace {
constexpr int64_t kUsPerSec = 1000000LL;
constexpr int64_t kUsPerMin = 60 * kUsPerSec;
constexpr int kRestlessMin = 20;
constexpr int kBoredMinLow = 45;
constexpr int kBoredMinHigh = 75;
constexpr int64_t kHeadpatCooldownUs = 2 * kUsPerSec;          // per-tap anti-spam
constexpr int64_t kVoiceAffectionCooldownUs = 2 * kUsPerMin;  // +1 per chat, not per turn
constexpr int kBoredMoodMin = 5;
constexpr int kSleepyMoodMin = 30;
constexpr int64_t kPickupCooldownUs = 2 * kUsPerMin;
constexpr int64_t kStillRequiredUs = 20 * kUsPerSec;
constexpr int32_t kStillToleranceMg = 60;
constexpr int32_t kPickupSpikeMg = 350;
constexpr int64_t kHenshinDurationUs = 20 * kUsPerSec;
constexpr int32_t kShakeThresholdMg = 2200;     // 2.2 g
constexpr int kShakeMinSamples = 2;             // over-threshold samples ...
constexpr uint8_t kShakeWindowMask = 0xFF;      // ... within the last 8 x 50 ms
constexpr int kDizzySeconds = 3;
constexpr int64_t kDizzyRearmUs = 5 * kUsPerSec;  // after a spin starts
constexpr int64_t kPickupConfirmUs = 600000;      // wait to rule out a shake
constexpr int kEmotionHoldSeconds = 6;
constexpr const char* kKeyAffection = "affection";

int RandomBoredThreshold() {
    return kBoredMinLow + static_cast<int>(esp_random() % (kBoredMinHigh - kBoredMinLow + 1));
}
}  // namespace

void AnyaBehaviorManager::Start(CyberdeckDisplay* display, Qmi8658* imu, BatteryMonitor* battery) {
    if (task_ != nullptr) {
        return;  // already running
    }
    display_ = display;
    imu_ = imu;
    battery_ = battery;
    {
        Settings settings(CyberdeckSettings::kNamespace, false);
        affection_ = std::clamp<int>(settings.GetInt(kKeyAffection, 50), 0, 100);
    }
    bored_threshold_min_ = RandomBoredThreshold();
    last_interaction_us_ = esp_timer_get_time();
    if (xTaskCreate([](void* arg) { static_cast<AnyaBehaviorManager*>(arg)->Task(); },
                    "anya_behavior", ANYA_TASK_STACK, this, 2, &task_) != pdPASS) {
        ESP_LOGE(TAG, "Failed to start behavior task");
        task_ = nullptr;
    }
}

void AnyaBehaviorManager::Task() {
    int ticks = 0;
    DeviceState last_state = Application::GetInstance().GetDeviceState();
    while (true) {
        // Board code cannot subscribe to the application's state machine, so
        // watch the state here (50 ms latency is fine for audio arbitration).
        DeviceState state = Application::GetInstance().GetDeviceState();
        if (state != last_state) {
            OnDeviceStateChanged(last_state, state);
            last_state = state;
        }
        PollImu();  // 20 Hz
        if (++ticks >= 20) {
            ticks = 0;
            TickSecond();
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

bool AnyaBehaviorManager::IsQuietHours() const {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year < 2025 - 1900) {
        return false;  // clock unknown: do not guess
    }
    int minutes = t.tm_hour * 60 + t.tm_min;
    return minutes >= (22 * 60 + 30) || minutes < (8 * 60);
}

bool AnyaBehaviorManager::IsOnline() const {
    return CyberdeckSettings::GetInstance().Get().wifi_enabled &&
           WifiManager::GetInstance().IsConnected();
}

bool AnyaBehaviorManager::Suppressed() const {
    return CyberdeckSettings::GetInstance().Get().dnd || IsQuietHours();
}

void AnyaBehaviorManager::NotifyInteraction() {
    last_interaction_us_ = esp_timer_get_time();
    if (stage_ != IdleStage::kHappy) {
        stage_ = IdleStage::kHappy;
        bored_threshold_min_ = RandomBoredThreshold();
    }
    boredom_ = 0;
}

void AnyaBehaviorManager::AddAffection(int delta) {
    int value = std::clamp(affection_.load() + delta, 0, 100);
    affection_ = value;
    Settings(CyberdeckSettings::kNamespace, true).SetInt(kKeyAffection, value);
}

bool AnyaBehaviorManager::OnHeadpat() {
    NotifyInteraction();
    int64_t now = esp_timer_get_time();
    if (now - last_headpat_us_ < kHeadpatCooldownUs && last_headpat_us_ != 0) {
        return false;
    }
    last_headpat_us_ = now;
    AddAffection(1);
    SetMood(Mood::kHappy, 8);
    return true;
}

int AnyaBehaviorManager::ApplyAffinityDelta(int delta) {
    delta = std::clamp(delta, -5, 5);
    AddAffection(delta);
    NotifyInteraction();
    return affection_;
}

bool AnyaBehaviorManager::dizzy_active() const {
    return mood_ == Mood::kDizzy && esp_timer_get_time() < mood_hold_until_us_;
}

void AnyaBehaviorManager::SetMood(Mood mood, int hold_s, bool force) {
    if (!force && mood != Mood::kDizzy && dizzy_active()) {
        return;  // let the head-spin finish
    }
    mood_ = mood;
    mood_hold_until_us_ = esp_timer_get_time() + static_cast<int64_t>(std::max(0, hold_s)) * kUsPerSec;
}

const char* AnyaBehaviorManager::MoodName(Mood mood) {
    switch (mood) {
        case Mood::kHappy: return "HAPPY";
        case Mood::kListening: return "LISTENING";
        case Mood::kShy: return "SHY";
        case Mood::kSurprised: return "SURPRISED";
        case Mood::kBored: return "BORED";
        case Mood::kSleepy: return "SLEEPY";
        case Mood::kAngry: return "ANGRY";
        case Mood::kSad: return "SAD";
        case Mood::kDisappointed: return "DISAPPOINTED";
        case Mood::kCurious: return "CURIOUS";
        case Mood::kDizzy: return "DIZZY";
    }
    return "HAPPY";
}

bool AnyaBehaviorManager::ParseMood(const std::string& name, Mood& mood) {
    std::string upper;
    for (char c : name) {
        upper.push_back(static_cast<char>(toupper(static_cast<unsigned char>(c))));
    }
    for (int i = 0; i < kMoodCount; i++) {
        Mood m = static_cast<Mood>(i);
        if (upper == MoodName(m)) {
            mood = m;
            return true;
        }
    }
    return false;
}

bool AnyaBehaviorManager::MoodForEmotion(const char* emotion, Mood& mood) {
    if (emotion == nullptr) {
        return false;
    }
    static const struct {
        const char* emotion;
        Mood mood;
    } kMap[] = {
        {"happy", Mood::kHappy},        {"laughing", Mood::kHappy},
        {"funny", Mood::kHappy},        {"loving", Mood::kHappy},
        {"winking", Mood::kHappy},      {"cool", Mood::kHappy},
        {"delicious", Mood::kHappy},    {"kissy", Mood::kHappy},
        {"confident", Mood::kHappy},    {"relaxed", Mood::kHappy},
        {"silly", Mood::kHappy},        {"angry", Mood::kAngry},
        {"sad", Mood::kSad},            {"crying", Mood::kSad},
        {"confused", Mood::kCurious},   {"thinking", Mood::kCurious},
        {"curious", Mood::kCurious},    {"surprised", Mood::kSurprised},
        {"shocked", Mood::kSurprised},  {"embarrassed", Mood::kShy},
        {"shy", Mood::kShy},            {"sleepy", Mood::kSleepy},
        {"disappointed", Mood::kDisappointed},
        {"dizzy", Mood::kDizzy},
    };
    for (const auto& entry : kMap) {
        if (strcmp(emotion, entry.emotion) == 0) {
            mood = entry.mood;
            return true;
        }
    }
    return false;
}

void AnyaBehaviorManager::OnEmotion(const char* emotion) {
    Mood mood;
    if (!MoodForEmotion(emotion, mood)) {
        return;  // "neutral" etc.: keep whatever the idle/voice logic shows
    }
    if (mood == Mood::kDizzy) {
        TriggerDizzy();
        return;
    }
    SetMood(mood, kEmotionHoldSeconds);
}

void AnyaBehaviorManager::TriggerDizzy() {
    last_dizzy_us_ = esp_timer_get_time();
    SetMood(Mood::kDizzy, kDizzySeconds, true);
    if (display_ != nullptr) {
        display_->WakeScreen();
        display_->ShowReaction("Whoa, my head is spinning~!");
    }
}

void AnyaBehaviorManager::UpdateMood(DeviceState state, int idle_min) {
    if (esp_timer_get_time() < mood_hold_until_us_) {
        return;  // a tap or the cloud persona chose this mood recently
    }
    Mood mood = Mood::kHappy;
    if (state == kDeviceStateListening) {
        mood = Mood::kListening;
    } else if (state == kDeviceStateSpeaking) {
        mood = Mood::kHappy;
    } else if (IsQuietHours() || idle_min >= kSleepyMoodMin) {
        mood = Mood::kSleepy;
    } else if (!CyberdeckSettings::GetInstance().Get().dnd && idle_min >= kBoredMoodMin) {
        mood = Mood::kBored;
    }
    mood_ = mood;
}

void AnyaBehaviorManager::SendSystemEvent(const char* event, const char* offline_clip) {
    auto& app = Application::GetInstance();
    if (display_ != nullptr) {
        display_->WakeScreen();
    }
    if (IsOnline() && app.GetDeviceState() == kDeviceStateIdle) {
        ESP_LOGI(TAG, "Invoking %s", event);
        app.WakeWordInvoke(event);
    } else if (offline_clip != nullptr) {
        SdVoice::GetInstance().PlayVoice(offline_clip);
    }
}

void AnyaBehaviorManager::TickSecond() {
    int64_t now = esp_timer_get_time();

    if (henshin_until_us_ > 0 && now > henshin_until_us_) {
        henshin_until_us_ = 0;
    }

    CheckBattery();

    // Boredom only accumulates while nobody is talking to her.
    auto state = Application::GetInstance().GetDeviceState();
    if (state != kDeviceStateIdle) {
        last_interaction_us_ = now;
    }
    int idle_min = static_cast<int>((now - last_interaction_us_) / kUsPerMin);
    boredom_ = std::min(100, idle_min * 100 / std::max(1, bored_threshold_min_));
    UpdateMood(state, idle_min);

    if (Suppressed()) {
        // DND / quiet hours: stay content and never escalate.
        stage_ = IdleStage::kHappy;
        return;
    }

    if (idle_min >= bored_threshold_min_) {
        stage_ = IdleStage::kBored;
        ESP_LOGI(TAG, "Bored after %d min idle", idle_min);
        SendSystemEvent("[IDLE_BORED]", "bored");
        AddAffection(-1);  // neglect costs a little affection
        last_interaction_us_ = now;
        bored_threshold_min_ = RandomBoredThreshold();
        stage_ = IdleStage::kHappy;
    } else if (idle_min >= kRestlessMin) {
        stage_ = IdleStage::kRestless;
    } else {
        stage_ = IdleStage::kHappy;
    }
}

void AnyaBehaviorManager::PollImu() {
    if (imu_ == nullptr) {
        return;
    }
    int32_t x, y, z;
    if (!imu_->ReadAccel(x, y, z)) {
        return;
    }
    // |a| without sqrt precision issues: integer sqrt is fine at mg scale.
    int64_t sq = static_cast<int64_t>(x) * x + static_cast<int64_t>(y) * y + static_cast<int64_t>(z) * z;
    int32_t mag = 0;
    while (static_cast<int64_t>(mag + 64) * (mag + 64) <= sq) mag += 64;
    while (static_cast<int64_t>(mag + 1) * (mag + 1) <= sq) mag++;

    int64_t now = esp_timer_get_time();
    int32_t delta = std::abs(mag - last_mag_mg_);
    last_mag_mg_ = mag;

    // Shake -> DIZZY: 2+ samples above 2.2 g within the last 400 ms.
    shake_bits_ = static_cast<uint8_t>((shake_bits_ << 1) | (mag > kShakeThresholdMg ? 1 : 0));
    if (__builtin_popcount(shake_bits_ & kShakeWindowMask) >= kShakeMinSamples &&
        (last_dizzy_us_ == 0 || now - last_dizzy_us_ >= kDizzyRearmUs)) {
        ESP_LOGI(TAG, "Shake detected (%ld mg): dizzy", static_cast<long>(mag));
        pending_pickup_us_ = 0;  // it was a shake, not a pick-up
        shake_bits_ = 0;
        NotifyInteraction();
        TriggerDizzy();
    }
    if (pending_pickup_us_ != 0 && now - pending_pickup_us_ >= kPickupConfirmUs) {
        pending_pickup_us_ = 0;
        if (!CyberdeckSettings::GetInstance().Get().dnd && !dizzy_active()) {
            ESP_LOGI(TAG, "Picked up");
            SendSystemEvent("[PICKED_UP]", "picked_up");
        }
    }

    if (delta < kStillToleranceMg) {
        if (still_since_us_ == 0) {
            still_since_us_ = now;
        }
        return;
    }

    bool was_still = still_since_us_ != 0 && (now - still_since_us_) >= kStillRequiredUs;
    still_since_us_ = 0;
    if (delta >= kPickupSpikeMg && was_still && (now - last_pickup_us_) > kPickupCooldownUs) {
        last_pickup_us_ = now;
        NotifyInteraction();
        if (display_ != nullptr) {
            display_->WakeScreen();
        }
        // Confirmed (and [PICKED_UP] sent) only if no shake follows.
        ESP_LOGI(TAG, "Pick-up spike %ld mg", static_cast<long>(delta));
        pending_pickup_us_ = now;
    }
}

void AnyaBehaviorManager::CheckBattery() {
    if (battery_ == nullptr) {
        return;
    }
    auto reading = battery_->Get();
    if (reading.percent < 0) {
        return;
    }
    if (reading.charging || reading.percent > BATTERY_LOW_PERCENT + 3) {
        low_battery_warned_ = false;  // re-arm once charged
        return;
    }
    if (reading.percent < BATTERY_LOW_PERCENT && !low_battery_warned_) {
        low_battery_warned_ = true;
        if (CyberdeckSettings::GetInstance().Get().dnd) {
            return;  // icon still turns red; voice stays silent
        }
        if (display_ != nullptr) {
            display_->WakeScreen();
            display_->ShowAnyaLine(
                "Master~ my battery is down to 15%, feed me USB-C juice soon!");
        }
        SdVoice::GetInstance().PlayVoice("low_battery");
    }
}

void AnyaBehaviorManager::PlayHenshin() {
    NotifyInteraction();
    henshin_until_us_ = esp_timer_get_time() + kHenshinDurationUs;
    if (display_ != nullptr) {
        display_->WakeScreen();
        display_->PlayHenshinAnimation();
    }
    SdVoice::GetInstance().PlayVoice("henshin");
}

void AnyaBehaviorManager::HandleOfflineCommand(const std::string& command) {
    NotifyInteraction();
    if (command == "henshin") {
        PlayHenshin();
    } else if (command == "status") {
        if (display_ != nullptr && battery_ != nullptr) {
            auto r = battery_->Get();
            char line[96];
            snprintf(line, sizeof(line), "Status: battery %d%%%s, affection %d, boredom %d",
                     r.percent, r.charging ? " (charging)" : "", affection_.load(),
                     boredom_.load());
            display_->ShowAnyaLine(line);
        }
        SdVoice::GetInstance().PlayVoice("status");
    } else if (command == "feed") {
        AddAffection(5);
        if (display_ != nullptr) {
            display_->ShowHearts();
            display_->ShowAnyaLine("Nom nom~ data snacks! Thank you!");
        }
        SdVoice::GetInstance().PlayVoice("feed");
    } else if (command == "hello") {
        if (display_ != nullptr) {
            display_->ShowAnyaLine("Hi hi~ I'm right here!");
        }
        SdVoice::GetInstance().PlayVoice("hello");
    }
}

void AnyaBehaviorManager::OnDeviceStateChanged(DeviceState old_state, DeviceState new_state) {
    (void)old_state;
    if (new_state != kDeviceStateIdle) {
        // Audio arbitration: XiaoZhi owns the ES8311 while it is active.
        SdVoice::GetInstance().Stop();
        NotifyInteraction();
        if (new_state == kDeviceStateListening && display_ != nullptr) {
            display_->WakeScreen();
        }
    }
    if (new_state == kDeviceStateListening || new_state == kDeviceStateSpeaking) {
        // Talking to her (wake word or TALK) makes her happy, once per chat.
        int64_t now = esp_timer_get_time();
        if (last_voice_affection_us_ == 0 || now - last_voice_affection_us_ >= kVoiceAffectionCooldownUs) {
            last_voice_affection_us_ = now;
            AddAffection(1);
        }
        if (!dizzy_active()) {
            mood_hold_until_us_ = 0;
            mood_ = new_state == kDeviceStateListening ? Mood::kListening : Mood::kHappy;
        }
    }
}

void AnyaBehaviorManager::OnDndChanged(bool dnd) {
    NotifyInteraction();
    if (dnd) {
        SdVoice::GetInstance().Stop();
    }
}

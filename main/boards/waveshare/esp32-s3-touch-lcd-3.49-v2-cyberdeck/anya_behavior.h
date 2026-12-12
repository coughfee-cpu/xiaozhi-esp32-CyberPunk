#ifndef CYBERDECK_ANYA_BEHAVIOR_H
#define CYBERDECK_ANYA_BEHAVIOR_H

#include <atomic>
#include <cstdint>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "device_state.h"

class CyberdeckDisplay;
class Qmi8658;
class BatteryMonitor;

// Clinginess, boredom & nickname engine for Cyberpunk Anya / 小雯.
//
// - Idle escalation (suppressed by DND and RTC quiet hours 22:30-08:00):
//     0-20 min   happy humming / blinking
//     20-45 min  restless (taps the glass, sighs)
//     45-75 min  (random threshold) wakes the screen and sends [IDLE_BORED]
// - QMI8658 pick-up: an acceleration spike after a period of stillness sends
//   [PICKED_UP] (DND off only).
// - Headpats (tapping the portrait): +1 affection (2 s anti-spam), hearts.
// - Voice: entering Listening/Speaking grants +1 affection (2 min cooldown).
// - Mood: HAPPY / LISTENING while active, BORED after 5 min idle, SLEEPY after
//   30 min or in quiet hours; the cloud persona can set SHY / SURPRISED / ...
//   through self.cyberdeck.set_mood. Affection is saved to NVS.
// - Offline: plays /sdcard/voice/<event>_{master,coughfee}.wav at random.
//
// All LVGL work is delegated to CyberdeckDisplay, which takes the LVGL lock.
class AnyaBehaviorManager {
public:
    enum class IdleStage : uint8_t { kHappy, kRestless, kBored };
    enum class Mood : uint8_t { kHappy, kListening, kShy, kSurprised, kBored, kSleepy };

    static const char* MoodName(Mood mood);
    // Case-insensitive; returns false for an unknown name.
    static bool ParseMood(const std::string& name, Mood& mood);

    static AnyaBehaviorManager& GetInstance() {
        static AnyaBehaviorManager instance;
        return instance;
    }

    void Start(CyberdeckDisplay* display, Qmi8658* imu, BatteryMonitor* battery);

    // Any touch, button press or voice wake resets the boredom timer.
    void NotifyInteraction();
    // Portrait tap. Returns true if affection was granted (not on cooldown).
    bool OnHeadpat();
    // Cloud MCP: adjust affection by -5..+5 (clamped to 0..100, saved to NVS).
    int ApplyAffinityDelta(int delta);
    // Show a mood for hold_s seconds before the idle/voice logic takes over.
    void SetMood(Mood mood, int hold_s);
    // "HENSHIN!" transformation: SD clip + full-screen animation.
    void PlayHenshin();
    // Local (MultiNet / touch) offline commands: "henshin", "status", "feed", "hello".
    void HandleOfflineCommand(const std::string& command);
    void OnDeviceStateChanged(DeviceState old_state, DeviceState new_state);
    void OnDndChanged(bool dnd);

    int affection() const { return affection_; }
    int boredom() const { return boredom_; }
    IdleStage idle_stage() const { return stage_; }
    Mood mood() const { return mood_; }
    bool henshin_active() const { return henshin_until_us_ > 0; }
    bool IsQuietHours() const;
    bool IsOnline() const;

private:
    AnyaBehaviorManager() = default;
    void Task();
    void TickSecond();
    void PollImu();
    void CheckBattery();
    void SendSystemEvent(const char* event, const char* offline_clip);
    void AddAffection(int delta);
    bool Suppressed() const;
    void UpdateMood(DeviceState state, int idle_min);

    CyberdeckDisplay* display_ = nullptr;
    Qmi8658* imu_ = nullptr;
    BatteryMonitor* battery_ = nullptr;
    TaskHandle_t task_ = nullptr;

    std::atomic<int64_t> last_interaction_us_{0};
    std::atomic<int64_t> last_headpat_us_{0};
    std::atomic<int64_t> henshin_until_us_{0};
    std::atomic<int> affection_{50};
    std::atomic<int> boredom_{0};
    std::atomic<IdleStage> stage_{IdleStage::kHappy};
    std::atomic<Mood> mood_{Mood::kHappy};
    std::atomic<int64_t> mood_hold_until_us_{0};
    int64_t last_voice_affection_us_ = 0;
    int bored_threshold_min_ = 60;
    bool low_battery_warned_ = false;

    // IMU stillness / pick-up tracking
    int32_t last_mag_mg_ = 1000;
    int64_t still_since_us_ = 0;
    int64_t last_pickup_us_ = 0;
};

#endif  // CYBERDECK_ANYA_BEHAVIOR_H

#ifndef CYBERDECK_ANYA_BEHAVIOR_H
#define CYBERDECK_ANYA_BEHAVIOR_H

#include <atomic>
#include <climits>
#include <mutex>
#include <cstdint>
#include <string>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "device_state.h"
#include "motion_detect.h"

class CyberdeckDisplay;
#include "deck_sensors.h"
#include "lock_power.h"
class BatteryMonitor;

// Clinginess, boredom & nickname engine for Cyberpunk Anya / 小雯.
//
// - Idle escalation (suppressed by DND and RTC quiet hours 22:30-08:00):
//     0-20 min   happy humming / blinking
//     20-45 min  restless (taps the glass, sighs)
//     45-75 min  (random threshold) wakes the screen and sends [IDLE_BORED]
// - QMI8658 pick-up (accel + gyro, see PickupDetector): resting >= 2 s, then a
//   smooth lift + tilt. Only while the screen is awake (it never wakes a
//   locked one): HAPPY for 4 s, +1 AFF (at most once a minute); when nothing
//   is playing and DND is off, a [PICKED_UP] greeting (online) or the
//   picked_up clip (offline), also at most once a minute.
// - Screen locked (low power): the gyro is off, the QMI8658's own pedometer
//   counts steps, this task wakes at 2 Hz, hardware steps and the TAMA
//   simulation sync every 60 s (and at once on wake), no temperature reads,
//   no idle escalation. Automatic events (battery, [IDLE_BORED], dizzy) never
//   wake a locked screen.
// - Pedometer (StepDetector on |a|): daily steps, saved to NVS, reset each day.
// - QMI8658 die temperature every 2 s for the top bar.
// - Headpats (tapping the portrait): +1 affection (2 s anti-spam), hearts.
// - Voice: entering Listening/Speaking grants +1 affection (2 min cooldown).
// - Mood: HAPPY / LISTENING while active, BORED after 5 min idle, SLEEPY after
//   30 min or in quiet hours. XiaoZhi's emotions (SetEmotion) and the cloud
//   persona (self.cyberdeck.set_mood) can show SHY, SURPRISED, ANGRY, SAD,
//   DISAPPOINTED and CURIOUS for a while. Affection is saved to NVS.
// - QMI8658 shake (|a| > 2.2 g on 2+ samples within 400 ms, polled at 20 Hz):
//   3 s DIZZY head-spin. It overrides every other mood while it lasts.
// - Offline: plays /sdcard/voice/<event>_{master,coughfee}.wav at random.
//
// All LVGL work is delegated to CyberdeckDisplay, which takes the LVGL lock.
class AnyaBehaviorManager {
public:
    enum class IdleStage : uint8_t { kHappy, kRestless, kBored };
    enum class Mood : uint8_t {
        kHappy,
        kListening,
        kShy,
        kSurprised,
        kBored,
        kSleepy,
        kAngry,
        kSad,
        kDisappointed,
        kCurious,
        kDizzy,
    };
    static constexpr int kMoodCount = 11;

    static const char* MoodName(Mood mood);
    // Case-insensitive; returns false for an unknown name.
    static bool ParseMood(const std::string& name, Mood& mood);
    // XiaoZhi emotion name ("angry", "crying", "thinking", ...) -> mood.
    // Returns false for emotions that keep the current mood (e.g. "neutral").
    static bool MoodForEmotion(const char* emotion, Mood& mood);

    // PR #50: this lock's FIFO drain counters and the steps they counted (any
    // task; the lock dumps and the wake summary read them).
    void LockStepStats(lockpwr::FifoStats& stats, int64_t& steps, bool& fifo);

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
    // A running DIZZY spin is not interrupted unless `force` is set.
    void SetMood(Mood mood, int hold_s, bool force = false);
    // XiaoZhi SetEmotion() hook: shows the matching mood for a few seconds.
    void OnEmotion(const char* emotion);
    // Start the 3 s DIZZY head-spin (shake detection or the cloud persona).
    void TriggerDizzy();
    // "HENSHIN!" transformation: SD clip + full-screen animation.
    void PlayHenshin();
    // Local (MultiNet / touch) offline commands: "henshin", "status", "feed", "hello".
    void HandleOfflineCommand(const std::string& command);
    void OnDeviceStateChanged(DeviceState old_state, DeviceState new_state);
    void OnDndChanged(bool dnd);

    int affection() const { return affection_; }
    int daily_steps() const { return daily_steps_; }
    // Board (QMI8658 die) temperature in tenths of a degree C, or kNoTemp.
    static constexpr int32_t kNoTemp = INT32_MIN;
    int32_t temperature_deci_c() const { return temp_deci_c_; }
    int boredom() const { return boredom_; }
    IdleStage idle_stage() const { return stage_; }
    Mood mood() const { return mood_; }
    bool henshin_active() const { return henshin_until_us_ > 0; }
    bool dizzy_active() const;
    bool IsQuietHours() const;
    bool IsOnline() const;

private:
    AnyaBehaviorManager() = default;
    void Task();
    void TickSecond();
    void PollImu();
    void SetLowPower(bool low_power);  // screen locked / unlocked (behavior task)
    void DrainStepFifo();              // locked: QMI8658 FIFO -> StepDetector -> daily steps
    void AddSteps(int added, int64_t now_us);
    void OnPickedUp();
    void LoadSteps();
    void TickSteps(int64_t now_us);  // day rollover + throttled NVS save
    static int32_t Today();          // yyyymmdd, 0 while the clock is unknown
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

    // IMU: pick-up, pedometer, temperature
    PickupDetector pickup_;
    StepDetector steps_;
    int64_t last_pickup_affection_us_ = 0;
    int64_t last_pickup_greeting_us_ = 0;
    std::atomic<int> daily_steps_{0};
    std::atomic<int32_t> temp_deci_c_{kNoTemp};
    int32_t steps_day_ = 0;         // yyyymmdd the count belongs to (0: unknown)
    int saved_steps_ = 0;           // value last written to NVS
    int64_t steps_dirty_since_us_ = 0;
    int temp_ticks_ = 1000;  // read the temperature on the first second

    // Screen-lock low power (behavior task only)
    bool low_power_ = false;
    int64_t last_fifo_drain_us_ = 0;  // locked FIFO drains every LOCK_FIFO_DRAIN_MS
    bool fifo_steps_ = false;       // locked: steps from the QMI8658 FIFO, 1 s drains
    StepDetector locked_steps_;     // fed with the FIFO's 31.25 Hz samples
    FifoClock fifo_clock_{Qmi8658::kLowPowerSampleMs};  // sample-counted FIFO timestamps
    int64_t locked_step_total_ = 0; // steps counted while this lock lasts (log)
    std::mutex lock_stats_mutex_;   // PR #50: fifo_stats_ / locked_step_total_ for other tasks
    lockpwr::FifoStats fifo_stats_;
    int32_t fifo_mag_[Qmi8658::kFifoSamples] = {};
    int slow_ticks_ = 0;            // seconds since the last locked 60 s tick
    TickType_t lock_last_wake_ = 0;  // PR #53: fixed 1 s locked period (xTaskDelayUntil)
    bool lock_wake_valid_ = false;   // reset on every lock entry
    bool tama_due_ = false;         // tick TAMA on the next second (just unlocked)

    // Shake detection: one bit per 50 ms sample, 1 = |a| above the threshold.
    uint8_t shake_bits_ = 0;
    int64_t last_dizzy_us_ = 0;
};

#endif  // CYBERDECK_ANYA_BEHAVIOR_H

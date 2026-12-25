#ifndef CYBERDECK_POWER_H
#define CYBERDECK_POWER_H

#include <atomic>
#include <cstdint>
#include <mutex>

#include <sdkconfig.h>
#if CONFIG_PM_ENABLE
#include <esp_pm.h>
#endif

// Screen-lock power policy (see CLAUDE.md "Screen-lock power").
//
// esp_pm runs dynamic frequency scaling (240 MHz .. 40 MHz) with automatic
// light sleep. The chip only drops its clock / light-sleeps while nothing
// holds a PM lock, which this class arranges:
//   - "deck_awake" (CPU_FREQ_MAX): screen awake, so the UI never runs at a
//     reduced clock. Released 1 s after the screen locks (after the backlight
//     fade, whose LEDC PWM runs from the APB clock), taken again before wake.
//   - "deck_audio" (CPU_FREQ_MAX + NO_LIGHT_SLEEP): music, an SD clip, a voice
//     session (connecting / listening / speaking), or the wake word running
//     while locked (LOCK VOICE WAKE = ON). Audio keeps full quality locked.
// Mic parking: screen locked + LOCK VOICE WAKE off + idle -> the wake-word
// engine is stopped on the main task, then AudioService::PowerDownIdleAudio()
// closes the ES7210 and the ES8311 at once (no music / clip / session). With
// both codec devices closed both I2S channels are disabled, which releases the
// I2S driver's own PM lock. The screen waking restores the wake word.
// Diagnostics: esp_pm_dump_locks() is logged 3 s, 20 s and 60 s after locking.
class CyberdeckPower {
public:
    static CyberdeckPower& GetInstance() {
        static CyberdeckPower instance;
        return instance;
    }

    // Configure esp_pm and create the locks. Call once (LateInitialize).
    void Initialize();
    // Screen lock / wake (any task; never blocks on the LVGL lock).
    void SetScreenAwake(bool awake);
    // Re-evaluate audio and mic state: every 500 ms from the display's sleep
    // check, and when music starts or stops.
    void Update();

    // Wake word deliberately stopped for the screen lock.
    bool mic_parked() const { return mic_parked_.load(); }
    // Screen locked with LOCK VOICE WAKE on: Wi-Fi stays at MIN_MODEM.
    bool locked_listening() const { return locked_listening_.load(); }
    // An online stream (radio / podcast / music API) is playing: Wi-Fi power
    // save stays off (PS_NONE) until it stops. Set by Update().
    bool net_streaming() const { return net_streaming_.load(); }
    // The display's real lock state for the touch read (PR #34): set by
    // EnterSleep before the slow locked poll starts, cleared first thing in
    // ExitSleepLocked. Locked touches skip the UI ghost filter (touch_filter.h).
    void SetTouchLocked(bool locked) { touch_locked_.store(locked); }
    bool touch_locked() const { return touch_locked_.load(); }

private:
    CyberdeckPower() = default;
    void ApplyLocksLocked(int64_t now_us);
    void ScheduleWifiPowerSave();

    std::mutex mutex_;
    bool initialized_ = false;
    bool screen_awake_ = true;
    int64_t asleep_since_us_ = 0;
    bool audio_active_ = false;
    bool awake_held_ = false;
    bool audio_held_ = false;
    std::atomic<bool> mic_parked_{false};
    std::atomic<bool> locked_listening_{false};
    std::atomic<bool> touch_locked_{false};
    std::atomic<bool> net_streaming_{false};
    int64_t last_park_request_us_ = 0;
    int64_t last_power_down_us_ = 0;
    int next_dump_ = 0;  // index into the post-lock esp_pm_dump_locks() schedule
    void LogLockState(int64_t locked_for_us);
#if CONFIG_PM_ENABLE
    esp_pm_lock_handle_t awake_lock_ = nullptr;
    esp_pm_lock_handle_t audio_cpu_lock_ = nullptr;
    esp_pm_lock_handle_t audio_nls_lock_ = nullptr;
#endif
};

#endif  // CYBERDECK_POWER_H

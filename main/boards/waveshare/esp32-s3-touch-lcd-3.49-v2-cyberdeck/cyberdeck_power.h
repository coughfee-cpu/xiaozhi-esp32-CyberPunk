#ifndef CYBERDECK_POWER_H
#define CYBERDECK_POWER_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

#include <cJSON.h>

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
// PR #46 (lock_power.h): a one-line peripheral snapshot (battery mV / %, Wi-Fi,
// BLE, I2S, IMU mode, backlight duty + enable, panel, touch) at lock, in the
// dumps and at wake, with the GPIO4 mV change over the lock and a rough mA
// estimate; MCP get_status.power returns the last one. The backlight enable
// (TCA9554 EXIO1) drops once the fade has finished and comes back first thing
// on wake. Deep standby: after LOCK_DEEP_STANDBY_S with no audio the touch
// poll stops (PWR wakes).
class CyberdeckPower {
public:
    static CyberdeckPower& GetInstance() {
        static CyberdeckPower instance;
        return instance;
    }

    // Configure esp_pm and create the locks. Call once (LateInitialize).
    void Initialize();

    // Board probes for the diagnostics (LateInitialize; all optional).
    struct Probes {
        std::function<void(int& mv, int& pct)> battery;
        std::function<const char*()> wifi;        // "off", "connected", "searching", "pairing"
        std::function<const char*()> imu;         // Qmi8658::ModeName()
        std::function<uint32_t()> backlight_duty; // LEDC duty (10-bit)
        std::function<void(bool on)> backlight_enable;  // TCA9554 EXIO1
        std::function<void()> radio_off;          // idempotent: Wi-Fi OFF in [ SET ] -> station stopped
    };
    void SetProbes(Probes probes);
    // Deep standby (lock_power.h DeepStandby): the touch poll should stop.
    // Read by the display's sleep check (LVGL task), which pauses / resumes it.
    bool touch_should_stop() const { return touch_stop_.load(); }
    // MCP get_status.power (the live values + the lock / wake battery marks).
    cJSON* StatusJson();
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
    void LogSnapshot(const char* tag);
    void BatteryNow(int& mv, int& pct);
    Probes probes_;
    std::atomic<bool> touch_stop_{false};
    bool bl_enable_off_ = false;      // EXIO1 dropped for this lock
    bool bl_enable_pending_ = false;  // drop it on the next Update (after the fade)
    int lock_mv_ = 0, lock_pct_ = -1;
    int64_t lock_us_ = 0;
    int wake_mv_ = 0, wake_pct_ = -1, last_lock_ma_ = 0;
    int64_t last_lock_s_ = 0;
#if CONFIG_PM_ENABLE
    esp_pm_lock_handle_t awake_lock_ = nullptr;
    esp_pm_lock_handle_t audio_cpu_lock_ = nullptr;
    esp_pm_lock_handle_t audio_nls_lock_ = nullptr;
#endif
};

#endif  // CYBERDECK_POWER_H

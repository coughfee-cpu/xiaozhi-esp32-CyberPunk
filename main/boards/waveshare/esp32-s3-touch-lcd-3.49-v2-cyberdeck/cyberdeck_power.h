#ifndef CYBERDECK_POWER_H
#define CYBERDECK_POWER_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <cJSON.h>

#include <sdkconfig.h>
#if CONFIG_PM_ENABLE
#include <esp_pm.h>
#endif

#include "lock_power.h"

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
// PR #47 (from the PR #46 device log): both I2S channels verified off once the
// codecs close (CyberdeckAudioCodec), the lock dumps run on the main task with
// a per-task CPU audit since the lock (so "rtos1 Active = 1" can't be the dump
// itself), a wake snapshot taken BEFORE the wake restores the backlight enable
// and the touch poll, and battery lines with the raw mV, the curve % and the
// USB-C flag; no mA figure for short, USB-fed or inconsistent locks.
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
        std::function<void(lockpwr::BatteryMark& mark)> battery;
        std::function<const char*()> wifi;        // "off", "connected", "searching", "pairing"
        std::function<const char*()> imu;         // Qmi8658::ModeName()
        std::function<uint32_t()> backlight_duty; // LEDC duty (10-bit)
        std::function<void(bool on)> backlight_enable;  // TCA9554 EXIO1
        std::function<void()> radio_off;          // idempotent: Wi-Fi OFF in [ SET ] -> station stopped
        std::function<const char*()> i2s_state;   // CyberdeckAudioCodec::i2s_channel_state()
        std::function<void()> i2s_ensure_idle;    // CyberdeckAudioCodec::EnsureI2sIdle() (main task)
        // PR #48: keep the codec output open while the input runs (screen
        // awake), CyberdeckAudioCodec::SetKeepOutputWithInput. Non-blocking.
        std::function<void(bool keep)> keep_output;
        // PR #50: speaker amp state ("on (EXIO7 high)" / "off (EXIO7 low)").
        std::function<const char*()> amp;
        // PR #50: this lock's step FIFO drain counters (AnyaBehaviorManager).
        std::function<void(lockpwr::FifoStats& stats, int64_t& steps, bool& fifo)> lock_steps;
    };
    void SetProbes(Probes probes);
    // Deep standby (lock_power.h DeepStandby): the touch poll should stop.
    // Read by the display's sleep check (LVGL task), which pauses / resumes it.
    bool touch_should_stop() const { return touch_stop_.load(); }
    // MCP get_status.power (the live values + the lock / wake battery marks).
    cJSON* StatusJson();
    // Screen lock / wake (any task; never blocks on the LVGL lock). `source`
    // (a string literal) is the EnterSleep reason / the wake trigger, logged.
    void SetScreenAwake(bool awake, const char* source = "?");
    // Re-evaluate audio and mic state: every 500 ms from the display's sleep
    // check, and when music starts or stops.
    void Update();

    // Wake word deliberately stopped (PR #49: for the lock, offline, or a
    // real-time game screen; frame_policy.h ParkReasons).
    bool mic_parked() const { return mic_parked_.load(); }
    uint8_t park_reasons() const { return park_reasons_.load(); }
    // The TAMA fight / RPG combat is on screen (LVGL task, from the page ticks).
    // A change re-evaluates the wake word at once.
    void SetGameRealtime(bool on);
    bool game_realtime() const { return game_realtime_.load(); }
    // PR #59: TAMA / RPG taps or their sounds (framepolicy::TapInteraction):
    // the wake word rests so the p4 sfx / decoder / speaker tasks get core 0.
    void SetTapping(bool on);
    bool tapping() const { return tapping_.load(); }
    // Station has an IP (Wi-Fi board). Any task.
    static bool NetworkUp();
    // Awake UI diag (main task only): busy share of both cores and the top
    // `n` tasks by CPU since the previous call, e.g.
    // "cpu0 41.2% cpu1 63.0% | taskLVGL c1 p3 55.1%, audio_afe c0 p5 30.4%, ...".
    // PR #58: core0_n > 0 appends " | core0: ..." with the top core 0 tasks
    // (the 4th+ core 0 tasks made up the gap between cpu0 and the top 3).
    void AwakeTaskLine(char* out, size_t len, int n = 3, int core0_n = 0);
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
    std::atomic<uint8_t> park_reasons_{0};
    std::atomic<bool> game_realtime_{false};
    std::atomic<bool> tapping_{false};
    std::atomic<bool> locked_listening_{false};
    std::atomic<bool> touch_locked_{false};
    std::atomic<bool> net_streaming_{false};
    int64_t last_park_request_us_ = 0;
    int64_t last_power_down_us_ = 0;
    int next_dump_ = 0;  // index into the post-lock esp_pm_dump_locks() schedule
    void LogLockState(int64_t locked_for_us);
    void LogSnapshot(const char* tag);
    void LogTaskAudit(const char* tag);
    void ScheduleDump(int64_t locked_for_us, const char* tag);
    // PR #50: light sleep counter (esp_pm exit callback) and the wake summary.
    static lockpwr::SleepMark SleepNow();
    void FormatLockLines(char* sleep_line, size_t sleep_len, char* fifo_line, size_t fifo_len,
                         int64_t locked_ms, lockpwr::SleepMark now_mark, int64_t* steps_out,
                         uint32_t* drains_out = nullptr, lockpwr::FifoStats* fifo_out = nullptr);
    __attribute__((noinline)) void BuildWakeSummary(std::string& text, const lockpwr::BatteryMark& mark,
                                                    const lockpwr::DrainEstimate& est, int64_t secs, int64_t now);
    bool sleep_counter_ = false;      // the exit callback is registered
    lockpwr::SleepMark sleep_at_lock_;
    static void CaptureTasks(std::vector<lockpwr::TaskRow>& rows, uint32_t& clock_us);
    void BatteryNow(lockpwr::BatteryMark& mark);
    Probes probes_;
    std::atomic<bool> touch_stop_{false};
    bool bl_enable_off_ = false;      // EXIO1 dropped for this lock
    bool bl_enable_pending_ = false;  // drop it on the next Update (after the fade)
    bool i2s_verified_ = false;       // EnsureI2sIdle requested for this lock
    lockpwr::BatteryMark lock_mark_, wake_mark_;
    bool have_lock_mark_ = false;
    int64_t lock_us_ = 0;
    const char* lock_source_ = "?";
    int64_t deep_standby_since_us_ = 0;
    int last_lock_ma_ = 0;
    lockpwr::Drain last_drain_why_ = lockpwr::Drain::kNoDrop;
    int64_t last_lock_s_ = 0;
    bool have_wake_mark_ = false;
    // Task audit: run-time counters at the lock (heap, the main task compares).
    std::mutex audit_mutex_;
    std::vector<lockpwr::TaskRow> audit_start_;
    uint32_t audit_start_clock_ = 0;
    std::vector<lockpwr::TaskRow> awake_audit_;  // AwakeTaskLine baseline (main task)
    uint32_t awake_audit_clock_ = 0;
#if CONFIG_PM_ENABLE
    esp_pm_lock_handle_t awake_lock_ = nullptr;
    esp_pm_lock_handle_t audio_cpu_lock_ = nullptr;
    esp_pm_lock_handle_t audio_nls_lock_ = nullptr;
#endif
};

#endif  // CYBERDECK_POWER_H

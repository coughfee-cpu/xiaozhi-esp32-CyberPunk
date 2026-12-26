// Screen-lock peripheral plan (PR #46), pure C++ (host-tested by
// scripts/tests/test_cyberdeck_assets_power.py).
//
// CyberdeckDisplay::EnterSleep / ExitSleepLocked walk these step lists in
// order, so the order the tests check is the order the firmware runs:
//   lock: backlight duty 0 -> LVGL timers paused -> touch slow (or stopped)
//         -> panel sleep (LCD_SLEEP_ON_LOCK 1 only) -> PM awake lock released
//         -> radios checked (Wi-Fi OFF in [ SET ] = esp_wifi stopped)
//         -> audio: PA mute -> I2S stop -> codec standby (no music / clip /
//            session, LOCK VOICE WAKE off) -> IMU accel-only FIFO
//         -> backlight enable (EXIO1) low once the fade has finished
//   wake: PM awake lock -> backlight enable (EXIO1) high -> panel wake
//         (SLPOUT + settle, toggle only) -> touch fast -> LVGL timers resume
//         -> fresh frame -> DISPON (toggle only) -> backlight fade to the
//         saved level; the ES7210 is checked (chip id read back, re-init on
//         a bad read) before the mic is used again.
// The board has no PA enable pin (AUDIO_CODEC_PA_PIN NC): "PA mute" there is
// the ES8311 DAC mute that esp_codec_dev's close does first.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace lockpwr {

enum class Step : uint8_t {
    kBacklightZero = 0,   // LEDC duty 0 (the 40 % duty floor is only for an unlocked, lit screen)
    kPauseLvgl,           // UI tick, anim timer, refresh timer, port tick esp_timer
    kTouchSlow,           // touch read period LOCK_TOUCH_READ_MS (double-tap unlock)
    kTouchStop,           // touch read paused (deep standby / panel asleep): PWR wakes
    kPanelSleep,          // DISPOFF + SLPIN (LCD_SLEEP_ON_LOCK 1)
    kReleaseAwakeLock,    // deck_awake PM lock (after the 1 s fade)
    kRadioCheck,          // Wi-Fi OFF in [ SET ] -> esp_wifi stopped; no BT controller compiled
    kPaMute,              // speaker mute first (no pop)
    kI2sStop,             // both I2S channels disabled (releases the I2S PM lock)
    kCodecStandby,        // ES8311 + ES7210 closed (esp_codec_dev suspend registers)
    kImuLowPower,         // QMI8658: gyro off, accel 62.5 Hz into the FIFO
    kBacklightEnableOff,  // TCA9554 EXIO1 low: the LED boost driver is off too
    // wake
    kAcquireAwakeLock,
    kBacklightEnableOn,
    kPanelWake,           // SLPOUT, settle kPanelSettleMs (LCD_SLEEP_ON_LOCK 1)
    kTouchFast,           // LVGL_TOUCH_READ_MS again (UI ghost filter on)
    kResumeLvgl,          // timers resume, whole screen invalidated
    kFreshFrame,          // the first new frame reaches panel RAM
    kDisplayOn,           // DISPON after that frame (toggle only)
    kBacklightRestore,    // fade to the saved user brightness
    kCodecCheck,          // ES7210 chip id read back before the mic is used; re-init if bad
    kImuNormal,           // accel + gyro back at the UI rate
    kSteps
};

constexpr int kMaxPlan = 16;
// SLPOUT -> first frame (DCS needs >= 120 ms after SLPOUT before SLPIN, and
// the AXS15231B's charge pump settles in about that time).
constexpr int kPanelSettleMs = 150;

struct Inputs {
    bool lcd_sleep_on_lock = false;  // LCD_SLEEP_ON_LOCK
    bool audio_busy = false;         // music audible, SD clip or voice session
    bool lock_voice_wake = false;    // LOCK VOICE WAKE on: mic + wake word keep running
    bool deep_standby = false;       // touch polling stops (PWR only)
};

struct Plan {
    Step steps[kMaxPlan] = {};
    int count = 0;
    void Add(Step s) {
        if (count < kMaxPlan) steps[count++] = s;
    }
    int IndexOf(Step s) const {
        for (int i = 0; i < count; i++) {
            if (steps[i] == s) return i;
        }
        return -1;
    }
    bool Has(Step s) const { return IndexOf(s) >= 0; }
};

// Touch polling stops when the panel itself sleeps (the same chip runs the
// digitizer) or once the lock is old enough for deep standby.
constexpr bool TouchStops(const Inputs& in) { return in.lcd_sleep_on_lock || in.deep_standby; }

inline Plan PlanLock(const Inputs& in) {
    Plan p;
    p.Add(Step::kBacklightZero);
    p.Add(Step::kPauseLvgl);
    p.Add(TouchStops(in) ? Step::kTouchStop : Step::kTouchSlow);
    if (in.lcd_sleep_on_lock) p.Add(Step::kPanelSleep);
    p.Add(Step::kReleaseAwakeLock);
    p.Add(Step::kRadioCheck);
    if (!in.audio_busy && !in.lock_voice_wake) {
        p.Add(Step::kPaMute);
        p.Add(Step::kI2sStop);
        p.Add(Step::kCodecStandby);
    }
    p.Add(Step::kImuLowPower);
    p.Add(Step::kBacklightEnableOff);
    return p;
}

inline Plan PlanWake(const Inputs& in) {
    Plan p;
    p.Add(Step::kAcquireAwakeLock);
    p.Add(Step::kBacklightEnableOn);
    if (in.lcd_sleep_on_lock) p.Add(Step::kPanelWake);
    p.Add(Step::kTouchFast);
    p.Add(Step::kResumeLvgl);
    p.Add(Step::kFreshFrame);
    if (in.lcd_sleep_on_lock) p.Add(Step::kDisplayOn);
    p.Add(Step::kBacklightRestore);
    p.Add(Step::kCodecCheck);
    p.Add(Step::kImuNormal);
    return p;
}

// Deep standby: after this long locked with no audio, touch polling stops
// (PWR wakes; the double tap works for the first kDeepStandbyAfterS).
// 0 disables it. Board value: LOCK_DEEP_STANDBY_S in config.h.
constexpr bool DeepStandby(int64_t locked_ms, bool audio_busy, int after_s) {
    return after_s > 0 && !audio_busy && locked_ms >= static_cast<int64_t>(after_s) * 1000;
}

// ES7210 read-back after the codec reopens: chip id registers 0x3D / 0x3E
// read 0x72 / 0x10. A failed read or zeros means it lost its configuration
// (or the I2C transaction never finished): re-initialize before the mic is used.
constexpr uint8_t kEs7210IdReg = 0x3D;
constexpr uint8_t kEs7210IdHi = 0x72;
constexpr uint8_t kEs7210IdLo = 0x10;
constexpr bool Es7210Healthy(bool read_ok, uint8_t hi, uint8_t lo) {
    return read_ok && hi == kEs7210IdHi && lo == kEs7210IdLo;
}

// "Battery lock: 3874 mV 61 %" / "Battery wake: 3861 mV 60 % (-13 mV, -1 % in 312 s)".
// The mV delta separates a real drain from curve skew / voltage sag.
inline int FormatBatteryLine(char* out, size_t size, const char* tag, int mv, int pct, bool have_ref, int ref_mv,
                             int ref_pct, int64_t secs) {
    if (!have_ref) {
        return snprintf(out, size, "Battery %s: %d mV %d %%", tag, mv, pct);
    }
    return snprintf(out, size, "Battery %s: %d mV %d %% (%+d mV, %+d %% in %lld s)", tag, mv, pct, mv - ref_mv,
                    pct - ref_pct, static_cast<long long>(secs));
}

// Average current over a lock, from the % drop of a 1000 mAh cell (rough: the
// percent curve is not linear). 0 when not measurable.
constexpr int EstimateMilliAmps(int pct_drop, int64_t secs, int capacity_mah = 1000) {
    return secs > 0 && pct_drop > 0 ? static_cast<int>(static_cast<int64_t>(pct_drop) * capacity_mah * 36 / secs) : 0;
}

constexpr const char* StepName(Step s) {
    switch (s) {
        case Step::kBacklightZero: return "backlight 0";
        case Step::kPauseLvgl: return "lvgl paused";
        case Step::kTouchSlow: return "touch slow";
        case Step::kTouchStop: return "touch stopped";
        case Step::kPanelSleep: return "panel sleep";
        case Step::kReleaseAwakeLock: return "awake lock released";
        case Step::kRadioCheck: return "radios checked";
        case Step::kPaMute: return "pa mute";
        case Step::kI2sStop: return "i2s stop";
        case Step::kCodecStandby: return "codec standby";
        case Step::kImuLowPower: return "imu low power";
        case Step::kBacklightEnableOff: return "bl enable off";
        case Step::kAcquireAwakeLock: return "awake lock";
        case Step::kBacklightEnableOn: return "bl enable on";
        case Step::kPanelWake: return "panel wake";
        case Step::kTouchFast: return "touch fast";
        case Step::kResumeLvgl: return "lvgl resumed";
        case Step::kFreshFrame: return "fresh frame";
        case Step::kDisplayOn: return "display on";
        case Step::kBacklightRestore: return "backlight restore";
        case Step::kCodecCheck: return "codec check";
        case Step::kImuNormal: return "imu normal";
        default: return "?";
    }
}

}  // namespace lockpwr

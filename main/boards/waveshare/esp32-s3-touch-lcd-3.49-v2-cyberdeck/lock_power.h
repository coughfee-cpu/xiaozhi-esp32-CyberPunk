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
#include <cstdlib>
#include <cstring>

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
    kI2sVerify,           // both I2S channels confirmed disabled (forced if esp_codec_dev left one on)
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
    kI2sReopen,           // esp_codec_dev reopens the codec and re-enables its I2S channel(s)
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
        p.Add(Step::kI2sVerify);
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
    p.Add(Step::kI2sReopen);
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
        case Step::kI2sVerify: return "i2s verified off";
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
        case Step::kI2sReopen: return "i2s reopen";
        case Step::kCodecCheck: return "codec check";
        case Step::kImuNormal: return "imu normal";
        default: return "?";
    }
}

// ===================================================================== PR #47
// I2S channel model (esp_codec_dev 1.6 on one full-duplex port, ESP32-S3).
// BoxAudioCodec enables TX + RX itself when it creates them, outside
// esp_codec_dev's bookkeeping, and opening the input reconfigures (and so
// re-enables) TX as the clock master even while the output is closed. Closing
// a device only disables what esp_codec_dev thinks it enabled, and closing a
// device that was never opened is a no-op, so a channel could stay enabled
// with both codec devices closed: each enabled channel holds one
// "i2s_driver" APB_FREQ_MAX PM lock (PR #46 device log: two, Active = 1).
// CyberdeckAudioCodec forces both channels off once both devices are closed.
struct I2sChannels {
    bool in_open = false, out_open = false;
    bool rx_on = false, tx_on = false;
    bool rx_pending = false, tx_pending = false;  // esp_codec_dev's deferred disables

    // CreateDuplexChannels(): both enabled, neither device open.
    void Create() { rx_on = tx_on = true; }
    void Open(bool out) {
        if (out) {
            out_open = true;
            tx_on = true;
            tx_pending = false;
        } else {
            in_open = true;
            rx_on = true;
            tx_on = true;  // RX clock change on a duplex port reconfigures TX too
            rx_pending = false;
        }
    }
    void Close(bool out) {
        if (out) {
            if (!out_open) return;  // never opened: esp_codec_dev_close returns early
            out_open = false;
            if (in_open) {
                tx_pending = true;  // TX keeps clocking the running RX
            } else {
                tx_on = false;
                if (rx_pending) rx_on = rx_pending = false;
            }
        } else {
            if (!in_open) return;
            in_open = false;
            if (out_open) {
                rx_pending = true;  // S3: RX off would stall TX
            } else {
                rx_on = false;
                if (tx_pending) tx_on = tx_pending = false;
            }
        }
    }
    int pm_locks() const { return (rx_on ? 1 : 0) + (tx_on ? 1 : 0); }
    bool NeedsForceOff() const { return !in_open && !out_open && pm_locks() > 0; }
    // RX first (TX is the clock master). Returns how many locks it released.
    int ForceOff() {
        if (in_open || out_open) return 0;
        const int n = pm_locks();
        rx_on = tx_on = rx_pending = tx_pending = false;
        return n;
    }
};

// Locked task audit: FreeRTOS run-time counters at lock vs at a dump.
struct TaskRow {
    uint32_t id = 0;      // stable per task (xTaskNumber)
    uint32_t run = 0;     // ulRunTimeCounter (esp_timer us, wraps after ~71 min)
    int8_t core = -1;     // pinned core, -1 = no affinity
    uint8_t prio = 0;     // current priority (PR #49 awake audit)
    char state = '?';     // R ready, B blocked, S suspended, X running, D deleted
    char name[16] = {};
};
struct TaskDelta {
    const TaskRow* row = nullptr;
    uint32_t run = 0;       // us of CPU since the lock
    int per_mille = 0;      // of one core's time over the window
};
// Rank tasks by CPU used between two samples (a task created since counts from 0).
inline int RankTaskDeltas(const TaskRow* before, int nb, const TaskRow* after, int na, uint32_t elapsed_us,
                          TaskDelta* out, int max) {
    int n = 0;
    for (int i = 0; i < na && elapsed_us > 0; i++) {
        uint32_t base = 0;
        for (int j = 0; j < nb; j++) {
            if (before[j].id == after[i].id) {
                base = before[j].run;
                break;
            }
        }
        TaskDelta d;
        d.row = &after[i];
        d.run = after[i].run - base;  // unsigned: wrap-safe within one wrap
        d.per_mille = static_cast<int>(static_cast<uint64_t>(d.run) * 1000 / elapsed_us);
        // insertion sort, largest first, keep `max`
        int pos = n < max ? n : max;
        while (pos > 0 && out[pos - 1].run < d.run) {
            if (pos < max) out[pos] = out[pos - 1];
            pos--;
        }
        if (pos < max) {
            out[pos] = d;
            if (n < max) n++;
        }
    }
    return n;
}
// Busy share of core `core` = 1000 - its idle task's share ("IDLE0" / "IDLE1").
inline int CoreBusyPerMille(const TaskDelta* d, int n, int core) {
    char idle[8];
    snprintf(idle, sizeof(idle), "IDLE%d", core);
    for (int i = 0; i < n; i++) {
        if (d[i].row != nullptr && strcmp(d[i].row->name, idle) == 0) {
            const int busy = 1000 - d[i].per_mille;
            return busy < 0 ? 0 : busy;
        }
    }
    return -1;  // idle task not in the ranked list (it would be, unless max was tiny)
}

// Deep-standby wake snapshot: what the locked state really was, captured
// BEFORE the wake path restores the backlight enable and the touch poll (the
// PR #46 "Power wake" line was logged after both, so it always read
// "enable high, touch 100 Hz").
struct WakeSnapshot {
    int64_t lock_start_ms = 0;
    int64_t wake_ms = 0;
    const char* lock_source = "?";   // EnterSleep reason: "pwr" or "auto"
    const char* wake_source = "?";
    bool deep_standby = false;
    int64_t deep_standby_entered_ms = 0;  // 0 = never entered
    int touch_poll_hz = 0;                // 0 = stopped
    bool bl_enable_low = false;
    uint32_t bl_duty = 0;
};
constexpr int TouchPollHz(bool awake, bool stopped, int locked_period_ms, int awake_period_ms) {
    return stopped ? 0 : (awake ? (awake_period_ms > 0 ? 1000 / awake_period_ms : 0)
                                : (locked_period_ms > 0 ? 1000 / locked_period_ms : 0));
}
inline int FormatWakeSnapshot(char* out, size_t size, const WakeSnapshot& w) {
    return snprintf(out, size,
                    "Wake snapshot (before restore): locked %lld ms (lock_start_ms %lld by %s, wake_ms %lld by %s), "
                    "deep_standby=%d entered_ms %lld, touch_poll_hz %d, bl duty %u enable %s",
                    static_cast<long long>(w.wake_ms - w.lock_start_ms), static_cast<long long>(w.lock_start_ms),
                    w.lock_source, static_cast<long long>(w.wake_ms), w.wake_source, w.deep_standby ? 1 : 0,
                    static_cast<long long>(w.deep_standby_entered_ms), w.touch_poll_hz,
                    static_cast<unsigned>(w.bl_duty), w.bl_enable_low ? "low" : "high");
}

// Battery over a lock. `mv` = the EMA-filtered reading, `raw_mv` = the last
// unsmoothed burst, `pct` = the shown (slew-limited) %, `curve_pct` = the Li-Po
// curve at `mv` (what the shown % walks toward at 1 % per 5 s poll, never
// down while on USB).
// PR #51: where "on USB" comes from. The board has no VBUS pin: kHost = the
// USB Serial/JTAG sees a PC host's 1 ms frames (usb_serial_jtag_is_connected);
// kVoltage = the old voltage-rise guess (a wall charger sends no frames).
enum class UsbSource : uint8_t { kNone, kHost, kVoltage };
constexpr UsbSource UsbSourceOf(bool host, bool voltage_guess) {
    return host ? UsbSource::kHost : voltage_guess ? UsbSource::kVoltage : UsbSource::kNone;
}
constexpr const char* UsbText(UsbSource s) {
    return s == UsbSource::kHost ? "yes (host)" : s == UsbSource::kVoltage ? "yes (voltage)" : "no";
}
struct BatteryMark {
    int mv = 0, raw_mv = 0, pct = -1, curve_pct = -1;
    bool charging = false;  // usb != kNone
    UsbSource usb = UsbSource::kNone;
};
// A mark built without a source (charging set alone) reads as the voltage guess.
constexpr const char* UsbTextOf(const BatteryMark& m) {
    return m.usb != UsbSource::kNone ? UsbText(m.usb) : m.charging ? UsbText(UsbSource::kVoltage) : "no";
}
enum class Drain : uint8_t { kOk, kTooShort, kCharging, kRising, kDisagree, kNoDrop };
struct DrainEstimate {
    Drain why = Drain::kNoDrop;
    int ma = 0;
};
constexpr int64_t kMinEstimateSecs = 15 * 60;  // shorter locks: sag / EMA lag swamp the signal
constexpr int kRisingRawMv = 20;              // raw mV up this much over a lock = USB-C fed it
constexpr int kDisagreePct = 3;               // shown % vs curve % deltas further apart than this
inline DrainEstimate EstimateDrain(const BatteryMark& lock, const BatteryMark& wake, int64_t secs,
                                   int capacity_mah = 1000) {
    DrainEstimate e;
    if (lock.charging || wake.charging) {
        e.why = Drain::kCharging;
    } else if (wake.raw_mv - lock.raw_mv >= kRisingRawMv) {
        e.why = Drain::kRising;
    } else if (secs < kMinEstimateSecs) {
        e.why = Drain::kTooShort;
    } else if (std::abs((lock.pct - wake.pct) - (lock.curve_pct - wake.curve_pct)) > kDisagreePct) {
        e.why = Drain::kDisagree;
    } else if (lock.curve_pct - wake.curve_pct <= 0) {
        e.why = Drain::kNoDrop;
    } else {
        e.why = Drain::kOk;
        e.ma = EstimateMilliAmps(lock.curve_pct - wake.curve_pct, secs, capacity_mah);
    }
    return e;
}
constexpr const char* DrainWhy(Drain d) {
    switch (d) {
        case Drain::kOk: return "ok";
        case Drain::kTooShort: return "lock < 15 min";
        case Drain::kCharging: return "USB-C / charging detected";
        case Drain::kRising: return "voltage rose over the lock (USB-C?)";
        case Drain::kDisagree: return "mV and % deltas disagree";
        case Drain::kNoDrop: return "no measurable drop";
        default: return "?";
    }
}
// "Battery wake: 3913 mV (raw 3921) 60 % [curve 67 %] usb no | lock 3916 mV (raw 3918) 68 % at 4934 s |
//  -3 mV (raw +3), -8 % shown, +0 % curve in 982 s"
inline int FormatBatteryWake(char* out, size_t size, const BatteryMark& lock, const BatteryMark& wake,
                             int64_t lock_start_s, int64_t secs) {
    return snprintf(out, size,
                    "Battery wake: %d mV (raw %d) %d %% [curve %d %%] usb %s | lock %d mV (raw %d) %d %% at %lld s | "
                    "%+d mV (raw %+d), %+d %% shown, %+d %% curve in %lld s",
                    wake.mv, wake.raw_mv, wake.pct, wake.curve_pct,
                    UsbTextOf(wake.charging || wake.usb != UsbSource::kNone ? wake : lock),
                    lock.mv, lock.raw_mv, lock.pct, static_cast<long long>(lock_start_s), wake.mv - lock.mv,
                    wake.raw_mv - lock.raw_mv, wake.pct - lock.pct, wake.curve_pct - lock.curve_pct,
                    static_cast<long long>(secs));
}

// Locked IMU: accel-only 31.25 Hz (QMI8658 aODR 0b1000) into the 128-sample
// FIFO (4.1 s deep), drained every 3 s by a 1 Hz loop (PR #46: 62.5 Hz, 1 s
// drains, 2 Hz loop). The locked StepDetector uses a time-equivalent low-pass
// (alpha 0.65 per 32 ms sample vs 0.5 per 16 ms) so it counts what 62.5 Hz did.
constexpr int kLockImuSampleMs = 32;
constexpr int kLockFifoSamples = 128;  // QMI8658 FIFO depth (Qmi8658::kFifoSamples)
constexpr int kLockFifoDrainMs = 3000;
constexpr int kLockLoopMs = 1000;
constexpr float kLockStepAlpha = 0.65f;
// The worst gap between drains (drain interval + one loop period of jitter)
// must fit in the FIFO, or samples (and steps) are lost.
constexpr bool FifoDrainSafe(int sample_ms, int fifo_samples, int drain_ms, int loop_ms) {
    return sample_ms > 0 && (drain_ms + loop_ms) < sample_ms * fifo_samples;
}

// PR #53: the PR #51 battery locks drained every ~3.33 s, not 3.0 s: the loop
// was `work + vTaskDelay(1000)`, so each 1 Hz pass took ~1.11 s and three passes
// crept towards the FIFO's 4.1 s. It now runs on a fixed 1000 ms period
// (xTaskDelayUntil from `last_wake`, ticks). A pass that ends a whole period or
// more past its deadline (last_wake + period) re-bases the period at `now`
// instead of running back-to-back catch-up passes, which would also keep the
// chip out of light sleep. Unsigned tick math (wrap-safe).
constexpr bool LockLoopLate(uint32_t last_wake, uint32_t now, uint32_t period) {
    return static_cast<uint32_t>(now - last_wake) >= 2u * period;
}

// ------------------------------------------------------------ PR #50 sleep
// Light sleep counter, fed by an esp_pm light-sleep EXIT callback
// (CONFIG_PM_LIGHT_SLEEP_CALLBACKS). The callback runs in the IDLE task with
// the scheduler stopped: it only adds to these words (no allocation, no lock,
// no logging). Readers take deltas; uint32 ms wrap after 49 days, and unsigned
// subtraction stays right across one wrap.
// PR #51: `attempts` counts every exit call. IDF calls the exit callback with 0
// when it skipped the sleep (planned sleep under the 30 ms idle threshold, or
// rejected), so "attempts 0" = FreeRTOS never idled 30 ms (a frequent waker),
// "attempts > 0, slept 0" = always too short or rejected.
struct SleepAccum {
    volatile uint32_t attempts = 0;
    volatile uint32_t entries = 0;
    volatile uint32_t ms = 0;
    volatile uint32_t rem_us = 0;
    __attribute__((always_inline)) inline void Add(int64_t slept_us) {
        attempts = attempts + 1;
        if (slept_us <= 0) return;
        // 32-bit math only (hardware divide; no libgcc call from an IRAM
        // callback). One light sleep never lasts 71 minutes; clamp anyway.
        const uint32_t t = slept_us > 0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<uint32_t>(slept_us);
        uint32_t us = rem_us + t % 1000u;
        uint32_t add_ms = t / 1000u;
        if (us >= 1000) {
            us -= 1000;
            add_ms++;
        }
        rem_us = us;
        ms = ms + add_ms;
        entries = entries + 1;
    }
};
struct SleepMark {
    uint32_t attempts = 0;
    uint32_t entries = 0;
    uint32_t ms = 0;
};
// Share of wall time spent in light sleep, 0..1000 (per mille).
inline int SleepPermille(uint32_t sleep_ms, int64_t wall_ms) {
    if (wall_ms <= 0) return 0;
    int64_t p = static_cast<int64_t>(sleep_ms) * 1000 / wall_ms;
    return p > 1000 ? 1000 : static_cast<int>(p);
}
// "light sleep 97.4 % (attempts 12100, slept 12034, 2h44m59s of 2h45m10s)"
inline int FormatDuration(char* out, size_t len, int64_t secs) {
    if (secs < 0) secs = 0;
    const long long h = secs / 3600, m = (secs / 60) % 60, s = secs % 60;
    if (h > 0) return snprintf(out, len, "%lldh%02lldm%02llds", h, m, s);
    if (m > 0) return snprintf(out, len, "%lldm%02llds", m, s);
    return snprintf(out, len, "%llds", s);
}
inline void FormatSleep(char* out, size_t len, const SleepMark& from, const SleepMark& to, int64_t wall_ms) {
    const uint32_t ms = to.ms - from.ms;
    const uint32_t n = to.entries - from.entries;
    const uint32_t tries = to.attempts - from.attempts;
    const int pm = SleepPermille(ms, wall_ms);
    char slept[24], wall[24];
    FormatDuration(slept, sizeof(slept), ms / 1000);
    FormatDuration(wall, sizeof(wall), wall_ms / 1000);
    snprintf(out, len, "light sleep %d.%d %% (attempts %u, slept %u, %s of %s)", pm / 10, pm % 10,
             static_cast<unsigned>(tries), static_cast<unsigned>(n), slept, wall);
}

// ------------------------------------------------------- PR #50 FIFO stats
// Locked step drains: every LOCK_FIFO_DRAIN_MS the behavior loop reads the
// QMI8658 FIFO. During light sleep a late wake-up would let the 128-sample FIFO
// (4.1 s at 31.25 Hz) overflow and lose steps; these counters show it.
struct FifoStats {
    uint32_t drains = 0;
    uint32_t samples = 0;
    uint32_t max_batch = 0;
    uint32_t full = 0;        // a drain found the FIFO full (samples may be lost)
    uint32_t late = 0;        // the gap since the last drain exceeded the FIFO depth
    uint32_t max_gap_ms = 0;
    void OnDrain(int n, uint32_t gap_ms, int capacity, int sample_ms) {
        drains++;
        if (n > 0) samples += static_cast<uint32_t>(n);
        if (n > 0 && static_cast<uint32_t>(n) > max_batch) max_batch = static_cast<uint32_t>(n);
        if (n >= capacity) full++;
        if (gap_ms > max_gap_ms) max_gap_ms = gap_ms;
        if (sample_ms > 0 && gap_ms >= static_cast<uint32_t>(capacity * sample_ms)) late++;
    }
    // Drains expected for `locked_ms` at `drain_ms` (the loop is 1 Hz, so a
    // drain lands within one loop period of being due).
    static uint32_t Expected(int64_t locked_ms, int drain_ms) {
        return drain_ms > 0 && locked_ms > 0 ? static_cast<uint32_t>(locked_ms / drain_ms) : 0;
    }
};
inline void FormatFifo(char* out, size_t len, const FifoStats& f, int64_t locked_ms, int drain_ms, int capacity,
                       int64_t steps) {
    snprintf(out, len,
             "steps +%lld, fifo drains %u (expected ~%u), samples %u, max batch %u/%d, max gap %u ms, full %u, "
             "late %u",
             static_cast<long long>(steps), static_cast<unsigned>(f.drains),
             static_cast<unsigned>(FifoStats::Expected(locked_ms, drain_ms)), static_cast<unsigned>(f.samples),
             static_cast<unsigned>(f.max_batch), capacity, static_cast<unsigned>(f.max_gap_ms),
             static_cast<unsigned>(f.full), static_cast<unsigned>(f.late));
}

// ------------------------------------------------------ PR #50 lock summary
// The last lock, kept in RTC no-init RAM (survives esp_restart, not a power
// cut) so an overnight run on battery reports itself on wake and in
// self.cyberdeck.get_status.power.last_lock, with no USB log.
constexpr uint32_t kLockSummaryMagic = 0x4C4B3533;  // "LK53" (PR #53, 40 bytes; was "LK50", 28)
constexpr int64_t kLockNoticeMinSecs = 10 * 60;     // shorter locks: no wake notice
// PR #51: every wake logs "Wake banner: shown" or "Wake banner: skipped (<why>)".
// nullptr = show it.
constexpr const char* WakeBannerSkip(bool had_lock, int64_t locked_s) {
    return !had_lock ? "no lock mark" : locked_s < kLockNoticeMinSecs ? "lock under 10 min" : nullptr;
}
// PR #53: 40 bytes (was 28). RTC RAM only, never NVS / SD: the magic changed
// ("LK53"), so a summary written by an older build is dropped once.
struct LockSummary {
    uint32_t magic = 0;
    uint32_t locked_s = 0;
    int32_t dmv = 0;               // raw mV change (wake - lock): one unsmoothed burst each
    int16_t dpct = 0;              // curve % change, from the smoothed (EMA) mV
    int16_t ma = -1;               // >= 0 estimate; < 0 = PackMa reason code (-1 unknown)
    int16_t sleep_permille = -1;   // -1 = no light-sleep counter
    uint16_t drains = 0;           // PR #51: step FIFO drains
    uint32_t steps = 0;            // steps counted while locked
    int16_t ema_dmv = 0;           // PR #53: smoothed mV change, the one dpct comes from
    uint8_t usb = 0;               // PR #53: kUsbAtLock | kUsbAtWake
    uint8_t reserved = 0;
    uint16_t fifo_full = 0;        // PR #53: drains that found the FIFO full
    uint16_t fifo_late = 0;        // PR #53: drains later than the FIFO depth
    uint16_t max_gap_ms = 0;       // PR #53: longest gap between two drains
    uint16_t reserved2 = 0;
    uint32_t check = 0;
};
static_assert(sizeof(LockSummary) == 40, "RTC summary: 40 bytes, whole words");
constexpr uint8_t kUsbAtLock = 1u << 0;
constexpr uint8_t kUsbAtWake = 1u << 1;
constexpr bool MarkOnUsb(const BatteryMark& m) { return m.charging || m.usb != UsbSource::kNone; }
constexpr uint8_t UsbFlags(const BatteryMark& lock, const BatteryMark& wake) {
    return static_cast<uint8_t>((MarkOnUsb(lock) ? kUsbAtLock : 0) | (MarkOnUsb(wake) ? kUsbAtWake : 0));
}
constexpr int16_t Clamp16(int64_t v) {
    return static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}
constexpr uint16_t ClampU16(int64_t v) { return static_cast<uint16_t>(v > 0xFFFF ? 0xFFFF : v < 0 ? 0 : v); }
// PR #53: "estimated_ma": -1 was read as "minus 1 mA". The summary keeps the
// reason as a negative code; JSON shows null + estimated_ma_reason.
constexpr int16_t PackMa(const DrainEstimate& e) {
    return e.why == Drain::kOk ? Clamp16(e.ma < 0 ? 0 : e.ma) : static_cast<int16_t>(-1 - static_cast<int>(e.why));
}
constexpr const char* MaReason(int16_t ma) {
    if (ma >= 0) return "ok";
    switch (-1 - ma) {
        case static_cast<int>(Drain::kTooShort): return "too_short";
        case static_cast<int>(Drain::kCharging): return "usb";
        case static_cast<int>(Drain::kRising): return "rising";
        case static_cast<int>(Drain::kDisagree): return "disagree";
        case static_cast<int>(Drain::kNoDrop): return "no_drop";
        default: return "unknown";
    }
}
constexpr const char* SleepReason(int16_t permille) { return permille >= 0 ? "ok" : "no_counter"; }
inline uint32_t LockSummaryCheck(const LockSummary& s) {
    uint32_t h = 2166136261u;
    auto mix = [&h](uint32_t v) {
        for (int i = 0; i < 4; i++) {
            h ^= (v >> (8 * i)) & 0xFF;
            h *= 16777619u;
        }
    };
    mix(s.magic);
    mix(s.locked_s);
    mix(static_cast<uint32_t>(s.dmv));
    mix(static_cast<uint16_t>(s.dpct) | (static_cast<uint32_t>(static_cast<uint16_t>(s.ma)) << 16));
    mix(static_cast<uint16_t>(s.sleep_permille) | (static_cast<uint32_t>(s.drains) << 16));
    mix(s.steps);
    mix(static_cast<uint16_t>(s.ema_dmv) | (static_cast<uint32_t>(s.usb) << 16) |
        (static_cast<uint32_t>(s.reserved) << 24));
    mix(s.fifo_full | (static_cast<uint32_t>(s.fifo_late) << 16));
    mix(s.max_gap_ms | (static_cast<uint32_t>(s.reserved2) << 16));
    return h;
}
inline void SealLockSummary(LockSummary& s) {
    s.magic = kLockSummaryMagic;
    s.check = LockSummaryCheck(s);
}
inline bool LockSummaryValid(const LockSummary& s) {
    return s.magic == kLockSummaryMagic && s.check == LockSummaryCheck(s);
}
// Wake notice: "Locked 2h45m: -9% (-120 mV), ~33 mA, sleep 97.4%, +412 steps".
inline void FormatLockNotice(char* out, size_t len, const LockSummary& s) {
    const long long h = s.locked_s / 3600, m = (s.locked_s / 60) % 60;
    char dur[16];
    if (h > 0) snprintf(dur, sizeof(dur), "%lldh%02lldm", h, m);
    else snprintf(dur, sizeof(dur), "%lldm", m);
    char ma[16] = "";
    if (s.ma >= 0) snprintf(ma, sizeof(ma), ", ~%d mA", s.ma);
    char sl[24] = "";
    if (s.sleep_permille >= 0) snprintf(sl, sizeof(sl), ", sleep %d.%d%%", s.sleep_permille / 10, s.sleep_permille % 10);
    snprintf(out, len, "Locked %s: %+d%% (%+d mV)%s%s, +%u steps", dur, s.dpct, static_cast<int>(s.dmv), ma, sl,
             static_cast<unsigned>(s.steps));
}

}  // namespace lockpwr

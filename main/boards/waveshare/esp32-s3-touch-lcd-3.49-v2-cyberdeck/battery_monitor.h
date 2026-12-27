#ifndef CYBERDECK_BATTERY_MONITOR_H
#define CYBERDECK_BATTERY_MONITOR_H

#include <atomic>
#include <cstdint>
#include <functional>

#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_oneshot.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Li-Po monitor on GPIO4 (ADC1_CH3).
// - adc_oneshot + adc_cali (curve fitting) for calibrated millivolts, x3 divider
//   (same as Waveshare's V2 ADC demo)
// - each poll reads a burst of samples and drops the highest/lowest quarter,
//   then an exponential moving average rides out speaker / Wi-Fi voltage sag
// - resting-voltage Li-Po curve: 4.20 V 100 %, 4.06 V 90 %, 3.95 V 75 %,
//   3.82 V 50 %, 3.70 V 25 %, 3.55 V 10 %, 3.25 V 0 %
// - the shown percentage moves at most 1 % per poll, never rises while
//   discharging (unless the cell clearly recovered) and rises slowly while
//   charging, so it neither drops in jumps nor leaps up on USB-C
// - charging is inferred: the board has no VBUS or charger status line, so a
//   sustained voltage rise (or a reading above a full cell) means "on USB-C".
//   PR #51: a PC host is detected for real from the USB Serial/JTAG frames
//   (usb_serial_jtag_is_connected); the voltage guess stays for wall chargers.
class BatteryMonitor {
public:
    struct Reading {
        int percent = -1;  // -1 until the first sample
        int millivolts = 0;      // EMA-filtered (what the % follows)
        int raw_millivolts = 0;  // last burst, unsmoothed (PR #47 lock / wake telemetry)
        bool charging = false;   // on USB: host frames or the voltage guess
        bool usb_host = false;   // PR #51: a PC host's USB frames seen
    };

    BatteryMonitor();
    ~BatteryMonitor();

    void Start();  // idempotent; starts the polling task
    bool ok() const { return adc_ != nullptr; }
    Reading Get() const;

private:
    adc_oneshot_unit_handle_t adc_ = nullptr;
    adc_cali_handle_t cali_ = nullptr;
    TaskHandle_t task_ = nullptr;

    float ema_mv_ = 0.0f;  // filtered battery millivolts (0 until the first poll)
    int shown_percent_ = -1;
    int64_t last_charge_step_us_ = 0;

    // Trend history (one entry per poll) for the charging heuristic.
    static constexpr int kTrendLen = 12;  // 12 x 5 s = 60 s window
    int trend_[kTrendLen] = {};
    int trend_count_ = 0;
    int trend_index_ = 0;

    std::atomic<int> percent_{-1};
    std::atomic<int> millivolts_{0};
    std::atomic<int> raw_millivolts_{0};
    std::atomic<bool> charging_{false};
    std::atomic<bool> usb_host_{false};
    bool voltage_charging_ = false;  // the voltage-rise latch alone (no host frames)

    int ReadRawMillivolts();
    int ReadBurstMillivolts();  // trimmed mean of a burst, pin millivolts
    void Poll();

public:
    // Resting cell voltage -> 0..100 % (piecewise-linear Li-Po curve).
    static int MillivoltsToPercent(int mv);
    // Next shown percentage: at most 1 % per step; while discharging it only
    // falls (or rises once the target is 3+ % higher); while charging it rises
    // at most 1 % per `charge_step_allowed` and does not fall.
    static int StepShownPercent(int shown, int target, bool charging, bool charge_step_allowed);
};

#endif  // CYBERDECK_BATTERY_MONITOR_H

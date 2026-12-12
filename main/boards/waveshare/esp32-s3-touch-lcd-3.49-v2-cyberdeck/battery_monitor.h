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
// - adc_oneshot + adc_cali (curve fitting) for calibrated millivolts
// - 16-sample moving average to remove jitter
// - divider multiplier -> battery millivolts -> 3.30 V (0%) .. 4.20 V (100%) curve
// - charging is inferred: the board has no charger status line, so a sustained
//   voltage rise (or a reading above a full cell) is treated as "on USB-C".
class BatteryMonitor {
public:
    struct Reading {
        int percent = -1;  // -1 until the first sample
        int millivolts = 0;
        bool charging = false;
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

    int samples_[16] = {};
    int sample_count_ = 0;
    int sample_index_ = 0;
    int sample_sum_ = 0;

    // Trend history (one entry per poll) for the charging heuristic.
    static constexpr int kTrendLen = 12;  // 12 x 5 s = 60 s window
    int trend_[kTrendLen] = {};
    int trend_count_ = 0;
    int trend_index_ = 0;

    std::atomic<int> percent_{-1};
    std::atomic<int> millivolts_{0};
    std::atomic<bool> charging_{false};

    int ReadRawMillivolts();
    void Poll();
    static int MillivoltsToPercent(int mv);
};

#endif  // CYBERDECK_BATTERY_MONITOR_H

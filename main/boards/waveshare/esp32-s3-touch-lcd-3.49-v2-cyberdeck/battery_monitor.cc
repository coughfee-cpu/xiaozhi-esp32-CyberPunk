#include "battery_monitor.h"

#include <algorithm>

#include <esp_log.h>

#include "config.h"

#define TAG "BatteryMonitor"

static_assert(BATTERY_SAMPLE_COUNT == 16, "samples_ buffer is sized for 16 samples");

BatteryMonitor::BatteryMonitor() {
    adc_oneshot_unit_init_cfg_t unit_cfg = {};
    unit_cfg.unit_id = BATTERY_ADC_UNIT;
    unit_cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
    // Failures are logged, never fatal: a missing battery reading must not
    // stop the deck from booting.
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &adc_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC unit init failed: %s", esp_err_to_name(err));
        adc_ = nullptr;
        return;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    err = adc_oneshot_config_channel(adc_, BATTERY_ADC_CHANNEL, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ADC channel config failed: %s", esp_err_to_name(err));
        adc_oneshot_del_unit(adc_);
        adc_ = nullptr;
        return;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {};
    cali_cfg.unit_id = BATTERY_ADC_UNIT;
    cali_cfg.chan = BATTERY_ADC_CHANNEL;
    cali_cfg.atten = ADC_ATTEN_DB_12;
    cali_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali_) != ESP_OK) {
        ESP_LOGW(TAG, "ADC calibration unavailable, using raw scaling");
        cali_ = nullptr;
    }
#endif
}

BatteryMonitor::~BatteryMonitor() {
    if (task_ != nullptr) {
        vTaskDelete(task_);
    }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (cali_ != nullptr) {
        adc_cali_delete_scheme_curve_fitting(cali_);
    }
#endif
    if (adc_ != nullptr) {
        adc_oneshot_del_unit(adc_);
    }
}

void BatteryMonitor::Start() {
    if (adc_ == nullptr || task_ != nullptr) {
        return;
    }
    // Prime the moving average so the status bar shows a value immediately.
    for (int i = 0; i < BATTERY_SAMPLE_COUNT; i++) {
        Poll();
    }
    // Own task (not the shared esp_timer task, whose stack is small).
    BaseType_t ok = xTaskCreate(
        [](void* arg) {
            auto self = static_cast<BatteryMonitor*>(arg);
            while (true) {
                vTaskDelay(pdMS_TO_TICKS(BATTERY_POLL_MS));
                self->Poll();
            }
        },
        "battery_poll", BATTERY_TASK_STACK, this, 1, &task_);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to start battery task");
        task_ = nullptr;
    }
}

BatteryMonitor::Reading BatteryMonitor::Get() const {
    Reading r;
    r.percent = percent_.load();
    r.millivolts = millivolts_.load();
    r.charging = charging_.load();
    return r;
}

int BatteryMonitor::ReadRawMillivolts() {
    if (adc_ == nullptr) {
        return -1;
    }
    int raw = 0;
    if (adc_oneshot_read(adc_, BATTERY_ADC_CHANNEL, &raw) != ESP_OK) {
        return -1;
    }
    int mv = 0;
    if (cali_ != nullptr && adc_cali_raw_to_voltage(cali_, raw, &mv) == ESP_OK) {
        return mv;
    }
    // 12 dB attenuation spans roughly 0..3100 mV over 12 bits.
    return raw * 3100 / 4095;
}

void BatteryMonitor::Poll() {
    int pin_mv = ReadRawMillivolts();
    if (pin_mv < 0) {
        return;
    }
    int battery_mv = static_cast<int>(pin_mv * BATTERY_DIVIDER_RATIO);

    // 16-sample moving average
    if (sample_count_ < BATTERY_SAMPLE_COUNT) {
        sample_count_++;
    } else {
        sample_sum_ -= samples_[sample_index_];
    }
    samples_[sample_index_] = battery_mv;
    sample_sum_ += battery_mv;
    sample_index_ = (sample_index_ + 1) % BATTERY_SAMPLE_COUNT;
    int avg_mv = sample_sum_ / sample_count_;

    // Charging heuristic: compare against the average ~60 s ago.
    int oldest = trend_count_ < kTrendLen ? trend_[0] : trend_[trend_index_];
    if (trend_count_ < kTrendLen) {
        trend_[trend_count_++] = avg_mv;
    } else {
        trend_[trend_index_] = avg_mv;
        trend_index_ = (trend_index_ + 1) % kTrendLen;
    }
    bool charging = charging_.load();
    int delta = trend_count_ >= 2 ? avg_mv - oldest : 0;
    if (avg_mv >= BATTERY_FULL_MV + 30) {
        charging = true;  // above a full cell: USB-C is feeding the charger
    } else if (delta >= 12) {
        charging = true;
    } else if (delta <= -6) {
        charging = false;
    }

    millivolts_ = avg_mv;
    percent_ = MillivoltsToPercent(avg_mv);
    charging_ = charging;
}

int BatteryMonitor::MillivoltsToPercent(int mv) {
    // Typical single-cell Li-Po discharge curve between 3.30 V and 4.20 V.
    static const struct {
        int mv;
        int pct;
    } kCurve[] = {
        {BATTERY_EMPTY_MV, 0}, {3500, 8},  {3600, 15}, {3700, 35}, {3750, 45},
        {3800, 55},            {3850, 63}, {3900, 72}, {4000, 85}, {4100, 94},
        {BATTERY_FULL_MV, 100},
    };
    constexpr int n = sizeof(kCurve) / sizeof(kCurve[0]);
    if (mv <= kCurve[0].mv) {
        return 0;
    }
    if (mv >= kCurve[n - 1].mv) {
        return 100;
    }
    for (int i = 1; i < n; i++) {
        if (mv <= kCurve[i].mv) {
            int span_mv = kCurve[i].mv - kCurve[i - 1].mv;
            int span_pct = kCurve[i].pct - kCurve[i - 1].pct;
            return kCurve[i - 1].pct + (mv - kCurve[i - 1].mv) * span_pct / span_mv;
        }
    }
    return 100;
}

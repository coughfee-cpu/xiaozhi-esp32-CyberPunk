#include "battery_monitor.h"

#include <algorithm>

#include <esp_timer.h>

#include <esp_log.h>

#include "config.h"

#include <sdkconfig.h>
#if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#include <driver/usb_serial_jtag.h>
#define CYBERDECK_USJ_HOST 1
#else
#define CYBERDECK_USJ_HOST 0
#endif

#define TAG "BatteryMonitor"

static_assert(BATTERY_BURST_SAMPLES >= 8 && BATTERY_BURST_SAMPLES <= 64, "burst size");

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
    // First poll seeds the filter so the status bar shows a value immediately.
    Poll();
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
    r.raw_millivolts = raw_millivolts_.load();
    r.charging = charging_.load();
    r.usb_host = usb_host_.load();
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

int BatteryMonitor::ReadBurstMillivolts() {
    int values[BATTERY_BURST_SAMPLES];
    int n = 0;
    for (int i = 0; i < BATTERY_BURST_SAMPLES; i++) {
        int mv = ReadRawMillivolts();
        if (mv >= 0) {
            values[n++] = mv;
        }
    }
    if (n == 0) {
        return -1;
    }
    std::sort(values, values + n);
    int drop = n / 4;  // trimmed mean: ignore the highest and lowest quarter
    int sum = 0;
    int count = 0;
    for (int i = drop; i < n - drop; i++) {
        sum += values[i];
        count++;
    }
    return count > 0 ? sum / count : values[n / 2];
}

void BatteryMonitor::Poll() {
    int pin_mv = ReadBurstMillivolts();
    if (pin_mv < 0) {
        return;
    }
    float battery_mv = pin_mv * BATTERY_DIVIDER_RATIO;

    // Exponential moving average over polls.
    if (ema_mv_ <= 0.0f) {
        ema_mv_ = battery_mv;
    } else {
        ema_mv_ += (battery_mv - ema_mv_) * BATTERY_EMA_ALPHA;
    }
    int avg_mv = static_cast<int>(ema_mv_ + 0.5f);

    // Charging heuristic: compare against the filtered voltage ~60 s ago.
    int oldest = trend_count_ < kTrendLen ? trend_[0] : trend_[trend_index_];
    if (trend_count_ < kTrendLen) {
        trend_[trend_count_++] = avg_mv;
    } else {
        trend_[trend_index_] = avg_mv;
        trend_index_ = (trend_index_ + 1) % kTrendLen;
    }
    bool guess = voltage_charging_;
    int delta = trend_count_ >= 2 ? avg_mv - oldest : 0;
    if (avg_mv >= BATTERY_FULL_MV + 30) {
        guess = true;  // above a full cell: USB-C is feeding the charger
    } else if (delta >= 15) {
        guess = true;
    } else if (delta <= -8) {
        guess = false;
    }
    voltage_charging_ = guess;
    // PR #51: a PC on the USB-C port is seen directly (its 1 ms frames). A
    // steady charge voltage never trips the rise guess, so a reboot on USB
    // used to show the charging terminal voltage as 98 %, "usb no".
#if CYBERDECK_USJ_HOST
    const bool host = usb_serial_jtag_is_connected();
#else
    const bool host = false;
#endif
    const bool charging = host || guess;

    // While charging the terminal voltage sits above the resting voltage.
    int resting_mv = charging ? avg_mv - BATTERY_CHARGE_OFFSET_MV : avg_mv;
    int target = MillivoltsToPercent(resting_mv);
    if (charging && avg_mv >= BATTERY_FULL_MV + 30 && delta <= 2) {
        target = 100;  // charger in constant-voltage phase: full
    }

    int64_t now = esp_timer_get_time();
    if (shown_percent_ < 0) {
        // First reading: on USB (host frames at boot) `target` already has the
        // charge offset taken off, so a reboot on USB no longer starts at the
        // charging terminal voltage's 98 %.
        shown_percent_ = target;
        last_charge_step_us_ = now;
    } else {
        bool charge_step = (now - last_charge_step_us_) >= 30 * 1000000LL;
        int next = StepShownPercent(shown_percent_, target, charging, charge_step);
        if (next > shown_percent_ && charging) {
            last_charge_step_us_ = now;
        }
        shown_percent_ = next;
    }

    millivolts_ = avg_mv;
    raw_millivolts_ = static_cast<int>(battery_mv + 0.5f);
    percent_ = shown_percent_;
    charging_ = charging;
    usb_host_ = host;
}

int BatteryMonitor::StepShownPercent(int shown, int target, bool charging, bool charge_step_allowed) {
    if (target == shown) {
        return shown;
    }
    if (charging) {
        if (target > shown && charge_step_allowed) {
            return shown + 1;
        }
        return shown;  // never drops while on USB-C
    }
    if (target < shown) {
        return shown - 1;
    }
    // Discharging but the target is higher: only follow a clear recovery
    // (e.g. after a heavy load ended), never small upward jitter.
    return (target - shown >= 3) ? shown + 1 : shown;
}

int BatteryMonitor::MillivoltsToPercent(int mv) {
    // Resting single-cell Li-Po discharge curve.
    static const struct {
        int mv;
        int pct;
    } kCurve[] = {
        {BATTERY_EMPTY_MV, 0}, {3550, 10}, {3700, 25}, {3820, 50},
        {3950, 75},            {4060, 90}, {BATTERY_FULL_MV, 100},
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

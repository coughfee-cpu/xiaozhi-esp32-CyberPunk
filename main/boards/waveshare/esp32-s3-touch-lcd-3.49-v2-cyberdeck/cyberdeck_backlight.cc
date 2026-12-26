#include "cyberdeck_backlight.h"

#include <esp_err.h>
#include <esp_timer.h>

#include "config.h"

CyberdeckBacklight::CyberdeckBacklight(gpio_num_t pin, bool output_invert, ledc_mode_t mode,
                                       ledc_timer_t timer, ledc_channel_t channel,
                                       uint32_t freq_hz)
    : Backlight(), mode_(mode), channel_(channel) {
    ledc_timer_config_t timer_cfg = {};
    timer_cfg.speed_mode = mode;
    timer_cfg.duty_resolution = LEDC_TIMER_10_BIT;
    timer_cfg.timer_num = timer;
    timer_cfg.freq_hz = freq_hz;  // high enough to avoid audible inductor whine
    timer_cfg.clk_cfg = LEDC_AUTO_CLK;
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    ledc_channel_config_t channel_cfg = {};
    channel_cfg.gpio_num = pin;
    channel_cfg.speed_mode = mode;
    channel_cfg.channel = channel;
    channel_cfg.intr_type = LEDC_INTR_DISABLE;
    channel_cfg.timer_sel = timer;
    channel_cfg.duty = 0;
    channel_cfg.hpoint = 0;
    channel_cfg.flags.output_invert = output_invert ? 1 : 0;
    ESP_ERROR_CHECK(ledc_channel_config(&channel_cfg));
}

CyberdeckBacklight::~CyberdeckBacklight() { ledc_stop(mode_, channel_, 0); }

uint32_t CyberdeckBacklight::EffectivePercent(uint8_t percent) {
    if (percent == 0) {
        return 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    constexpr uint32_t kFloor = BACKLIGHT_MIN_DUTY_PERCENT;
    constexpr uint32_t kUiMin = 10;  // the [ SET ] slider starts at 10 %
    if (percent <= kUiMin) {
        return kFloor;
    }
    return kFloor + (percent - kUiMin) * (100 - kFloor) / (100 - kUiMin);
}

void CyberdeckBacklight::SetLevel(uint8_t percent) {
    if (percent > 100) {
        percent = 100;
    }
    level_target_ = percent;
    target_brightness_ = percent;
    if (brightness_ == percent) {
        if (transition_timer_ != nullptr) {
            esp_timer_stop(transition_timer_);
        }
        SetBrightnessImpl(percent);  // re-assert the duty
        return;
    }
    step_ = (target_brightness_ > brightness_) ? 1 : -1;
    if (transition_timer_ != nullptr) {
        esp_timer_stop(transition_timer_);
        esp_timer_start_periodic(transition_timer_, 5 * 1000);
    }
}

void CyberdeckBacklight::SetBrightnessImpl(uint8_t brightness) {
    uint32_t duty = (1023u * EffectivePercent(brightness)) / 100u;
    ledc_set_duty(mode_, channel_, duty);
    ledc_update_duty(mode_, channel_);
}

uint32_t CyberdeckBacklight::duty() const { return ledc_get_duty(mode_, channel_); }

bool CyberdeckBacklight::TakeExternalLevel(uint8_t& percent) {
    uint8_t target = target_brightness_;
    if (target == level_target_) {
        return false;
    }
    level_target_ = target;
    percent = target;
    return true;
}

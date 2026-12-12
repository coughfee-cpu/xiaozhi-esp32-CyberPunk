#ifndef CYBERDECK_BACKLIGHT_H
#define CYBERDECK_BACKLIGHT_H

#include <driver/gpio.h>
#include <driver/ledc.h>

#include "backlight.h"

// V2 LCD_BL (GPIO42) on its own LEDC timer/channel, separate from the shared
// PwmBacklight resources and from the ES8311 I2S MCLK on GPIO7.
class CyberdeckBacklight : public Backlight {
public:
    CyberdeckBacklight(gpio_num_t pin, bool output_invert, ledc_mode_t mode, ledc_timer_t timer,
                       ledc_channel_t channel, uint32_t freq_hz);
    ~CyberdeckBacklight();

protected:
    void SetBrightnessImpl(uint8_t brightness) override;

private:
    ledc_mode_t mode_;
    ledc_channel_t channel_;
};

#endif  // CYBERDECK_BACKLIGHT_H

#ifndef CYBERDECK_BACKLIGHT_H
#define CYBERDECK_BACKLIGHT_H

#include <driver/gpio.h>
#include <driver/ledc.h>

#include "backlight.h"

// V2 LCD_BL (GPIO42), active-low like the stock board (output_invert = true) on its own LEDC timer/channel, separate from the shared
// PwmBacklight resources and from the ES8311 I2S MCLK on GPIO7.
class CyberdeckBacklight : public Backlight {
public:
    CyberdeckBacklight(gpio_num_t pin, bool output_invert, ledc_mode_t mode, ledc_timer_t timer,
                       ledc_channel_t channel, uint32_t freq_hz);
    ~CyberdeckBacklight();

    // Fade to `percent` (0 = off). Unlike Backlight::SetBrightness() this always
    // retargets a fade already in progress, so waking during the sleep fade-out
    // can never leave the panel dark.
    void SetLevel(uint8_t percent);

    // UI brightness 1..100 % -> effective PWM duty 40..100 %. Below ~35 % duty
    // the panel's LED boost driver drops out and the screen goes black, so only
    // 0 (screen off) reaches 0 % duty.
    static uint32_t EffectivePercent(uint8_t percent);

    // True once when something other than SetLevel() (the built-in MCP tool
    // self.screen.set_brightness, which calls Backlight::SetBrightness) picked a
    // new level; `percent` is that level. The display then saves it as the user
    // brightness so sleep/wake and reboots restore it.
    bool TakeExternalLevel(uint8_t& percent);

    // Diagnostics (PR #46): the LEDC duty now (0..1023, 10-bit) and the level
    // the fade is heading for. Locked: both 0 (the duty floor applies only to
    // an unlocked, lit screen).
    uint32_t duty() const;
    uint8_t level_target() const { return level_target_; }

protected:
    void SetBrightnessImpl(uint8_t brightness) override;

private:
    ledc_mode_t mode_;
    ledc_channel_t channel_;
    volatile uint8_t level_target_ = 0;  // last level chosen through SetLevel()
};

#endif  // CYBERDECK_BACKLIGHT_H

// Waveshare ESP32-S3-Touch-LCD-3.49B V2 (Rev1.1) - Cyberdeck Anya / 小雯
//
// Same V2 wiring as boards/waveshare/esp32-s3-touch-lcd-3.49-v2, plus:
//   - 640 x 172 landscape 5-tab Cyberdeck shell (CyberdeckDisplay)
//   - dedicated LEDC timer/channel for LCD_BL (GPIO42)
//   - GPIO4 Li-Po monitor, QMI8658 pick-up detection, PCF85063 RTC
//   - MicroSD offline voice clips and AnyaBehaviorManager

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include <cJSON.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lvgl_port.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <wifi_manager.h>
#include <ssid_manager.h>
#include <esp_wifi.h>

#include <utility>

#include "anya_behavior.h"
#include "audio_guard.h"
#include "frame_policy.h"
#include "application.h"
#include "battery_monitor.h"
#include "button.h"
#include "codecs/box_audio_codec.h"
#include "cyberdeck_audio_codec.h"
#include "config.h"
#include "cyberdeck_backlight.h"
#include "cyberdeck_display.h"
#include "cyberdeck_power.h"
#include "cyberdeck_settings.h"
#include "deck_sensors.h"
#include "pwr_hold.h"
#include "tca9554_latch.h"
#include "touch_filter.h"
#include "esp_lcd_axs15231b.h"
#include "mcp_server.h"
#include "net_stream.h"
#include "online_audio.h"
#include "mp3_page.h"
#include "music_player.h"
#include "sd_voice.h"
#include "save_mirror.h"
#include "sfx_player.h"
#include "rpg_cache.h"
#include "rpg_game.h"
#include "tama_cache.h"
#include "tama_game.h"
#include "wifi_board.h"
#include "screen_policy.h"

#include <lvgl.h>

#define TAG "CyberdeckBoard"

// Set when a PWR power-off starts. RTC no-init memory survives a reset
// (brown-out while the rail decays, panic) but not a real power loss, so a
// boot that finds it with PWR still held is the tail of that power-off: it
// keeps EXIO6 low instead of latching the power on again.
constexpr uint32_t kPwrOffMagic = 0x50574f46;  // "PWOF"
RTC_NOINIT_ATTR static uint32_t g_pwr_off_magic;

static const axs15231b_lcd_init_cmd_t kLcdInitCmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 150},  // SLPOUT: >= 120 ms before the next sleep command
    {0x29, (uint8_t[]){0x00}, 0, 100},
};

// PR #56 (T3): ESP_SLEEP_GPIO_RESET_WORKAROUND (kept on) isolates every pad in
// light sleep: output off, input off, no pull. The panel's QSPI lines, the I2S
// clocks into the closed codecs and the SD lines then floated, which cost ~31
// mA while locked (T3: 54 -> 23 mA with no isolation at all). These driven /
// bus pins keep their awake pad state instead (gpio_sleep_sel_dis); I2S DIN
// (an input facing the closed ES7210), the battery ADC, the unused TCA9554
// INT and every unused pin stay isolated; PWR / BOOT are already exempt as
// wake pins (gpio_wakeup_enable). The TCA9554 holds its own output latch, so
// EXIO6 / EXIO7 don't depend on any of this.
static constexpr gpio_num_t kSleepKeepPins[] = {
    LCD_CS,  LCD_PCLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3,          // panel QSPI (CS idles high)
    DISPLAY_BACKLIGHT_PIN,                                       // LEDC PWM, duty 0 = low
    AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT,  // to the codecs
    SD_PIN_CLK, SD_PIN_CMD, SD_PIN_D0,                           // SDMMC (CMD / D0 keep their pull-ups)
    SENSOR_I2C_SDA_PIN, SENSOR_I2C_SCL_PIN, TOUCH_I2C_SDA_PIN, TOUCH_I2C_SCL_PIN,  // I2C idles high
};

constexpr bool SleepKeepListOk() {
    const gpio_num_t isolated[] = {AUDIO_I2S_GPIO_DIN, BATTERY_ADC_GPIO, EXIO_INT_GPIO, BOOT_BUTTON_GPIO,
                                   PWR_BUTTON_GPIO};
    for (size_t i = 0; i < sizeof(kSleepKeepPins) / sizeof(kSleepKeepPins[0]); i++) {
        if (kSleepKeepPins[i] < 0) return false;
        for (gpio_num_t pin : isolated) {
            if (kSleepKeepPins[i] == pin) return false;
        }
        for (size_t j = i + 1; j < sizeof(kSleepKeepPins) / sizeof(kSleepKeepPins[0]); j++) {
            if (kSleepKeepPins[i] == kSleepKeepPins[j]) return false;
        }
    }
    return true;
}
static_assert(SleepKeepListOk(), "sleep keep list: no duplicates, no NC pin, DIN / ADC / INT / buttons stay isolated");

class CyberdeckBoard : public WifiBoard {
private:
    Button boot_button_;
    Button pwr_button_;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    Tca9554Latch io_expander_;
    CyberdeckDisplay* display_ = nullptr;
    i2c_master_dev_handle_t touch_dev_ = nullptr;
    lv_indev_t* touch_indev_ = nullptr;
    BatteryMonitor* battery_ = nullptr;
    Qmi8658* imu_ = nullptr;
    Pcf85063* rtc_ = nullptr;
    bool pwr_control_enabled_ = false;
    bool pwr_press_woke_ = false;  // current PWR press woke the screen
    std::mutex pwr_mutex_;         // PWR state below (button driver + esp_timer task)
    PwrHoldTracker pwr_hold_ = MakePwrHoldTracker();
    esp_timer_handle_t pwr_timer_ = nullptr;
    int64_t pwr_arm_high_since_ = -1;
    std::atomic<bool> shutting_down_{false};  // power-off started: PWR ignored
    bool play_music_registered_ = false;      // self.audio.play_music is in the tool list (PR #60)
    bool network_started_ = false;
    esp_timer_handle_t amp_test_timer_ = nullptr;  // PR #50 speaker_amp_test

    void InitializeI2c() {
        i2c_master_bus_config_t cfg = {};
        cfg.i2c_port = I2C_NUM_0;
        cfg.sda_io_num = SENSOR_I2C_SDA_PIN;
        cfg.scl_io_num = SENSOR_I2C_SCL_PIN;
        cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        cfg.glitch_ignore_cnt = 7;
        cfg.flags.enable_internal_pullup = 1;
        ESP_ERROR_CHECK(i2c_new_master_bus(&cfg, &i2c_bus_));
    }

    void InitializeTca9554() {
        // The first thing the board does: EXIO6 (power hold latch) output high,
        // plus EXIO5 (LCD reset) / EXIO7 high and EXIO1 (backlight enable) low,
        // like the stock V2 board. Tca9554Latch never resets the chip: on a warm
        // reboot (RESET button, esp_restart()) EXIO6 is still driving high, and
        // the stock driver's reset (direction 0xFF) released it, so RESET on
        // battery powered the board off. Errors are logged, never fatal.
        // PWR is read before iot_button configures it: input + pull-up first.
        gpio_set_direction(PWR_BUTTON_GPIO, GPIO_MODE_INPUT);
        gpio_set_pull_mode(PWR_BUTTON_GPIO, GPIO_PULLUP_ONLY);
        const bool finishing_power_off =
            g_pwr_off_magic == kPwrOffMagic && gpio_get_level(PWR_BUTTON_GPIO) == 0;
        g_pwr_off_magic = 0;
        // Normally EXIO6 high at once. Reset in the middle of a PWR power-off
        // (the held button still powers the board): keep it released instead
        // until PWR is let go.
        const uint8_t high = EXIO_LCD_RESET | EXIO_AUX | (finishing_power_off ? 0 : EXIO_PWR_HOLD);
        const uint8_t low = EXIO_LCD_BL_EN | (finishing_power_off ? EXIO_PWR_HOLD : 0);
        if (!io_expander_.Init(i2c_bus_, TCA9554_I2C_ADDR, high, low)) {
            ESP_LOGE(TAG, "TCA9554 not reachable: power latch not set");
        }
        if (finishing_power_off) {
            ESP_LOGW(TAG, "Boot during a PWR power-off: power latch stays released");
            shutting_down_ = true;
            HoldPowerOffUntilReleased("Boot");
            // Still alive: external power (USB-C). Boot normally.
            ESP_LOGW(TAG, "Still powered after PWR release: booting");
            SetExio(EXIO_PWR_HOLD, 1, "EXIO6 high");
            shutting_down_ = false;
        }
    }

    static void LogIfError(esp_err_t err, const char* what) {
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s failed: %s", what, esp_err_to_name(err));
        }
    }

    void SetExio(uint32_t pins, uint32_t level, const char* what) {
        if (!io_expander_.ok()) {
            return;
        }
        LogIfError(io_expander_.Set(static_cast<uint8_t>(pins), level != 0), what);
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.data0_io_num = LCD_D0;
        buscfg.data1_io_num = LCD_D1;
        buscfg.data2_io_num = LCD_D2;
        buscfg.data3_io_num = LCD_D3;
        buscfg.sclk_io_num = LCD_PCLK;
        buscfg.max_transfer_sz = LVGL_DMA_BUFF_LEN;
        ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = LCD_CS;
        io_config.dc_gpio_num = GPIO_NUM_NC;
        io_config.spi_mode = 3;
        io_config.pclk_hz = LCD_QSPI_PCLK_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 32;
        io_config.lcd_param_bits = 8;
        io_config.flags.quad_mode = true;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_SPI_HOST, &io_config, &panel_io));

        const axs15231b_vendor_config_t vendor_config = {
            .init_cmds = kLcdInitCmds,
            .init_cmds_size = sizeof(kLcdInitCmds) / sizeof(kLcdInitCmds[0]),
            .flags = {.use_qspi_interface = 1},
        };
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        panel_config.reset_gpio_num = LCD_RST;
        panel_config.vendor_config = (void*)&vendor_config;
        // Like the stock V2 board, a driver error is logged, not fatal.
        LogIfError(esp_lcd_new_panel_axs15231b(panel_io, &panel_config, &panel), "AXS15231B panel");

        // V2: LCD reset is driven by TCA9554 EXIO5 (stock timing).
        SetExio(EXIO_LCD_RESET, 1, "EXIO5 high");
        vTaskDelay(pdMS_TO_TICKS(30));
        SetExio(EXIO_LCD_RESET, 0, "EXIO5 low");
        vTaskDelay(pdMS_TO_TICKS(250));
        SetExio(EXIO_LCD_RESET, 1, "EXIO5 high");
        vTaskDelay(pdMS_TO_TICKS(30));
        if (panel != nullptr) {
            // Also a software reset (SWRESET + 120 ms, the driver's reset with no
            // reset GPIO): after esp_restart() / a reflash the panel keeps its
            // power, so start it from a known state even if the EXIO5 pulse was
            // lost on the I2C bus. Then SLPOUT + DISPON (kLcdInitCmds).
            LogIfError(esp_lcd_panel_reset(panel), "AXS15231B software reset");
            LogIfError(esp_lcd_panel_init(panel), "AXS15231B init");
            ESP_LOGI(TAG, "AXS15231B ready (reset cause %d)", static_cast<int>(esp_reset_reason()));
        }

        CyberdeckHooks hooks;
        hooks.on_wifi_toggle = [this](bool on) {
            Application::GetInstance().Schedule([this, on]() { ApplyWifi(on); });
        };
        hooks.on_bt_toggle = [](bool on) {
            // BLE (NimBLE) is not compiled into this build (CONFIG_BT_ENABLED=n), so
            // the stack never claims SRAM. The preference is stored for Phase 2.
            ESP_LOGI(TAG, "Bluetooth LE preference: %s", on ? "ON" : "OFF");
        };
        display_ = new CyberdeckDisplay(panel_io, panel, deck_backlight(), battery_, hooks);
        // V2: backlight enable is TCA9554 EXIO1.
        SetExio(EXIO_LCD_BL_EN, 1, "EXIO1 high");
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            OnUserInput();
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && network_started_) {
                EnterWifiConfigMode();
                return;
            }
            if (AnyaBehaviorManager::GetInstance().IsOnline()) {
                app.ToggleChatState();
            } else {
                AnyaBehaviorManager::GetInstance().HandleOfflineCommand("hello");
            }
        });
        boot_button_.OnLongPress([this]() {
            OnUserInput();
            AnyaBehaviorManager::GetInstance().PlayHenshin();
        });

        // PWR (GPIO16, active low, pull-up), driven by PwrHoldTracker
        // (pwr_hold.h): press-down starts a 20 ms sampling timer and the pin
        // level decides everything after that. The driver's press-up event is
        // not used: a contact bounce during a long hold looked like a click
        // and locked the screen.
        // - asleep: wakes on press-down to the saved brightness
        // - awake: locks on a debounced release of a press < PWR_CLICK_MAX_MS
        // - "Hold to power off..." at PWR_HOLD_CUE_MS, power-off at
        //   PWR_LONG_PRESS_MS while still held (battery only)
        pwr_button_.OnPressDown([this]() { OnPwrDown(); });
    }

    // Press-down (button driver context). Only a real press (pin low) counts:
    // the power-save driver wakes on GPIO edges.
    void OnPwrDown() {
        if (shutting_down_) {
            return;
        }
        if (gpio_get_level(PWR_BUTTON_GPIO) != 0) {
            ESP_LOGW(TAG, "PWR down event with the pin high: ignored");
            return;
        }
        bool new_press = false;
        {
            std::lock_guard<std::mutex> lock(pwr_mutex_);
            if (!pwr_control_enabled_) {
                // Still the press that switched the board on: arms on release.
            } else {
                new_press = !pwr_hold_.active();
                if (new_press) {
                    pwr_press_woke_ = display_ != nullptr && display_->screen_asleep();
                }
                pwr_hold_.Down(esp_timer_get_time());
            }
        }
        if (new_press) {
            ESP_LOGI(TAG, "PWR down (screen %s)", pwr_press_woke_ ? "asleep" : "awake");
            if (pwr_press_woke_) {
                OnUserInput();
            }
        }
        StartPwrSampling();
    }

    void StartPwrSampling() {
        if (pwr_timer_ == nullptr) {
            esp_timer_create_args_t args = {};
            args.callback = [](void* arg) { static_cast<CyberdeckBoard*>(arg)->OnPwrSample(); };
            args.arg = this;
            args.name = "pwr_hold";
            args.skip_unhandled_events = true;  // a late GPIO sample is just skipped (PR #47 timer audit)
            if (esp_timer_create(&args, &pwr_timer_) != ESP_OK) {
                pwr_timer_ = nullptr;
                ESP_LOGE(TAG, "PWR: sampling timer not created");
                return;
            }
        }
        if (!esp_timer_is_active(pwr_timer_)) {
            esp_timer_start_periodic(pwr_timer_, PWR_SAMPLE_MS * 1000);
        }
    }

    // esp_timer task, every PWR_SAMPLE_MS while a press is tracked.
    void OnPwrSample() {
        const bool pressed = gpio_get_level(PWR_BUTTON_GPIO) == 0;
        const int64_t now = esp_timer_get_time();
        PwrHoldTracker::Event ev = PwrHoldTracker::kNone;
        bool keep_running = true;
        bool woke = false;
        {
            std::lock_guard<std::mutex> lock(pwr_mutex_);
            if (!pwr_control_enabled_) {
                // Arming: the press that switched the board on must be
                // released (debounced) before PWR can lock or power off.
                if (pressed) {
                    pwr_arm_high_since_ = -1;
                } else if (pwr_arm_high_since_ < 0) {
                    pwr_arm_high_since_ = now;
                } else if (now - pwr_arm_high_since_ >= PWR_RELEASE_DEBOUNCE_MS * 1000LL) {
                    pwr_control_enabled_ = true;
                    keep_running = false;
                    ESP_LOGI(TAG, "PWR released after power-on: lock / power-off armed");
                }
            } else {
                ev = pwr_hold_.Sample(now, pressed);
                keep_running = pwr_hold_.active();
                woke = pwr_press_woke_;
            }
        }
        if (!keep_running && pwr_timer_ != nullptr) {
            esp_timer_stop(pwr_timer_);
        }
        switch (ev) {
            case PwrHoldTracker::kCue:
                if (display_ != nullptr && !display_->screen_asleep()) {
                    ESP_LOGI(TAG, "PWR held %d ms: power-off armed", PWR_HOLD_CUE_MS);
                    display_->ShowNotification("Hold to power off...", PWR_LONG_PRESS_MS - PWR_HOLD_CUE_MS + 1500);
                }
                break;
            case PwrHoldTracker::kShortRelease:
                if (!woke && display_ != nullptr) {
                    ESP_LOGI(TAG, "PWR click: screen lock");
                    display_->LockScreen();
                }
                break;
            case PwrHoldTracker::kLongRelease:
                ESP_LOGI(TAG, "PWR released after %d+ ms: no lock, no power-off", PWR_CLICK_MAX_MS);
                break;
            case PwrHoldTracker::kPowerOff:
                StartPowerOff();
                break;
            case PwrHoldTracker::kNone:
                break;
        }
    }

    // 2 s hold reached with PWR still down. The work runs on its own task: the
    // NVS flushes used to run inside the button callback's small stack.
    void StartPowerOff() {
        if (shutting_down_.exchange(true)) {
            return;
        }
        ESP_LOGI(TAG, "PWR long press: powering off");
        if (xTaskCreate([](void* arg) {
                static_cast<CyberdeckBoard*>(arg)->PowerOffTask();
                vTaskDelete(nullptr);
            }, "pwr_off", 6144, this, 10, nullptr) != pdPASS) {
            PowerOffTask();  // no memory for a task: do it here
        }
    }

    void PowerOffTask() {
        // Dark at once (no fade), then save everything.
        SetExio(EXIO_LCD_BL_EN, 0, "EXIO1 low");
        deck_backlight()->SetLevel(0);
        CyberdeckSettings::GetInstance().FlushNow();  // pending debounced writes
        TamaGame::GetInstance().FlushNow();           // pet + last simulated RTC minute
        RpgGame::GetInstance().FlushNow();            // [ RPG ] character (NVS "rpg")
        SaveMirror::GetInstance().FlushNow();         // the same, onto /sdcard/save/
        g_pwr_off_magic = kPwrOffMagic;  // survives a brown-out reset, not a power loss
        // Holding PWR keeps the board powered through the button, so it only
        // switches off once the button is let go. Keep EXIO6 low the whole
        // time: a reset during the rail's decay (brown-out) used to boot
        // again and re-latch the power. Boot honours g_pwr_off_magic too.
        if (!HoldPowerOffUntilReleased("PWR")) {
            // Still running seconds after the release: USB-C powers the board.
            ESP_LOGW(TAG, "Still powered after PWR release (USB-C?): power-off skipped");
            g_pwr_off_magic = 0;
            SetExio(EXIO_PWR_HOLD, 1, "EXIO6 high");
            SetExio(EXIO_LCD_BL_EN, 1, "EXIO1 high");
            if (display_ != nullptr && !display_->screen_asleep()) {
                deck_backlight()->SetLevel(static_cast<uint8_t>(
                    std::clamp<int>(CyberdeckSettings::GetInstance().Get().brightness, 10, 100)));
            }
            {
                std::lock_guard<std::mutex> lock(pwr_mutex_);
                pwr_hold_ = MakePwrHoldTracker();
            }
            shutting_down_ = false;
        }
    }

    // Drives EXIO6 low every 20 ms until PWR has been released (debounced) and
    // then for PWR_OFF_GRACE_MS more. On battery the power is gone by then;
    // returning (false) means something else powers the board (USB-C).
    bool HoldPowerOffUntilReleased(const char* why) {
        int64_t released_since = -1;
        int64_t last_log = 0;
        while (true) {
            SetExio(EXIO_PWR_HOLD, 0, "EXIO6 low");
            const int64_t now = esp_timer_get_time();
            if (gpio_get_level(PWR_BUTTON_GPIO) == 0) {
                released_since = -1;
                if (now - last_log > 2000000) {
                    last_log = now;
                    ESP_LOGI(TAG, "%s: power latch released; let go of PWR to switch off", why);
                }
            } else if (released_since < 0) {
                released_since = now;
            } else if (now - released_since > PWR_OFF_GRACE_MS * 1000LL) {
                return false;
            }
            vTaskDelay(pdMS_TO_TICKS(20) > 0 ? pdMS_TO_TICKS(20) : 1);
        }
    }

    static PwrHoldTracker MakePwrHoldTracker() {
        return PwrHoldTracker(PWR_RELEASE_DEBOUNCE_MS * 1000LL, PWR_CLICK_MAX_MS * 1000LL,
                              PWR_HOLD_CUE_MS * 1000LL, PWR_LONG_PRESS_MS * 1000LL);
    }

    void OnUserInput() {
        if (display_ != nullptr) {
            display_->WakeScreen("button");
        }
        AnyaBehaviorManager::GetInstance().NotifyInteraction();
    }

    void InitializeTouch() {
        i2c_master_bus_handle_t touch_bus = nullptr;
        i2c_master_bus_config_t cfg = {};
        cfg.i2c_port = I2C_NUM_1;
        cfg.sda_io_num = TOUCH_I2C_SDA_PIN;
        cfg.scl_io_num = TOUCH_I2C_SCL_PIN;
        cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        cfg.glitch_ignore_cnt = 7;
        cfg.flags.enable_internal_pullup = 1;
        esp_err_t err = i2c_new_master_bus(&cfg, &touch_bus);
        if (err != ESP_OK) {
            LogIfError(err, "touch I2C bus");
            return;
        }

        i2c_device_config_t dev_cfg = {};
        dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        dev_cfg.device_address = TOUCH_I2C_ADDR;
        dev_cfg.scl_speed_hz = 300000;
        err = i2c_master_bus_add_device(touch_bus, &dev_cfg, &touch_dev_);
        if (err != ESP_OK || touch_dev_ == nullptr) {
            LogIfError(err, "touch I2C device");
            touch_dev_ = nullptr;
            return;
        }

        lvgl_port_lock(0);
        touch_indev_ = lv_indev_create();
        lv_indev_set_type(touch_indev_, LV_INDEV_TYPE_POINTER);
        lv_indev_set_read_cb(touch_indev_, TouchReadCallback);
        lv_indev_set_user_data(touch_indev_, touch_dev_);
        // 100 Hz polling (LVGL's default read period is 33 ms) and scroll physics
        // tuned for the short TAMA / SET lists: start after 4 px, glide on a flick.
        if (lv_timer_t* read = lv_indev_get_read_timer(touch_indev_); read != nullptr) {
            lv_timer_set_period(read, LVGL_TOUCH_READ_MS);
        }
        lv_indev_set_scroll_limit(touch_indev_, LVGL_SCROLL_LIMIT);
        lv_indev_set_scroll_throw(touch_indev_, LVGL_SCROLL_THROW);
        if (display_ != nullptr && display_->lvgl_display() != nullptr) {
            lv_indev_set_display(touch_indev_, display_->lvgl_display());
        }
        lvgl_port_unlock();
    }

    // AXS15231B touch, same raw I2C protocol as the stock V2 board and the
    // Waveshare V2 demo. The controller reports its point in the long-axis
    // frame: raw X runs 0..639 along the 640 px side and raw Y 0..171 along the
    // 172 px side. Like the Waveshare demo, convert to the native portrait
    // panel point (x = rawY, y = 639 - rawX); LVGL then applies the display's
    // 90 degree rotation (x' = 639 - y, y' = x), so the 640 x 172 landscape UI
    // receives (rawX, rawY). The old code clamped raw X to 171, which pinned
    // every touch to one strip outside the buttons.
    static void TouchReadCallback(lv_indev_t* indev, lv_indev_data_t* data) {
        CyberdeckDisplay::NoteTouchRead();  // PR #49 UI diag: touch read interval
        auto dev = static_cast<i2c_master_dev_handle_t>(lv_indev_get_user_data(indev));
        if (dev == nullptr || data == nullptr) {
            return;
        }
        uint8_t cmd[11] = {0xb5, 0xab, 0xa5, 0x5a, 0x0, 0x0, 0x0, 0x0e, 0x0, 0x0, 0x0};
        uint8_t buf[32] = {0};
        const bool ok = i2c_master_transmit_receive(dev, cmd, sizeof(cmd), buf, sizeof(buf), 50) == ESP_OK;
        // Ghost points (0, 0 / out of range) and failed reads never become a
        // press elsewhere (touch_filter.h; one landed on the ANYA tab).
        // While the screen is locked (the display's real state) every press and
        // release goes straight to the double-tap detector: no glitch hold, no
        // two-sample confirm, (0, 0) allowed (PR #34; PR #33's hold merged taps).
        static cyberdeck::TouchFilter filter;
        static bool was_pressed = false;
        const bool locked = CyberdeckPower::GetInstance().touch_locked();
        if (locked != filter.locked()) {
            ESP_LOGI(TAG, "Touch: %s mode", locked ? "locked pass-through" : "UI filter");
        }
        int raw_x = 0, raw_y = 0;
        const auto sample = cyberdeck::TouchFilter::Decode(ok, buf, raw_x, raw_y, locked);
        const auto out = filter.Step(sample, raw_x, raw_y, locked);
        if (locked && out.pressed != was_pressed) {
            if (out.pressed) {
                ESP_LOGI(TAG, "Touch(locked): press at (%d, %d)", out.x, out.y);
            } else {
                ESP_LOGI(TAG, "Touch(locked): release%s", ok ? "" : " (read failed)");
            }
        }
        was_pressed = out.pressed;
        // Native portrait point (x = rawY, y = 639 - rawX); LVGL's rotation
        // turns it back into the landscape (rawX, rawY).
        data->point.x = out.y;
        data->point.y = (DISPLAY_HEIGHT - 1) - out.x;
        data->state = out.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    }

    void InitializeSensors() {
        rtc_ = new Pcf85063(i2c_bus_, PCF85063_I2C_ADDR);
        if (rtc_ != nullptr && rtc_->present()) {
            rtc_->RestoreSystemTime();
        }
        imu_ = new Qmi8658(i2c_bus_, QMI8658_I2C_ADDR);
        if (imu_ != nullptr && (!imu_->present() || !imu_->Initialize())) {
            delete imu_;
            imu_ = nullptr;
        }
        // Keep the RTC in step once XiaoZhi has synced the clock from the server.
        esp_timer_create_args_t args = {};
        args.callback = [](void* arg) {
            auto rtc = static_cast<Pcf85063*>(arg);
            if (rtc != nullptr && rtc->present()) {
                rtc->SaveSystemTime();
            }
        };
        args.arg = rtc_;
        args.dispatch_method = ESP_TIMER_TASK;
        // Periodic and not urgent: after a light sleep, run once instead of
        // catching up every missed period (no wake-up burst; PR #46).
        args.skip_unhandled_events = true;
        args.name = "rtc_sync";
        esp_timer_handle_t timer = nullptr;
        if (esp_timer_create(&args, &timer) == ESP_OK) {
            esp_timer_start_periodic(timer, 30ULL * 60 * 1000000);  // every 30 min
        }
    }

    void ApplyWifi(bool on) {
        if (on) {
            // PR #63: an OFF still waiting for its sockets is cancelled.
            net_off_since_us_ = 0;
            if (net_off_timer_ != nullptr) {
                esp_timer_stop(net_off_timer_);
            }
            net::EndNetworkOff();
            StartPairingRetry();
            if (!network_started_) {
                network_started_ = true;
                WifiBoard::StartNetwork();
            } else {
                TryWifiConnect();
            }
        } else if (network_started_) {
            // Pause everything Wi-Fi is doing: the reconnect timeout (it would
            // open the pairing portal), the pairing hotspot itself and the
            // station. ON again resumes: TryWifiConnect() reconnects, or opens
            // the portal again when no network is saved.
            if (connect_timer_ != nullptr) {
                esp_timer_stop(connect_timer_);
            }
            if (pairing_retry_timer_ != nullptr) {
                esp_timer_stop(pairing_retry_timer_);  // PR #59 C2: no retries with Wi-Fi OFF
            }
            if (!NetworkSocketsClosed()) {
                return;  // PR #63: re-run from net_off_timer_ once every socket is closed
            }
            quiet_config_reentry_ = false;
            auto& wifi = WifiManager::GetInstance();
            const bool pairing = in_config_mode_ || wifi.IsConfigMode();
            if (wifi.IsConfigMode()) {
                wifi.StopConfigAp();
            }
            in_config_mode_ = false;
            wifi.StopStation();  // stops esp_wifi (its Disconnected event drops the MQTT client, PR #59)
            ESP_LOGI(TAG, "Wi-Fi radio off%s: offline MultiNet + SD voice mode",
                     pairing ? " (pairing paused)" : "");
            if (display_ != nullptr) {
                display_->ShowNotification(pairing ? "Wi-Fi OFF - pairing paused" : "Wi-Fi OFF", 3000);
            }
        }
        if (display_ != nullptr) {
            display_->UpdateStatusBar(true);
        }
    }

    void RegisterMcpTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool(
            "self.cyberdeck.get_status",
            "Get the Cyberdeck status: active tab, battery percent and charging state, Work/DND "
            "mode, Anya affection and boredom, Wi-Fi, daily steps, MP3 player, the [ RPG ] lane "
            "summary (zone, job, level, HP, weapon, relic pity, care buff, SD art), the "
            "[ TAMA ] pet summary and the power report. power.last_lock is the last screen lock "
            "on battery: duration (seconds), estimated mA, raw mV change (one reading), "
            "ema_mv_delta (smoothed mV change, the one curve_percent_delta comes from), battery % "
            "change, light sleep per mille, usb_at_lock / usb_at_wake, steps counted, step-buffer "
            "drains, fifo_full / fifo_late (should be 0) and max_gap_ms (~3000). estimated_ma or "
            "light_sleep_permille null means no estimate, never zero or negative mA: say why from "
            "estimated_ma_reason (too_short = under 15 min, usb = USB-C at lock or wake, rising, "
            "disagree, no_drop) or light_sleep_reason. When asked how the last lock or standby "
            "went, read power.last_lock and report those numbers.",
            PropertyList(), [this](const PropertyList&) -> ReturnValue {
                static const char* tabs[] = {"ANYA", "TAMA", "RPG", "MP3", "SET", "HUB"};  // PR #64 hub
                auto cfg = CyberdeckSettings::GetInstance().Get();
                auto& behavior = AnyaBehaviorManager::GetInstance();
                BatteryMonitor::Reading battery;
                if (battery_ != nullptr) {
                    battery = battery_->Get();
                }
                cJSON* root = cJSON_CreateObject();
                int tab = display_ != nullptr ? static_cast<int>(display_->active_tab()) : 0;
                cJSON_AddStringToObject(root, "active_tab",
                                        tabs[(tab >= 0 && tab < 6) ? tab : 0]);
                cJSON_AddNumberToObject(root, "battery_percent", battery.percent);
                cJSON_AddNumberToObject(root, "battery_mv", battery.millivolts);
                cJSON_AddBoolToObject(root, "charging", battery.charging);
                cJSON_AddBoolToObject(root, "dnd", cfg.dnd);
                cJSON_AddBoolToObject(root, "game_voice_wake", cfg.game_voice_wake);
                cJSON_AddBoolToObject(root, "screen_locked",
                                      display_ != nullptr && display_->screen_asleep());
                cJSON_AddBoolToObject(root, "lock_voice_wake", cfg.lock_voice_wake);
                cJSON_AddBoolToObject(root, "wifi_enabled", cfg.wifi_enabled);
                cJSON_AddNumberToObject(root, "anya_affection", behavior.affection());
                cJSON_AddNumberToObject(root, "anya_boredom", behavior.boredom());
                cJSON_AddStringToObject(root, "anya_mood",
                                        AnyaBehaviorManager::MoodName(behavior.mood()));
                {
                    auto& player = MusicPlayer::GetInstance();
                    auto info = player.GetInfo();
                    cJSON* mp3 = cJSON_AddObjectToObject(root, "mp3");
                    cJSON_AddStringToObject(mp3, "state", MusicStateName(player.state()));
                    cJSON_AddNumberToObject(mp3, "tracks", info.count);
                    cJSON_AddStringToObject(mp3, "source",
                                            info.source.empty() ? "microsd" : Lower(info.source).c_str());
                    if (player.streaming()) {
                        cJSON_AddBoolToObject(mp3, "live", player.stream_live());
                        cJSON_AddBoolToObject(mp3, "buffering", player.buffering());
                        cJSON_AddStringToObject(mp3, "title", info.title.c_str());
                        cJSON_AddStringToObject(mp3, "artist", info.artist.c_str());
                        cJSON_AddStringToObject(mp3, "station_or_album", info.album.c_str());
                    }
                    if (!info.error.empty()) {
                        cJSON_AddStringToObject(mp3, "error", info.error.c_str());
                    }
                    cJSON_AddStringToObject(mp3, "music_api",
                                            OnlineAudio::GetInstance().music_api_summary().c_str());
                    if (info.index >= 0) {
                        cJSON_AddStringToObject(mp3, "title", info.title.c_str());
                        cJSON_AddStringToObject(mp3, "artist", info.artist.c_str());
                        cJSON_AddNumberToObject(mp3, "elapsed_s", player.elapsed_ms() / 1000);
                    }
                }
                cJSON_AddNumberToObject(root, "daily_steps", behavior.daily_steps());
                if (int32_t t = behavior.temperature_deci_c(); t != AnyaBehaviorManager::kNoTemp) {
                    cJSON_AddNumberToObject(root, "board_temp_c", t / 10.0);
                }
                cJSON* power = CyberdeckPower::GetInstance().StatusJson();
                LogLastLock(power);
                cJSON_AddItemToObject(root, "power", power);
                cJSON_AddItemToObject(root, "rpg", RpgGame::GetInstance().SummaryJson());
                cJSON_AddItemToObject(root, "tama", TamaGame::GetInstance().StatusJson());
                return root;
            });

        // self.screen.set_brightness is NOT registered here: McpServer::AddCommonTools()
        // adds it for any board whose GetBacklight() is non-null, and registering it
        // twice makes the server reject the whole tool list ("Duplicate tool names").
        // The display adopts the level that tool sets (see CyberdeckBacklight::
        // TakeExternalLevel), so it is still saved to cyberdeck_cfg and keeps the floor.

        mcp.AddTool(
            "self.cyberdeck.set_affinity",
            "Adjust Anya's affection (AFF) toward the user by a delta from -5 to +5, e.g. +2 "
            "when the user is kind or shares something nice, -1 when teased. The value is "
            "clamped to 0..100 and saved on the device. Returns the new affection.",
            PropertyList({Property("delta", kPropertyTypeInteger, -5, 5)}),
            [](const PropertyList& properties) -> ReturnValue {
                int delta = properties["delta"].value<int>();
                return AnyaBehaviorManager::GetInstance().ApplyAffinityDelta(delta);
            });

        mcp.AddTool(
            "self.cyberdeck.set_mood",
            "Set Anya's on-screen mood and face for a while: HAPPY, SHY, SURPRISED, BORED, "
            "SLEEPY, ANGRY, SAD, DISAPPOINTED, CURIOUS or DIZZY (a 3 second head-spin). Use it "
            "to match how Anya feels in the conversation.",
            PropertyList({Property("mood", kPropertyTypeString)}),
            [](const PropertyList& properties) -> ReturnValue {
                auto name = properties["mood"].value<std::string>();
                auto& behavior = AnyaBehaviorManager::GetInstance();
                AnyaBehaviorManager::Mood mood;
                if (!AnyaBehaviorManager::ParseMood(name, mood) ||
                    mood == AnyaBehaviorManager::Mood::kListening) {
                    // C++ exceptions are disabled in this firmware: report in-band.
                    return std::string(
                        "error: mood must be HAPPY, SHY, SURPRISED, BORED, SLEEPY, ANGRY, SAD, "
                        "DISAPPOINTED, CURIOUS or DIZZY");
                }
                if (mood == AnyaBehaviorManager::Mood::kDizzy) {
                    behavior.TriggerDizzy();
                } else {
                    behavior.SetMood(mood, 120, true);
                }
                return std::string(AnyaBehaviorManager::MoodName(mood));
            });

        RegisterMusicTools(mcp);
        RegisterTamaTools(mcp);
        RegisterRpgTools(mcp);
        RegisterRpgChestTool(mcp);
        RegisterRpgActionTool(mcp);
        RegisterGameVoiceTool(mcp);
        RegisterAmpTestTool(mcp);
        RegisterAudioTools();
    }

    // PR #49: GAME VOICE WAKE (cyberdeck_cfg "game_voice", default off). Off:
    // the wake word is parked while a TAMA fight / RPG combat is on screen
    // (frame_policy.h kParkGame), never during a voice session.
    __attribute__((noinline)) void RegisterGameVoiceTool(McpServer& mcp) {
        mcp.AddTool(
            "self.cyberdeck.set_game_voice_wake",
            "Turn the wake word on or off during real-time games (a [ TAMA ] fight on the VS screen, "
            "[ RPG ] lane combat). Off (the default) keeps the games smooth: the wake word pauses "
            "there and comes back when the fight ends. On: always listening, also mid-fight. "
            "The TALK button works either way.",
            PropertyList({Property("enabled", kPropertyTypeBoolean)}),
            [](const PropertyList& properties) -> ReturnValue {
                const bool on = properties["enabled"].value<bool>();
                CyberdeckSettings::GetInstance().SetGameVoiceWake(on);
                CyberdeckPower::GetInstance().Update();
                return std::string(on ? "game voice wake on" : "game voice wake off");
            });
    }

    // PR #50: on-device check that EXIO7 low really silences the speaker amp
    // (the pin is named NS_MODE in Waveshare's demo; no schematic in hand). It
    // holds EXIO7 low for kAmpTestMs while the output stays open, so the reply
    // to this very call is the test tone: silent = low shuts the amp down.
    static constexpr int kAmpTestMs = 6000;
    // PR #51: get_status logs what it hands the AI for the last lock, so a
    // missing answer can be told apart from missing data.
    __attribute__((noinline)) static void LogLastLock(cJSON* power) {
        cJSON* last = power != nullptr ? cJSON_GetObjectItem(power, "last_lock") : nullptr;
        if (last == nullptr) {
            ESP_LOGI(TAG, "get_status: power.last_lock none (no valid lock summary since power-on)");
            return;
        }
        char* text = cJSON_PrintUnformatted(last);
        ESP_LOGI(TAG, "get_status: power.last_lock %s", text != nullptr ? text : "?");
        cJSON_free(text);
    }

    __attribute__((noinline)) void RegisterAmpTestTool(McpServer& mcp) {
        mcp.AddTool(
            "self.cyberdeck.speaker_amp_test",
            "Hardware check of the speaker amplifier switch (TCA9554 EXIO7). Holds the amp pin low for "
            "6 seconds, then restores it. Say the returned sentence: if the user can hear it, the pin does "
            "not switch the amp off (report that); if it is silent, the lock-time amp shutdown works. "
            "Only when the user asks for the speaker amp test.",
            PropertyList(), [this](const PropertyList&) -> ReturnValue {
                auto* codec = static_cast<CyberdeckAudioCodec*>(GetAudioCodec());
                codec->AmpTest(true);
                if (amp_test_timer_ == nullptr) {
                    esp_timer_create_args_t args = {};
                    args.callback = [](void*) {
                        Application::GetInstance().Schedule([]() {
                            static_cast<CyberdeckAudioCodec*>(Board::GetInstance().GetAudioCodec())->AmpTest(false);
                        });
                    };
                    args.name = "amp_test";
                    esp_timer_create(&args, &amp_test_timer_);
                }
                if (amp_test_timer_ != nullptr) {
                    esp_timer_stop(amp_test_timer_);
                    esp_timer_start_once(amp_test_timer_, kAmpTestMs * 1000LL);
                } else {
                    codec->AmpTest(false);
                    return std::string("amp test could not start (no timer)");
                }
                return std::string(
                    "Speaker amp test running: the amp pin is low for 6 seconds. If you can hear this sentence, "
                    "the pin does not switch the amplifier off.");
            });
    }

    // self.rpg.get_status (RPG v2 engine since PR B). The game itself is played by touch.
    __attribute__((noinline)) void RegisterRpgTools(McpServer& mcp) {
        mcp.AddTool(
            "self.rpg.get_status",
            "Get the [ RPG ] side-scrolling cyberpunk platformer status: current zone (the Neon "
            "Crossroads hub, a region camp, or one of 23 hunting maps; safe zones hold NPCs only, "
            "hunting maps mobs and loot only), class title and job tier (Novice, then Vanguard / "
            "Striker / Cipher / Ghost at Lv 10, tier 2 at Lv 30, tier 3 at Lv 60), level, EXP, HP, "
            "MP, AP to spend, STR / DEX / INT / LUK, ATK, crit, the class skill, equipped weapon, "
            "the inventory (which items this class can use), kills, credits paid into the shared "
            "wallet today (cap 250), whether good [ TAMA ] care gives the +10% EXP / drop buff, "
            "and how many optional SD sprites are loaded.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                return RpgGame::GetInstance().StatusJson();
            });
    }

    static ReturnValue RpgResult(bool ok, const char* msg) {
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ok", ok);
        cJSON_AddStringToObject(root, "message", msg);
        cJSON_AddItemToObject(root, "rpg", RpgGame::GetInstance().SummaryJson());
        return root;
    }

    // self.rpg.claim_chests: the Phase 4B step chests were retired in RPG v2
    // (PR B); the tool stays registered so old role prompts get a clear answer.
    __attribute__((noinline)) void RegisterRpgChestTool(McpServer& mcp) {
        mcp.AddTool(
            "self.rpg.claim_chests",
            "Retired: the [ RPG ] daily step chests no longer exist (steps still give Athletics "
            "XP). Returns a short message saying so; use self.rpg.get_status instead.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                char msg[96];
                const bool ok = RpgGame::GetInstance().Action("claim_chests", "", msg, sizeof(msg));
                return RpgResult(ok, msg);
            });
    }

    // self.rpg.action (RPG v2): travel / rest / salvage / advance, PR D: accept_quest / turn_in / reset_ap.
    __attribute__((noinline)) void RegisterRpgActionTool(McpServer& mcp) {
        mcp.AddTool(
            "self.rpg.action",
            "Do one [ RPG ] action for the user. action: travel (arg = zone name or id, e.g. "
            "hub, camp, map_1_2; from a safe zone any zone the level allows, from a hunting map "
            "only back to its camp or the hub), rest (safe zones: HP and MP full), salvage "
            "(unequipped Common / Uncommon weapons -> scrap and coins), advance (arg = vanguard, "
            "striker, cipher or ghost for the first advancement at Lv 10 in the hub; later tiers "
            "at Lv 30 / 60 in any safe zone; each also needs the class quest done and the class "
            "stats, see self.rpg.get_status advance_checklist), accept_quest / turn_in (arg = quest "
            "title, in the quest giver's zone), reset_ap (stats back to base, AP refunded; first "
            "free, then 50 scrap). Refusals come back with the reason.",
            PropertyList({Property("action", kPropertyTypeString), Property("arg", kPropertyTypeString, "")}),
            [](const PropertyList& properties) -> ReturnValue {
                const std::string action = properties["action"].value<std::string>();
                const std::string arg = properties["arg"].value<std::string>();
                char msg[96];
                const bool ok = RpgGame::GetInstance().Action(action.c_str(), arg.c_str(), msg, sizeof(msg));
                return RpgResult(ok, msg);
            });
    }

    // self.music.play, and PR #58: self.audio.play_music without a Music API.
    // any_track: a query that matches nothing still plays (resume / the first
    // track) instead of an error. Queued to the player task, returns at once.
    __attribute__((noinline)) ReturnValue PlaySdMusic(const std::string& query, int index, bool any_track) {
        auto& player = MusicPlayer::GetInstance();
        const auto state = player.state();
        if (state == MusicPlayer::State::kNoCard) {
            return std::string("error: no microSD card");
        }
        auto paths = player.GetTrackPaths();
        if (paths.empty()) {
            return std::string("error: no .mp3 / .wav files on the card (add them to /music)");
        }
        int pick = -1;
        bool pick_missed = false;
        if (index > 0) {
            if (index > static_cast<int>(paths.size())) {
                return std::string("error: index out of range, there are ") +
                       std::to_string(paths.size()) + " tracks";
            }
            pick = index - 1;
        } else if (!query.empty()) {
            pick = FindTrack(paths, query);
            pick_missed = pick < 0;
            if (pick < 0 && !any_track) {
                return std::string("error: no track matches \"") + query + "\"";
            }
        }
        if (display_ != nullptr) {
            display_->ShowTab(CyberdeckDisplay::kTabMp3);
        }
        // Called mid-conversation: let Anya finish her short reply, then
        // end the session (no extra listening turn) so music starts at once.
        Application::GetInstance().EndConversationAfterSpeech();
        if (pick >= 0) {
            player.PlayIndex(pick);
        } else {
            player.Resume();
            pick = std::max(player.GetInfo().index, 0);
        }
        auto label = MusicPlayer::DescribeTrack(paths[pick], true);
        cJSON* root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "status", "playing");
        cJSON_AddStringToObject(root, "source", "microsd");
        if (pick_missed) {
            cJSON_AddStringToObject(root, "note", "no track matched the query: playing the microSD library");
        }
        cJSON_AddNumberToObject(root, "index", pick + 1);
        cJSON_AddStringToObject(root, "title", label.title.c_str());
        cJSON_AddStringToObject(root, "artist", label.artist.c_str());
        if (label.duration_ms > 0) {
            cJSON_AddNumberToObject(root, "duration_s", label.duration_ms / 1000);
        }
        return root;
    }

    // self.music.*: lets the assistant browse and drive the [ MP3 ] player.
    // Every action is queued to the player task and returns at once; nothing
    // here waits on audio or takes the LVGL lock except ShowTab().
    __attribute__((noinline)) void RegisterMusicTools(McpServer& mcp) {
        mcp.AddTool(
            "self.music.list_tracks",
            "List the songs on the Cyberdeck's microSD card (/sdcard/music and the card root). "
            "Returns up to 30 tracks with their 1-based track number, title and artist, plus "
            "the total count and the player state. Use the number with self.music.play.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                auto& player = MusicPlayer::GetInstance();
                auto paths = player.GetTrackPaths();
                cJSON* root = cJSON_CreateObject();
                cJSON_AddStringToObject(root, "state", MusicStateName(player.state()));
                cJSON_AddNumberToObject(root, "total", static_cast<double>(paths.size()));
                cJSON* list = cJSON_AddArrayToObject(root, "tracks");
                const size_t n = std::min<size_t>(paths.size(), 30);
                for (size_t i = 0; i < n; i++) {
                    auto label = MusicPlayer::DescribeTrack(paths[i], true);
                    cJSON* t = cJSON_CreateObject();
                    cJSON_AddNumberToObject(t, "index", static_cast<double>(i + 1));
                    cJSON_AddStringToObject(t, "title", label.title.c_str());
                    cJSON_AddStringToObject(t, "artist", label.artist.c_str());
                    cJSON_AddItemToArray(list, t);
                }
                if (paths.size() > n) {
                    cJSON_AddStringToObject(root, "note", "only the first 30 tracks are listed");
                }
                return root;
            });

        mcp.AddTool(
            "self.music.play",
            "Play songs from the deck's own microSD card (the local /music/ library) and show the "
            "MP3 tab: for \"play music / 播放音乐 / 放歌\" and song requests, unless the user asks "
            "for ONLINE music / a song from the internet (then do not call this: use the online "
            "music service instead). Give either `query` (part "
            "of a song title or artist, case-insensitive) or `index` (1-based number from "
            "self.music.list_tracks). With neither, resumes or starts the first track. "
            "The voice session ends right after your short spoken confirmation so the music "
            "starts immediately (the user can say the wake word again after pausing, or tap "
            "TALK). Returns the chosen track.",
            PropertyList({Property("query", kPropertyTypeString, ""),
                          Property("index", kPropertyTypeInteger, 0, 0, 256)}),
            [this](const PropertyList& properties) -> ReturnValue {
                return PlaySdMusic(properties["query"].value<std::string>(), properties["index"].value<int>(),
                                   false);
            });

        mcp.AddTool(
            "self.music.control",
            "Control the MP3 player. action: pause, resume, stop, next, prev, repeat_off, "
            "repeat_all, repeat_one, viz_drive, viz_matrix or viz_city (the visualizer shown "
            "beside the player).",
            PropertyList({Property("action", kPropertyTypeString)}),
            [](const PropertyList& properties) -> ReturnValue {
                auto& player = MusicPlayer::GetInstance();
                std::string action = properties["action"].value<std::string>();
                std::transform(action.begin(), action.end(), action.begin(),
                               [](unsigned char c) { return static_cast<char>(tolower(c)); });
                if (action == "pause") {
                    player.Pause();
                } else if (action == "resume" || action == "play") {
                    Application::GetInstance().EndConversationAfterSpeech();
                    player.Resume();
                } else if (action == "stop") {
                    player.Stop();
                } else if (action == "next") {
                    Application::GetInstance().EndConversationAfterSpeech();
                    player.Next();
                } else if (action == "prev" || action == "previous") {
                    Application::GetInstance().EndConversationAfterSpeech();
                    player.Prev();
                } else if (action == "repeat_off") {
                    player.SetRepeat(MusicPlayer::Repeat::kOff);
                } else if (action == "repeat_all") {
                    player.SetRepeat(MusicPlayer::Repeat::kAll);
                } else if (action == "repeat_one") {
                    player.SetRepeat(MusicPlayer::Repeat::kOne);
                } else if (action == "viz_drive") {
                    Mp3Page::RequestViz(static_cast<int>(Visualizer::Mode::kDrive));
                } else if (action == "viz_matrix") {
                    Mp3Page::RequestViz(static_cast<int>(Visualizer::Mode::kMatrix));
                } else if (action == "viz_city") {
                    Mp3Page::RequestViz(static_cast<int>(Visualizer::Mode::kCity));
                } else {
                    return std::string(
                        "error: action must be pause, resume, stop, next, prev, repeat_off, "
                        "repeat_all, repeat_one, viz_drive, viz_matrix or viz_city");
                }
                return std::string("ok: ") + action;
            });
    }

    // self.tama.*: full voice control of the [ TAMA ] pet (TamaGame does the
    // work under its own lock; nothing here touches LVGL).
    __attribute__((noinline)) void RegisterTamaTools(McpServer& mcp) {
        mcp.AddTool(
            "self.tama.get_status",
            "Get the [ TAMA ] virtual pet's full status: species (+ species_id like egg3_14), stage "
            "(egg, Stage I-VI, Super Ultimate; stage_number), attribute (Vaccine / Data / Virus), "
            "cm (care mistakes), trainings, effort hearts, battles / wins / win_ratio, xp, encounters, "
            "trophies per cup, the field guide, a waiting wild foe, "
            "generation, hunger and happiness (0-5), poop count, sickness, credits, care mistakes, "
            "whether it needs care (alert + reasons), ANYA DAY CARE, its sleep state (awake / "
            "sleeping / napping, lights_on, bedtime window), offline_catch_up (what happened while "
            "the deck was off), evolution (minutes in this stage, care mistakes, steps, minutes to "
            "the next stage), inventory (meals, snacks, supplements, furniture, rooms owned), the placed furniture and relationships "
            "(hearts with each character met, can_mate). Use it to tell the user how their pet is "
            "doing.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                return TamaGame::GetInstance().StatusJson();
            });

        mcp.AddTool(
            "self.tama.care",
            "Take care of the [ TAMA ] virtual pet for the user. action: feed_food (a meal; with "
            "`item` a named meal, e.g. Synth-Noodles, Byte-Burger, Nano-Bento, Katsu-Don, "
            "Wagyu-Skewer, else the best stocked one or the free Cyber-Ration), feed_snack (a "
            "snack that raises happiness; `item` e.g. Neon-Boba, Plasma-Donut, Volt-Candy, "
            "Holo-Mochi, Yuzu-Fizz; unstocked food is bought with credits), pet (a head pat, +1 "
            "happiness at most every 18 s), clean_poop, medicine (cures sickness or a battle "
            "injury, 20 credits, only when sick; clean_room is the same), play, daycare_on / daycare_off (Anya auto-cares offline and "
            "turns the lights off at bedtime), explore (an outing, Stage II+, awake and healthy, "
            "1 hunger heart: `item` = Neon Alley, Akiba Grid, Chrome Docks, Sky-Spire or Undercity "
            "Sewer, else random; the pet is back after 20 min or 300 steps; explore again then "
            "claims the find: an NPC heart, coins, an item or a wild foe for VS; while away it "
            "reports progress; item cancel or action explore_cancel brings it home early), mate (Stage IV+ with 5/5 "
            "hearts; `item` = the partner's name, else the first eligible one; then a new egg "
            "must be chosen with self.tama.select_egg), lights_off / lights_on (at bedtime turn "
            "the lights off, or it costs a care mistake after 30 min; a sleeping pet can't eat or "
            "play), wake (wakes a sleeping pet; counts as a sleep disturbance, and at night it "
            "falls asleep again after 30 min), farewell (after a neglected pet passed away: "
            "says goodbye, then pick a new egg with self.tama.select_egg; credits, trophies and "
            "items stay). Returns what happened.",
            PropertyList({Property("action", kPropertyTypeString), Property("item", kPropertyTypeString, "")}),
            [](const PropertyList& properties) -> ReturnValue {
                std::string action = Lower(properties["action"].value<std::string>());
                const std::string item = properties["item"].value<std::string>();
                static const char* const kActions[] = {
                    "feed_food", "feed_snack", "feed", "pet",     "clean_poop", "clean_room", "medicine", "play",
                    "farewell", "daycare_on", "daycare_off", "explore", "explore_cancel", "mate", "lights_off", "lights_on", "wake"};
                bool known = false;
                for (const char* a : kActions) {
                    known = known || action == a;
                }
                if (!known) {
                    return std::string(
                        "error: action must be feed_food, feed_snack, pet, clean_poop, medicine (or clean_room), "
                        "play, daycare_on, daycare_off, explore, explore_cancel, mate, lights_off, lights_on, wake "
                        "or farewell");
                }
                tama::Result r = TamaGame::GetInstance().Care(action, item);
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });

        RegisterTamaShopTools(mcp);
    }

    __attribute__((noinline)) void RegisterTamaShopTools(McpServer& mcp) {
        mcp.AddTool(
            "self.tama.select_egg",
            "Choose the [ TAMA ] egg: egg = egg_1..egg_7 or its name: neon_bio (Neon Bio-Egg), "
            "chrome_core (Chrome Core-Egg), plasma_ember, tide_circuit, glitch_void, solar_prism, "
            "omega_holo. Use it when there is no pet yet or after mating "
            "(get_status species \"none\"). restart = true replaces a living pet with a brand-new "
            "egg (generation 1; credits, items and relationships reset): only when the user "
            "clearly asks to start over, and confirm with them first.",
            PropertyList({Property("egg", kPropertyTypeString), Property("restart", kPropertyTypeBoolean, false)}),
            [](const PropertyList& properties) -> ReturnValue {
                tama::Result r = TamaGame::GetInstance().SelectEgg(properties["egg"].value<std::string>(),
                                                                   properties["restart"].value<bool>());
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });

        mcp.AddTool(
            "self.tama.shop_equip",
            "The [ TAMA ] shop (5 groups, at most 5 items each per day, rotating daily; a festival "
            "item is featured in season) and bag. action: list (today's shelves, prices, what is "
            "owned), buy (from today's shelf only), equip (place an owned furniture piece, move to an "
            "owned room, eat a food, use a supplement) or unequip (clear the furniture from the room). "
            "category: room (item \"auto\" = seasonal festival room), food, snack, supp (supplements: "
            "Vitamin Drop, Stamina Tea, Electrolyte Drink, Strength Tonic, Protein Bite, Herbal Balm) or "
            "furn (house furniture, one placed in the room: Mini Arcade, Potted Plant, Beanbag "
            "Cushion, Retro TV, Floor Lamp, Bookshelf, and festival pieces such as the Mini "
            "Fireplace); may be empty when the item name says it. item: the name.",
            PropertyList({Property("action", kPropertyTypeString), Property("category", kPropertyTypeString, ""),
                          Property("item", kPropertyTypeString, "")}),
            [](const PropertyList& properties) -> ReturnValue {
                std::string action = Lower(properties["action"].value<std::string>());
                const std::string category = Lower(properties["category"].value<std::string>());
                auto& game = TamaGame::GetInstance();
                if (action == "list" || action == "inventory" || action == "shop") {
                    return game.ShopJson(category);
                }
                tama::Result r = game.ShopEquip(action, category, properties["item"].value<std::string>(), 0);
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });

        RegisterTamaBattleTools(mcp);
    }

    __attribute__((noinline)) void RegisterTamaBattleTools(McpServer& mcp) {
        mcp.AddTool(
            "self.tama.train",
            "Train the [ TAMA ] pet once (Stage II+, awake, not sick; no cooldown). Each session "
            "burns 2 g of weight; a good one fills an effort and a strength heart (max 4), which make "
            "it stronger in battle and "
            "steers Stage III-V evolutions. From Stage III a wild foe may show up (more likely after "
            "many steps today); with fight = true (default) it is fought at once. Returns what happened.",
            PropertyList({Property("fight", kPropertyTypeBoolean, true)}),
            [](const PropertyList& properties) -> ReturnValue {
                tama::Result r = TamaGame::GetInstance().Train(properties["fight"].value<bool>());
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });

        mcp.AddTool(
            "self.tama.battle_wild",
            "Make the [ TAMA ] pet (Stage II+) fight a wild foe: the one a training session found, "
            "else a new one of about its stage. Every battle costs 1 DP (of 10; sleep refills it, a "
            "snack adds 1), burns 4 g and injures the pet 15% of the time (MEDICINE cures it). Power "
            "(base + 4 per strength heart, +32 with the attribute advantage) sets the hit odds. "
            "Battles count toward the win ratio that decides evolutions from Stage IV up and earn XP "
            "and credits. Returns win / loss and the new win ratio.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                tama::Result r = TamaGame::GetInstance().BattleWild();
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });

        mcp.AddTool(
            "self.tama.colosseum",
            "Enter the [ TAMA ] pet in a COLOSSEUM cup and fight every round: cup = rookie (Stage II+, "
            "3 rounds), champion (IV+, 3), ultimate (V+, 4), mega_masters (VI+, 4), or the 2v2 tag "
            "cups tag (IV+, 3) and tag_masters (VI+, 4) where the pet and a CPU partner share 30 HP. "
            "Each round costs 1 DP; a loss or an injury ends the run. Winning gives a trophy and "
            "credits; a Mega Masters trophy is needed for the Super Ultimate evolution.",
            PropertyList({Property("cup", kPropertyTypeString)}),
            [](const PropertyList& properties) -> ReturnValue {
                tama::Result r = TamaGame::GetInstance().Colosseum(properties["cup"].value<std::string>());
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });

        mcp.AddTool(
            "self.tama.adventure",
            "Send the [ TAMA ] pet (Stage II+) through adventure Area 1-7: 3 waves, the last a boss. "
            "Area n opens once Area n - 1 is cleared. Each wave is a battle (1 DP, -4 g, 15% injury "
            "risk); a loss or an injury ends the run. Clearing Area 7 completes the adventure.",
            PropertyList({Property("area", kPropertyTypeInteger, 1, 1, 7)}),
            [](const PropertyList& properties) -> ReturnValue {
                tama::Result r = TamaGame::GetInstance().Adventure(properties["area"].value<int>());
                return std::string(r.ok ? "ok: " : "not done: ") + r.msg;
            });
    }

    // self.audio.*: online radio, podcasts and a user-configured music API
    // (online_audio.h; PR #58: Radio DJ Host Mode removed). The lookups run on
    // their own task; these tools wait a few seconds for them at most.
    __attribute__((noinline)) void RegisterAudioTools() {
        auto& mcp = McpServer::GetInstance();
        auto outcome_json = [this](const OnlineAudio::Outcome& out, const char* kind) -> ReturnValue {
            if (!out.ok) {
                return "error: " + (out.detail.empty() ? std::string("not found") : out.detail);
            }
            if (display_ != nullptr) {
                display_->ShowTab(CyberdeckDisplay::kTabMp3);
            }
            // Let Anya confirm in one short sentence, then close the session so
            // the stream starts right away (as self.music.play does).
            Application::GetInstance().EndConversationAfterSpeech();
            cJSON* root = cJSON_CreateObject();
            cJSON_AddStringToObject(root, "status", out.pending ? "searching, starts by itself" : "playing");
            cJSON_AddStringToObject(root, "type", kind);
            if (!out.title.empty()) cJSON_AddStringToObject(root, "title", out.title.c_str());
            if (!out.artist.empty()) cJSON_AddStringToObject(root, "artist", out.artist.c_str());
            if (!out.detail.empty()) cJSON_AddStringToObject(root, "detail", out.detail.c_str());
            return root;
        };

        mcp.AddTool(
            "self.audio.play_radio",
            "Play live internet radio on the deck (MP3 tab). query: a station name (e.g. Darksynth "
            "Radio, KEXP, BFM, J-Pop Powerplay, Capital FM), a genre (synthwave, cyberpunk, jazz, "
            "lofi, jpop, news...) or a country (Malaysia, Japan, Singapore, Taiwan, UK, USA, or any "
            "other: searched on Radio Browser). Or index: 1-based number of a built-in station "
            "(see the RADIO list). Needs Wi-Fi. Say one short sentence; the radio starts when you "
            "finish. NEXT / PREV then switch stations.",
            PropertyList({Property("query", kPropertyTypeString, ""), Property("index", kPropertyTypeInteger, 0, 0, 64)}),
            [outcome_json](const PropertyList& properties) -> ReturnValue {
                auto out = OnlineAudio::GetInstance().PlayRadio(properties["query"].value<std::string>(),
                                                                properties["index"].value<int>(), 7000);
                return outcome_json(out, "radio");
            });

        mcp.AddTool(
            "self.audio.play_podcast",
            "Play a podcast episode on the deck (iTunes podcast search, then the show's RSS feed; "
            "MP3 episodes). query: the podcast name or topic. episode: 1 = newest (default), 2 = "
            "the one before, ... Needs Wi-Fi. NEXT plays the next older episode.",
            PropertyList({Property("query", kPropertyTypeString), Property("episode", kPropertyTypeInteger, 1, 1, 20)}),
            [outcome_json](const PropertyList& properties) -> ReturnValue {
                auto out = OnlineAudio::GetInstance().PlayPodcast(properties["query"].value<std::string>(),
                                                                  properties["episode"].value<int>(), 8000);
                return outcome_json(out, "podcast");
            });

        // PR #60: registered only when a Music API is configured (NVS, at boot).
        // Without one the device has no online library, so the tool stays out
        // of the list and online song requests go to the voice server's own
        // music service, as before PR #24 (PR #58's microSD fallback hid it).
        play_music_registered_ = OnlineAudio::GetInstance().music_api_configured();
        if (play_music_registered_) {
            mcp.AddTool(
                "self.audio.play_music",
                "Only when the user explicitly asks for ONLINE music (\"play it online\", "
                "\"search the internet for ...\"): search and stream through the user's music API "
                "(NetEase Cloud Music / QQ Music / Kugou / Kuwo / Baidu, set with "
                "self.audio.set_music_api). Songs on the microSD card use self.music.play. "
                "query: song and/or artist, e.g. \"晴天 周杰伦\". NEXT plays the next search result.",
                PropertyList({Property("query", kPropertyTypeString)}),
                [outcome_json](const PropertyList& properties) -> ReturnValue {
                    auto out = OnlineAudio::GetInstance().PlayMusic(properties["query"].value<std::string>(), 7000);
                    return outcome_json(out, "music");
                });
        }

        mcp.AddTool(
            "self.audio.set_music_api",
            "Configure the online music API used by self.audio.play_music (saved on the device). "
            "url: the base URL of the user's own API server, e.g. http://192.168.1.20:3000 for "
            "NeteaseCloudMusicApi, a Meting API, a GD Studio style api.php, or a XiaoZhi music "
            "proxy; empty clears it. type: auto (default), netease, meting, gd or xiaozhi. "
            "source (meting / gd): netease, qq, kugou, kuwo or baidu. Only use a URL the user "
            "gave you.",
            PropertyList({Property("url", kPropertyTypeString, ""), Property("type", kPropertyTypeString, "auto"),
                          Property("source", kPropertyTypeString, "netease")}),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string r = OnlineAudio::GetInstance().SetMusicApi(properties["url"].value<std::string>(),
                                                                       properties["type"].value<std::string>(),
                                                                       properties["source"].value<std::string>());
                if (r.rfind("ok:", 0) == 0 &&
                    play_music_registered_ != OnlineAudio::GetInstance().music_api_configured()) {
                    r += " (self.audio.play_music appears / goes away after the next restart)";
                }
                return r;
            });

    }

    static const char* MusicStateName(MusicPlayer::State state) {
        static const char* const names[] = {"no_sd_card", "scanning", "no_music",
                                            "stopped",    "playing",  "paused"};
        int st = static_cast<int>(state);
        return names[(st >= 0 && st < 6) ? st : 0];
    }

    static std::string Lower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(tolower(c)); });
        return s;
    }

    // Case-insensitive match: file names first (cheap), then tags of the first
    // 64 tracks. Returns a 0-based index or -1.
    static int FindTrack(const std::vector<std::string>& paths, const std::string& query) {
        const std::string q = Lower(query);
        for (size_t i = 0; i < paths.size(); i++) {
            const size_t slash = paths[i].rfind('/');
            const std::string name =
                Lower(slash == std::string::npos ? paths[i] : paths[i].substr(slash + 1));
            if (name.find(q) != std::string::npos) {
                return static_cast<int>(i);
            }
        }
        const size_t n = std::min<size_t>(paths.size(), 64);
        for (size_t i = 0; i < n; i++) {
            auto label = MusicPlayer::DescribeTrack(paths[i], true);
            if (Lower(label.title).find(q) != std::string::npos ||
                Lower(label.artist).find(q) != std::string::npos ||
                Lower(label.artist + " " + label.title).find(q) != std::string::npos) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

private:
    void GetPwrCurrentState() {
        int level = gpio_get_level(PWR_BUTTON_GPIO);
        ESP_LOGI(TAG, "PWR (GPIO16) level at boot: %d (%s)", level,
                 level ? "released, long press armed" : "held, arms on release");
        if (level) {
            pwr_control_enabled_ = true;
        } else {
            StartPwrSampling();  // arms once the power-on press is released
        }
    }

    // Everything that is not needed to draw the first frame starts here, after
    // Application::Initialize() has built the UI and the audio service. Starting
    // background tasks inside the board constructor let them call into the
    // display, codec and Application before those existed.
    // Lock diagnostics + the lock / wake backlight enable (cyberdeck_power.h, PR #46).
    void SetPowerProbes() {
        CyberdeckPower::Probes p;
        p.battery = [this](lockpwr::BatteryMark& m) {
            if (battery_ != nullptr) {
                const BatteryMonitor::Reading r = battery_->Get();
                m.mv = r.millivolts;
                m.raw_mv = r.raw_millivolts;
                m.pct = r.percent;
                m.curve_pct = r.millivolts > 0 ? BatteryMonitor::MillivoltsToPercent(r.millivolts) : -1;
                m.charging = r.charging;
                m.usb = lockpwr::UsbSourceOf(r.usb_host, r.charging);
            }
        };
        // PR #47: the I2S channels behind the codec (both off once both devices
        // are closed; CyberdeckAudioCodec forces it).
        p.i2s_state = [this]() -> const char* {
            return static_cast<CyberdeckAudioCodec*>(GetAudioCodec())->i2s_channel_state();
        };
        p.i2s_ensure_idle = [this]() { static_cast<CyberdeckAudioCodec*>(GetAudioCodec())->EnsureI2sIdle(); };
        p.keep_output = [this](bool keep) {
            static_cast<CyberdeckAudioCodec*>(GetAudioCodec())->SetKeepOutputWithInput(keep);
        };
        p.lock_steps = [](lockpwr::FifoStats& stats, int64_t& steps, bool& fifo) {
            AnyaBehaviorManager::GetInstance().LockStepStats(stats, steps, fifo);
        };
        p.amp = [this]() -> const char* {
            return static_cast<CyberdeckAudioCodec*>(GetAudioCodec())->amp_high() ? "on (EXIO7 high)"
                                                                                   : "off (EXIO7 low)";
        };
        p.wifi = [this]() -> const char* {
            if (!CyberdeckSettings::GetInstance().Get().wifi_enabled || !network_started_) {
                return "off";
            }
            auto& wifi = WifiManager::GetInstance();
            if (!wifi.IsInitialized()) return "off";
            if (wifi.IsConfigMode()) return "pairing";
            return wifi.IsConnected() ? "connected" : "searching";
        };
        p.imu = [this]() -> const char* { return imu_ != nullptr ? imu_->ModeName() : "absent"; };
        p.backlight_duty = []() -> uint32_t {
            CyberdeckBacklight* bl = deck_backlight();
            return bl != nullptr ? bl->duty() : 0;
        };
        p.backlight_enable = [this](bool on) {
            SetExio(EXIO_LCD_BL_EN, on ? 1 : 0, on ? "EXIO1 high (wake)" : "EXIO1 low (locked)");
        };
        p.radio_off = [this]() {
            // Wi-Fi OFF in [ SET ] must leave esp_wifi stopped; stop it again if
            // anything (a reconnect, the portal) brought it back.
            auto& wifi = WifiManager::GetInstance();
            if (!CyberdeckSettings::GetInstance().Get().wifi_enabled && network_started_ && wifi.IsInitialized() &&
                (wifi.IsConnected() || wifi.IsConfigMode())) {
                ESP_LOGW(TAG, "Wi-Fi is OFF in [ SET ] but the radio runs: stopping it");
                if (wifi.IsConfigMode()) wifi.StopConfigAp();
                wifi.StopStation();
            }
        };
        CyberdeckPower::GetInstance().SetProbes(std::move(p));
    }

    void LateInitialize() {
        if (late_init_done_) {
            return;
        }
        late_init_done_ = true;
        // PR #53: warnings from esp-sr's AFE off (errors stay on); the overload
        // shows as UI diag "afe_behind N" (afe_rate_meter.h) instead.
        esp_log_level_set(AFE_LOG_TAG, ESP_LOG_ERROR);
        InitializeSensors();
        // DFS + automatic light sleep, with PM locks that keep full speed while
        // the screen is awake or audio plays (see cyberdeck_power.h).
        CyberdeckPower::GetInstance().Initialize();
        SetPowerProbes();
        Application::GetInstance().GetAudioService().SetEchoTailGuardMs(AUDIO_ECHO_TAIL_GUARD_MS);
        // Realtime listening (device AEC) keeps the mic open while Anya talks;
        // speaker leak into the ES7210 then triggered barge-in mid-sentence.
        // Feed the voice pipeline silence while the speaker plays + the tail.
        Application::GetInstance().GetAudioService().SetMuteInputDuringPlayback(true);
        const bool sd = SdVoice::GetInstance().Mount();
        // NVS mirror on the card: after a full flash (NVS erased) the settings
        // and the pet come back from /sdcard/save/. Before the behavior task
        // starts, which loads the pet and the affection from NVS.
        SaveMirror::GetInstance().RestoreAndStart(sd, [this](int volume) {
            if (display_ != nullptr) {
                display_->ReapplySettings();
            }
            if (volume >= 0) {
                static_cast<CyberdeckAudioCodec*>(GetAudioCodec())->SetOutputVolumeFor(volume, "SD settings restore");
            }
        });
        TamaCache::GetInstance().StartPreload(sd);  // SD art -> PSRAM (Tier 1 then Tier 2), off LVGL
        RpgCache::GetInstance().StartPreload(sd);   // /sdcard/rpg_assets RPGS sprites (Tier 1 first)
        MusicPlayer::GetInstance().Start();  // scans the card; shows "NO SD" without one
        // Online radio / podcasts / music API (lookups on core 0).
        OnlineAudio::GetInstance().Start();
        AnyaBehaviorManager::GetInstance().Start(display_, imu_, battery_);
        SfxPlayer::GetInstance().Start();  // TAMA / RPG sounds (PR #48)
        StartAudioPriorityBoost();
        KeepDrivenPinsInSleep();  // PR #56: after every pin-owning driver is set up
    }

    // PR #56: see kSleepKeepPins. Once, at the end of LateInitialize (display,
    // codec, SD and LEDC have configured their pins by then; only
    // gpio_wakeup_disable would turn the sleep switch back on, and nothing here
    // calls it). The dump shows "SleepSelEn: 0" for each pin (printed after the
    // USB console is up, unlike IDF's early sleep_gpio lines).
    void KeepDrivenPinsInSleep() {
        uint64_t mask = 0;
        int kept = 0;
        for (gpio_num_t pin : kSleepKeepPins) {
            if (gpio_sleep_sel_dis(pin) == ESP_OK) {
                mask |= 1ULL << pin;
                kept++;
            } else {
                ESP_LOGW(TAG, "Sleep GPIO: GPIO%d keeps the isolated sleep state", static_cast<int>(pin));
            }
        }
        ESP_LOGI(TAG,
                 "Sleep GPIO: %d driven / bus pins keep their awake state in light sleep (mask 0x%012llx); "
                 "I2S DIN, battery ADC, EXIO INT and unused pins stay isolated, PWR / BOOT are wake pins",
                 kept, static_cast<unsigned long long>(mask));
        gpio_dump_io_configuration(stdout, mask);
    }

    // PR #48: real-time audio outranks UI rendering (audio_guard.h
    // kPrioBoosts): the AFE / MultiNet task (stock 3, like LVGL) and the Opus
    // decoder (stock 2) lost the CPU to TAMA's full-frame redraws, so
    // AFE(FEED) overflowed and SFX sat undecoded. Both tasks are created by the
    // audio service / the wake word init, so a 2 s esp_timer looks them up
    // until all are boosted, then stops.
    void StartAudioPriorityBoost() {
        esp_timer_create_args_t args = {};
        args.callback = [](void* arg) { static_cast<CyberdeckBoard*>(arg)->ApplyAudioPriorities(); };
        args.arg = this;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "audio_prio";
        args.skip_unhandled_events = true;
        if (esp_timer_create(&args, &prio_timer_) == ESP_OK) {
            esp_timer_start_periodic(prio_timer_, 2 * 1000 * 1000);
        }
    }

    void ApplyAudioPriorities() {
        static_assert(audioguard::kLvglPriority == LVGL_TASK_PRIORITY, "keep audio_guard.h in step with config.h");
        static_assert(audioguard::kFlushPriority == LVGL_FLUSH_TASK_PRIORITY, "keep audio_guard.h in step with config.h");
        static_assert(framepolicy::kFlushPriority == LVGL_FLUSH_TASK_PRIORITY, "keep frame_policy.h in step with config.h");
        static_assert(framepolicy::kLvglPriority == LVGL_TASK_PRIORITY && framepolicy::kLvglCore == LVGL_TASK_CORE,
                      "keep frame_policy.h in step with config.h");
        static_assert(framepolicy::kAudioCore == LVGL_FLUSH_TASK_CORE, "flush task shares the audio core");
        bool all = true;
        for (const auto& boost : audioguard::kPrioBoosts) {
            TaskHandle_t task = xTaskGetHandle(boost.task);
            if (task == nullptr) {
                all = false;
                continue;
            }
            const UBaseType_t before = uxTaskPriorityGet(task);
            if (before < boost.priority) {
                vTaskPrioritySet(task, boost.priority);
                // PR #49: created on core 0 (audio_task_cores.h); "any" here
                // means the build lost the pin and the boost can starve LVGL.
                const BaseType_t core = xTaskGetCoreID(task);
                ESP_LOGI(TAG, "Task %s priority %u -> %u on core %s (LVGL %u on core %d, flush %u)", boost.task,
                         static_cast<unsigned>(before), static_cast<unsigned>(boost.priority),
                         core == tskNO_AFFINITY ? "any" : (core == 0 ? "0" : "1"),
                         static_cast<unsigned>(audioguard::kLvglPriority), LVGL_TASK_CORE,
                         static_cast<unsigned>(audioguard::kFlushPriority));
                if (core != framepolicy::kAudioCore) {
                    ESP_LOGW(TAG, "Task %s is not on core %d: it can preempt the UI", boost.task,
                             framepolicy::kAudioCore);
                }
            }
        }
        if (all && prio_timer_ != nullptr) {
            esp_timer_stop(prio_timer_);
        }
    }

    esp_timer_handle_t prio_timer_ = nullptr;
    esp_timer_handle_t pairing_retry_timer_ = nullptr;  // PR #59 C2
    esp_timer_handle_t net_off_timer_ = nullptr;        // PR #63: Wi-Fi OFF socket wait
    int64_t net_off_since_us_ = 0;                      // PR #63: 0 = no OFF waiting
    bool late_init_done_ = false;
    PowerSaveLevel wifi_ps_level_ = PowerSaveLevel::BALANCED;  // last applied (for the log)

public:
    // Same order as the stock V2 board (I2C -> TCA9554 -> QSPI -> panel ->
    // buttons -> touch -> PWR state -> backlight); the Cyberdeck extras are
    // non-fatal and the background tasks start later in LateInitialize().
    // Buttons in iot_button power-save mode: GPIO interrupt + light-sleep wakeup
    // instead of a 5 ms polling esp_timer, which would keep the chip awake.
    CyberdeckBoard()
        : boot_button_(BOOT_BUTTON_GPIO, false, 0, 0, true),
          pwr_button_(PWR_BUTTON_GPIO, false, PWR_LONG_PRESS_MS, 0, true) {
        InitializeI2c();
        InitializeTca9554();
        CyberdeckSettings::GetInstance().Load();
        InitializeSpi();
        battery_ = new BatteryMonitor();
        if (!battery_->ok()) {
            delete battery_;
            battery_ = nullptr;
        }
        InitializeDisplay();
        InitializeButtons();
        InitializeTouch();
        GetPwrCurrentState();
        // The backlight comes on with the saved brightness (NVS, clamped 10..100 %,
        // so never 0) once the first boot frame is on the panel; see
        // CyberdeckDisplay::StartBootBacklight(). Never tied to the lock state.
        if (display_ != nullptr) {
            display_->StartBootBacklight();
        } else {
            deck_backlight()->SetLevel(
                static_cast<uint8_t>(CyberdeckSettings::GetInstance().Get().brightness));
        }
        RegisterMcpTools();
    }

    // No Wi-Fi icon at all while the radio is switched off in [ SET ] (the
    // stock one showed "Wi-Fi" while the pairing portal still ran).
    const char* GetNetworkStateIcon() override {
        if (!CyberdeckSettings::GetInstance().Get().wifi_enabled || !network_started_) {
            return "";
        }
        return WifiBoard::GetNetworkStateIcon();
    }

    void StartNetwork() override {
        LateInitialize();
        StartPairingRetry();  // PR #59 C2: idle ticks unless pairing with a saved network
        if (battery_ != nullptr) {
            battery_->Start();
        }
        if (!CyberdeckSettings::GetInstance().Get().wifi_enabled) {
            ESP_LOGI(TAG, "Wi-Fi disabled in [ SET ]: staying offline");
            return;
        }
        network_started_ = true;
        WifiBoard::StartNetwork();
    }

    // PR #59 (C2): retry the saved network from pairing mode every
    // kPairingRetryS, only with no phone on the pairing hotspot. Stopping the
    // hotspot raises ConfigModeExit, and WifiBoard runs its normal connect
    // (60 s timeout): success = Connected -> activating -> idle; a timeout
    // re-enters pairing quietly (quiet_config_reentry_).
    void StartPairingRetry() {
        if (pairing_retry_timer_ != nullptr) {
            if (!esp_timer_is_active(pairing_retry_timer_)) {
                esp_timer_start_periodic(pairing_retry_timer_, cyberdeck::kPairingRetryS * 1000000LL);
            }
            return;
        }
        esp_timer_create_args_t args = {};
        args.callback = [](void* arg) {
            auto* self = static_cast<CyberdeckBoard*>(arg);
            Application::GetInstance().Schedule([self]() { self->PairingRetryTick(); });
        };
        args.arg = this;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "pair_retry";
        args.skip_unhandled_events = true;
        if (esp_timer_create(&args, &pairing_retry_timer_) == ESP_OK) {
            esp_timer_start_periodic(pairing_retry_timer_, cyberdeck::kPairingRetryS * 1000000LL);
        }
    }

    // PR #63 (Wi-Fi OFF crash, InstrFetchProhibited at PC 0 in net_audio):
    // StopStation() destroys the station netif, and a socket that still held
    // received Wi-Fi buffers later freed one through the dead netif's NULL free
    // hook. Main task. First call: stop new connections, end the radio stream /
    // lookups after their current read and drop the MQTT client while the netif
    // still exists. True once no socket is open (or after kNetOffWaitMs);
    // false = poll again in kNetOffPollMs.
    bool NetworkSocketsClosed() {
        const int64_t now = esp_timer_get_time();
        if (net_off_since_us_ == 0) {
            net_off_since_us_ = now;
            net::BeginNetworkOff();
            Application::GetInstance().PrepareNetworkDown();
        }
        const int64_t waited_ms = (now - net_off_since_us_) / 1000;
        switch (stream_util::NetOffStepOf(net::Busy(), waited_ms)) {
            case stream_util::NetOffStep::kWait:
                if (StartNetOffTimer()) {
                    return false;
                }
                ESP_LOGW(TAG, "Wi-Fi off: no net_off timer, stopping the station now");
                break;
            case stream_util::NetOffStep::kForce:
                ESP_LOGW(TAG, "Wi-Fi off: a socket is still open after %lld ms, stopping anyway",
                         static_cast<long long>(waited_ms));
                break;
            case stream_util::NetOffStep::kStopNow:
                ESP_LOGI(TAG, "Wi-Fi off: network sockets closed (%lld ms), stopping the station",
                         static_cast<long long>(waited_ms));
                break;
        }
        net_off_since_us_ = 0;
        return true;
    }

    bool StartNetOffTimer() {
        if (net_off_timer_ == nullptr) {
            esp_timer_create_args_t args = {};
            args.callback = [](void* arg) {
                auto* self = static_cast<CyberdeckBoard*>(arg);
                Application::GetInstance().Schedule([self]() {
                    if (self->net_off_since_us_ != 0) {
                        self->ApplyWifi(false);
                    }
                });
            };
            args.arg = this;
            args.dispatch_method = ESP_TIMER_TASK;
            args.name = "net_off";
            if (esp_timer_create(&args, &net_off_timer_) != ESP_OK) {
                net_off_timer_ = nullptr;
                return false;
            }
        }
        esp_timer_stop(net_off_timer_);
        return esp_timer_start_once(net_off_timer_, stream_util::kNetOffPollMs * 1000LL) == ESP_OK;
    }

    // Main task.
    void PairingRetryTick() {
        auto& wifi = WifiManager::GetInstance();
        const bool pairing = in_config_mode_ && wifi.IsConfigMode();
        if (!pairing) {
            return;
        }
        wifi_sta_list_t list = {};
        const int clients = esp_wifi_ap_get_sta_list(&list) == ESP_OK ? list.num : 0;
        const bool saved = !SsidManager::GetInstance().GetSsidList().empty();
        if (!cyberdeck::PairingRetryDue(pairing, CyberdeckSettings::GetInstance().Get().wifi_enabled, saved,
                                        clients)) {
            if (clients > 0) {
                ESP_LOGI(TAG, "Pairing: %d phone(s) on the hotspot, saved-network retry skipped", clients);
            }
            return;
        }
        ESP_LOGI(TAG, "Pairing: retrying the saved network (no phone on the hotspot)");
        quiet_config_reentry_ = true;
        wifi.StopConfigAp();  // ConfigModeExit -> WifiBoard::TryWifiConnect()
    }

    // The application asks for LOW_POWER (MAX_MODEM) whenever it is idle. While
    // the screen is locked with LOCK VOICE WAKE on, keep MIN_MODEM instead so a
    // wake-word session connects quickly; CyberdeckPower re-applies the idle
    // level at every lock / wake.
    // While a voice session's channel is open (listening / speaking), Wi-Fi
    // stays at PERFORMANCE (WIFI_PS_NONE) whatever is asked: modem sleep drops
    // uplink audio and the UDP probe's pongs, and the server then closes the
    // session right after the wake greeting. The application sets PERFORMANCE
    // itself before it opens the channel and LOW_POWER once it is closed.
    // PR #51: "xiao wen" fired 70 ms after "Wake word parked (locked)" and
    // opened a session while locked. Parking is scheduled on the main task, so
    // a detection already queued then is dropped here (mic_parked() is set
    // when the park is decided, before the scheduled stop runs).
    bool ShouldIgnoreWakeWord() override {
        auto& power = CyberdeckPower::GetInstance();
        return power.mic_parked() && power.park_reasons() != 0;
    }

    void SetPowerSaveLevel(PowerSaveLevel level) override {
        auto& app = Application::GetInstance();
        DeviceState state = app.GetDeviceState();
        bool in_session = (state == kDeviceStateConnecting || state == kDeviceStateListening ||
                           state == kDeviceStateSpeaking) &&
                          app.IsAudioChannelOpened();
        if (in_session && level != PowerSaveLevel::PERFORMANCE) {
            ESP_LOGI(TAG, "Wi-Fi power save kept off: voice session open");
            level = PowerSaveLevel::PERFORMANCE;
        } else if (CyberdeckPower::GetInstance().net_streaming() &&
                   level != PowerSaveLevel::PERFORMANCE) {
            // Online radio / podcast / music API playing (CyberdeckPower
            // re-applies the idle level once it stops).
            ESP_LOGI(TAG, "Wi-Fi power save kept off: online stream playing");
            level = PowerSaveLevel::PERFORMANCE;
        } else if (level == PowerSaveLevel::LOW_POWER &&
                   CyberdeckPower::GetInstance().locked_listening()) {
            level = PowerSaveLevel::BALANCED;
        }
        if (level != wifi_ps_level_) {
            ESP_LOGI(TAG, "Wi-Fi power save: %s",
                     level == PowerSaveLevel::PERFORMANCE ? "off (PS_NONE)"
                     : level == PowerSaveLevel::BALANCED  ? "MIN_MODEM"
                                                          : "MAX_MODEM");
            wifi_ps_level_ = level;
        }
        WifiBoard::SetPowerSaveLevel(level);
    }

    AudioCodec* GetAudioCodec() override {
        // Same codec and pins as the stock 3.49 V2 board, but:
        // - CyberdeckAudioCodec drops esp_codec_dev's +3.6 dB DAC boost (it
        //   assumed a 5 V PA rail against the 3.3 V DAC and drove loud peaks
        //   past full scale) and runs every output through a peak limiter
        //   with ~80 % headroom, so TTS no longer clips the small speaker.
        // - The volume curve lifts the middle (esp_codec_dev's default is a
        //   straight -50..0 dB line, leaving 70 % at -15 dB), with a -3 dB
        //   ceiling for the small enclosure: 100 % is -3 dB, 85 % -4.5 dB and
        //   70 % -6 dB. A 150 Hz high-pass in CyberdeckAudioCodec removes the
        //   sub-bass the speaker can't play (it rattled / rasped).
        static CyberdeckAudioCodec audio_codec(
            i2c_bus_, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE, AUDIO_INPUT_GAIN_DB);
        static const bool curve_set = [] {
            static const esp_codec_dev_vol_map_t kCurve[] = {
                {.vol = 1, .db_value = -43.0f},  {.vol = 25, .db_value = -21.0f},
                {.vol = 50, .db_value = -11.0f}, {.vol = 70, .db_value = -6.0f},
                {.vol = 85, .db_value = -4.5f},  {.vol = 100, .db_value = -3.0f},
            };
            bool ok = audio_codec.SetOutputVolumeCurve(kCurve, sizeof(kCurve) / sizeof(kCurve[0]));
            if (!ok) {
                ESP_LOGW(TAG, "Could not set the speaker volume curve; using the default");
            }
            return ok;
        }();
        (void)curve_set;
        // The screen starts awake (rule 18): keep the output open with the
        // input until the first lock (PR #48, CyberdeckPower::SetScreenAwake).
        static const bool keep_set = [] {
            audio_codec.SetKeepOutputWithInput(true);
            return true;
        }();
        (void)keep_set;
        // PR #50: TCA9554 EXIO7 = the speaker amp (audio_guard.h AmpGate): low
        // only while locked with the speaker closed. Read-modify-write through
        // Tca9554Latch (EXIO6, the power hold, is never touched); the readback
        // shows the pin's real level in the log.
        static const bool amp_set = [this] {
            audio_codec.SetAmpControl([this](bool high, const char* why) {
                SetExio(EXIO_AUX, high ? 1 : 0, "EXIO7 (speaker amp)");
                uint8_t out = 0, in = 0;
                if (io_expander_.ok() && io_expander_.ReadBack(&out, &in) == ESP_OK) {
                    ESP_LOGI(TAG, "Speaker amp: EXIO7 %s (%s), readback out 0x%02X pin %s", high ? "high" : "low",
                             why, out, (in & EXIO_AUX) != 0 ? "high" : "low");
                } else {
                    ESP_LOGI(TAG, "Speaker amp: EXIO7 %s (%s), readback failed", high ? "high" : "low", why);
                }
            });
            return true;
        }();
        (void)amp_set;
        return &audio_codec;
    }

    Display* GetDisplay() override { return display_; }

    Backlight* GetBacklight() override { return deck_backlight(); }

    static CyberdeckBacklight* deck_backlight() {
        static CyberdeckBacklight backlight(
            DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT, DISPLAY_BACKLIGHT_LEDC_MODE,
            DISPLAY_BACKLIGHT_LEDC_TIMER, DISPLAY_BACKLIGHT_LEDC_CHANNEL, DISPLAY_BACKLIGHT_PWM_HZ);
        return &backlight;
    }

    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (battery_ == nullptr) {
            return false;
        }
        auto r = battery_->Get();
        if (r.percent < 0) {
            return false;
        }
        level = r.percent;
        charging = r.charging;
        discharging = !r.charging;
        return true;
    }
};

DECLARE_BOARD(CyberdeckBoard);

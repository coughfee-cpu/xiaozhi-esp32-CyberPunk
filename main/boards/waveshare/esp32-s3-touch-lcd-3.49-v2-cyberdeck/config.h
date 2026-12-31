#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

// Waveshare ESP32-S3-Touch-LCD-3.49B V2 (Rev1.1 PCB) - "Cyberdeck Anya" build.
//
// Rev1.1 is electrically identical to ESP32-S3-Touch-LCD-3.49 V2. These pins are
// the V2 wiring (see ../esp32-s3-touch-lcd-3.49-v2): do NOT use the V1 pinout.
//   V1 -> V2: LCD_BL GPIO8 -> GPIO42, GPIO8 becomes TCA9554 EXIO_INT,
//             LCD_RESET moves to TCA9554 EXIO5, backlight enable is TCA9554 EXIO1.

#include <driver/gpio.h>
#include <driver/ledc.h>
#include <driver/spi_master.h>
#include <esp_adc/adc_oneshot.h>
#include "lvgl.h"

// ---------------------------------------------------------------- Audio (ES8311 + ES7210)
#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000
#define AUDIO_INPUT_REFERENCE    true   // ES7210 reference channel feeds the device AEC
#define AUDIO_INPUT_GAIN_DB      24.0f  // ES7210 mic gain (BoxAudioCodec default is 30 dB)
// After Anya speaks, feed the mic as silence until this long after the last
// speaker sample so her own echo tail is not detected as the user's speech.
#define AUDIO_ECHO_TAIL_GUARD_MS 350
// PR #53: esp-sr's "Ringbuffer of AFE(FEED) is full" warning (tag "AFE", the
// tag on the PR #51 log lines) printed ~100 lines/s from audio_input (p8, core
// 0) once the AFE fell behind, which kept it behind. Its level is set to ERROR
// (real AFE errors still print); "afe_behind" in UI diag counts the overload.
#define AFE_LOG_TAG              "AFE"

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_7
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_46
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_15
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_6
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_45

#define AUDIO_CODEC_PA_PIN      GPIO_NUM_NC
#define AUDIO_CODEC_ES8311_ADDR ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR ES7210_CODEC_DEFAULT_ADDR

// ---------------------------------------------------------------- Sensor I2C bus (I2C_NUM_0)
// PCF85063 RTC, QMI8658 IMU, TCA9554PWR IO expander, ES8311 DAC, ES7210 ADC.
#define SENSOR_I2C_SDA_PIN GPIO_NUM_47
#define SENSOR_I2C_SCL_PIN GPIO_NUM_48
#define PCF85063_I2C_ADDR  0x51
#define QMI8658_I2C_ADDR   0x6B

// TCA9554 pins (V2), as bit masks. Driven by Tca9554Latch (tca9554_latch.*),
// which never resets the chip: EXIO6 holds the power on battery, see
// CLAUDE.md rule 20.
#define TCA9554_I2C_ADDR 0x20
#define EXIO_LCD_BL_EN  (1u << 1)
#define EXIO_LCD_RESET  (1u << 5)
#define EXIO_PWR_HOLD   (1u << 6)
#define EXIO_AUX        (1u << 7)
#define EXIO_INT_GPIO   GPIO_NUM_8

// ---------------------------------------------------------------- Touch I2C bus (I2C_NUM_1)
#define TOUCH_I2C_ADDR    0x3B
#define TOUCH_I2C_SDA_PIN GPIO_NUM_17
#define TOUCH_I2C_SCL_PIN GPIO_NUM_18

// ---------------------------------------------------------------- Buttons
#define BOOT_BUTTON_GPIO GPIO_NUM_0
#define PWR_BUTTON_GPIO  GPIO_NUM_16
#define PWR_LONG_PRESS_MS 2000  // hold PWR this long to power off (battery only)
// PWR hold state machine (pwr_hold.h): the pin is sampled every PWR_SAMPLE_MS
// while pressed; a release counts after PWR_RELEASE_DEBOUNCE_MS of "released";
// only a press shorter than PWR_CLICK_MAX_MS locks / wakes; the "Hold to power
// off..." hint shows at PWR_HOLD_CUE_MS; after the power-off starts, EXIO6 is
// kept low until PWR has been released for PWR_OFF_GRACE_MS (then USB-C).
#define PWR_SAMPLE_MS            20
#define PWR_RELEASE_DEBOUNCE_MS  60
#define PWR_CLICK_MAX_MS         800
#define PWR_HOLD_CUE_MS          1200
#define PWR_OFF_GRACE_MS         3000

// ---------------------------------------------------------------- AXS15231B QSPI panel
#define LCD_CS   GPIO_NUM_9
#define LCD_PCLK GPIO_NUM_10
#define LCD_D0   GPIO_NUM_11
#define LCD_D1   GPIO_NUM_12
#define LCD_D2   GPIO_NUM_13
#define LCD_D3   GPIO_NUM_14
#define LCD_RST  GPIO_NUM_NC  // reset is TCA9554 EXIO5 on V2
#define LCD_SPI_HOST SPI3_HOST

// Native panel orientation is portrait 172 x 640. LVGL renders the
// 640 x 172 landscape Cyberdeck UI and rotates it in software.
#define DISPLAY_WIDTH  172
#define DISPLAY_HEIGHT 640
#define DISPLAY_LANDSCAPE_ROTATION LV_DISPLAY_ROTATION_90
// The AXS15231B only takes whole frames over QSPI (RAMWR at row 0, then RAMWRC
// continues), so LVGL renders FULL frames, double-buffered in PSRAM: it draws
// the next frame while a flush task sends the last one. The flush task rotates +
// byte-swaps the frame in 32-row chunks straight into two internal DMA buffers
// (ping-pong), so the QSPI transfer of one chunk overlaps preparing the next.
#define LVGL_FLUSH_CHUNK_ROWS 32
#define LVGL_DMA_BUFF_LEN    (DISPLAY_WIDTH * LVGL_FLUSH_CHUNK_ROWS * 2)  // 11 KB each, x2
#define LVGL_FRAME_BUFF_LEN  (DISPLAY_WIDTH * DISPLAY_HEIGHT * 2)         // 220 KB each, x2 (PSRAM)
// QSPI pixel clock. 40 MHz is what Waveshare's V2 demo and the stock board run;
// a full frame takes ~11 ms at this rate.
#define LCD_QSPI_PCLK_HZ     (40 * 1000 * 1000)

// ANYA mood badge (PR #32): a name that doesn't fit scrolls back and forth at
// this speed, and the badge keeps each mood at least this long.
#define MOOD_SCROLL_PX_PER_S 14
#define MOOD_BADGE_DWELL_MS 1500
// Long subtitles wait this long, then glide up at this many ms per pixel.
#define SUBTITLE_SCROLL_DELAY_MS 2500
#define SUBTITLE_SCROLL_MS_PER_PX 80
#define SUBTITLE_SCROLL_MAX_MS 30000

// TAMA sound effects (PR #32): pet taps, buttons and battle hits at most this
// often; alerts and battle results always play.
#define TAMA_SFX_MIN_GAP_MS 150

// UI cadence (see CLAUDE.md "UI performance rules"). The LVGL tick must be
// fine-grained: at the old 50 ms tick every timer (touch read, refresh) was
// quantized to 50 ms, which was most of the input lag.
#define LVGL_TICK_PERIOD_MS     5
#define LVGL_REFRESH_PERIOD_MS  10   // display refresh timer (renders only when dirty)
#define LVGL_TOUCH_READ_MS      10   // 100 Hz touch polling
#define LVGL_SCROLL_LIMIT       3    // px of drag before a list starts scrolling
#define LVGL_SCROLL_THROW       11   // % slow-down per step after a flick (lower = longer coast)
#define LVGL_TASK_PRIORITY      3    // above anya_behavior (2) / battery (1), below audio_output (4)
#define LVGL_TASK_CORE          1    // audio_input + AFE live on core 0
// PR #49: 6, above the AFE / MultiNet task (5), which now runs on core 0 too
// (frame_policy.h kTaskPlan); below audio_input (8). Mostly blocked on DMA.
#define LVGL_FLUSH_TASK_PRIORITY 6
// Core 0: LVGL renders frame N+1 on core 1 while frame N is rotated + sent here.
#define LVGL_FLUSH_TASK_CORE    0
#define LVGL_FLUSH_TASK_STACK   3072

// Screen lock power (see CLAUDE.md "Screen-lock power"). While locked the
// backlight is off (the panel controller stays on, see LCD_SLEEP_ON_LOCK), LVGL
// stops rendering and its 5 ms tick esp_timer, touch is polled at 12.5 Hz for
// the double-tap unlock, and the chip may enter automatic light sleep.
#define LCD_SLEEP_ON_LOCK          0    // 1 = DISPOFF + SLPIN on lock: broke the panel's charge
                                        // pump on wake in PR #21 (distorted, fading, black), keep 0.
                                        // A/B test: set 1 here (the only change), flash, lock,
                                        // compare "Battery wake" lines; the wake runs SLPOUT ->
                                        // 150 ms settle -> frame -> DISPON (PR #46 path)
#define LCD_SLPOUT_DELAY_MS        150  // settle after SLPOUT before the first frame (only with
                                        // LCD_SLEEP_ON_LOCK 1; lock_power.h kPanelSettleMs)
#define LOCK_TOUCH_READ_MS         80   // touch polling while locked (12.5 Hz): long idle gaps
                                        // for light sleep; a touch must last >= 80 ms to be seen
#define LOCK_DOUBLE_TAP_MS         500  // max time between the two unlock taps (release to release)
#define LOCK_DOUBLE_TAP_PX         45   // max distance between their press points
#define LOCK_TAP_DEBOUNCE_MS       50   // a re-press this soon after a release is the same touch
#define LOCK_TAP_MAX_HOLD_MS       800  // longer touches are not taps
#define LOCK_WAKE_BACKLIGHT_MS     300  // backlight fallback if no frame follows a wake
                                        // (LCD_SLEEP_ON_LOCK 1 adds the 150 ms settle to it)
#define LOCK_DEEP_STANDBY_S        300  // locked this long with no audio: touch polling stops
                                        // (deep standby, PWR wakes); 0 = never
#define LOCK_BACKLIGHT_ENABLE_OFF  1    // TCA9554 EXIO1 (backlight enable) low while locked,
                                        // after the fade; high again first thing on wake
#define LCD_BOOT_BACKLIGHT_MS      1500 // boot backlight fallback if no frame has reached the panel
#define PM_MIN_CPU_FREQ_MHZ        40   // DFS floor (XTAL) when nothing holds a PM lock
#define PM_MAX_CPU_FREQ_MHZ        240
#define LOCK_TICK_MS               1000 // anya_behavior loop while locked (1 Hz; was 2 Hz before
                                        // PR #47, lock_power.h kLockLoopMs)
#define LOCK_FIFO_DRAIN_MS         3000 // QMI8658 FIFO drain while locked (31.25 Hz x 128 = 4.1 s
                                        // deep; lock_power.h kLockFifoDrainMs / FifoDrainSafe)
#define LOCK_SLEEP_CHECK_MS        1000 // display sleep check while locked (500 ms awake)
#define LOCK_SLOW_TICK_S           60   // TAMA + hardware step sync cadence while locked

// Landscape logical resolution seen by the UI.
#define CYBERDECK_UI_WIDTH      640
#define CYBERDECK_UI_HEIGHT     172
#define CYBERDECK_STATUS_HEIGHT 22
#define CYBERDECK_VIEW_HEIGHT   (CYBERDECK_UI_HEIGHT - CYBERDECK_STATUS_HEIGHT)  // 150
// City Hub (PR #64): the tab strip leaves the top bar; a 640 x 150 city picture
// with five building hitboxes opens each view, and every view has a "< HUB"
// sign at the top bar's left (hub_layout.h). 0 = the old 5-tab top bar.
#define CYBERDECK_HUB_UI        1

// ---------------------------------------------------------------- Backlight (V2: GPIO42)
// A dedicated LEDC timer/channel. LEDC_TIMER_0 / LEDC_CHANNEL_0 are what the
// shared PwmBacklight helper claims; the ES8311 MCLK on GPIO7 is produced by
// the I2S peripheral. Keeping the backlight on TIMER_1 / CHANNEL_1 means no
// other helper can retune the backlight frequency underneath us.
#define DISPLAY_BACKLIGHT_PIN           GPIO_NUM_42
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT true
#define DISPLAY_BACKLIGHT_LEDC_MODE     LEDC_LOW_SPEED_MODE
#define DISPLAY_BACKLIGHT_LEDC_TIMER    LEDC_TIMER_1
#define DISPLAY_BACKLIGHT_LEDC_CHANNEL  LEDC_CHANNEL_1
#define DISPLAY_BACKLIGHT_PWM_HZ        25000
#define BACKLIGHT_MIN_DUTY_PERCENT      40     // UI 10 % -> 40 % duty; 0 % only for screen-off
#define BACKLIGHT_DEFAULT_PERCENT       75

// ---------------------------------------------------------------- Battery sense (GPIO4 = ADC1_CH3)
#define BATTERY_ADC_GPIO    GPIO_NUM_4
#define BATTERY_ADC_UNIT    ADC_UNIT_1
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_3
// Board divider: VBAT -> 200k -> GPIO4 -> 100k -> GND (x3). Confirm against a
// multimeter on your unit and adjust if the reading is off.
#define BATTERY_DIVIDER_RATIO 3.0f
// Same x3 divider and curve-fitting calibration as Waveshare's own V2 ADC demo
// (01_ADC_Test: adc_cali_raw_to_voltage(...) * 3).
#define BATTERY_EMPTY_MV      3250   // resting cell voltage shown as 0 %
#define BATTERY_FULL_MV       4200
#define BATTERY_BURST_SAMPLES 32     // ADC reads per poll; the 8 highest/lowest are dropped
#define BATTERY_POLL_MS       5000
#define BATTERY_EMA_ALPHA     0.15f  // per poll: ~30 s time constant, rides out speaker sag
// While charging the cell reads ~0.1 V above its resting voltage; subtract it so
// the percentage does not jump the moment USB-C is plugged in.
#define BATTERY_CHARGE_OFFSET_MV 100
#define BATTERY_LOW_PERCENT   15

// FreeRTOS task stacks (bytes). Generous on purpose: these tasks format text,
// write NVS and call into LVGL/ESP-SR helpers.
#define BATTERY_TASK_STACK    6144
#define ANYA_TASK_STACK       8192
#define SD_VOICE_TASK_STACK   8192
#define LVGL_PORT_TASK_STACK  8192
#define MUSIC_TASK_STACK      12288  // PSRAM (decoder)
#define MUSIC_WRITER_TASK_STACK 8192 // internal (ring -> I2S, may open the ES8311)
#define MUSIC_TASK_CORE       1      // AudioInput is pinned to core 0
#define MUSIC_DECODE_PRIORITY 6      // above LVGL (3), its flush task (4) and the AFE task (3)
#define MUSIC_WRITER_PRIORITY 7      // below AudioInput (8)
// Online audio (net_stream.cc / online_audio.cc): both on core 0, away from
// LVGL rendering and the music decoder / writer on core 1. PSRAM stacks (TLS
// handshakes and JSON need room; nothing here runs with the cache disabled).
#define NET_STREAM_TASK_STACK      12288  // HTTP(S) stream fetch -> 128 KB PSRAM ByteRing
#define NET_STREAM_TASK_PRIORITY   4
#define NET_STREAM_TASK_CORE       0
#define ONLINE_AUDIO_TASK_STACK    16384  // lookups: music API / Radio Browser / iTunes + RSS
#define ONLINE_AUDIO_TASK_PRIORITY 2
#define ONLINE_AUDIO_TASK_CORE     0

// ---------------------------------------------------------------- MicroSD (SDMMC 1-bit)
// The slot is wired CLK=41, CMD=39, D0=40, D3/CS=38. SDMMC 1-bit mode needs
// only CLK/CMD/D0, so GPIO38 is never configured (the SPI-mode driver used to
// reserve it as CS and again on cleanup, which logged "conflict found for
// GPIO[38]").
#define SD_PIN_CLK    GPIO_NUM_41
#define SD_PIN_CMD    GPIO_NUM_39
#define SD_PIN_D0     GPIO_NUM_40
#define SD_MOUNT_POINT "/sdcard"

#endif  // _BOARD_CONFIG_H_

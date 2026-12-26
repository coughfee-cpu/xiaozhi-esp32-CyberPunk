#ifndef CYBERDECK_AUDIO_CODEC_H
#define CYBERDECK_AUDIO_CODEC_H

#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <vector>

#include <driver/i2c_master.h>
#include <driver/i2s_common.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "codecs/box_audio_codec.h"
#include "lock_power.h"

// Peak limiter for the small enclosure speaker. Every sample that reaches the
// ES8311 (XiaoZhi TTS, MP3 player, SD voice clips) goes through OutputData(),
// so this one place keeps all of them out of clipping.
//
// - Ceiling: kCeiling of digital full scale (~80 %, about -1.9 dBFS), the
//   headroom that keeps loud TTS peaks from distorting the speaker.
// - Attack is instant (gain drops on the very sample that would exceed the
//   ceiling, so nothing ever clips), release is ~60 ms, so quiet passages
//   come back to full level without pumping.
// - Gain is Q15 fixed point; cost is a few integer ops per sample.
class PeakLimiter {
public:
    static constexpr int32_t kCeiling = 26214;  // 0.80 * 32768

    explicit PeakLimiter(int sample_rate = 24000) { SetSampleRate(sample_rate); }

    void SetSampleRate(int sample_rate) {
        // Recover ~1/e of the gap to unity every ~60 ms.
        int samples = sample_rate > 0 ? sample_rate * 60 / 1000 : 1440;
        release_step_ = samples > 0 ? 32768 / samples + 1 : 23;
    }

    void Process(int16_t* data, size_t count) {
        for (size_t i = 0; i < count; i++) {
            const int32_t x = data[i];
            const int32_t mag = x < 0 ? -x : x;
            // Instant attack: never let |x * gain| exceed the ceiling.
            if (mag * gain_ > kCeiling * 32768) {
                gain_ = (kCeiling * 32768) / mag;
            }
            data[i] = static_cast<int16_t>((x * gain_) >> 15);
            // Release toward unity.
            if (gain_ < 32768) {
                gain_ += ((32768 - gain_) * release_step_) >> 15;
                if (gain_ > 32768) {
                    gain_ = 32768;
                }
                if (gain_ < 32768 && ((32768 - gain_) * release_step_) >> 15 == 0) {
                    gain_++;  // make sure the release always finishes
                }
            }
        }
    }

private:
    int32_t gain_ = 32768;  // Q15, 32768 = unity
    int32_t release_step_ = 23;
};

// 1st-order high-pass (~150 Hz) for the small enclosure speaker: it cannot
// reproduce sub-bass, and trying to only makes the cone rattle ("rasp").
//   y[n] = a * (y[n-1] + x[n] - x[n-1]),  a = 1 / (1 + 2*pi*fc/fs)
// -3 dB at fc, -6 dB/octave below it. Q15 fixed point; DC is removed too.
class HighPass150 {
public:
    static constexpr int kCutoffHz = 150;

    explicit HighPass150(int sample_rate = 24000) {
        const double fs = sample_rate > 0 ? sample_rate : 24000;
        const double a = 1.0 / (1.0 + 2.0 * 3.14159265358979 * kCutoffHz / fs);
        a_ = static_cast<int32_t>(a * 32768.0 + 0.5);  // 24 kHz: 31529 (0.962)
    }

    void Process(int16_t* data, size_t count) {
        for (size_t i = 0; i < count; i++) {
            const int32_t x = data[i];
            // y is kept with 4 extra fractional bits so the feedback loop
            // doesn't drift on rounding.
            y_ = static_cast<int32_t>((static_cast<int64_t>(a_) * (y_ + ((x - x_prev_) << 4))) >> 15);
            x_prev_ = x;
            int32_t out = y_ >> 4;
            data[i] = static_cast<int16_t>(out > 32767 ? 32767 : (out < -32768 ? -32768 : out));
        }
    }

private:
    int32_t a_ = 31529;
    int32_t x_prev_ = 0;
    int32_t y_ = 0;  // Q4
};

// ES8311 cold reset, run before BoxAudioCodec configures the chip.
//
// esp_restart() resets the ESP32-S3 but not the ES8311: its clock manager and
// DAC state machines keep running on whatever they held, and esp_codec_dev's
// open sequence only sets CSM_ON (REG00 = 0x80) without resetting them. After
// a soft reboot the speaker then crackled at random until a full power-off.
// REG00 = 0x1F resets the digital, clock-manager, master, ADC and DAC blocks;
// REG00 = 0x00 releases them, and the normal init follows.
//
// It is a base class listed before BoxAudioCodec, so it runs first (bases are
// built in declaration order), while I2S isn't clocking the chip yet.
class Es8311ColdReset {
protected:
    Es8311ColdReset(void* i2c_master_handle, uint8_t es8311_addr) {
        auto bus = static_cast<i2c_master_bus_handle_t>(i2c_master_handle);
        if (bus == nullptr) {
            return;
        }
        i2c_device_config_t cfg = {};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = es8311_addr >> 1;  // esp_codec_dev uses 8-bit addresses
        cfg.scl_speed_hz = 100 * 1000;
        i2c_master_dev_handle_t dev = nullptr;
        if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) {
            ESP_LOGW("CyberdeckCodec", "ES8311 cold reset skipped (no I2C device)");
            return;
        }
        // Same I2C noise-immunity write the driver starts with; the first
        // write to a freshly reset ES8311 sometimes fails, so it is repeated.
        Write(dev, 0x44, 0x08);
        Write(dev, 0x44, 0x08);
        bool ok = Write(dev, 0x00, 0x1F);  // REG00: reset all blocks
        vTaskDelay(2);                     // >= 10 ms at the 100 Hz tick
        ok = Write(dev, 0x00, 0x00) && ok;  // REG00: release
        i2c_master_bus_rm_device(dev);
        ESP_LOGI("CyberdeckCodec", "ES8311 cold reset %s", ok ? "done" : "failed");
    }

private:
    static bool Write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
        uint8_t buf[2] = {reg, value};
        return i2c_master_transmit(dev, buf, sizeof(buf), 50) == ESP_OK;
    }
};

// BoxAudioCodec (ES8311 + ES7210) with the high-pass + limiter on the output
// path (high-pass first, so the limiter sees what the speaker will play).
//
// It is also built with pa_voltage = codec_dac_voltage = 3.3 V. With the stock
// 5.0 V, esp_codec_dev adds 20*log10(5.0/3.3) = +3.6 dB of ES8311 DAC gain to
// "match" the PA rail, so any setting above about -3.6 dB drove the DAC past
// digital full scale and loud TTS peaks clipped ("blown speaker"). Without
// that boost, 100 % volume is 0 dB at the DAC: one step (3.6 dB) below the old
// maximum and never clipping.
//
// Each time the output is switched on, one I2S DMA ring (60 ms) of silence is
// written first, so the freshly started DAC ramps in from zeros instead of
// whatever the DMA buffers held, and the filter / limiter state is cleared.
class CyberdeckAudioCodec : private Es8311ColdReset, public BoxAudioCodec {
public:
    CyberdeckAudioCodec(void* i2c_master_handle, int input_sample_rate, int output_sample_rate,
                        gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout,
                        gpio_num_t din, gpio_num_t pa_pin, uint8_t es8311_addr,
                        uint8_t es7210_addr, bool input_reference, float input_gain)
        : Es8311ColdReset(i2c_master_handle, es8311_addr),
          BoxAudioCodec(i2c_master_handle, input_sample_rate, output_sample_rate, mclk, bclk, ws,
                        dout, din, pa_pin, es8311_addr, es7210_addr, input_reference, input_gain,
                        /*reference_gain_channel=*/-1, /*reference_gain=*/0.0f,
                        /*pa_voltage=*/3.3f),
          high_pass_(output_sample_rate),
          limiter_(output_sample_rate),
          i2c_bus_(static_cast<i2c_master_bus_handle_t>(i2c_master_handle)),
          es7210_addr_(es7210_addr) {}

    // The ES7210 is closed while the screen is locked (rule 20). After a long
    // standby, check that it answers with its chip id when the mic comes back
    // (lock_power.h Es7210Healthy) and close / reopen it once if it doesn't,
    // so a mic that lost its state never leaves the wake word deaf.
    void EnableInput(bool enable) override {
        std::lock_guard<std::mutex> lock(power_mutex_);
        const bool was_enabled = input_enabled();
        BoxAudioCodec::EnableInput(enable);
        if (!enable) {
            if (was_enabled) {
                ForceI2sOffIfIdleLocked();
            }
            return;
        }
        if (was_enabled || !input_enabled()) {
            return;
        }
        i2s_forced_off_ = false;
        if (Es7210Ok()) {
            return;
        }
        ESP_LOGW("CyberdeckCodec", "ES7210 chip id check failed after enable: re-initialising");
        BoxAudioCodec::EnableInput(false);
        vTaskDelay(2);
        BoxAudioCodec::EnableInput(true);
        ESP_LOGI("CyberdeckCodec", "ES7210 re-init %s", Es7210Ok() ? "ok" : "failed (mic may be silent)");
    }

    // PR #47: both I2S channels are off (no "i2s_driver" PM lock) once both
    // codec devices are closed. Diagnostics read this.
    const char* i2s_channel_state() const {
        return input_enabled() || output_enabled() ? "running"
               : i2s_forced_off_                     ? "off (verified)"
                                                     : "unverified";
    }
    int i2s_forced_releases() const { return i2s_forced_releases_; }
    // Locked + both devices closed but not verified yet (e.g. a device that was
    // never opened since boot, whose channel BoxAudioCodec enabled itself):
    // CyberdeckPower calls this from the main task.
    void EnsureI2sIdle() {
        std::lock_guard<std::mutex> lock(power_mutex_);
        if (!i2s_forced_off_) {
            ForceI2sOffIfIdleLocked();
        }
    }

    void OutputData(std::vector<int16_t>& data) override {
        // Callers (AudioService output task, music writer, SD voice) never
        // write at the same time: the music player and SD voice hold while
        // XiaoZhi owns the speaker (CLAUDE.md 0.2 rule 9).
        high_pass_.Process(data.data(), data.size());
        limiter_.Process(data.data(), data.size());
        BoxAudioCodec::OutputData(data);
    }

    void EnableOutput(bool enable) override {
        std::lock_guard<std::mutex> lock(power_mutex_);
        bool was_enabled = output_enabled();
        BoxAudioCodec::EnableOutput(enable);
        if (!enable) {
            if (was_enabled) {
                ForceI2sOffIfIdleLocked();
            }
            return;
        }
        if (!was_enabled && output_enabled()) {
            i2s_forced_off_ = false;
            high_pass_ = HighPass150(output_sample_rate());
            limiter_ = PeakLimiter(output_sample_rate());
            std::vector<int16_t> silence(AUDIO_CODEC_DMA_DESC_NUM * AUDIO_CODEC_DMA_FRAME_NUM, 0);
            BoxAudioCodec::OutputData(silence);
        }
    }

private:
    // Both codec devices closed: disable both I2S channels whatever
    // esp_codec_dev did (lock_power.h I2sChannels). BoxAudioCodec enabled them
    // itself at creation, and opening the input re-enables TX as the duplex
    // clock master; esp_codec_dev only disables what it enabled, so a channel
    // (and its "i2s_driver" APB_FREQ_MAX PM lock) could outlive both devices.
    // The ES8311 DAC was already muted / put in standby by esp_codec_dev_close
    // (no PA pin on this board), so nothing pops. RX first: TX is the clock
    // master. The next EnableInput / EnableOutput reopens through
    // esp_codec_dev, which enables the channel(s) it needs again (24 kHz, the
    // high-pass and limiter reset, the ES7210 check: all unchanged).
    void ForceI2sOffIfIdleLocked() {
        if (input_enabled() || output_enabled()) {
            return;
        }
        // i2s_channel_disable() logs an error for a channel that is already
        // off ("not enabled yet"): expected here, so keep the log quiet.
        const esp_log_level_t level = esp_log_level_get("i2s_common");
        esp_log_level_set("i2s_common", ESP_LOG_NONE);
        const bool rx = rx_handle_ != nullptr && i2s_channel_disable(rx_handle_) == ESP_OK;
        const bool tx = tx_handle_ != nullptr && i2s_channel_disable(tx_handle_) == ESP_OK;
        esp_log_level_set("i2s_common", level);
        i2s_forced_off_ = true;
        if (rx || tx) {
            i2s_forced_releases_ += (rx ? 1 : 0) + (tx ? 1 : 0);
            ESP_LOGW("CyberdeckCodec", "Codecs closed but I2S%s%s still enabled: disabled now (i2s_driver PM lock%s released)",
                     rx ? " RX" : "", tx ? " TX" : "", rx && tx ? "s" : "");
        } else {
            ESP_LOGI("CyberdeckCodec", "Codecs closed: I2S RX + TX already off");
        }
    }

    bool Es7210Ok() {
        if (i2c_bus_ == nullptr) {
            return true;  // nothing to check with
        }
        i2c_device_config_t cfg = {};
        cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
        cfg.device_address = es7210_addr_ >> 1;  // esp_codec_dev uses 8-bit addresses
        cfg.scl_speed_hz = 100 * 1000;
        i2c_master_dev_handle_t dev = nullptr;
        if (i2c_master_bus_add_device(i2c_bus_, &cfg, &dev) != ESP_OK) {
            return true;  // can't check: assume the driver's own init held
        }
        // One register per read (no reliance on address auto-increment).
        uint8_t id[2] = {0, 0};
        bool read = true;
        for (int i = 0; i < 2; i++) {
            const uint8_t reg = static_cast<uint8_t>(lockpwr::kEs7210IdReg + i);
            read = i2c_master_transmit_receive(dev, &reg, 1, &id[i], 1, 50) == ESP_OK && read;
        }
        i2c_master_bus_rm_device(dev);
        const bool ok = lockpwr::Es7210Healthy(read, id[0], id[1]);
        ESP_LOGI("CyberdeckCodec", "ES7210 id %02X %02X%s", id[0], id[1], ok ? "" : " (unexpected)");
        return ok;
    }

    HighPass150 high_pass_;
    PeakLimiter limiter_;
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    uint8_t es7210_addr_ = 0;
    std::mutex power_mutex_;  // EnableInput / EnableOutput run on different tasks
    bool i2s_forced_off_ = false;
    int i2s_forced_releases_ = 0;
};

#endif  // CYBERDECK_AUDIO_CODEC_H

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
#include <esp_timer.h>

#include <atomic>
#include <functional>

#include "audio_guard.h"
#include "frame_policy.h"
#include "codecs/box_audio_codec.h"
#include "lock_power.h"
#include "volume_book.h"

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

    bool at_rest() const { return gain_ == 32768; }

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

    // Fed zeros, the output is within 1 LSB of zero (the Q4 tail can stick at
    // -1 with the arithmetic shift); Settle() then drops that tail.
    bool at_rest() const { return x_prev_ == 0 && y_ >= -16 && y_ < 16; }
    void Settle() { y_ = 0; }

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

    // PR #75 (rule 63): every committed volume change lands here (SET slider,
    // SD restore, the assistant's self.audio_speaker.set_volume). It logs
    // "Volume changed: old -> new (reason)" and bumps volume_gen(), which the
    // display polls to refresh the SET slider and the cfg copy. Previews while
    // dragging use ApplyOutputVolume (no log, no NVS).
    void SetOutputVolume(int volume) override {
        volume = volumebook::Clamp(volume);
        const int old = output_volume_;
        const char* reason = volumebook::ReasonOr(volume_reason_.exchange(nullptr));
        BoxAudioCodec::SetOutputVolume(volume);
        if (old != volume) {
            ESP_LOGI("CyberdeckCodec", "Volume changed: %d -> %d (%s)", old, volume, reason);
        }
        volume_gen_.fetch_add(1);
    }
    void SetOutputVolumeFor(int volume, const char* reason) {
        volume_reason_.store(reason);
        SetOutputVolume(volume);
    }
    uint32_t volume_gen() const { return volume_gen_.load(); }

    // PR #48: every open / close runs an audio_guard.h plan under power_mutex_:
    // TX (the duplex clock master) is configured before RX, so esp_codec_dev
    // never re-slots TX under a running TDM RX; channels PR #47 forced off are
    // enabled again just before esp_codec_dev's open disables them (no
    // "channel has not been enabled yet" errors); and while the screen is awake
    // the output stays open as long as the input runs (no mid-stream TX
    // reconfiguration on the first sound, SFX start at once).
    //
    // The ES7210 is closed while the screen is locked (rule 20). After a long
    // standby, check that it answers with its chip id when the mic comes back
    // (lock_power.h Es7210Healthy) and close / reopen it once if it doesn't,
    // so a mic that lost its state never leaves the wake word deaf.
    void EnableInput(bool enable) override {
        std::lock_guard<std::mutex> lock(power_mutex_);
        const audioguard::DuplexState state = DuplexStateLocked();
        if (!enable) {
            RunPlanLocked(audioguard::PlanCloseInput(state));
            return;
        }
        if (state.in_open) {
            return;
        }
        RunPlanLocked(audioguard::PlanOpenInput(state));
        if (!input_enabled()) {
            return;
        }
        pacer_.Reset(esp_timer_get_time());
        if (Es7210Ok()) {
            return;
        }
        ESP_LOGW("CyberdeckCodec", "ES7210 chip id check failed after enable: re-initialising");
        BoxAudioCodec::EnableInput(false);
        vTaskDelay(2);
        EnsureChannelLocked(rx_handle_);
        EnsureChannelLocked(tx_handle_);
        BoxAudioCodec::EnableInput(true);
        ESP_LOGI("CyberdeckCodec", "ES7210 re-init %s", Es7210Ok() ? "ok" : "failed (mic may be silent)");
    }

    // Screen awake (CyberdeckPower::SetScreenAwake): keep the output open with
    // the input. Off while locked, so the codecs still close (rule 20, PR #47).
    void SetKeepOutputWithInput(bool keep) { keep_output_.store(keep); }

    // PR #50: the speaker amp control (TCA9554 EXIO7, audio_guard.h AmpGate).
    // `pin(high)` writes the expander (read-modify-write, EXIO6 untouched). Set
    // once by the board before any output opens.
    void SetAmpControl(std::function<void(bool high, const char* why)> pin) {
        std::lock_guard<std::mutex> lock(power_mutex_);
        amp_pin_ = std::move(pin);
    }
    bool amp_high() {
        std::lock_guard<std::mutex> lock(power_mutex_);
        return amp_.pin_high();
    }
    // MCP self.cyberdeck.speaker_amp_test: hold EXIO7 low (true) / release it
    // back to what the output wants (false). Low must silence the speaker.
    void AmpTest(bool low) {
        std::lock_guard<std::mutex> lock(power_mutex_);
        const bool was = amp_.pin_high();
        amp_.test_low = low;
        if (amp_.pin_high() != was && amp_pin_) {
            amp_pin_(amp_.pin_high(), low ? "amp test: forced low" : "amp test over");
        }
    }

    // audio_input (prio 8, core 0) reads through here. BoxAudioCodec::Read
    // returns 0 for a failed / closed read; either way the task sleeps instead
    // of spinning, and reads that run ahead of the wall clock (a broken RX
    // clock) are paced back to real time (audio_guard.h InputPacer).
    int Read(int16_t* dest, int samples) override {
        const int got = BoxAudioCodec::Read(dest, samples);
        if (got <= 0) {
            vTaskDelay(audioguard::SleepTicks(pacer_.OnError(), configTICK_RATE_HZ));
            return 0;
        }
        const int channels = input_channels() > 0 ? input_channels() : 1;
        const int64_t now = esp_timer_get_time();
        const int sleep_ms = pacer_.OnRead(now, static_cast<uint32_t>(got / channels),
                                           static_cast<uint32_t>(input_sample_rate()));
        if (sleep_ms > 0) {
            if (now - last_pace_log_us_ > 10 * 1000 * 1000) {
                last_pace_log_us_ = now;
                ESP_LOGW("CyberdeckCodec", "audio_input ran ahead of real time: paced %d ms (throttled %u, errors %u)",
                         sleep_ms, static_cast<unsigned>(pacer_.throttled()), static_cast<unsigned>(pacer_.errors()));
            }
            vTaskDelay(audioguard::SleepTicks(sleep_ms, configTICK_RATE_HZ));
        }
        return got;
    }
    uint32_t input_throttled() const { return pacer_.throttled(); }
    uint32_t input_errors() const { return pacer_.errors(); }
    uint32_t i2s_reenabled() const { return reenabled_.load(); }
    uint32_t output_close_deferred() const { return deferred_.load(); }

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
        // PR #56 (T1): a speaker output never opened since boot has no
        // kCloseOutput step, so EXIO7 stayed high through the lock. Both devices
        // closed + locked (keep_output off): drop it here too. The next open
        // raises it again (20 ms settle + 60 ms silence, kOpenOutput).
        if (!input_enabled() && !output_enabled() && amp_.OnOutputClosing(keep_output_.load()) && amp_pin_) {
            amp_pin_(false, "locked, speaker never opened");
        }
    }

    void OutputData(std::vector<int16_t>& data) override {
        // Callers (AudioService output task, music writer, SD voice) never
        // write at the same time: the music player and SD voice hold while
        // XiaoZhi owns the speaker (CLAUDE.md 0.2 rule 9).
        // PR #49 idle fast path: silence with both filters at rest stays
        // silence; skip the per-sample work (the speaker stays open while awake).
        if (high_pass_.at_rest() && limiter_.at_rest() && framepolicy::AllZero(data.data(), data.size())) {
            high_pass_.Settle();
        } else {
            high_pass_.Process(data.data(), data.size());
            limiter_.Process(data.data(), data.size());
        }
        BoxAudioCodec::OutputData(data);
    }

    void EnableOutput(bool enable) override {
        std::lock_guard<std::mutex> lock(power_mutex_);
        const audioguard::DuplexState state = DuplexStateLocked();
        RunPlanLocked(enable ? audioguard::PlanOpenOutput(state) : audioguard::PlanCloseOutput(state));
    }

private:
    audioguard::DuplexState DuplexStateLocked() const {
        audioguard::DuplexState st;
        st.in_open = input_enabled();
        st.out_open = output_enabled();
        st.keep_output = keep_output_.load();
        return st;
    }

    void RunPlanLocked(const audioguard::Plan& plan) {
        using audioguard::Step;
        for (int i = 0; i < plan.count; i++) {
            switch (plan.steps[i]) {
                case Step::kEnsureTx:
                    EnsureChannelLocked(tx_handle_);
                    break;
                case Step::kEnsureRx:
                    EnsureChannelLocked(rx_handle_);
                    break;
                case Step::kOpenOutput:
                    BoxAudioCodec::EnableOutput(true);
                    if (output_enabled()) {
                        i2s_forced_off_ = false;
                        high_pass_ = HighPass150(output_sample_rate());
                        limiter_ = PeakLimiter(output_sample_rate());
                        // PR #50: DAC biased first, then the amp, then a short
                        // settle; the 60 ms of silence below plays before any
                        // audio, so the first word is never clipped.
                        if (amp_.OnOutputOpened() && amp_pin_) {
                            amp_pin_(true, "speaker open");
                            vTaskDelay(audioguard::SleepTicks(audioguard::kAmpSettleMs, configTICK_RATE_HZ));
                        }
                        std::vector<int16_t> silence(AUDIO_CODEC_DMA_DESC_NUM * AUDIO_CODEC_DMA_FRAME_NUM, 0);
                        BoxAudioCodec::OutputData(silence);
                    }
                    break;
                case Step::kOpenInput:
                    BoxAudioCodec::EnableInput(true);
                    if (input_enabled()) {
                        i2s_forced_off_ = false;
                    }
                    break;
                case Step::kCloseInput:
                    BoxAudioCodec::EnableInput(false);
                    break;
                case Step::kCloseOutput:
                    // PR #50: amp off before the DAC powers down (no pop). Only a
                    // real close gets here (locked; awake closes are deferred).
                    if (amp_.OnOutputClosing(keep_output_.load()) && amp_pin_) {
                        amp_pin_(false, "locked, speaker closed");
                    }
                    BoxAudioCodec::EnableOutput(false);
                    break;
                case Step::kDeferClose:
                    deferred_.fetch_add(1);
                    break;
                case Step::kForceOff:
                    ForceI2sOffIfIdleLocked();
                    break;
            }
        }
    }

    // Enable a channel that is off (PR #47 forced it off, or esp_codec_dev's
    // close disabled it) right before esp_codec_dev's open disables it again.
    // An already running channel returns "already enabled": expected, quiet.
    void EnsureChannelLocked(i2s_chan_handle_t handle) {
        if (handle == nullptr) {
            return;
        }
        const esp_log_level_t level = esp_log_level_get("i2s_common");
        esp_log_level_set("i2s_common", ESP_LOG_NONE);
        const bool enabled = i2s_channel_enable(handle) == ESP_OK;
        esp_log_level_set("i2s_common", level);
        if (enabled) {
            reenabled_.fetch_add(1);
        }
    }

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
    std::atomic<bool> keep_output_{false};
    std::atomic<uint32_t> reenabled_{0};
    std::atomic<uint32_t> deferred_{0};
    audioguard::AmpGate amp_;  // power_mutex_
    std::function<void(bool high, const char* why)> amp_pin_;  // power_mutex_
    audioguard::InputPacer pacer_;  // audio_input task only
    int64_t last_pace_log_us_ = 0;
    std::atomic<const char*> volume_reason_{nullptr};
    std::atomic<uint32_t> volume_gen_{0};
};

#endif  // CYBERDECK_AUDIO_CODEC_H

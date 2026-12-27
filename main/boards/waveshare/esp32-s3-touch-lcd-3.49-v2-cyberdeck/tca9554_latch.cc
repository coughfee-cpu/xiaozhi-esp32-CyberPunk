#include "tca9554_latch.h"

#include <esp_log.h>

namespace {
const char* const TAG = "Tca9554";
constexpr uint8_t kRegInput = 0x00;
constexpr uint8_t kRegOutput = 0x01;
constexpr uint8_t kRegDirection = 0x03;
constexpr int kTimeoutMs = 50;
}  // namespace

esp_err_t Tca9554Latch::Write(uint8_t reg, uint8_t value) {
    const uint8_t data[2] = {reg, value};
    return i2c_master_transmit(dev_, data, sizeof(data), kTimeoutMs);
}

esp_err_t Tca9554Latch::Read(uint8_t reg, uint8_t* value) {
    return i2c_master_transmit_receive(dev_, &reg, 1, value, 1, kTimeoutMs);
}

bool Tca9554Latch::Init(i2c_master_bus_handle_t bus, uint8_t addr, uint8_t high, uint8_t low) {
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = addr;
    cfg.scl_speed_hz = 400000;
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &dev_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "add device failed: %s", esp_err_to_name(err));
        dev_ = nullptr;
        return false;
    }
    tca9554::Regs live{0xFF, 0xFF};
    uint8_t input = 0;
    // Output / direction registers are readable on the TCA9554. If a read fails,
    // assume the power-on defaults (0xFF / 0xFF): PlanBoot then still never
    // releases a pin, it only sets more.
    bool read_ok = Read(kRegOutput, &live.output) == ESP_OK &&
                   Read(kRegDirection, &live.direction) == ESP_OK;
    if (!read_ok) {
        live = {0xFF, 0xFF};
    }
    (void)Read(kRegInput, &input);
    const tca9554::Regs plan = tca9554::PlanBoot(live, high, low);
    // Output latch first (a pin that becomes an output starts at its level),
    // then the direction. Never a reset to 0xFF.
    esp_err_t e1 = Write(kRegOutput, plan.output);
    esp_err_t e2 = Write(kRegDirection, plan.direction);
    if (e1 == ESP_OK && e2 == ESP_OK) {
        regs_ = plan;
    } else {
        ESP_LOGE(TAG, "boot write failed: output %s, direction %s", esp_err_to_name(e1),
                 esp_err_to_name(e2));
        regs_ = plan;  // best effort: the next Set() retries with these bits
    }
    ESP_LOGI(TAG, "boot: was out 0x%02X dir 0x%02X in 0x%02X%s -> out 0x%02X dir 0x%02X",
             live.output, live.direction, input, read_ok ? "" : " (read failed)", plan.output,
             plan.direction);
    return true;
}

esp_err_t Tca9554Latch::Set(uint8_t pins, bool level) {
    if (dev_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    uint8_t out = level ? static_cast<uint8_t>(regs_.output | pins)
                        : static_cast<uint8_t>(regs_.output & ~pins);
    esp_err_t err = Write(kRegOutput, out);
    if (err == ESP_OK) {
        regs_.output = out;
    }
    return err;
}

esp_err_t Tca9554Latch::ReadBack(uint8_t* output, uint8_t* input) {
    if (dev_ == nullptr || output == nullptr || input == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    esp_err_t err = Read(kRegOutput, output);
    if (err == ESP_OK) {
        err = Read(kRegInput, input);
    }
    return err;
}

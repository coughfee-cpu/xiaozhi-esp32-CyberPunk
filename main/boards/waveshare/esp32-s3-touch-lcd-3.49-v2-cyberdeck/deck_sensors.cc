#include "deck_sensors.h"

#include <sys/time.h>
#include <ctime>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "DeckSensors"

namespace {
constexpr int kI2cTimeoutMs = 50;

uint8_t ToBcd(int v) { return static_cast<uint8_t>(((v / 10) << 4) | (v % 10)); }
int FromBcd(uint8_t v) { return ((v >> 4) & 0x0F) * 10 + (v & 0x0F); }
}  // namespace

SensorI2cDevice::SensorI2cDevice(i2c_master_bus_handle_t bus, uint8_t addr) {
    if (bus == nullptr || i2c_master_probe(bus, addr, kI2cTimeoutMs) != ESP_OK) {
        ESP_LOGW(TAG, "I2C device 0x%02X not found", addr);
        return;
    }
    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = addr;
    cfg.scl_speed_hz = 400 * 1000;
    if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) {
        dev_ = nullptr;
    }
}

SensorI2cDevice::~SensorI2cDevice() {
    if (dev_ != nullptr) {
        i2c_master_bus_rm_device(dev_);
    }
}

bool SensorI2cDevice::WriteReg(uint8_t reg, uint8_t value) {
    if (dev_ == nullptr) {
        return false;
    }
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(dev_, buf, sizeof(buf), kI2cTimeoutMs) == ESP_OK;
}

bool SensorI2cDevice::ReadRegs(uint8_t reg, uint8_t* buffer, size_t length) {
    if (dev_ == nullptr) {
        return false;
    }
    return i2c_master_transmit_receive(dev_, &reg, 1, buffer, length, kI2cTimeoutMs) == ESP_OK;
}

// ------------------------------------------------------------------ QMI8658
namespace qmi {
constexpr uint8_t kWhoAmI = 0x00;
constexpr uint8_t kCtrl1 = 0x02;
constexpr uint8_t kCtrl2 = 0x03;
constexpr uint8_t kCtrl3 = 0x04;
constexpr uint8_t kCtrl7 = 0x08;
constexpr uint8_t kCtrl8 = 0x09;
constexpr uint8_t kCtrl9 = 0x0A;
constexpr uint8_t kFifoWtmTh = 0x13;
constexpr uint8_t kFifoCtrl = 0x14;     // [3:2] size (3 = 128 samples), [1:0] mode (2 = stream)
constexpr uint8_t kFifoSmplCntL = 0x15; // FIFO bytes = 2 * ((CNT_H[1:0] << 8) | CNT_L)
constexpr uint8_t kFifoData = 0x17;
constexpr uint8_t kStatusInt = 0x2D;  // bit 7: CTRL9 command done
constexpr uint8_t kCtrl2Normal = 0x16;    // accel +/-4 g, ~117 Hz ODR
constexpr uint8_t kCtrl2LowPower = 0x18;  // accel +/-4 g, 31.25 Hz ODR (accel only, aODR 0b1000)
constexpr uint8_t kCtrl8Handshake = 0x80; // CTRL9 handshake on STATUSINT.bit7
constexpr uint8_t kFifoStream128 = (0x03 << 2) | 0x02;
constexpr uint8_t kFifoBypass = 0x00;
constexpr uint8_t kCmdAck = 0x00;
constexpr uint8_t kCmdResetFifo = 0x04;
constexpr uint8_t kCmdRequestFifo = 0x05;
constexpr int kFifoReadChunk = 240;     // bytes per I2C read
constexpr uint8_t kTempL = 0x33;  // TEMP_L, TEMP_H, then AX_L .. GZ_H
constexpr uint8_t kAxL = 0x35;
constexpr uint8_t kReset = 0x60;
constexpr uint8_t kWhoAmIValue = 0x05;
}  // namespace qmi

Qmi8658::Qmi8658(i2c_master_bus_handle_t bus, uint8_t addr) : SensorI2cDevice(bus, addr) {}

bool Qmi8658::Initialize() {
    uint8_t id = 0;
    if (!ReadRegs(qmi::kWhoAmI, &id, 1) || id != qmi::kWhoAmIValue) {
        ESP_LOGW(TAG, "QMI8658 not detected (id=0x%02X)", id);
        return false;
    }
    WriteReg(qmi::kReset, 0xB0);
    vTaskDelay(pdMS_TO_TICKS(20));
    ready_ = WriteReg(qmi::kCtrl1, 0x40)     // register address auto-increment
             && WriteReg(qmi::kCtrl2, qmi::kCtrl2Normal)  // accel +/-4 g, ~117 Hz ODR
             && WriteReg(qmi::kCtrl3, 0x56); // gyro +/-512 dps, ~117 Hz ODR
    // Accel + gyro on; fall back to accel only if the gyro write fails.
    gyro_ok_ = ready_ && WriteReg(qmi::kCtrl7, 0x03);
    if (ready_ && !gyro_ok_) {
        ready_ = WriteReg(qmi::kCtrl7, 0x01);
    }
    ESP_LOGI(TAG, "QMI8658 %s (gyro %s)", ready_ ? "ready" : "init failed",
             gyro_ok_ ? "on" : "off");
    return ready_;
}

bool Qmi8658::ReadMotion(Motion& m) {
    if (!ready_) {
        return false;
    }
    uint8_t raw[12];
    if (!ReadRegs(qmi::kAxL, raw, sizeof(raw))) {
        return false;
    }
    auto s16 = [&raw](int i) {
        return static_cast<int32_t>(static_cast<int16_t>((raw[i + 1] << 8) | raw[i]));
    };
    m.ax_mg = s16(0) * 4000 / 32768;  // +/-4 g full scale
    m.ay_mg = s16(2) * 4000 / 32768;
    m.az_mg = s16(4) * 4000 / 32768;
    // +/-512 dps: 64 LSB per dps -> centi-dps = raw * 100 / 64
    m.gx_cdps = gyro_ok_ ? s16(6) * 100 / 64 : 0;
    m.gy_cdps = gyro_ok_ ? s16(8) * 100 / 64 : 0;
    m.gz_cdps = gyro_ok_ ? s16(10) * 100 / 64 : 0;
    return true;
}

bool Qmi8658::ReadTemperature(int32_t& deci_c) {
    if (!ready_) {
        return false;
    }
    uint8_t raw[2];
    if (!ReadRegs(qmi::kTempL, raw, sizeof(raw))) {
        return false;
    }
    // TEMP_H is whole degrees, TEMP_L 1/256 degree.
    int32_t v = static_cast<int16_t>((raw[1] << 8) | raw[0]);
    deci_c = v * 10 / 256;
    return true;
}

bool Qmi8658::Ctrl9Command(uint8_t cmd) {
    // Write the command, wait for STATUSINT.bit7, acknowledge, wait for it to clear.
    auto wait_bit7 = [this](bool set) {
        for (int i = 0; i < 20; i++) {  // <= 200 ms (one tick per poll)
            uint8_t st = 0;
            if (ReadRegs(qmi::kStatusInt, &st, 1) && ((st & 0x80) != 0) == set) {
                return true;
            }
            vTaskDelay(1);
        }
        return false;
    };
    if (!WriteReg(qmi::kCtrl9, cmd) || !wait_bit7(true)) {
        ESP_LOGW(TAG, "QMI8658 CTRL9 0x%02X: no done flag", cmd);
        WriteReg(qmi::kCtrl9, qmi::kCmdAck);
        return false;
    }
    return WriteReg(qmi::kCtrl9, qmi::kCmdAck) && wait_bit7(false);
}

bool Qmi8658::EnterLowPower() {
    if (!ready_) {
        return false;
    }
    // Sensors off while the FIFO is set up (SensorLib's order), then the
    // accelerometer alone at 31.25 Hz: 128 samples hold ~4.1 s (PR #47; 62.5 Hz
    // held ~2 s and needed a drain every second).
    bool ok = WriteReg(qmi::kCtrl7, 0x00) && WriteReg(qmi::kCtrl8, qmi::kCtrl8Handshake) &&
              WriteReg(qmi::kCtrl2, qmi::kCtrl2LowPower) && Ctrl9Command(qmi::kCmdResetFifo) &&
              WriteReg(qmi::kFifoWtmTh, 64) && WriteReg(qmi::kFifoCtrl, qmi::kFifoStream128);
    bool accel = WriteReg(qmi::kCtrl7, 0x01);
    fifo_on_ = ok && accel;
    if (!fifo_on_) {
        WriteReg(qmi::kFifoCtrl, qmi::kFifoBypass);
        ESP_LOGW(TAG, "QMI8658 FIFO unavailable: 20 Hz software step polling");
    }
    gyro_ok_ = false;  // ReadMotion() reports 0 dps while the gyro is off
    return fifo_on_;
}

void Qmi8658::ExitLowPower() {
    if (!ready_) {
        return;
    }
    fifo_on_ = false;
    WriteReg(qmi::kCtrl7, 0x00);
    WriteReg(qmi::kFifoCtrl, qmi::kFifoBypass);
    Ctrl9Command(qmi::kCmdResetFifo);
    WriteReg(qmi::kCtrl8, qmi::kCtrl8Handshake);
    WriteReg(qmi::kCtrl2, qmi::kCtrl2Normal);
    gyro_ok_ = WriteReg(qmi::kCtrl7, 0x03);
    if (!gyro_ok_) {
        WriteReg(qmi::kCtrl7, 0x01);
    }
}

int Qmi8658::ReadFifoMagnitudes(int32_t* mag_mg, int max) {
    if (!ready_ || !fifo_on_ || mag_mg == nullptr || max <= 0) {
        return -1;
    }
    uint8_t cnt[2];
    if (!ReadRegs(qmi::kFifoSmplCntL, cnt, sizeof(cnt))) {
        return -1;
    }
    int bytes = 2 * (((cnt[1] & 0x03) << 8) | cnt[0]);
    int samples = bytes / 6;  // accel only: 6 bytes per sample
    if (samples > kFifoSamples) {
        samples = kFifoSamples;
    }
    if (samples > max) {
        samples = max;
    }
    if (samples <= 0) {
        return 0;
    }
    // Request FIFO read mode, read the payload in chunks, then write FIFO_CTRL
    // again to leave read mode (SensorLib's sequence).
    if (!Ctrl9Command(qmi::kCmdRequestFifo)) {
        return -1;
    }
    const int total = samples * 6;
    bool ok = true;
    for (int off = 0; ok && off < total; off += qmi::kFifoReadChunk) {
        int chunk = total - off < qmi::kFifoReadChunk ? total - off : qmi::kFifoReadChunk;
        ok = ReadRegs(qmi::kFifoData, fifo_raw_ + off, static_cast<size_t>(chunk));
    }
    WriteReg(qmi::kFifoCtrl, qmi::kFifoStream128);
    if (!ok) {
        return -1;
    }
    for (int i = 0; i < samples; i++) {
        const uint8_t* p = fifo_raw_ + i * 6;
        auto s16 = [p](int k) {
            return static_cast<int32_t>(static_cast<int16_t>((p[k + 1] << 8) | p[k]));
        };
        mag_mg[i] = AccelMagnitudeMg(s16(0) * 4000 / 32768, s16(2) * 4000 / 32768,
                                     s16(4) * 4000 / 32768);
    }
    return samples;
}

int32_t AccelMagnitudeMg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg) {
    int64_t sq = static_cast<int64_t>(ax_mg) * ax_mg + static_cast<int64_t>(ay_mg) * ay_mg +
                 static_cast<int64_t>(az_mg) * az_mg;
    int32_t mag = 0;
    while (static_cast<int64_t>(mag + 64) * (mag + 64) <= sq) mag += 64;
    while (static_cast<int64_t>(mag + 1) * (mag + 1) <= sq) mag++;
    return mag;
}

// ------------------------------------------------------------------ PCF85063
namespace pcf {
constexpr uint8_t kSeconds = 0x04;
}

Pcf85063::Pcf85063(i2c_master_bus_handle_t bus, uint8_t addr) : SensorI2cDevice(bus, addr) {}

bool Pcf85063::RestoreSystemTime() {
    uint8_t r[7];
    if (!ReadRegs(pcf::kSeconds, r, sizeof(r))) {
        return false;
    }
    if (r[0] & 0x80) {  // OS flag: oscillator stopped, time invalid
        ESP_LOGW(TAG, "PCF85063 time invalid (oscillator stopped)");
        return false;
    }
    struct tm t = {};
    t.tm_sec = FromBcd(r[0] & 0x7F);
    t.tm_min = FromBcd(r[1] & 0x7F);
    t.tm_hour = FromBcd(r[2] & 0x3F);
    t.tm_mday = FromBcd(r[3] & 0x3F);
    t.tm_mon = FromBcd(r[5] & 0x1F) - 1;
    t.tm_year = FromBcd(r[6]) + 100;  // 2000-based
    if (t.tm_year < 2025 - 1900) {
        return false;
    }
    time_t now = mktime(&t);
    struct timeval tv = {.tv_sec = now, .tv_usec = 0};
    settimeofday(&tv, nullptr);
    ESP_LOGI(TAG, "System time restored from PCF85063");
    return true;
}

bool Pcf85063::SaveSystemTime() {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    if (t.tm_year < 2025 - 1900) {
        return false;
    }
    bool ok = true;
    ok &= WriteReg(pcf::kSeconds + 0, ToBcd(t.tm_sec));  // also clears OS flag
    ok &= WriteReg(pcf::kSeconds + 1, ToBcd(t.tm_min));
    ok &= WriteReg(pcf::kSeconds + 2, ToBcd(t.tm_hour));
    ok &= WriteReg(pcf::kSeconds + 3, ToBcd(t.tm_mday));
    ok &= WriteReg(pcf::kSeconds + 4, ToBcd(t.tm_wday));
    ok &= WriteReg(pcf::kSeconds + 5, ToBcd(t.tm_mon + 1));
    ok &= WriteReg(pcf::kSeconds + 6, ToBcd(t.tm_year - 100));
    return ok;
}

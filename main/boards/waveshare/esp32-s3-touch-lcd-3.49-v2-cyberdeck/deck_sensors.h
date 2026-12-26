#ifndef CYBERDECK_DECK_SENSORS_H
#define CYBERDECK_DECK_SENSORS_H

#include <cstdint>

#include <driver/i2c_master.h>

// Minimal, non-aborting drivers for the sensor bus (SDA=GPIO47, SCL=GPIO48).
// A missing or unresponsive chip leaves the driver "not present" instead of
// crashing the firmware, so the deck still boots without that feature.

class SensorI2cDevice {
public:
    SensorI2cDevice(i2c_master_bus_handle_t bus, uint8_t addr);
    ~SensorI2cDevice();
    bool present() const { return dev_ != nullptr; }

protected:
    bool WriteReg(uint8_t reg, uint8_t value);
    bool ReadRegs(uint8_t reg, uint8_t* buffer, size_t length);
    i2c_master_dev_handle_t dev_ = nullptr;
};

// QMI8658 6-axis IMU: accelerometer (+/-4 g) and gyroscope (+/-512 dps) at
// ~117 Hz ODR, polled by AnyaBehaviorManager at 20 Hz (shake, pick-up, steps),
// plus the die temperature for the top bar.
//
// Screen lock: EnterLowPower() turns the gyro off, runs the accelerometer at
// 31.25 Hz into the chip's 128-sample FIFO (stream mode, ~4.1 s deep), and the
// CPU drains it every 3 s with ReadFifoMagnitudes() (PR #47; it was 62.5 Hz
// drained every second), so the same software
// StepDetector counts steps from every sample without a 20 Hz wake-up. (The
// chip's own pedometer engine, CTRL9 0x0D, stayed at 0 steps on the device.)
class Qmi8658 : public SensorI2cDevice {
public:
    struct Motion {
        int32_t ax_mg, ay_mg, az_mg;           // milli-g
        int32_t gx_cdps, gy_cdps, gz_cdps;     // centi-degrees per second
    };

    Qmi8658(i2c_master_bus_handle_t bus, uint8_t addr);
    bool Initialize();
    // One burst read of accel + gyro. Returns false on bus error.
    bool ReadMotion(Motion& m);
    // Die temperature in tenths of a degree C. Returns false on bus error.
    bool ReadTemperature(int32_t& deci_c);
    bool gyro_ok() const { return gyro_ok_; }

    static constexpr int kFifoSamples = 128;
    static constexpr int kLowPowerSampleMs = 32;  // 31.25 Hz (lock_power.h kLockImuSampleMs)

    // Gyro off, accel 31.25 Hz into the FIFO (stream mode). Returns false (and
    // keeps the accelerometer running) when the FIFO could not be set up; the
    // caller then keeps polling ReadMotion() at 20 Hz.
    bool EnterLowPower();
    // FIFO off, accel + gyro back to ~117 Hz.
    void ExitLowPower();
    // Drains the FIFO: |a| in milli-g, oldest first, at most kFifoSamples.
    // Returns the count (0 when empty), or -1 on a bus error.
    int ReadFifoMagnitudes(int32_t* mag_mg, int max);
    bool fifo_on() const { return fifo_on_; }
    // Diagnostics (PR #46): what the IMU runs right now.
    const char* ModeName() const {
        return !ready_     ? "absent"
               : fifo_on_  ? "accel 31.25 Hz FIFO (3 s drain), gyro off"
               : gyro_ok_  ? "accel + gyro ~117 Hz, polled 20 Hz"
                           : "accel only, polled 20 Hz";
    }

private:
    bool Ctrl9Command(uint8_t cmd);

    bool ready_ = false;
    bool gyro_ok_ = false;
    bool fifo_on_ = false;
    uint8_t fifo_raw_[kFifoSamples * 6] = {};
};

// |a| in milli-g from the three axes (integer square root, no float).
int32_t AccelMagnitudeMg(int32_t ax_mg, int32_t ay_mg, int32_t az_mg);

// PCF85063 RTC: keeps wall-clock time for quiet hours / aging while offline.
class Pcf85063 : public SensorI2cDevice {
public:
    Pcf85063(i2c_master_bus_handle_t bus, uint8_t addr);
    // Copy the RTC into the system clock if the RTC holds a valid time.
    bool RestoreSystemTime();
    // Copy the system clock into the RTC (call once the network synced time).
    bool SaveSystemTime();
};

#endif  // CYBERDECK_DECK_SENSORS_H

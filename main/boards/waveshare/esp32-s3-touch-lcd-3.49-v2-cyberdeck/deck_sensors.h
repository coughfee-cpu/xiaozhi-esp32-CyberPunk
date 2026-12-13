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

private:
    bool ready_ = false;
    bool gyro_ok_ = false;
};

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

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

// QMI8658 6-axis IMU: accelerometer only (pick-up detection, Phase 2 pedometer).
class Qmi8658 : public SensorI2cDevice {
public:
    Qmi8658(i2c_master_bus_handle_t bus, uint8_t addr);
    bool Initialize();
    // Acceleration in milli-g. Returns false on bus error.
    bool ReadAccel(int32_t& x_mg, int32_t& y_mg, int32_t& z_mg);

private:
    bool ready_ = false;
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

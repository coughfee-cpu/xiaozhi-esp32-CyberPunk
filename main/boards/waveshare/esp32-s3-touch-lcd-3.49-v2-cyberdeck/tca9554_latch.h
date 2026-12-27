#ifndef CYBERDECK_TCA9554_LATCH_H
#define CYBERDECK_TCA9554_LATCH_H

#include <cstdint>

// Minimal TCA9554 driver for the V2 power latch.
//
// EXIO6 (SYS_EN) keeps the board powered on battery. The stock
// esp_io_expander_tca9554 driver "resets" the chip when it is created: it
// writes the direction register to 0xFF (all inputs) and then the output
// register. The TCA9554 is not reset by the ESP32's RESET button or
// esp_restart(), so on a warm reboot EXIO6 is still an output driving high;
// that reset turned it into an input and the board lost power (RESET on
// battery = shutdown). This driver never writes 0xFF: it reads the live
// output / direction registers, preloads the output latch first, then only
// adds output bits.

namespace tca9554 {

struct Regs {
    uint8_t output;
    uint8_t direction;  // 1 = input, 0 = output (TCA9554 polarity)
};

// Pure: the registers to write at boot. `live` is what the chip holds now
// (power-on default 0xFF / 0xFF), `high` / `low` the output pins to drive.
// Pins outside high | low keep their direction and level. The output latch is
// written before the direction, so a pin never becomes an output at the
// wrong level, and a pin that already drives high is never released.
inline Regs PlanBoot(Regs live, uint8_t high, uint8_t low) {
    Regs r;
    r.output = static_cast<uint8_t>((live.output | high) & ~low);
    r.direction = static_cast<uint8_t>(live.direction & ~(high | low));
    return r;
}

// True when `pin` is configured as an output driving high: on a warm reboot
// this is the power latch still holding the board on.
inline bool DrivesHigh(Regs live, uint8_t pin) {
    return (live.direction & pin) == 0 && (live.output & pin) != 0;
}

}  // namespace tca9554

#ifdef ESP_PLATFORM
#include <driver/i2c_master.h>
#include <esp_err.h>
#include <mutex>

class Tca9554Latch {
public:
    // Adds the device and applies PlanBoot(high, low). Returns false (and logs)
    // if the chip can't be reached; Set() is then a no-op.
    bool Init(i2c_master_bus_handle_t bus, uint8_t addr, uint8_t high, uint8_t low);
    // Drives `pins` (already outputs) to `level`. Read-modify-write on the cached
    // output register, so other pins never change.
    // PR #50: serialised (the codec's speaker amp control, EXIO7, now runs on
    // audio tasks next to the PWR / lock paths' EXIO1 / EXIO6 writes).
    esp_err_t Set(uint8_t pins, bool level);
    // PR #50: the chip's output latch and the pins' actual levels (input
    // register), for the amp diagnostics. Never writes anything.
    esp_err_t ReadBack(uint8_t* output, uint8_t* input);
    bool ok() const { return dev_ != nullptr; }

private:
    i2c_master_dev_handle_t dev_ = nullptr;
    tca9554::Regs regs_{0xFF, 0xFF};
    std::mutex mutex_;
    esp_err_t Write(uint8_t reg, uint8_t value);
    esp_err_t Read(uint8_t reg, uint8_t* value);
};
#endif

#endif  // CYBERDECK_TCA9554_LATCH_H

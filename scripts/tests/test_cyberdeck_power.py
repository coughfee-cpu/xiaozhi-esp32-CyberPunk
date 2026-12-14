"""Host tests for the Cyberdeck battery fixes: the TCA9554 power latch keeps
EXIO6 driven across a warm reboot, and locked step counting from the QMI8658
FIFO (62.5 Hz samples through the same StepDetector as when awake)."""

import os
import shlex
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cmath>
    #include <cstdio>
    #include <random>
    #include "motion_detect.h"
    #include "tca9554_latch.h"

    using tca9554::Regs;
    constexpr uint8_t kBl = 1u << 1, kRst = 1u << 5, kHold = 1u << 6, kAux = 1u << 7;
    constexpr uint8_t kHigh = kRst | kHold | kAux;

    int Walk(double amp, double hz, int period_ms, int phase_ms, double secs, unsigned seed) {
        std::mt19937 rng(seed);
        std::normal_distribution<float> noise(0, 0.02f);
        StepDetector d;
        int steps = 0;
        for (double t = phase_ms; t < secs * 1000; t += period_ms) {
            double s = t / 1000.0;
            double g = 1.0 + amp * std::sin(2 * M_PI * hz * s) +
                       0.4 * amp * std::sin(4 * M_PI * hz * s + 0.7) + noise(rng);
            steps += d.Feed(static_cast<int32_t>(g * 1000), static_cast<int64_t>(t));
        }
        return steps;
    }

    int main() {
        {   // Cold power-on: chip defaults (all inputs, all high).
            Regs r = tca9554::PlanBoot({0xFF, 0xFF}, kHigh, kBl);
            assert(r.output == (0xFF & ~kBl));
            assert((r.direction & (kHigh | kBl)) == 0);   // our pins are outputs
            assert((r.direction & ~(kHigh | kBl)) == (0xFF & ~(kHigh | kBl)));  // others untouched
        }
        {   // Warm reboot (RESET button / esp_restart): EXIO6 already an output
            // driving high, backlight enable high. Nothing ever goes back to input,
            // EXIO6 stays high.
            Regs live{static_cast<uint8_t>(kHold | kRst | kAux | kBl), static_cast<uint8_t>(~(kHigh | kBl))};
            assert(tca9554::DrivesHigh(live, kHold));
            Regs r = tca9554::PlanBoot(live, kHigh, kBl);
            assert(tca9554::DrivesHigh(r, kHold));
            assert((r.direction & live.direction) == r.direction);  // only clears bits (adds outputs)
            assert((r.output & kBl) == 0);
        }
        {   // Every possible live state: the plan never releases a driven-high EXIO6
            // and always leaves it driving high.
            for (int out = 0; out < 256; out++) {
                for (int dir = 0; dir < 256; dir++) {
                    Regs live{static_cast<uint8_t>(out), static_cast<uint8_t>(dir)};
                    Regs r = tca9554::PlanBoot(live, kHigh, kBl);
                    assert(tca9554::DrivesHigh(r, kHold));
                    assert((r.direction & ~live.direction) == 0);  // never makes a pin an input
                }
            }
        }
        {   // Locked steps: the FIFO's 62.5 Hz (16 ms) samples through the awake
            // StepDetector count >= 95 % of the steps of a normal walk at every
            // sample phase (a 10 Hz poll counted 0-50 % of the same walks).
            for (double amp : {0.2, 0.3, 0.45}) {
                for (double hz : {1.4, 1.8, 2.2, 2.8}) {
                    for (int phase = 0; phase < 16; phase += 4) {
                        int steps = Walk(amp, hz, 16, phase, 60, 7);
                        double expect = hz * 60;
                        assert(steps >= 0.95 * expect && steps <= expect + 1);
                    }
                }
            }
            // Sitting still (noise only) and tiny sways count nothing.
            assert(Walk(0.0, 1.8, 16, 0, 60, 3) == 0);
            assert(Walk(0.04, 1.8, 16, 0, 60, 3) == 0);
        }
        std::puts("power ok");
        return 0;
    }
    """
)


class CyberdeckPowerTest(unittest.TestCase):
    def test_latch_and_locked_steps(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("power ok", out.stdout)

    def test_board_never_resets_the_tca9554(self):
        # The stock driver's create() writes the direction register to 0xFF,
        # which released EXIO6 and powered the board off on a warm reboot.
        board = (BOARD / "cyberdeck_board.cc").read_text()
        self.assertNotIn("esp_io_expander_new_i2c_tca9554", board)
        self.assertNotIn("esp_io_expander_reset", board)
        ctor = board[board.index("    CyberdeckBoard()"):]
        self.assertLess(ctor.index("InitializeTca9554();"), ctor.index("InitializeSpi();"))
        self.assertLess(ctor.index("InitializeI2c();"), ctor.index("InitializeTca9554();"))

    def test_locked_power_down(self):
        power = (BOARD / "cyberdeck_power.cc").read_text()
        self.assertIn("PowerDownIdleAudio()", power)
        self.assertIn("esp_pm_dump_locks(stdout)", power)
        audio = (ROOT / "main" / "audio" / "audio_service.cc").read_text()
        self.assertIn("bool AudioService::PowerDownIdleAudio()", audio)


if __name__ == "__main__":
    unittest.main()

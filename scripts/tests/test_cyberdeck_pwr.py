"""Host tests for the Cyberdeck PWR (GPIO16) hold state machine (pwr_hold.h):
debounced release, lock only on a short press, power-off at 2 s while held."""

import os
import re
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
    #include <cstdio>
    #include <vector>
    #include "pwr_hold.h"

    using P = PwrHoldTracker;
    const int64_t ms = 1000;
    P Make() { return P(60 * ms, 800 * ms, 1200 * ms, 2000 * ms); }

    // Simulate the 20 ms sampler: `low(t)` says whether the pin is pressed at t
    // (ms). Press-down events arrive on every high -> low edge, like the GPIO
    // interrupt. Returns every non-kNone event in order.
    template <class F>
    std::vector<P::Event> Run(P& p, F low, int64_t end_ms, int64_t phase = 0) {
        std::vector<P::Event> out;
        bool was_low = false;
        for (int64_t t = phase; t <= end_ms; t += 20) {
            bool l = low(t);
            if (l && !was_low) {
                p.Down(t * ms);
            }
            was_low = l;
            P::Event e = p.Sample(t * ms, l);
            if (e != P::kNone) {
                out.push_back(e);
            }
        }
        return out;
    }

    int main() {
        for (int64_t phase = 0; phase < 20; phase += 5) {
            {   // Short click (150 ms) locks once, after the debounce.
                P p = Make();
                auto ev = Run(p, [](int64_t t) { return t >= 100 && t < 250; }, 1000, phase);
                assert(ev.size() == 1 && ev[0] == P::kShortRelease);
            }
            {   // 700 ms press still locks; 900 ms is a long release (no lock).
                P a = Make();
                auto ev = Run(a, [](int64_t t) { return t >= 100 && t < 800; }, 2000, phase);
                assert(ev.size() == 1 && ev[0] == P::kShortRelease);
                P b = Make();
                ev = Run(b, [](int64_t t) { return t >= 100 && t < 1000; }, 2000, phase);
                assert(ev.size() == 1 && ev[0] == P::kLongRelease);
            }
            {   // Glitches (< 60 ms high) during a long hold never release:
                // cue at 1.2 s, power-off at 2 s, nothing after.
                P p = Make();
                auto low = [](int64_t t) {
                    if (t < 100) return false;
                    if (t >= 400 && t < 440) return false;    // 40 ms bounce
                    if (t >= 900 && t < 920) return false;    // 20 ms bounce
                    if (t >= 1500 && t < 1550) return false;  // 50 ms bounce
                    return t < 2600;
                };
                auto ev = Run(p, low, 4000, phase);
                assert(ev.size() == 2 && ev[0] == P::kCue && ev[1] == P::kPowerOff);
                assert(p.off());
            }
            {   // A 1.5 s hold: cue, then a long release (no lock, no power-off).
                P p = Make();
                auto ev = Run(p, [](int64_t t) { return t >= 0 && t < 1500; }, 3000, phase);
                assert(ev.size() == 2 && ev[0] == P::kCue && ev[1] == P::kLongRelease);
                assert(!p.off());
            }
            {   // Two quick clicks 200 ms apart: two locks (lock, then wake is the board's job).
                P p = Make();
                auto ev = Run(p, [](int64_t t) {
                    return (t >= 0 && t < 120) || (t >= 320 && t < 440);
                }, 1500, phase);
                assert(ev.size() == 2 && ev[0] == P::kShortRelease && ev[1] == P::kShortRelease);
            }
        }
        {   // After power-off every event is ignored, including a release.
            P p = Make();
            p.Down(0);
            assert(p.Sample(2000 * ms, true) == P::kPowerOff);
            p.Down(2100 * ms);
            assert(p.Sample(2200 * ms, false) == P::kNone);
            assert(p.Sample(2400 * ms, false) == P::kNone);
        }
        {   // The release time is when the pin first went high, not the debounce end:
            // a 790 ms press released and confirmed at 850 ms still locks.
            P p = Make();
            p.Down(0);
            assert(p.Sample(780 * ms, true) == P::kNone);
            assert(p.Sample(790 * ms, false) == P::kNone);
            assert(p.Sample(851 * ms, false) == P::kShortRelease);
        }
        {   // Samples without a press do nothing; Cancel() drops a press.
            P p = Make();
            assert(p.Sample(0, false) == P::kNone);
            p.Down(0);
            p.Cancel();
            assert(p.Sample(3000 * ms, true) == P::kNone);
        }
        std::puts("pwr ok");
        return 0;
    }
    """
)


def define(name):
    text = (BOARD / "config.h").read_text()
    m = re.search(rf"#define {name}\s+(\d+)", text)
    assert m, name
    return int(m.group(1))


class PwrHoldTest(unittest.TestCase):
    def test_pwr_state_machine(self):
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
            self.assertIn("pwr ok", out.stdout)

    def test_config_matches_the_test(self):
        self.assertEqual(define("PWR_LONG_PRESS_MS"), 2000)
        self.assertEqual(define("PWR_CLICK_MAX_MS"), 800)
        self.assertEqual(define("PWR_HOLD_CUE_MS"), 1200)
        self.assertEqual(define("PWR_RELEASE_DEBOUNCE_MS"), 60)
        self.assertLessEqual(define("PWR_SAMPLE_MS"), 20)

    def test_board_uses_the_tracker(self):
        board = (BOARD / "cyberdeck_board.cc").read_text()
        # The driver's press-up / long-press events are not trusted any more.
        self.assertNotIn("pwr_button_.OnPressUp(", board)
        self.assertNotIn("pwr_button_.OnLongPress(", board)
        self.assertIn("pwr_hold_.Sample(", board)
        off = board.split("void PowerOffTask() {", 1)[1].split("\n    }\n", 1)[0]
        # Dark first, then both saves, then the latch held low until release.
        self.assertLess(off.index("EXIO_LCD_BL_EN, 0"), off.index("CyberdeckSettings::GetInstance().FlushNow()"))
        self.assertLess(off.index("CyberdeckSettings::GetInstance().FlushNow()"),
                        off.index("TamaGame::GetInstance().FlushNow()"))
        self.assertLess(off.index("TamaGame::GetInstance().FlushNow()"), off.index("HoldPowerOffUntilReleased"))
        self.assertIn("shutting_down_.exchange(true)", board)
        self.assertIn('"Hold to power off..."', board)
        # A reset in the middle of a power-off must not latch the power back on.
        tca = board.split("void InitializeTca9554() {", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("g_pwr_off_magic == kPwrOffMagic", tca)


if __name__ == "__main__":
    unittest.main()

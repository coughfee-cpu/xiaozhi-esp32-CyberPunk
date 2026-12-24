"""Host tests for the Cyberdeck screen lock: the double-tap unlock rule and the
build settings the lock's light sleep depends on."""

import json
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

DOUBLE_TAP_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include "lock_gesture.h"

    using D = DoubleTapDetector;
    const int64_t ms = 1000;
    D Make() { return D(500 * ms, 45, 50 * ms, 800 * ms); }

    // One tap: press at t, release `hold` ms later.
    D::Result Tap(D& d, int64_t t, int x, int y, int64_t hold = 80) {
        d.Down(t * ms, x, y);
        return d.Up((t + hold) * ms);
    }

    int main() {
        {   // A single tap never unlocks; the second (release within 500 ms) does.
            D d = Make();
            assert(Tap(d, 1000, 100, 50) == D::kFirstTap);
            assert(Tap(d, 1250, 130, 80) == D::kDoubleTap);  // ~42 px away
            // Disarmed afterwards: the next tap is a new first tap.
            assert(Tap(d, 1500, 130, 80) == D::kFirstTap);
        }
        {   // The tap counts on release, not on press.
            D d = Make();
            d.Down(0, 10, 10);
            d.Down(10 * ms, 10, 10);  // repeated press reports are ignored
            assert(d.Up(90 * ms) == D::kFirstTap);
            d.Down(300 * ms, 10, 10);
            assert(d.Up(380 * ms) == D::kDoubleTap);
        }
        {   // Exactly 500 ms between releases and exactly 45 px still count.
            D d = Make();
            assert(Tap(d, 0, 0, 0) == D::kFirstTap);
            assert(Tap(d, 420, 27, 36) == D::kDoubleTap);  // release at 500 ms, 45 px
        }
        {   // Too slow: the late tap becomes a new first tap, a quick follow-up unlocks.
            D d = Make();
            assert(Tap(d, 0, 10, 10) == D::kFirstTap);
            assert(Tap(d, 510, 10, 10) == D::kFirstTap);  // released 510 ms after the first
            assert(Tap(d, 810, 12, 12) == D::kDoubleTap);
        }
        {   // Too far apart (> 45 px): two different brushes of the glass.
            D d = Make();
            assert(Tap(d, 0, 0, 0) == D::kFirstTap);
            assert(Tap(d, 150, 46, 0) == D::kFirstTap);
            assert(Tap(d, 300, 600, 150) == D::kFirstTap);
            assert(Tap(d, 450, 590, 140) == D::kDoubleTap);
        }
        {   // Bounce: a one-sample dropout during the first tap is still one tap.
            D d = Make();
            d.Down(0, 50, 50);
            assert(d.Up(70 * ms) == D::kFirstTap);   // dropout ...
            d.Down(105 * ms, 50, 50);                // ... finger was still there
            assert(d.Up(150 * ms) == D::kNone);      // real release: not a second tap
            assert(Tap(d, 400, 52, 50) == D::kDoubleTap);
        }
        {   // A dropout during the second tap still unlocks (once).
            D d = Make();
            assert(Tap(d, 0, 50, 50) == D::kFirstTap);
            d.Down(250 * ms, 50, 50);
            assert(d.Up(290 * ms) == D::kDoubleTap);
        }
        {   // A long press is not a tap and clears a pending first tap.
            D d = Make();
            assert(Tap(d, 0, 5, 5) == D::kFirstTap);
            assert(Tap(d, 150, 5, 5, 900) == D::kNone);
            assert(Tap(d, 1200, 5, 5) == D::kFirstTap);
        }
        {   // Reset() (lock / wake) forgets a pending first tap.
            D d = Make();
            assert(Tap(d, 0, 5, 5) == D::kFirstTap);
            d.Reset();
            assert(Tap(d, 150, 5, 5) == D::kFirstTap);
        }
        {   // A clock that went backwards never pairs taps.
            D d = Make();
            assert(Tap(d, 500, 5, 5) == D::kFirstTap);
            assert(Tap(d, 200, 5, 5) == D::kFirstTap);
        }
        {   // A release without a press is ignored.
            D d = Make();
            assert(d.Up(10 * ms) == D::kNone);
        }
        {   // Sampled at the locked poll rate (LOCK_TOUCH_READ_MS 80): a normal double
            // tap (each touch >= 85 ms, 100..250 ms between them) unlocks at every
            // poll phase, and one long touch never does.
            const int64_t poll = 80;
            for (int64_t hold = 85; hold <= 200; hold += 15) {
                for (int64_t gap = 100; gap <= 250; gap += 25) {
                    for (int64_t phase = 0; phase < poll; phase += 5) {
                        D d = Make();
                        const int64_t t1 = 1000, u1 = t1 + hold, t2 = u1 + gap, u2 = t2 + hold;
                        bool was_down = false, unlocked = false;
                        for (int64_t t = phase; t < u2 + 3 * poll; t += poll) {
                            bool down = (t >= t1 && t < u1) || (t >= t2 && t < u2);
                            if (down) {
                                d.Down(t * ms, 60, 60);
                            } else if (was_down && d.Up(t * ms) == D::kDoubleTap) {
                                unlocked = true;
                            }
                            was_down = down;
                        }
                        assert(unlocked);
                    }
                }
            }
            for (int64_t phase = 0; phase < poll; phase += 5) {
                D d = Make();
                bool was_down = false;
                for (int64_t t = phase; t < 2000; t += poll) {
                    bool down = t >= 500 && t < 1400;
                    if (down) {
                        d.Down(t * ms, 60, 60);
                    } else if (was_down) {
                        assert(d.Up(t * ms) == D::kNone);
                    }
                    was_down = down;
                }
            }
        }
        std::puts("double tap ok");
        return 0;
    }
    """
)


class DoubleTapTest(unittest.TestCase):
    def test_double_tap_rule(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(DOUBLE_TAP_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("double tap ok", out.stdout)

    def test_config_matches_firmware(self):
        config = (BOARD / "config.h").read_text()
        self.assertIn("#define LOCK_DOUBLE_TAP_MS         500", config)
        self.assertIn("#define LOCK_DOUBLE_TAP_PX         45", config)
        self.assertIn("#define LOCK_TAP_DEBOUNCE_MS       50", config)
        self.assertIn("#define LOCK_TAP_MAX_HOLD_MS       800", config)
        self.assertIn("#define LOCK_TOUCH_READ_MS         80", config)

    def test_panel_stays_on_while_locked(self):
        # SLPIN on lock broke the AXS15231B's charge pump on wake (distorted,
        # fading, black screen until a reboot) and powers down the touch the
        # double tap needs: the lock only turns the backlight off.
        config = (BOARD / "config.h").read_text()
        self.assertIn("#define LCD_SLEEP_ON_LOCK          0", config)


class LockPowerConfigTest(unittest.TestCase):
    def test_light_sleep_enabled_in_build(self):
        # esp_pm automatic light sleep needs both options; without them the
        # lock only turns the backlight and panel off.
        board = json.loads((BOARD / "config.json").read_text())
        append = board["builds"][0]["sdkconfig_append"]
        self.assertIn("CONFIG_PM_ENABLE=y", append)
        self.assertIn("CONFIG_FREERTOS_USE_TICKLESS_IDLE=y", append)

    def test_lock_voice_wake_is_persisted(self):
        # NVS keys are persistent API (CLAUDE.md rule 3): "lock_voice" in
        # "cyberdeck_cfg", default OFF.
        src = (BOARD / "cyberdeck_settings.cc").read_text()
        self.assertIn('kKeyLockVoice = "lock_voice"', src)
        self.assertIn("settings.GetBool(kKeyLockVoice, false)", src)

    def test_pickup_never_wakes_a_locked_screen(self):
        src = (BOARD / "anya_behavior.cc").read_text()
        body = src.split("void AnyaBehaviorManager::OnPickedUp()", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("screen_asleep()", body)
        self.assertNotIn("WakeScreen", body)



class BootAndVoiceSessionTest(unittest.TestCase):
    """Source checks for the PR #23 fixes (boot screen, cold-wake voice drop)."""

    def test_boot_backlight_not_tied_to_lock_wake(self):
        board = (BOARD / "cyberdeck_board.cc").read_text()
        ctor = board.split("    CyberdeckBoard()", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("StartBootBacklight()", ctor)
        display = (BOARD / "cyberdeck_display.cc").read_text()
        body = display.split("void CyberdeckDisplay::StartBootBacklight()", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("asleep_ = false", body)
        self.assertIn("std::clamp<int32_t>", body)  # never 0 from a bad NVS value
        self.assertNotIn("g_wake_level", body)
        self.assertIn('ApplyBootBacklight("first frame")', display)

    def test_lone_pwr_release_never_locks(self):
        # Lock comes only from PwrHoldTracker's debounced short release of a
        # press that started with the pin low (test_cyberdeck_pwr.py).
        board = (BOARD / "cyberdeck_board.cc").read_text()
        self.assertNotIn("pwr_button_.OnPressUp(", board)
        down = board.split("void OnPwrDown() {", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("gpio_get_level(PWR_BUTTON_GPIO) != 0", down)
        sample = board.split("void OnPwrSample() {", 1)[1].split("\n    }\n", 1)[0]
        self.assertLess(sample.index("case PwrHoldTracker::kShortRelease"), sample.index("LockScreen()"))

    def test_wifi_stays_awake_during_a_voice_session(self):
        board = (BOARD / "cyberdeck_board.cc").read_text()
        body = board.split("void SetPowerSaveLevel(PowerSaveLevel level) override {", 1)[1].split(
            "\n    }\n", 1)[0]
        self.assertIn("IsAudioChannelOpened()", body)
        self.assertIn("level = PowerSaveLevel::PERFORMANCE", body)

    def test_idle_transitions_are_logged_with_a_reason(self):
        app = (ROOT / "main" / "application.cc").read_text()
        # The only direct idle transition left is inside GoIdle() itself.
        self.assertEqual(app.count("SetDeviceState(kDeviceStateIdle)"), 1)
        go_idle = app.split("void Application::GoIdle(const char* reason)", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("SetDeviceState(kDeviceStateIdle)", go_idle)
        self.assertIn("-> idle: %s", go_idle)

    def test_early_close_reopen_is_bounded(self):
        app = (ROOT / "main" / "application.cc").read_text()
        body = app.split("bool Application::TryReopenAfterEarlyClose()", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("6 * 1000 * 1000", body)
        self.assertIn("wake_reopen_available_ = false", body)  # once per wake word
        self.assertIn("GetDeviceState() != kDeviceStateListening", body)
        sm = (ROOT / "main" / "device_state_machine.cc").read_text()
        listening = sm.split("case kDeviceStateListening:", 1)[1].split("case ", 1)[0]
        self.assertIn("kDeviceStateConnecting", listening)


if __name__ == "__main__":
    unittest.main()

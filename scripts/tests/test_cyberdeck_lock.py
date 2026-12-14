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

    int main() {
        const int64_t ms = 1000;
        DoubleTapDetector d(400 * ms, 30);

        // A single tap never unlocks.
        assert(!d.Press(1000 * ms, 100, 50));
        // Second tap 250 ms later, 10 px away: unlock.
        assert(d.Press(1250 * ms, 108, 56));
        // The detector disarms: a third tap right after is a new first tap.
        assert(!d.Press(1300 * ms, 108, 56));

        // Too slow (> 400 ms): the late tap becomes a new first tap ...
        DoubleTapDetector slow(400 * ms, 30);
        assert(!slow.Press(0, 10, 10));
        assert(!slow.Press(401 * ms, 10, 10));
        // ... and a quick follow-up to it unlocks.
        assert(slow.Press(600 * ms, 12, 12));

        // Exactly 400 ms still counts.
        DoubleTapDetector edge(400 * ms, 30);
        assert(!edge.Press(0, 0, 0));
        assert(edge.Press(400 * ms, 0, 0));

        // Too far apart (>= 30 px): no unlock (two different brushes of the glass).
        DoubleTapDetector far(400 * ms, 30);
        assert(!far.Press(0, 0, 0));
        assert(!far.Press(100 * ms, 30, 0));
        assert(!far.Press(150 * ms, 600, 150));
        assert(far.Press(300 * ms, 590, 140));

        // Reset() (lock / wake) forgets a pending first tap.
        DoubleTapDetector reset(400 * ms, 30);
        assert(!reset.Press(0, 5, 5));
        reset.Reset();
        assert(!reset.Press(100 * ms, 5, 5));

        // A clock that went backwards never pairs taps.
        DoubleTapDetector back(400 * ms, 30);
        assert(!back.Press(500 * ms, 5, 5));
        assert(!back.Press(200 * ms, 5, 5));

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
        self.assertIn("#define LOCK_DOUBLE_TAP_MS         400", config)
        self.assertIn("#define LOCK_DOUBLE_TAP_PX         30", config)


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


if __name__ == "__main__":
    unittest.main()

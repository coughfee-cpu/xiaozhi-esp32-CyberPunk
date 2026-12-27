"""Host tests for PR #56 (from the T3 throwaway build: with every pad isolated in
light sleep the lock drew ~54 mA, with no isolation ~23 mA).

- ESP_SLEEP_GPIO_RESET_WORKAROUND / PM_SLP_DISABLE_GPIO stay at their defaults
  (unused pins stay isolated), and the board exempts exactly the driven / bus
  pins with gpio_sleep_sel_dis() at the end of LateInitialize();
- I2S DIN, the battery ADC, the TCA9554 INT and the buttons are not in the list;
- T1: EnsureI2sIdle() drops EXIO7 when the speaker was never opened since boot
  (AmpGate model: a fresh gate closes, the next open raises it again);
- guardrails: LCD_SLEEP_ON_LOCK 0, no TCA9554 write added, EXIO6 untouched.
"""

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

# The T3-approved table: panel QSPI, backlight, I2S out / clocks, SDMMC, both I2C buses.
EXPECTED_KEEP = {9, 10, 11, 12, 13, 14, 42, 7, 15, 46, 45, 41, 39, 40, 47, 48, 17, 18}
STAY_ISOLATED = {6, 4, 8, 0, 16}  # I2S DIN, battery ADC, EXIO INT, BOOT, PWR (wake pins)


def board(name):
    return (BOARD / name).read_text()


def body(text, start):
    i = text.index(start)
    j = text.index("{", i)
    depth = 0
    for k in range(j, len(text)):
        if text[k] == "{":
            depth += 1
        elif text[k] == "}":
            depth -= 1
            if depth == 0:
                return text[j:k + 1]
    raise AssertionError("unbalanced: " + start)


def code_only(text):
    """Source without // and /* */ comments (string literals kept)."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def config_pins():
    pins = {}
    for m in re.finditer(r"#define\s+(\w+)\s+GPIO_NUM_(\d+)", board("config.h")):
        pins[m.group(1)] = int(m.group(2))
    return pins


def keep_list():
    src = board("cyberdeck_board.cc")
    block = src[src.index("kSleepKeepPins[] = {"):]
    block = block[:block.index("};")]
    block = re.sub(r"//[^\n]*", "", block)
    names = re.findall(r"\b([A-Z][A-Z0-9_]+)\b", block.split("{", 1)[1])
    pins = config_pins()
    return names, [pins[n] for n in names]


CPP_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include "audio_guard.h"

    int main() {
        // Fresh boot: EXIO7 high (Tca9554Latch), output never opened.
        audioguard::AmpGate g;
        assert(g.pin_high());
        // Awake (keep_output): never dropped.
        assert(!g.OnOutputClosing(true));
        assert(g.pin_high());
        // Locked, both devices closed, never opened: EnsureI2sIdle drops it once.
        assert(g.OnOutputClosing(false));
        assert(!g.pin_high());
        assert(!g.OnOutputClosing(false));  // a second check writes nothing
        // The next open (wake, a locked MP3, a lock-voice reply) raises it first.
        assert(g.OnOutputOpened());
        assert(g.pin_high());
        // speaker_amp_test still wins.
        audioguard::AmpGate t;
        t.test_low = true;
        assert(!t.OnOutputClosing(false));  // no pin write while the test holds it
        std::puts("sleep gpio host test OK");
        return 0;
    }
    """
)


def compile_and_run(source):
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        exe = Path(tmp) / "t"
        src.write_text(source)
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src), "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


class SleepGpioTest(unittest.TestCase):
    def test_keep_list_matches_t3_table(self):
        names, pins = keep_list()
        self.assertEqual(len(pins), len(set(pins)), names)
        self.assertEqual(set(pins), EXPECTED_KEEP)
        self.assertFalse(set(pins) & STAY_ISOLATED)
        self.assertNotIn("AUDIO_I2S_GPIO_DIN", names)
        self.assertNotIn("BATTERY_ADC_GPIO", names)

    def test_isolated_pins_are_what_we_think(self):
        pins = config_pins()
        self.assertEqual(pins["AUDIO_I2S_GPIO_DIN"], 6)
        self.assertEqual(pins["BATTERY_ADC_GPIO"], 4)
        self.assertEqual(pins["EXIO_INT_GPIO"], 8)
        self.assertEqual(pins["PWR_BUTTON_GPIO"], 16)
        self.assertEqual(pins["BOOT_BUTTON_GPIO"], 0)

    def test_applied_last_in_late_initialize(self):
        src = board("cyberdeck_board.cc")
        late = body(src, "void LateInitialize()")
        self.assertIn("KeepDrivenPinsInSleep();", late)
        self.assertGreater(late.index("KeepDrivenPinsInSleep();"), late.index("SfxPlayer::GetInstance().Start();"))
        self.assertGreater(late.index("KeepDrivenPinsInSleep();"), late.index("SdVoice::GetInstance().Mount()"))
        fn = body(src, "void KeepDrivenPinsInSleep()")
        self.assertIn("gpio_sleep_sel_dis(pin)", fn)
        self.assertIn("gpio_dump_io_configuration(stdout, mask)", fn)
        self.assertIn("Sleep GPIO:", fn)
        self.assertIn("static_assert(SleepKeepListOk()", src)
        # Nothing re-enables the sleep switch on these pins.
        code = code_only(src)
        self.assertNotIn("gpio_wakeup_disable", code)
        self.assertNotIn("gpio_sleep_sel_en", code)

    def test_workaround_stays_default(self):
        cfg = board("config.json")
        self.assertNotIn("GPIO_RESET_WORKAROUND", cfg)
        self.assertNotIn("PM_SLP_DISABLE_GPIO", cfg)
        self.assertIn("CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION=y", cfg)
        self.assertIn("CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP=n", cfg)

    def test_t1_amp_drop_when_never_opened(self):
        codec = board("cyberdeck_audio_codec.h")
        fn = body(codec, "void EnsureI2sIdle()")
        self.assertIn("std::lock_guard<std::mutex> lock(power_mutex_)", fn)
        self.assertIn("!input_enabled() && !output_enabled()", fn)
        self.assertIn("amp_.OnOutputClosing(keep_output_.load())", fn)
        self.assertIn('"locked, speaker never opened"', fn)
        # The open path still raises, settles 20 ms, then plays the silence.
        run = body(codec, "void RunPlanLocked(")
        self.assertIn("kAmpSettleMs", run)
        self.assertLess(run.index('amp_pin_(true, "speaker open")'), run.index("BoxAudioCodec::OutputData(silence)"))
        self.assertIn("sleep gpio host test OK", compile_and_run(CPP_TEST))

    def test_guardrails(self):
        self.assertRegex(board("config.h"), r"#define\s+LCD_SLEEP_ON_LOCK\s+0\b")
        src = board("cyberdeck_board.cc")
        fn = code_only(body(src, "void KeepDrivenPinsInSleep()"))
        self.assertNotIn("Tca9554", fn)
        self.assertNotIn("SetExio", fn)


if __name__ == "__main__":
    unittest.main()

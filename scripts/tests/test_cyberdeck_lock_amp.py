"""Host tests for PR #50 (from the PR #49 overnight lock test: ~30-37 mA locked
with Wi-Fi off and LOCK VOICE WAKE off, the same as before PR #49).

- speaker amp (TCA9554 EXIO7, audio_guard.h AmpGate): off only while locked
  with the speaker closed, on again before any audio plays, never touched while
  the screen is awake; the codec raises it after the DAC opens and before the
  priming silence, and drops it before the DAC closes;
- light sleep counter (lock_power.h SleepAccum): exact sums, per-mille share,
  unsigned deltas across a wrap; the IRAM exit callback only adds;
- step FIFO under light sleep (FifoStats): the 1 Hz loop with wake jitter drains
  on time, never finds the 128-sample FIFO full, and a late drain is reported;
- last-lock summary (RTC no-init): sealed / validated, the wake notice text;
- wiring greps: TCA9554 read-modify-write under a mutex, EXIO6 untouched, the
  callback registered, dumps at 3 / 10 / 60 / 600 s, LCD_SLEEP_ON_LOCK still 0.
"""

import json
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

CPP_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <random>
    #include "audio_guard.h"
    #include "lock_power.h"

    using namespace lockpwr;

    // The codec's open / close order with the gate, as RunPlanLocked runs it.
    struct Pin {
        bool high = true;  // Tca9554Latch boot: EXIO7 high
        int writes = 0;
        void Set(bool h) { high = h; writes++; }
    };
    struct Codec {
        audioguard::AmpGate gate;
        Pin pin;
        bool out_open = false;
        bool keep = true;   // screen awake
        bool audio_before_amp = false;
        void Open() {
            out_open = true;               // DAC biased
            if (gate.OnOutputOpened()) pin.Set(true);
            if (!pin.high && !gate.test_low) audio_before_amp = true;  // the silence / audio would be lost
        }
        void Close() {
            audioguard::DuplexState st;
            st.out_open = out_open;
            st.keep_output = keep;
            audioguard::Plan p = audioguard::PlanCloseOutput(st);
            for (int i = 0; i < p.count; i++) {
                if (p.steps[i] == audioguard::Step::kCloseOutput) {
                    if (gate.OnOutputClosing(keep)) pin.Set(false);
                    out_open = false;
                }
            }
        }
    };

    void AmpTests() {
        Codec c;
        // Awake: open, sounds, close requests are deferred: the amp never moves.
        c.Open();
        c.Close();
        c.Close();
        assert(c.pin.high && c.pin.writes == 0 && c.out_open);
        // Lock: keep off, the close is real: amp low.
        c.keep = false;
        c.Close();
        assert(!c.pin.high && !c.out_open && c.pin.writes == 1);
        // A second close while closed does nothing.
        c.Close();
        assert(c.pin.writes == 1);
        // Locked MP3 / TTS: open raises it first, then the close drops it again.
        c.Open();
        assert(c.pin.high && c.pin.writes == 2 && !c.audio_before_amp);
        c.Close();
        assert(!c.pin.high);
        // Wake: nothing moves until the first sound; that open raises it.
        c.keep = true;
        assert(!c.pin.high);
        c.Open();
        assert(c.pin.high && !c.audio_before_amp);
        // Awake close stays deferred (amp on: instant SFX).
        c.Close();
        assert(c.pin.high && c.out_open);
        // Test override: low while open, back on afterwards, gate state kept.
        audioguard::AmpGate g;
        g.test_low = true;
        assert(!g.pin_high() && g.on);
        g.test_low = false;
        assert(g.pin_high());
        // Closing during the test keeps the pin low and does not double-write.
        g.test_low = true;
        assert(!g.OnOutputClosing(false) && !g.on);
        assert(!g.OnOutputOpened() && g.on);  // test still holds it low
        g.test_low = false;
        assert(g.pin_high());
        static_assert(audioguard::kAmpSettleMs > 0 && audioguard::kAmpSettleMs <= 50, "short settle");
    }

    void SleepTests() {
        SleepAccum a;
        a.Add(0);
        a.Add(-5);
        assert(a.entries == 0 && a.ms == 0 && a.attempts == 2);  // PR #51: skips count as attempts
        long long total = 0;
        std::mt19937 rng(7);
        for (int i = 0; i < 100000; i++) {
            int us = static_cast<int>(rng() % 900000) + 1;
            total += us;
            a.Add(us);
        }
        assert(a.entries == 100000 && a.attempts == 100002);
        assert(static_cast<long long>(a.ms) * 1000 + a.rem_us == total);
        // Clamp: a huge value can't overflow the 32-bit math.
        SleepAccum b;
        b.Add(10000000000LL);
        assert(b.ms == 0xFFFFFFFFu / 1000u);
        // Unsigned deltas across a wrap.
        SleepMark from{0u, 0xFFFFFFF0u, 0xFFFFFF00u}, to{0u, 0x10u, 0x100u};
        assert(to.ms - from.ms == 0x200u && to.entries - from.entries == 0x20u);
        assert(SleepPermille(500, 1000) == 500);
        assert(SleepPermille(2000, 1000) == 1000);
        assert(SleepPermille(5, 0) == 0);
        char line[128];
        FormatSleep(line, sizeof(line), SleepMark{20, 10, 1000}, SleepMark{170, 110, 9000}, 10000);
        assert(std::strstr(line, "light sleep 80.0 %") != nullptr);
        assert(std::strstr(line, "attempts 150, slept 100") != nullptr);
    }

    // The locked behavior loop: vTaskDelay(1000) with tickless idle wakes a
    // little late (timer + light-sleep exit), drains once >= 2950 ms passed.
    // The FIFO fills at 31.25 Hz and holds 128 samples.
    FifoStats Simulate(int hours, int max_late_ms, unsigned seed, int extra_stall_at = -1, int stall_ms = 0) {
        std::mt19937 rng(seed);
        FifoStats f;
        double fifo = 0;
        long long now = 0, last = 0;
        const long long end = hours * 3600LL * 1000;
        int loops = 0;
        while (now < end) {
            long long step = kLockLoopMs + static_cast<long long>(rng() % (max_late_ms + 1));
            if (loops++ == extra_stall_at) step += stall_ms;
            fifo += static_cast<double>(step) / kLockImuSampleMs;
            if (fifo > kLockFifoSamples) fifo = kLockFifoSamples;  // overflow: oldest lost
            now += step;
            if (now - last >= kLockFifoDrainMs - 50) {
                int n = static_cast<int>(fifo);
                f.OnDrain(n, static_cast<uint32_t>(now - last), kLockFifoSamples, kLockImuSampleMs);
                fifo -= n;
                last = now;
            }
        }
        return f;
    }

    void FifoTests() {
        static_assert(kLockFifoSamples * kLockImuSampleMs > kLockFifoDrainMs + kLockLoopMs, "depth");
        for (unsigned seed = 1; seed <= 20; seed++) {
            // Up to 50 ms late per loop wake (tick + light-sleep exit slack).
            FifoStats f = Simulate(2, 50, seed);
            assert(f.full == 0 && f.late == 0);
            assert(f.max_batch < static_cast<uint32_t>(kLockFifoSamples));
            assert(f.max_gap_ms < 4100);
            const uint32_t exp = FifoStats::Expected(2 * 3600 * 1000LL, kLockFifoDrainMs);
            // A drain every 3-4 loop periods: between 3/4 and all of the nominal count.
            assert(f.drains >= exp * 3 / 4 && f.drains <= exp);
        }
        // A stalled loop (e.g. a blocked task) is reported, not hidden.
        FifoStats s = Simulate(1, 10, 3, 500, 3000);
        assert(s.full >= 1 && s.late >= 1);
        char line[200];
        FormatFifo(line, sizeof(line), s, 3600 * 1000LL, kLockFifoDrainMs, kLockFifoSamples, 1234);
        assert(std::strstr(line, "steps +1234") != nullptr && std::strstr(line, "late 1") != nullptr);
    }

    void SummaryTests() {
        LockSummary s;
        s.locked_s = 2 * 3600 + 45 * 60;
        s.dmv = -120;
        s.dpct = -9;
        s.ma = 33;
        s.sleep_permille = 974;
        s.steps = 412;
        assert(!LockSummaryValid(s));
        SealLockSummary(s);
        assert(LockSummaryValid(s));
        LockSummary t = s;
        t.steps++;
        assert(!LockSummaryValid(t));  // a changed field breaks the seal
        LockSummary junk;
        unsigned char noise[sizeof(LockSummary)];
        std::memset(noise, 0xA5, sizeof(noise));
        std::memcpy(&junk, noise, sizeof(junk));
        assert(!LockSummaryValid(junk));  // RTC no-init garbage after a power cut
        char n[112];
        FormatLockNotice(n, sizeof(n), s);
        assert(std::strcmp(n, "Locked 2h45m: -9% (-120 mV), ~33 mA, sleep 97.4%, +412 steps") == 0);
        LockSummary u;
        u.locked_s = 20 * 60;
        u.ma = -1;
        u.sleep_permille = -1;
        FormatLockNotice(n, sizeof(n), u);
        assert(std::strcmp(n, "Locked 20m: +0% (+0 mV), +0 steps") == 0);
        static_assert(sizeof(LockSummary) % 4 == 0, "whole words");
        static_assert(kLockNoticeMinSecs == 600, "10 min notice");
    }

    int main() {
        AmpTests();
        SleepTests();
        FifoTests();
        SummaryTests();
        std::printf("lock amp host test OK\n");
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
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wformat-truncation=2", f"-I{BOARD}",
               str(src), "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


def board(name):
    return (BOARD / name).read_text()


def body(text, start):
    """The brace-balanced body that follows the first `start`."""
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


class LockAmpLogicTest(unittest.TestCase):
    def test_pure_logic(self):
        self.assertIn("lock amp host test OK", compile_and_run(CPP_TEST))


class LockAmpWiringTest(unittest.TestCase):
    def test_codec_amp_order(self):
        codec = board("cyberdeck_audio_codec.h")
        open_step = codec[codec.index("case Step::kOpenOutput:"):codec.index("case Step::kOpenInput:")]
        # DAC open -> amp up (+ settle) -> priming silence.
        i_dac = open_step.index("BoxAudioCodec::EnableOutput(true)")
        i_amp = open_step.index("amp_.OnOutputOpened()")
        i_settle = open_step.index("kAmpSettleMs")
        i_sil = open_step.index("BoxAudioCodec::OutputData(silence)")
        self.assertLess(i_dac, i_amp)
        self.assertLess(i_amp, i_settle)
        self.assertLess(i_settle, i_sil)
        close_step = codec[codec.index("case Step::kCloseOutput:"):codec.index("case Step::kDeferClose:")]
        # Amp down before the DAC powers down, and only for a real (not kept) close.
        self.assertLess(close_step.index("amp_.OnOutputClosing(keep_output_.load())"),
                        close_step.index("BoxAudioCodec::EnableOutput(false)"))
        # The deferred close never touches the amp.
        defer = codec[codec.index("case Step::kDeferClose:"):codec.index("case Step::kForceOff:")]
        self.assertNotIn("amp", defer)

    def test_amp_pin_is_exio7_rmw_only(self):
        b = board("cyberdeck_board.cc")
        amp = body(b, "audio_codec.SetAmpControl(")
        self.assertIn("SetExio(EXIO_AUX", amp)
        self.assertNotIn("EXIO_PWR_HOLD", amp)
        self.assertNotIn("esp_io_expander", b)  # rule 20: never the stock driver
        self.assertIn("ReadBack(&out, &in)", amp)
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define EXIO_AUX\s+\(1u << 7\)")
        self.assertRegex(cfg, r"#define EXIO_PWR_HOLD\s+\(1u << 6\)")
        latch = board("tca9554_latch.cc")
        self.assertIn("std::lock_guard<std::mutex> lock(mutex_);", body(latch, "esp_err_t Tca9554Latch::Set("))
        readback = body(latch, "esp_err_t Tca9554Latch::ReadBack(")
        self.assertNotIn("Write(", readback)
        self.assertNotIn("kRegDirection, 0xFF", latch)  # never a reset write

    def test_amp_test_tool(self):
        b = board("cyberdeck_board.cc")
        self.assertIn('"self.cyberdeck.speaker_amp_test"', b)
        self.assertIn("RegisterAmpTestTool(mcp);", b)
        self.assertRegex(b, r"__attribute__\(\(noinline\)\) void RegisterAmpTestTool")
        tool = body(b, "void RegisterAmpTestTool(")
        self.assertIn("AmpTest(true)", tool)
        self.assertIn("AmpTest(false)", tool)  # always restored (timer, or at once on failure)
        self.assertIn("esp_timer_start_once", tool)

    def test_light_sleep_callback_minimal(self):
        p = board("cyberdeck_power.cc")
        cb = body(p, "esp_err_t IRAM_ATTR OnLightSleepExit(")
        self.assertEqual(re.sub(r"\s+", " ", cb).strip(), "{ g_sleep.Add(slept_us); return ESP_OK; }")
        self.assertIn("DRAM_ATTR lockpwr::SleepAccum g_sleep;", p)
        self.assertIn("esp_pm_light_sleep_register_cbs(&cbs)", p)
        self.assertIn("cbs.exit_cb = OnLightSleepExit;", p)
        lp = board("lock_power.h")
        add = body(lp, "inline void Add(int64_t slept_us)")
        for banned in ("printf", "LOG", "malloc", "new ", "lock", "/ 1000)", "% 1000)"):
            self.assertNotIn(banned, add)
        self.assertIn("always_inline", lp[lp.index("struct SleepAccum"):lp.index("struct SleepMark")])
        cfg = json.loads(board("config.json"))
        append = cfg["builds"][0]["sdkconfig_append"]
        for opt in ("CONFIG_PM_ENABLE=y", "CONFIG_FREERTOS_USE_TICKLESS_IDLE=y", "CONFIG_PM_LIGHT_SLEEP_CALLBACKS=y"):
            self.assertIn(opt, append)
        self.assertFalse([o for o in append if "WAKE_WORD" in o])

    def test_dumps_and_summary(self):
        p = board("cyberdeck_power.cc")
        dumps = p[p.index("constexpr int64_t kDumpAtUs[]"):p.index("constexpr int kDumpCount")]
        for s in ("3LL", "10LL", "60LL", "600LL"):
            self.assertIn(s, dumps)
        self.assertNotIn("20LL", dumps)
        self.assertIn("RTC_NOINIT_ATTR uint32_t g_last_lock_words", p)
        self.assertIn("SealLockSummary(sum)", p)
        self.assertIn('"last_lock"', p)
        self.assertIn('"speaker_amp"', p)
        self.assertIn("sleep_at_lock_ = SleepNow();", p)
        # The lock dumps print the sleep share and the FIFO drain counters.
        state = body(p, "void CyberdeckPower::LogLockState(")
        self.assertIn("FormatLockLines(", state)
        # The summary is built off the SetScreenAwake frame.
        self.assertIn("__attribute__((noinline)) void BuildWakeSummary(", board("cyberdeck_power.h"))

    def test_fifo_stats_wired(self):
        a = board("anya_behavior.cc")
        drain = body(a, "void AnyaBehaviorManager::DrainStepFifo(")
        self.assertIn("fifo_stats_.OnDrain(n, gap_ms", drain)
        self.assertLess(drain.index("fifo_stats_.OnDrain"), drain.index("if (n <= 0)"))  # empty drains count
        self.assertIn("fifo_stats_ = lockpwr::FifoStats();", a)
        self.assertIn("Qmi8658::kFifoSamples == lockpwr::kLockFifoSamples", a)
        # The FIFO stays accel only (no gyro) while locked.
        s = board("deck_sensors.cc")
        self.assertIn("WriteReg(qmi::kCtrl7, 0x01)", body(s, "bool Qmi8658::EnterLowPower("))

    def test_guardrails_unchanged(self):
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0")
        self.assertRegex(cfg, r"#define LVGL_FLUSH_TASK_PRIORITY\s+6")
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", board("tama_engine.h"))
        self.assertIn("constexpr uint16_t kSaveVersion = 3;", board("rpg_save.h"))


if __name__ == "__main__":
    unittest.main()

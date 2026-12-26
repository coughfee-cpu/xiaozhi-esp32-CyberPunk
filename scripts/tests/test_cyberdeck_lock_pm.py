"""Host tests for the PR #47 locked-screen PM fixes (from the PR #46 device log):

- both I2S channels (and their "i2s_driver" APB_FREQ_MAX PM locks) are released
  once both codec devices are closed, whatever esp_codec_dev left enabled;
- the lock / deep-standby task audit (which core runs the dump, CPU per task);
- the wake snapshot is taken BEFORE the wake restores EXIO1 / the touch poll;
- the locked IMU at 31.25 Hz with 3 s FIFO drains counts the same steps as the
  PR #46 62.5 Hz / 1 s baseline (no overflow, no lost or double steps);
- USB-C / charging, rising voltage, short or inconsistent locks give no mA figure.
"""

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
    #include <algorithm>
    #include <cassert>
    #include <cmath>
    #include <cstdio>
    #include <cstring>
    #include <random>
    #include "lock_power.h"
    #include "motion_detect.h"

    using namespace lockpwr;

    // A walk: sinusoidal |a| (milli-g) with a 2nd harmonic and noise.
    struct Gait {
        double amp, hz, phase;
        float noise;
        unsigned seed;
    };
    // |a| sampled on a shared 1 ms grid so both rates see the same signal.
    std::vector<int32_t> Signal(const Gait& g, int ms) {
        std::mt19937 rng(g.seed);
        std::normal_distribution<float> n(0, g.noise);
        std::vector<int32_t> out(ms);
        for (int t = 0; t < ms; t++) {
            double s = t / 1000.0;
            double a = 1.0 + g.amp * std::sin(2 * M_PI * g.hz * s + g.phase) +
                       0.4 * g.amp * std::sin(4 * M_PI * g.hz * s + 0.7 + g.phase);
            out[t] = static_cast<int32_t>((a + n(rng)) * 1000);
        }
        return out;
    }

    // Continuous polling at `period` ms (the reference).
    int Continuous(const std::vector<int32_t>& sig, int period, float alpha) {
        StepDetector d(alpha);
        int steps = 0;
        for (int t = 0; t < static_cast<int>(sig.size()); t += period) steps += d.Feed(sig[t], t);
        return steps;
    }

    // FIFO bursts: samples every `period` ms, drained every `drain` ms (+ loop
    // jitter up to `loop` ms), timestamped by FifoClock like the firmware.
    // Returns steps; *max_burst = the largest drain (must stay <= 128).
    int Bursts(const std::vector<int32_t>& sig, int period, int drain, int loop, float alpha, unsigned seed,
               int* max_burst) {
        std::mt19937 rng(seed);
        std::uniform_int_distribution<int> jitter(0, loop);
        StepDetector d(alpha);
        FifoClock clock(period);
        const int total = static_cast<int>(sig.size()) / period;
        int i = 0, steps = 0;
        int64_t now = 0;
        *max_burst = 0;
        while (i < total) {
            now += drain + jitter(rng) - loop / 2;
            int ready = static_cast<int>(now / period) - i;  // samples the chip has buffered
            int n = std::min(ready, total - i);
            if (n <= 0) continue;
            *max_burst = std::max(*max_burst, n);
            // The signal ends at `total`: a read after that sees only what was
            // recorded (on the device the FIFO keeps filling, so this is just
            // the end of the test signal, not lost samples).
            const int64_t read_at = std::min<int64_t>(now, int64_t(total) * period);
            int64_t t = clock.Burst(n, read_at);
            for (int k = 0; k < n; k++, i++, t += period) steps += d.Feed(sig[i * period], t);
        }
        return steps;
    }

    int main() {
        std::setvbuf(stdout, nullptr, _IONBF, 0);
        // ============================================= A: I2S PM lock release
        {   // PR #46 leak: duplex channels created enabled, only the mic ever
            // opened, both devices closed -> TX still enabled (one lock).
            I2sChannels c;
            c.Create();
            assert(c.pm_locks() == 2);
            c.Open(false);
            c.Close(false);
            c.Close(true);  // never opened: esp_codec_dev returns early
            assert(c.pm_locks() == 1 && c.tx_on && !c.rx_on);
            assert(c.NeedsForceOff());
            assert(c.ForceOff() == 1);
            assert(c.pm_locks() == 0 && !c.NeedsForceOff());
        }
        {   // Both opened, closed speaker first: RX disable deferred, then
            // both closed -> pending applied, nothing left.
            I2sChannels c;
            c.Create();
            c.Open(false);
            c.Open(true);
            c.Close(true);
            assert(c.tx_pending && c.tx_on);   // TX keeps clocking the open mic
            c.Close(false);
            assert(c.pm_locks() == 0 && !c.NeedsForceOff());
            assert(c.ForceOff() == 0);         // nothing to release: a no-op
        }
        {   // Mic closed first while the speaker plays: RX deferred (S3 rule),
            // then the speaker closes -> both off.
            I2sChannels c;
            c.Create();
            c.Open(true);
            c.Open(false);
            c.Close(false);
            assert(c.rx_pending && c.rx_on && c.pm_locks() == 2);
            c.Close(true);
            assert(c.pm_locks() == 0);
        }
        {   // Never force while a device is open (music / locked wake word).
            I2sChannels c;
            c.Create();
            c.Open(true);
            assert(!c.NeedsForceOff());
            assert(c.ForceOff() == 0 && c.tx_on);
        }
        {   // Wake: reopen after a forced release re-enables what is used.
            I2sChannels c;
            c.Create();
            c.ForceOff();
            assert(c.pm_locks() == 0);
            c.Open(false);  // ES7210 check opens the mic: RX + TX (clock master)
            assert(c.rx_on && c.tx_on && c.pm_locks() == 2);
            c.Close(false);
            c.Close(true);
            // Every lock / wake cycle ends at zero locks after the verify step.
            if (c.NeedsForceOff()) c.ForceOff();
            assert(c.pm_locks() == 0);
        }
        {   // Lock / wake plans: verify after the codec standby, reopen before
            // the ES7210 check; audio-busy locks never touch I2S.
            Inputs in;
            Plan lock = PlanLock(in);
            assert(lock.Has(Step::kI2sVerify));
            assert(lock.IndexOf(Step::kPaMute) < lock.IndexOf(Step::kI2sStop));
            assert(lock.IndexOf(Step::kCodecStandby) < lock.IndexOf(Step::kI2sVerify));
            assert(lock.IndexOf(Step::kI2sVerify) < lock.IndexOf(Step::kBacklightEnableOff));
            Plan wake = PlanWake(in);
            assert(wake.IndexOf(Step::kBacklightRestore) < wake.IndexOf(Step::kI2sReopen));
            assert(wake.IndexOf(Step::kI2sReopen) < wake.IndexOf(Step::kCodecCheck));
            in.audio_busy = true;
            assert(!PlanLock(in).Has(Step::kI2sVerify) && !PlanLock(in).Has(Step::kI2sStop));
            in.audio_busy = false;
            in.lock_voice_wake = true;
            assert(!PlanLock(in).Has(Step::kI2sVerify));
            assert(std::strcmp(StepName(Step::kI2sVerify), "i2s verified off") == 0);
            assert(std::strcmp(StepName(Step::kI2sReopen), "i2s reopen") == 0);
        }

        // ============================================= B: task audit
        {
            TaskRow before[4] = {}, after[5] = {};
            auto set = [](TaskRow& r, uint32_t id, uint32_t run, int core, const char* name) {
                r.id = id; r.run = run; r.core = static_cast<int8_t>(core);
                std::snprintf(r.name, sizeof(r.name), "%s", name);
            };
            set(before[0], 1, 1000, 0, "IDLE0");
            set(before[1], 2, 2000, 1, "IDLE1");
            set(before[2], 3, 500, 1, "taskLVGL");
            set(before[3], 4, 0xFFFFFF00u, 0, "main");    // wraps during the window
            set(after[0], 1, 1000 + 2'940'000, 0, "IDLE0");  // 98 % idle over 3 s
            set(after[1], 2, 2000 + 2'700'000, 1, "IDLE1");  // 90 % idle
            set(after[2], 3, 500 + 240'000, 1, "taskLVGL");   // 8 %
            set(after[3], 4, 0x00000F00u, 0, "main");         // +0x1000 us across the wrap
            set(after[4], 9, 30'000, 1, "anya_behavior");     // created after the lock
            TaskDelta d[8];
            int n = RankTaskDeltas(before, 4, after, 5, 3'000'000, d, 8);
            assert(n == 5);
            for (int i = 1; i < n; i++) assert(d[i - 1].run >= d[i].run);  // largest first
            assert(std::strcmp(d[0].row->name, "IDLE0") == 0);
            assert(CoreBusyPerMille(d, n, 0) == 20);
            assert(CoreBusyPerMille(d, n, 1) == 100);
            int lvgl = -1, mainr = -1, anya = -1;
            for (int i = 0; i < n; i++) {
                if (!std::strcmp(d[i].row->name, "taskLVGL")) lvgl = i;
                if (!std::strcmp(d[i].row->name, "main")) mainr = i;
                if (!std::strcmp(d[i].row->name, "anya_behavior")) anya = i;
            }
            assert(d[lvgl].per_mille == 80);
            assert(d[mainr].run == 0x1000u);            // wrap-safe delta
            assert(d[anya].run == 30'000);              // new task counts from 0
            // Keeping only the top 2 still keeps the largest two.
            TaskDelta top[2];
            assert(RankTaskDeltas(before, 4, after, 5, 3'000'000, top, 2) == 2);
            assert(std::strcmp(top[0].row->name, "IDLE0") == 0 && std::strcmp(top[1].row->name, "IDLE1") == 0);
            assert(CoreBusyPerMille(top, 2, 0) == 20);
            assert(CoreBusyPerMille(d, 0, 0) == -1);    // no idle row: unknown
            assert(RankTaskDeltas(before, 4, after, 5, 0, d, 8) == 0);  // no window: nothing
        }

        // ============================================= C: wake snapshot
        {
            assert(TouchPollHz(false, true, 80, 10) == 0);    // deep standby: stopped
            assert(TouchPollHz(false, false, 80, 10) == 12);  // locked 80 ms
            assert(TouchPollHz(true, false, 80, 10) == 100);  // awake
            WakeSnapshot w;
            w.lock_start_ms = 120'000;
            w.wake_ms = 120'000 + 301'000;
            w.lock_source = "auto";
            w.wake_source = "button";
            w.deep_standby = true;
            w.deep_standby_entered_ms = 120'000 + 300'000;
            w.touch_poll_hz = TouchPollHz(false, true, 80, 10);
            w.bl_enable_low = true;
            w.bl_duty = 0;
            char line[320];
            int len = FormatWakeSnapshot(line, sizeof(line), w);
            assert(len > 0 && len < static_cast<int>(sizeof(line)));
            assert(std::strstr(line, "before restore"));
            assert(std::strstr(line, "locked 301000 ms"));
            assert(std::strstr(line, "by auto"));
            assert(std::strstr(line, "by button"));
            assert(std::strstr(line, "deep_standby=1 entered_ms 420000"));
            assert(std::strstr(line, "touch_poll_hz 0"));
            assert(std::strstr(line, "bl duty 0 enable low"));
            char tiny[24];
            FormatWakeSnapshot(tiny, sizeof(tiny), w);  // truncates, never overflows
            assert(std::strlen(tiny) == sizeof(tiny) - 1);
        }

        // ============================================= D: 31.25 Hz / 3 s FIFO
        static_assert(FifoDrainSafe(kLockImuSampleMs, 128, kLockFifoDrainMs, kLockLoopMs), "3 s drain fits");
        static_assert(!FifoDrainSafe(kLockImuSampleMs, 128, 4000, kLockLoopMs), "4 s would overflow");
        static_assert(FifoDrainSafe(16, 128, 1000, 500), "PR #46 baseline");
        static_assert(!FifoDrainSafe(16, 128, 3000, 1000), "62.5 Hz can't drain every 3 s");
        {
            int total_ref = 0, total_new = 0, worst = 0;
            int max_burst = 0;
            const double hz[] = {1.4, 1.7, 2.0, 2.3, 2.8};
            const double amp[] = {0.20, 0.25, 0.35};
            unsigned seed = 7;
            for (double h : hz) {
                for (double a : amp) {
                    Gait g{a, h, 0.3 * h, 0.03f, seed++};
                    auto sig = Signal(g, 120'000);
                    int mb_ref = 0, mb_new = 0;
                    const int ref = Bursts(sig, 16, 1000, 500, 0.5f, seed, &mb_ref);            // PR #46
                    const int cont = Continuous(sig, 16, 0.5f);
                    const int now = Bursts(sig, kLockImuSampleMs, kLockFifoDrainMs, kLockLoopMs,
                                           kLockStepAlpha, seed + 99, &mb_new);
                    assert(ref == cont);              // PR #46 bursts == polling (FifoClock)
                    assert(mb_new <= 128 && mb_ref <= 128);  // never overflows
                    max_burst = std::max(max_burst, mb_new);
                    worst = std::max(worst, std::abs(now - ref));
                    total_ref += ref;
                    total_new += now;
                    // the new rate counts what continuous 31.25 Hz polling counts
                    assert(now == Continuous(sig, kLockImuSampleMs, kLockStepAlpha));
                }
            }
            std::printf("31.25 Hz: %d steps vs %d at 62.5 Hz, worst gait %d, max burst %d\n", total_new, total_ref,
                        worst, max_burst);
            assert(total_ref > 2000);
            assert(worst <= 1);                                   // per 2-minute walk (measured: 0)
            assert(std::abs(total_new - total_ref) * 100 <= total_ref);  // within 1 %
            assert(max_burst >= 90 && max_burst <= 128);
        }
        {   // Standing still / sway (no steps at either rate).
            Gait still{0.02, 0.5, 0, 0.03f, 41};
            auto sig = Signal(still, 60'000);
            int mb = 0;
            assert(Bursts(sig, kLockImuSampleMs, kLockFifoDrainMs, kLockLoopMs, kLockStepAlpha, 3, &mb) == 0);
            Gait sway{0.06, 0.8, 0, 0.06f, 43};
            auto s2 = Signal(sway, 60'000);
            assert(Bursts(s2, kLockImuSampleMs, kLockFifoDrainMs, kLockLoopMs, kLockStepAlpha, 5, &mb) == 0);
        }
        {   // A drain bigger than the FIFO (a stalled task) loses samples but
            // never double counts: FifoClock resyncs.
            Gait g{0.3, 2.0, 0, 0.02f, 77};
            auto sig = Signal(g, 60'000);
            StepDetector cont(kLockStepAlpha), burst(kLockStepAlpha);
            FifoClock clock(kLockImuSampleMs);
            int cs = 0, bs = 0;
            const int total = 60'000 / kLockImuSampleMs;
            for (int i = 0; i < total; i++) cs += cont.Feed(sig[i * kLockImuSampleMs], int64_t(i) * kLockImuSampleMs);
            int i = 0;
            while (i < total) {
                int n = std::min(93, total - i);
                if (i >= 600 && i < 700) { i += 200; continue; }  // 200 samples overwritten
                int64_t t = clock.Burst(n, int64_t(i + n) * kLockImuSampleMs);
                for (int k = 0; k < n; k++, i++, t += kLockImuSampleMs) bs += burst.Feed(sig[i * kLockImuSampleMs], t);
            }
            assert(bs <= cs && bs >= cs - 16);
        }

        // ============================================= E: battery / mA gating
        {
            BatteryMark lock{3916, 3918, 68, 68, false};
            BatteryMark wake{3913, 3921, 60, 67, false};
            // The PR #46 log: 982 s, -8 % shown for -3 mV (-1 % on the curve).
            DrainEstimate e = EstimateDrain(lock, wake, 982);
            assert(e.why == Drain::kDisagree && e.ma == 0);
            e = EstimateDrain(lock, wake, 300);              // the ~5 min the user timed
            assert(e.why == Drain::kTooShort && e.ma == 0);
            BatteryMark fine{3880, 3882, 67, 67, false};
            assert(EstimateDrain(lock, fine, 14 * 60).why == Drain::kTooShort);  // < 15 min, even if consistent
            // USB-C: the charging flag at either end suppresses the estimate.
            BatteryMark usb = wake;
            usb.charging = true;
            assert(EstimateDrain(lock, usb, 4 * 3600).why == Drain::kCharging);
            assert(EstimateDrain(usb, wake, 4 * 3600).why == Drain::kCharging);
            assert(EstimateDrain(lock, usb, 4 * 3600).ma == 0);
            // Raw voltage rising over the lock = fed from USB (no flag yet).
            BatteryMark rise{3980, 3990, 69, 74, false};
            assert(EstimateDrain(lock, rise, 4 * 3600).why == Drain::kRising);
            // No drop.
            BatteryMark same{3915, 3917, 68, 68, false};
            assert(EstimateDrain(lock, same, 4 * 3600).why == Drain::kNoDrop);
            // A real 4 h 39 min lock: 56 % curve drop -> ~120 mA (PR #46 formula).
            BatteryMark a{4100, 4102, 92, 92, false}, b{3760, 3755, 36, 36, false};
            e = EstimateDrain(a, b, 4 * 3600 + 39 * 60);
            assert(e.why == Drain::kOk && e.ma == 120);
            for (int d = 0; d <= static_cast<int>(Drain::kNoDrop); d++) {
                assert(DrainWhy(static_cast<Drain>(d))[0] != '?');
            }
            char line[256];
            int len = FormatBatteryWake(line, sizeof(line), lock, wake, 4934, 982);
            assert(len > 0 && len < static_cast<int>(sizeof(line)));
            assert(std::strstr(line, "Battery wake: 3913 mV (raw 3921) 60 % [curve 67 %] usb no"));
            assert(std::strstr(line, "lock 3916 mV (raw 3918) 68 % at 4934 s"));
            assert(std::strstr(line, "-3 mV (raw +3), -8 % shown, -1 % curve in 982 s"));
            len = FormatBatteryWake(line, sizeof(line), lock, usb, 0, 60);
            assert(std::strstr(line, "usb yes"));
        }
        std::printf("lock pm host test OK\n");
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
        cmd = [cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src), "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


def read(name):
    return (BOARD / name).read_text()


class LockPmLogicTest(unittest.TestCase):
    def test_pure_logic(self):
        out = compile_and_run(CPP_TEST)
        self.assertIn("lock pm host test OK", out)


class LockPmWiringTest(unittest.TestCase):
    def test_i2s_release_in_codec(self):
        codec = read("cyberdeck_audio_codec.h")
        self.assertIn("ForceI2sOffIfIdleLocked()", codec)
        force = codec[codec.index("void ForceI2sOffIfIdleLocked()"):]
        force = force[:force.index("\n    }\n")]
        # RX before TX (TX is the clock master), only when both devices are closed.
        self.assertLess(force.index("i2s_channel_disable(rx_handle_)"), force.index("i2s_channel_disable(tx_handle_)"))
        self.assertIn("input_enabled()", force)
        self.assertIn("output_enabled()", force)
        # The ES7210 read-back on enable (PR #46) is kept; the 24 kHz rate untouched.
        self.assertIn("lockpwr::Es7210Healthy(", codec)
        self.assertIn("EnsureI2sIdle()", codec)
        power = read("cyberdeck_power.cc")
        self.assertIn("i2s_ensure_idle", power)
        board = read("cyberdeck_board.cc")
        self.assertIn("p.i2s_ensure_idle", board)
        self.assertIn("p.i2s_state", board)

    def test_dumps_on_main_task_with_audit(self):
        power = read("cyberdeck_power.cc")
        update = power[power.index("void CyberdeckPower::Update()"):]
        update = update[:update.index("\n}\n")]
        # Update runs on the LVGL task: it never dumps itself, it schedules.
        self.assertNotIn("LogLockState(locked_for)", update)
        self.assertIn('ScheduleDump(locked_for, "locked")', update)
        self.assertIn('ScheduleDump(standby_locked_for, "deep standby")', update)
        sched = power[power.index("void CyberdeckPower::ScheduleDump"):]
        sched = sched[:sched.index("\n}\n")]
        self.assertIn("Application::GetInstance().Schedule(", sched)
        self.assertIn("LogTaskAudit(tag)", sched)
        self.assertIn("uxTaskGetSystemState", power)
        self.assertIn("xTaskGetCoreID", power)
        self.assertIn("dump on core %d", power)
        self.assertEqual(power.count("    esp_pm_dump_locks(stdout);"), 1)

    def test_pm_configure_logged(self):
        power = read("cyberdeck_power.cc")
        self.assertIn('"esp_pm_configure(%d..%d MHz, light_sleep %d) -> %s', power)
        self.assertIn("esp_pm_get_configuration(", power)
        cfg = (BOARD / "config.json").read_text()
        self.assertIn("CONFIG_PM_ENABLE=y", cfg)
        self.assertIn("CONFIG_FREERTOS_USE_TICKLESS_IDLE=y", cfg)

    def test_periodic_timers_skip_unhandled(self):
        board = read("cyberdeck_board.cc")
        for name in ("pwr_hold", "rtc_sync"):
            i = board.index('args.name = "%s"' % name)
            block = board[i - 400:i + 200]
            self.assertIn("skip_unhandled_events = true", block, name)

    def test_wake_snapshot_before_restore(self):
        power = read("cyberdeck_power.cc")
        awake = power[power.index("void CyberdeckPower::SetScreenAwake"):]
        awake = awake[:awake.index("\n}\n")]
        snap = awake.index("snap.deep_standby = touch_stop_.load()")
        self.assertLess(snap, awake.index("touch_stop_ = false"))
        self.assertLess(awake.index("snap.bl_enable_low = bl_enable_off_"), awake.index("bl_enable_off_ = false"))
        self.assertLess(snap, awake.index("probes_.backlight_enable(true)"))
        self.assertIn("lockpwr::FormatWakeSnapshot(", awake)
        self.assertIn("deep_standby_since_us_ = now", power)
        # Logs leave the LVGL task (main task).
        self.assertIn("app.Schedule([this, text]()", awake)

    def test_wake_latency(self):
        disp = read("cyberdeck_display.cc")
        wake = disp[disp.index("void CyberdeckDisplay::WakeScreen"):]
        wake = wake[:wake.index("\n}\n")]
        self.assertIn("lvgl_port_task_wake(LVGL_PORT_EVENT_USER, nullptr)", wake)
        # Outside the LVGL lock (after the guarded block).
        self.assertLess(wake.index("ExitSleepLocked(source)"), wake.index("lvgl_port_task_wake"))
        self.assertIn("Wake: first frame %lld ms after wake", disp)
        cfg = read("config.h")
        self.assertRegex(cfg, r"#define LOCK_WAKE_BACKLIGHT_MS\s+300\b")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0\b")
        self.assertIn('EnterSleep("pwr")', disp)
        self.assertIn('EnterSleep("auto")', disp)

    def test_locked_imu_cadence(self):
        cfg = read("config.h")
        self.assertRegex(cfg, r"#define LOCK_TICK_MS\s+1000\b")
        self.assertRegex(cfg, r"#define LOCK_FIFO_DRAIN_MS\s+3000\b")
        sens = read("deck_sensors.cc")
        self.assertIn("kCtrl2LowPower = 0x18", sens)
        self.assertIn("kLowPowerSampleMs = 32", read("deck_sensors.h"))
        anya = read("anya_behavior.cc")
        self.assertIn("StepDetector(lockpwr::kLockStepAlpha)", anya)
        self.assertIn("lockpwr::FifoDrainSafe(Qmi8658::kLowPowerSampleMs", anya)

    def test_battery_raw_and_saves_unchanged(self):
        self.assertIn("raw_millivolts", read("battery_monitor.h"))
        self.assertIn("m.raw_mv = r.raw_millivolts", read("cyberdeck_board.cc"))
        self.assertIn("m.charging = r.charging", read("cyberdeck_board.cc"))
        # tama.sav v8 / rpg.sav v2 untouched by this PR.
        self.assertRegex(read("tama_engine.h"), r"kSaveVersion\s*=\s*8\b")
        self.assertRegex(read("rpg_save.h"), r"kSaveVersion\s*=\s*2\b")


if __name__ == "__main__":
    unittest.main()

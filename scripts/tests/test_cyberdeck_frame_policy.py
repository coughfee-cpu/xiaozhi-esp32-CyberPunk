"""Host tests for PR #49 (from the PR #48 on-device logs): 8-12 fps / 309-319 ms
UI lag on TAMA, menus, training and battles, plus the offline MQTT DNS loop.

- core / priority plan: no audio task that can starve LVGL shares its core,
  the panel flush outranks the AFE on core 0, audio_input stays on top;
- wake word parking: offline / real-time game / locked, only in idle (never a
  live voice session), restore waits for music, the codec is never touched;
- MQTT gate: no reconnect / DNS while offline (logged once), resume on connect;
- UI tick gaps: the lock never counts as a gap, spike lines are rate limited;
- fixed-step battles: the shot meter and fights run in real time at 8 fps and
  25 fps alike, a stall never fast-forwards more than 250 ms;
- idle silence fast path, and the wiring in the firmware (greps).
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

CPP_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <random>
    #include "frame_policy.h"
    #include "audio_guard.h"
    #include "tama_vs_flow.h"

    using namespace framepolicy;

    static_assert(PlanKeepsLvglFree(), "no audio task can starve LVGL on its core");
    static_assert(kFlushPriority > kAfePriority && kFlushPriority < kAudioInputPriority, "flush");
    static_assert(kAudioCore != kLvglCore, "audio off the LVGL core");
    static_assert(kFlushPriority == audioguard::kFlushPriority, "one flush priority");

    void PlanTests() {
        bool afe = false, opus = false, out = false, sfx = false;
        for (const auto& t : kTaskPlan) {
            if (std::strcmp(t.name, "audio_afe") == 0) afe = t.core == kAudioCore;
            if (std::strcmp(t.name, "opus_codec") == 0) opus = t.core == kAudioCore;
            if (std::strcmp(t.name, "audio_output") == 0) out = t.core == kAudioCore;
            if (std::strcmp(t.name, "sfx") == 0) sfx = t.core == kAudioCore;
            // Anything above LVGL's priority must not be on the LVGL core.
            if (t.priority > kLvglPriority) assert(t.core != kLvglCore);
        }
        assert(afe && opus && out && sfx);
        // The PR #48 boosts match the plan.
        for (const auto& b : audioguard::kPrioBoosts) {
            for (const auto& t : kTaskPlan) {
                if (std::strcmp(t.name, b.task) == 0) assert(t.priority == b.priority);
            }
        }
    }

    void ParkTests() {
        WakeInputs in;  // awake, online, no game
        assert(ParkReasons(in) == kParkNone);
        in.wifi_on = false;
        assert(ParkReasons(in) == kParkOffline);  // the PR #48 offline log
        in.wifi_on = true;
        in.net_up = false;
        assert(ParkReasons(in) == kParkOffline);  // Wi-Fi on, no IP yet
        in.net_up = true;
        in.game_realtime = true;
        assert(ParkReasons(in) == kParkGame);
        in.game_voice = true;  // GAME VOICE WAKE on: keep listening mid-fight
        assert(ParkReasons(in) == kParkNone);
        in.game_voice = false;
        in.screen_awake = false;  // locked: game never counts, lock does
        assert(ParkReasons(in) == kParkLocked);
        in.lock_voice = true;
        assert(ParkReasons(in) == kParkNone);

        // Only in idle: never mid-session, in either direction.
        assert(DecidePark(kParkGame, false, true, false) == ParkAction::kPark);
        assert(DecidePark(kParkGame, false, false, false) == ParkAction::kNone);
        assert(DecidePark(kParkNone, true, false, false) == ParkAction::kNone);
        assert(DecidePark(kParkGame, true, true, false) == ParkAction::kNone);
        assert(DecidePark(kParkNone, true, true, false) == ParkAction::kRestore);
        assert(DecidePark(kParkNone, true, true, true) == ParkAction::kNone);  // music owns it
        assert(DecidePark(kParkNone, false, true, false) == ParkAction::kNone);

        assert(GameRealtime(true, true, false, false));
        assert(!GameRealtime(true, false, false, false));  // TAMA menus: not real time
        assert(!GameRealtime(false, true, false, false));  // tab hidden
        assert(GameRealtime(false, false, true, true));
        assert(!GameRealtime(false, false, true, false));  // RPG hub / drawer

        char buf[32];
        assert(std::strcmp(ParkText(kParkNone, buf, sizeof(buf)), "none") == 0);
        ParkText(kParkOffline | kParkGame, buf, sizeof(buf));
        assert(std::strstr(buf, "offline") && std::strstr(buf, "game"));

        // Random walk: a voice session (not idle) never sees a park / restore.
        std::mt19937 rng(49);
        bool parked = false;
        for (int i = 0; i < 20000; i++) {
            WakeInputs w;
            w.screen_awake = rng() & 1;
            w.lock_voice = rng() & 1;
            w.wifi_on = (rng() % 4) != 0;
            w.net_up = (rng() % 4) != 0;
            w.game_realtime = rng() & 1;
            w.game_voice = (rng() % 4) == 0;
            const bool idle = (rng() % 3) != 0;
            const bool music = (rng() % 5) == 0;
            const ParkAction a = DecidePark(ParkReasons(w), parked, idle, music);
            if (!idle) assert(a == ParkAction::kNone);
            if (a == ParkAction::kPark) parked = true;
            if (a == ParkAction::kRestore) {
                assert(ParkReasons(w) == kParkNone && !music);
                parked = false;
            }
        }
    }

    void MqttTests() {
        MqttRetryGate g;
        // Offline: 10 reconnect timer fires -> one pause (one log), no connects.
        int connects = 0, pauses = 0;
        for (int i = 0; i < 10; i++) {
            RetryAction a = g.OnRetry(true, false);
            if (a == RetryAction::kConnect) connects++;
            if (a == RetryAction::kPause) pauses++;
        }
        assert(connects == 0 && pauses == 1 && g.paused && g.paused_count == 10);
        assert(!ShouldResolve(true, false));  // no getaddrinfo, no 7 s timeout
        // Wi-Fi connects: resume at once.
        assert(g.OnNetworkUp(false) && !g.paused);
        assert(g.OnRetry(true, true) == RetryAction::kConnect);
        assert(ShouldResolve(true, true));
        // Already connected and never paused: nothing to do.
        assert(!g.OnNetworkUp(true));
        // A non-Wi-Fi board keeps the stock behaviour.
        MqttRetryGate c;
        assert(c.OnRetry(false, false) == RetryAction::kConnect);
        assert(ShouldResolve(false, false));
    }

    void TickTests() {
        // The PR #48 log: a 19773 ms lock showed up as "tick gap 19810 ms".
        TickGapTracker t;
        int64_t now = 1000;
        for (int i = 0; i < 20; i++) { t.OnTick(now); now += 100; }
        assert(t.TakeMax() == 100);
        t.Reset();                        // lock
        now += 19773;                     // locked: the timer is paused
        t.Reset();                        // wake
        assert(t.OnTick(now) == 0);       // first awake tick: no gap
        now += 100;
        assert(t.OnTick(now) == 100);
        assert(t.TakeMax() == 100);
        assert(t.TakeMax() == 0);
        now += 230;
        assert(t.OnTick(now) == 230);
        assert(t.TakeMax() == 230);

        SpikeLimiter s;
        assert(!s.Allow(149, 0));
        assert(s.Allow(150, 0));
        assert(!s.Allow(400, 1999));      // at most one line per 2 s
        assert(s.Allow(400, 2000));

        FrameWindow w;
        w.render.Add(31400);
        w.render.Add(58000);
        w.flush.Add(11000);
        w.wait.Add(400);
        w.AddTouchGap(12);
        w.AddTouchGap(31);
        w.AddTimer(TimerId::kUi, 2000);
        w.AddTimer(TimerId::kTama, 41000);
        w.AddTimer(TimerId::kSleep, 500);
        char line[192];
        int n = FormatFrameWindow(line, sizeof(line), w);
        assert(n > 0 && n < static_cast<int>(sizeof(line)));
        assert(std::strstr(line, "render 44.7/58 ms"));
        assert(std::strstr(line, "touch gap 31 ms"));
        assert(std::strstr(line, "slowest cb tama 41 ms"));
        // Worst case still fits the display's buffer.
        FrameWindow big;
        big.render.Add(0xFFFFFFFFu);
        big.flush.Add(0xFFFFFFFFu);
        big.wait.Add(0xFFFFFFFFu);
        big.AddTouchGap(0xFFFFFFFFu);
        big.AddTimer(TimerId::kSleep, 0xFFFFFFFFu);
        n = FormatFrameWindow(line, sizeof(line), big);
        assert(n < static_cast<int>(sizeof(line)));
        w.Clear();
        assert(w.render.count == 0 && w.slowest_cb == TimerId::kNone);
    }

    // Simulates the page timer firing every `frame_ms` (plus jitter) and returns
    // the fight time the steps covered over `wall_ms` of real time.
    int FightMsAt(uint32_t frame_ms, int wall_ms, uint32_t seed) {
        FixedStepClock c{40, 250};
        std::mt19937 rng(seed);
        int64_t now = 5000;
        int steps = c.Advance(now);
        while (now < 5000 + wall_ms) {
            now += frame_ms + (rng() % 11) - 5;
            steps += c.Advance(now);
        }
        return steps * 40;
    }

    void ClockTests() {
        // 8 fps (the PR #48 battle log) and 25 fps run the fight at the same
        // speed: real time within one step.
        for (uint32_t seed = 1; seed < 20; seed++) {
            const int slow = FightMsAt(125, 10000, seed);
            const int fast = FightMsAt(40, 10000, seed);
            assert(slow >= 10000 - 80 && slow <= 10000 + 200);
            assert(fast >= 10000 - 80 && fast <= 10000 + 200);
        }
        // Before PR #49 one step per frame: 8 fps covered a third.
        assert(10000 / 125 * 40 == 3200);
        // A stall / hidden tab never fast-forwards more than 250 ms.
        FixedStepClock c{40, 250};
        c.Advance(0);
        assert(c.Advance(5000) == 6);  // 250 / 40, remainder kept
        assert(c.Advance(5030) == 1);  // 10 + 30 = 40
        c.Reset();
        assert(c.Advance(9000) == 1);  // first call after a reset: one step
        assert(c.Advance(8000) == 1);  // clock went back: restart, never negative

        // The real shot meter: its 4 s timeout fires after ~4 s of wall time at
        // 8 fps (1 step per frame would have taken 12.5 s).
        using namespace tama::vs;
        Meter m;
        m.Reset();
        FixedStepClock k{40, 250};
        int64_t now = 0;
        k.Advance(now);
        int wall = 0;
        while (!m.locked && wall < 20000) {
            now += 125;
            wall += 125;
            for (int s = k.Advance(now); s > 0; s--) m.Step(40);
        }
        assert(m.locked && m.timed_out);
        assert(wall >= kMeterTimeoutMs - 125 && wall <= kMeterTimeoutMs + 250);
    }

    void SilenceTests() {
        int16_t z[480] = {};
        assert(AllZero(z, 480));
        assert(AllZero(z, 0));
        z[479] = 1;
        assert(!AllZero(z, 480));
        z[479] = 0;
        z[0] = -1;
        assert(!AllZero(z, 480));
    }

    // PR #49: the output is never closed while the screen is awake, also with
    // the mic closed (wake word parked), so SFX need no open; locked, PR #47's
    // full release still holds.
    void DuplexTests() {
        using namespace audioguard;
        DuplexState awake_no_mic{false, true, true};
        Plan p = PlanCloseOutput(awake_no_mic);
        assert(p.count == 1 && p.steps[0] == Step::kDeferClose);
        DuplexState locked{false, true, false};
        Plan q = PlanCloseOutput(locked);
        bool closes = false, force = false;
        for (int i = 0; i < q.count; i++) {
            if (q.steps[i] == Step::kCloseOutput) closes = true;
            if (q.steps[i] == Step::kForceOff) force = true;
        }
        assert(closes && force);
        // Closing the input (wake word parked) while awake never touches TX.
        Plan r = PlanCloseInput(DuplexState{true, true, true});
        for (int i = 0; i < r.count; i++) {
            assert(r.steps[i] != Step::kCloseOutput && r.steps[i] != Step::kForceOff);
        }
    }

    int main() {
        PlanTests();
        ParkTests();
        MqttTests();
        TickTests();
        ClockTests();
        SilenceTests();
        DuplexTests();
        std::printf("frame policy host test OK\n");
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
               str(src), str(BOARD / "tama_vs_flow.cc"), str(BOARD / "tama_battle.cc"), "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


def read(path):
    return Path(path).read_text()


def board(name):
    return read(BOARD / name)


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


class FramePolicyLogicTest(unittest.TestCase):
    def test_pure_logic(self):
        out = compile_and_run(CPP_TEST)
        self.assertIn("frame policy host test OK", out)

    def test_pure_header(self):
        text = board("frame_policy.h")
        includes = re.findall(r"#include\s*[<\"]([^>\"]+)", text)
        self.assertEqual(set(includes) - {"cstddef", "cstdint", "cstdio"}, set())


class FramePolicyWiringTest(unittest.TestCase):
    def test_audio_tasks_pinned_to_core0(self):
        cores = read(ROOT / "main" / "audio" / "audio_task_cores.h")
        self.assertIn("CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_LCD_3_49_V2_CYBERDECK", cores)
        self.assertRegex(cores, r"AUDIO_HEAVY_TASK_CORE\s+0")
        service = read(ROOT / "main" / "audio" / "audio_service.cc")
        self.assertGreaterEqual(service.count("AUDIO_HEAVY_TASK_CORE"), 2)
        self.assertRegex(service, r'"opus_codec"[^;]*AUDIO_HEAVY_TASK_CORE')
        afe = read(ROOT / "main" / "audio" / "engines" / "afe_audio_engine.cc")
        self.assertIn("xTaskCreateStaticPinnedToCore", afe)
        self.assertIn("AUDIO_HEAVY_TASK_CORE", afe)
        sfx = board("sfx_player.cc")
        self.assertIn("framepolicy::kAudioCore", sfx)
        self.assertNotIn("tskNO_AFFINITY", sfx)

    def test_flush_priority(self):
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define LVGL_FLUSH_TASK_PRIORITY\s+6\b")
        self.assertRegex(cfg, r"#define LVGL_FLUSH_TASK_CORE\s+0\b")
        self.assertRegex(cfg, r"#define LVGL_TASK_CORE\s+1\b")
        self.assertIn("framepolicy::kFlushPriority == LVGL_FLUSH_TASK_PRIORITY", board("cyberdeck_board.cc"))

    def test_mqtt_gate(self):
        mqtt = read(ROOT / "main" / "protocols" / "mqtt_protocol.cc")
        self.assertIn("NetworkReady()", mqtt)
        self.assertIn("MQTT reconnect paused until Wi-Fi connects", mqtt)
        self.assertIn("void MqttProtocol::OnNetworkUp()", mqtt)
        start = body(mqtt, "bool MqttProtocol::StartMqttClient(")
        # The gate runs before any connect / DNS.
        self.assertLess(start.index("NetworkReady()"), start.index("Connect("))
        self.assertIn("virtual void OnNetworkUp()", read(ROOT / "main" / "protocols" / "protocol.h"))
        app = read(ROOT / "main" / "application.cc")
        self.assertIn("protocol_->OnNetworkUp()", body(app, "void Application::HandleNetworkConnectedEvent("))

    def test_wake_word_park(self):
        power = board("cyberdeck_power.cc")
        self.assertIn("framepolicy::DecidePark", power)
        self.assertIn("framepolicy::ParkReasons", power)
        self.assertIn("codec untouched", power)
        settings = board("cyberdeck_settings.cc")
        self.assertIn('"game_voice"', settings)
        self.assertIn('"self.cyberdeck.set_game_voice_wake"', board("cyberdeck_board.cc"))
        self.assertIn("__attribute__((noinline)) void RegisterGameVoiceTool", board("cyberdeck_board.cc"))
        display = board("cyberdeck_display.cc")
        self.assertIn("framepolicy::GameRealtime", display)
        self.assertIn("rpg_page_.in_combat()", display)

    def test_no_duplicate_brightness_tool(self):
        self.assertNotIn('"self.screen.set_brightness"', board("cyberdeck_board.cc"))

    def test_diag_wiring(self):
        display = board("cyberdeck_display.cc")
        wake = body(display, "void CyberdeckDisplay::ExitSleepLocked(")
        self.assertIn("ResetUiDiagWindow()", wake)
        self.assertIn("ResetUiDiagWindow()", body(display, "void CyberdeckDisplay::EnterSleep("))
        self.assertNotIn("max_tick_gap_ms_", display)
        self.assertIn("LV_EVENT_REFR_START", display)
        self.assertIn("UI spike: tick gap", display)
        self.assertIn("AwakeTaskLine", display)
        for tid in ("kUi", "kSleep", "kTama", "kRpg", "kMp3"):
            self.assertIn(f"NoteTimer(framepolicy::TimerId::{tid}", display)
        self.assertIn("CyberdeckDisplay::NoteTouchRead()", board("cyberdeck_board.cc"))
        self.assertIn("uxCurrentPriority", board("cyberdeck_power.cc"))

    def test_battles_run_on_elapsed_time(self):
        page = board("tama_page.cc")
        self.assertIn("battle_clock_.Advance(", page)
        self.assertIn("battle_clock_.Reset()", page)
        self.assertIn("FixedStepClock battle_clock_", board("tama_page.h"))
        # RPG already passed elapsed ms (PR #43).
        self.assertIn("eng.Update(static_cast<uint32_t>(ms))", board("rpg_page.cc"))

    def test_silence_fast_path(self):
        codec = board("cyberdeck_audio_codec.h")
        self.assertIn("framepolicy::AllZero", codec)
        self.assertIn("high_pass_.Settle()", codec)
        guard = board("audio_guard.h")
        close = body(guard, "constexpr Plan PlanCloseOutput(")
        self.assertIn("if (s.keep_output)", close)

    def test_saves_unchanged(self):
        self.assertRegex(board("tama_engine.h") + board("tama_data.h"), r"kSaveVersion\s*=\s*8\b")
        self.assertRegex(board("rpg_save.h") + board("rpg_types.h"), r"kSaveVersion\s*=\s*2\b")


if __name__ == "__main__":
    unittest.main()

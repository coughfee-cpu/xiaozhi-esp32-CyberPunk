"""Host tests for PR #48 (from the PR #47 on-device log): Wi-Fi / Anya-connected UI
lag, the IDLE0 task watchdog, AFE(FEED) ringbuffer overflow and silent / late TAMA
SFX.

- duplex order: TX before RX, output opened with the input while the screen is
  awake, channels re-enabled before esp_codec_dev's open disables them; a model of
  esp_codec_dev's I2S_IF proves no "channel has not been enabled yet" disable, no
  TX re-slot under a running TDM RX, and PR #47's both-channels-off release when
  both devices are closed;
- audio_input pacing: a failed / runaway read sleeps (no spin), real-time reads
  never sleep, a stall resyncs;
- SFX queue: non-blocking push, 400 ms TTL, coalescing, full-queue drop, the DND /
  voice-state / music / clip gate, waiting only while the speaker is busy;
- hidden ANYA work and unchanged habitat frames are skipped; the UI diag line fits;
- optional SD clips (henshin) resolved from a mount-time listing, logged once.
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
CODECS = ROOT / "main" / "audio" / "codecs"

CPP_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <random>
    #include "audio_guard.h"

    using namespace audioguard;

    // ---------------------------------------------------------------------
    // A model of the I2S channels under esp_codec_dev 1.6 I2S_IF + the
    // CyberdeckAudioCodec plan steps. BoxAudioCodec enables both channels at
    // creation (CreateDuplexChannels).
    struct Model {
        bool tx_on = true, rx_on = true;     // I2S driver channel state
        bool in_open = false, out_open = false;
        bool tx_pending_off = false;         // duplex TX disable deferred while RX runs
        int not_enabled_errors = 0;          // i2s_channel_disable on a disabled channel
        int reslot_under_rx = 0;             // TX reconfigured while TDM RX streams
        int force_offs = 0;

        void Disable(bool& ch) {
            if (!ch) not_enabled_errors++;
            ch = false;
        }
        // esp_codec_dev open of the playback device.
        void OpenOutput() {
            if (in_open && rx_on) reslot_under_rx++;  // "extended slot bits" path
            Disable(tx_on);                           // _i2s_data_set_fmt disables first
            tx_on = true;
            out_open = true;
            tx_pending_off = false;
        }
        // esp_codec_dev open of the record device.
        void OpenInput() {
            Disable(rx_on);
            if (!out_open) {
                // set_fs on the paired (closed) TX: disable, reconfigure, enable.
                Disable(tx_on);
                tx_on = true;
            } else {
                // "peer extend": TX re-slotted while RX is still disabled (fine).
                if (rx_on) reslot_under_rx++;
            }
            rx_on = true;
            in_open = true;
        }
        void CloseOutput() {
            out_open = false;
            if (in_open) {
                tx_pending_off = true;  // pended: RX needs the TX clock
            } else if (tx_on) {
                tx_on = false;
            }
        }
        void CloseInput() {
            in_open = false;
            if (rx_on) rx_on = false;
            if (!out_open && (tx_pending_off || tx_on)) {
                tx_on = false;
                tx_pending_off = false;
            }
        }
        void Ensure(bool& ch) { ch = true; }
        void ForceOff() {  // PR #47 ForceI2sOffIfIdleLocked (errors silenced)
            if (in_open || out_open) return;
            rx_on = false;
            tx_on = false;
            force_offs++;
        }
        DuplexState State(bool keep) const {
            DuplexState s;
            s.in_open = in_open;
            s.out_open = out_open;
            s.keep_output = keep;
            return s;
        }
        void Run(const Plan& p) {
            for (int i = 0; i < p.count; i++) {
                switch (p.steps[i]) {
                    case Step::kEnsureTx: Ensure(tx_on); break;
                    case Step::kEnsureRx: Ensure(rx_on); break;
                    case Step::kOpenOutput: OpenOutput(); break;
                    case Step::kOpenInput: OpenInput(); break;
                    case Step::kCloseInput: CloseInput(); break;
                    case Step::kCloseOutput: CloseOutput(); break;
                    case Step::kDeferClose: break;
                    case Step::kForceOff: ForceOff(); break;
                }
            }
        }
    };

    void DuplexTests() {
        // The PR #47 log: input opens first (wake word), then a TAMA tap opens the
        // output. Screen awake -> the output was opened with the input: the tap
        // needs no open at all.
        {
            Model m;
            m.Run(PlanOpenInput(m.State(true)));
            assert(m.in_open && m.out_open);
            assert(PlanOpenOutput(m.State(true)).count == 0);
            // Order inside the input plan: output (TX) before input (RX).
            Plan p = PlanOpenInput(DuplexState{false, false, true});
            int out_at = -1, in_at = -1;
            for (int i = 0; i < p.count; i++) {
                if (p.steps[i] == Step::kOpenOutput) out_at = i;
                if (p.steps[i] == Step::kOpenInput) in_at = i;
            }
            assert(out_at >= 0 && in_at > out_at);
            // AudioService closing the output while the mic runs: deferred.
            Plan c = PlanCloseOutput(m.State(true));
            assert(c.count == 1 && c.steps[0] == Step::kDeferClose);
            assert(m.not_enabled_errors == 0 && m.reslot_under_rx == 0);
        }
        // Before PR #48 (no plan): input, then output under the running RX.
        {
            Model m;
            m.OpenInput();
            m.OpenOutput();
            assert(m.reslot_under_rx == 1);
        }
        // Locked with LOCK VOICE WAKE (keep off): an output opened while the
        // input runs closes and reopens the input instead of re-slotting TX.
        {
            Model m;
            m.Run(PlanOpenInput(m.State(false)));
            assert(m.in_open && !m.out_open);
            m.Run(PlanOpenOutput(m.State(false)));
            assert(m.in_open && m.out_open);
            assert(m.reslot_under_rx == 0 && m.not_enabled_errors == 0);
        }
        // After PR #47 forced both channels off, the next opens re-enable them
        // first: no "channel has not been enabled yet" (456076 / 456106 in the log).
        {
            Model m;
            m.Run(PlanOpenInput(m.State(true)));
            m.Run(PlanCloseInput(m.State(false)));
            m.Run(PlanCloseOutput(m.State(false)));
            assert(!m.tx_on && !m.rx_on && m.force_offs == 1);
            m.Run(PlanOpenInput(m.State(true)));
            assert(m.not_enabled_errors == 0);
            Model n;  // same, output first (a sound before the wake word)
            n.Run(PlanOpenOutput(n.State(true)));
            // PR #49: awake, the output stays open even without the input.
            n.Run(PlanCloseOutput(n.State(true)));
            assert(n.out_open && n.tx_on);
            n.Run(PlanCloseOutput(n.State(false)));  // locked: it closes
            assert(!n.tx_on && !n.rx_on);
            n.Run(PlanOpenOutput(n.State(true)));
            assert(n.not_enabled_errors == 0);
            // Without the ensure steps the reopen would hit the disabled channel.
            Model raw;
            raw.ForceOff();
            raw.OpenInput();
            assert(raw.not_enabled_errors > 0);
        }
        // Random sequences: never an error, never a re-slot under RX, and every
        // time both devices are closed both channels are off (PR #47 release).
        std::mt19937 rng(48);
        for (int run = 0; run < 400; run++) {
            Model m;
            bool keep = rng() & 1;
            bool opened = false;
            for (int step = 0; step < 60; step++) {
                switch (rng() % 6) {
                    case 0: m.Run(PlanOpenInput(m.State(keep))); break;
                    case 1: m.Run(PlanOpenOutput(m.State(keep))); break;
                    case 2: m.Run(PlanCloseInput(m.State(keep))); break;
                    case 3: m.Run(PlanCloseOutput(m.State(keep))); break;
                    case 4: keep = !keep; break;  // lock / wake
                    default:
                        // Locking: keep off, then AudioService closes both devices.
                        keep = false;
                        m.Run(PlanCloseInput(m.State(keep)));
                        m.Run(PlanCloseOutput(m.State(keep)));
                        assert(!m.in_open && !m.out_open);
                        break;
                }
                assert(m.not_enabled_errors == 0);
                assert(m.reslot_under_rx == 0);
                opened |= m.in_open || m.out_open;
                // At boot both channels run with no device open (BoxAudioCodec
                // enables them at creation; PR #47 EnsureI2sIdle covers that
                // once locked). After the first open, closed = both off.
                if (opened && !m.in_open && !m.out_open) {
                    assert(!m.tx_on && !m.rx_on);
                }
                if (m.in_open) assert(m.rx_on && m.tx_on);  // RX needs the TX clock
                if (m.in_open && keep) {
                    // awake: a close while the mic runs is deferred (no change)
                    const bool was_out = m.out_open;
                    m.Run(PlanCloseOutput(m.State(keep)));
                    assert(m.out_open == was_out);
                }
            }
        }
        for (int s = 0; s <= static_cast<int>(Step::kForceOff); s++) {
            assert(StepName(static_cast<Step>(s))[0] != '?');
        }
    }

    void PacerTests() {
        constexpr uint32_t kRate = 16000;
        constexpr uint32_t kFrames = 160;  // 10 ms reads
        // Real time: reads blocking on the DMA (10 ms apart) never sleep.
        {
            InputPacer p;
            p.Reset(0);
            int64_t now = 0;
            for (int i = 0; i < 1000; i++) {
                now += 10000 + (i % 3) * 300 - 300;  // jitter
                assert(p.OnRead(now, kFrames, kRate) == 0);
            }
            assert(p.throttled() == 0);
        }
        // A runaway read loop (RX broken, reads return at once) is paced back to
        // real time: total slept time keeps audio within the slack of the clock.
        {
            InputPacer p;
            p.Reset(0);
            int64_t now = 0;
            int64_t audio = 0;
            for (int i = 0; i < 2000; i++) {
                now += 50;  // 50 us per read
                audio += 10000;
                int ms = p.OnRead(now, kFrames, kRate);
                assert(ms >= 0 && ms <= InputPacer::kMaxSleepMs);
                now += static_cast<int64_t>(ms) * 1000;
                assert(audio - now <= InputPacer::kSlackUs + 10000);
            }
            assert(p.throttled() > 0);
        }
        // Failed reads always sleep at least one tick (no spin at prio 8).
        {
            InputPacer p;
            assert(p.OnError() == InputPacer::kErrorSleepMs);
            assert(SleepTicks(p.OnError(), 100) >= 1);
            assert(SleepTicks(5, 100) == 1);   // rule 11: never 0 ticks
            assert(SleepTicks(0, 100) == 1);
            assert(SleepTicks(50, 100) == 5);
            assert(p.errors() == 2);
        }
        // A stall (reads 2 s late) resyncs instead of later reads counting as ahead.
        {
            InputPacer p;
            p.Reset(0);
            int64_t now = 0;
            for (int i = 0; i < 10; i++) {
                now += 10000;
                p.OnRead(now, kFrames, kRate);
            }
            now += 2000000;
            assert(p.OnRead(now, kFrames, kRate) == 0);
            assert(p.resyncs() == 1);
            for (int i = 0; i < 100; i++) {
                now += 10000;
                assert(p.OnRead(now, kFrames, kRate) == 0);
            }
        }
    }

    void SfxTests() {
        SfxQueue q;
        SfxItem it;
        // TTL: a sound queued 401 ms ago is dropped, never played late.
        q.Push(1, 0);
        assert(!q.Pop(kSfxTtlUs + 1, &it));
        assert(q.expired() == 1 && q.size() == 0);
        q.Push(1, 0);
        assert(q.Pop(kSfxTtlUs, &it) && it.sound == 1);
        assert(kSfxTtlUs >= 300000 && kSfxTtlUs <= 500000);
        // Coalesce: the same sound pending twice is one entry (newest time).
        q.Push(2, 100);
        q.Push(2, 200);
        assert(q.size() == 1 && q.Front(&it) && it.at_us == 200);
        q.Clear();
        // Full: the oldest is dropped, the newest tap wins; Push never blocks.
        for (int s = 0; s < kSfxQueueLen; s++) assert(q.Push(static_cast<uint8_t>(s), s));
        assert(!q.Push(9, 10));
        assert(q.dropped() == 1 && q.size() == kSfxQueueLen);
        assert(q.Front(&it) && it.sound == 1);
        // ExpireOlderThan trims the front only.
        q.Clear();
        q.Push(1, 0);
        q.Push(2, 300000);
        q.ExpireOlderThan(450000);
        assert(q.size() == 1 && q.Front(&it) && it.sound == 2);
        // Order: oldest first.
        q.Clear();
        q.Push(3, 10);
        q.Push(4, 20);
        assert(q.Pop(30, &it) && it.sound == 3);
        assert(q.Pop(30, &it) && it.sound == 4);
        assert(!q.Pop(30, &it));

        // Gate: idle + nothing else plays -> play.
        assert(SfxGate(true, false, false, false, true) == SfxBlock::kNone);
        // Voice session (StateAllowsSfx false) -> dropped, not delayed.
        assert(SfxGate(false, false, false, false, true) == SfxBlock::kState);
        assert(!SfxShouldWait(SfxBlock::kState));
        assert(SfxGate(true, true, false, false, true) == SfxBlock::kMusic);
        assert(SfxGate(true, false, true, false, true) == SfxBlock::kClip);
        assert(SfxGate(true, false, false, true, true) == SfxBlock::kDnd);
        assert(!SfxShouldWait(SfxBlock::kDnd) && !SfxShouldWait(SfxBlock::kMusic));
        // Speaker still playing the previous sound -> wait (bounded by the TTL).
        assert(SfxGate(true, false, false, false, false) == SfxBlock::kBusy);
        assert(SfxShouldWait(SfxBlock::kBusy));
        // DND outranks busy (never waits to then play under DND).
        assert(SfxGate(true, false, false, true, false) == SfxBlock::kDnd);

        // Simulated burst while busy: 10 taps over 1 s, speaker busy for 600 ms.
        // Nothing older than the TTL ever plays.
        SfxQueue b;
        int played = 0;
        for (int64_t t = 0; t <= 1000000; t += 20000) {
            if (t % 100000 == 0) b.Push(static_cast<uint8_t>((t / 100000) % 3), t);
            const bool busy = t < 600000;
            b.ExpireOlderThan(t);
            SfxItem f;
            if (!busy && b.Pop(t, &f)) {
                assert(t - f.at_us <= kSfxTtlUs);
                played++;
            }
        }
        assert(played > 0);
    }

    void PriorityTests() {
        static_assert(BoostsValid(), "valid");
        bool afe = false, opus = false;
        for (const auto& b : kPrioBoosts) {
            assert(b.priority > kLvglPriority && b.priority < kAudioInputPriority);
            // PR #49: both now run on core 0 (frame_policy.h), where lcd_flush
            // (6) outranks them so frame sends never wait behind MultiNet.
            if (std::strcmp(b.task, "audio_afe") == 0) afe = b.priority > kLvglPriority && b.priority < kFlushPriority;
            if (std::strcmp(b.task, "opus_codec") == 0) opus = b.priority > kLvglPriority && b.priority < kFlushPriority;
        }
        assert(afe && opus);
    }

    void RedrawTests() {
        uint16_t a[400 * 116];
        for (int i = 0; i < 400 * 116; i++) a[i] = static_cast<uint16_t>(i * 7);
        RedrawGate g;
        uint32_t h = HashFrame(a, 400 * 116);
        assert(g.Changed(h, false));       // first frame
        assert(!g.Changed(h, false));      // identical: skipped
        assert(g.Changed(h, true));        // forced (tab shown / woken)
        a[12345] ^= 1;                     // one pixel changes
        assert(g.Changed(HashFrame(a, 400 * 116), false));
        a[400 * 116 - 1] ^= 0x8000;        // the last pixel too
        assert(g.Changed(HashFrame(a, 400 * 116), false));
        assert(HashFrame(a, 3) != HashFrame(a, 4));
        assert(g.skipped() == 1 && g.drawn() == 4);
        g.Reset();
        assert(g.Changed(HashFrame(a, 400 * 116), false));

        // Hidden ANYA: no portrait / HUD work off the tab or while asleep.
        assert(AnyaWorkDue(true, false));
        assert(!AnyaWorkDue(false, false));
        assert(!AnyaWorkDue(true, true));
        assert(!AnyaWorkDue(false, true));
    }

    void DiagTests() {
        UiDiag d;
        d.tab = "TAMA";
        d.reason = "periodic";
        d.fps_x10 = FpsX10(240, 30000);
        assert(d.fps_x10 == 80);
        d.max_tick_gap_ms = 4294967295u;
        d.free_sram = 4294967295u;
        d.min_sram = 4294967295u;
        d.free_psram = 4294967295u;
        d.largest_psram = 4294967295u;
        d.device_state = "wifi_configuring";
        d.i2s_in_open = true;
        d.i2s_out_open = true;
        d.sfx_queued = -2147483647;
        d.sfx_played = d.sfx_dropped = d.input_throttled = d.input_errors = d.habitat_skipped = 4294967295u;
        d.sfx_expired = d.sfx_full = d.sfx_blocked = d.sfx_worst_delay_ms = d.afe_behind = 4294967295u;
        char line[448];
        int n = FormatUiDiag(line, sizeof(line), d);
        assert(n > 0 && n < static_cast<int>(sizeof(line)));  // worst case fits
        assert(std::strstr(line, "UI diag (periodic): tab TAMA, 8.0 fps"));
        assert(std::strstr(line, "state wifi_configuring, i2s in open out open"));
        assert(std::strstr(line, "psram 4194303 KB (largest 4194303 KB)"));
        assert(FpsX10(10, 0) == 0);
    }

    void ClipTests() {
        assert(ClipMatches("henshin_master.wav", "henshin"));
        assert(ClipMatches("HENSHIN_COUGHFEE.WAV", "henshin"));
        assert(ClipMatches("henshin.wav", "henshin"));
        assert(!ClipMatches("henshin2.wav", "henshin"));
        assert(!ClipMatches("hen.wav", "henshin"));
        assert(!ClipMatches("henshin_master.mp3", "henshin"));
        assert(!ClipMatches("picked_up_master.wav", "henshin"));
        assert(ClipMatches("picked_up_master.wav", "picked_up"));
        assert(EqualsNoCase("ABC", "abc") && !EqualsNoCase("ab", "abc"));
    }

    int main() {
        DuplexTests();
        PacerTests();
        SfxTests();
        PriorityTests();
        RedrawTests();
        DiagTests();
        ClipTests();
        std::printf("audio guard host test OK\n");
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


def body(text, start):
    """The body of the function / lambda starting at `start` (brace matched)."""
    i = text.index(start)
    i = text.index("{", i)
    depth = 0
    for j in range(i, len(text)):
        if text[j] == "{":
            depth += 1
        elif text[j] == "}":
            depth -= 1
            if depth == 0:
                return text[i:j + 1]
    raise AssertionError("unbalanced: " + start)


class AudioGuardLogicTest(unittest.TestCase):
    def test_pure_logic(self):
        out = compile_and_run(CPP_TEST)
        self.assertIn("audio guard host test OK", out)

    def test_header_is_pure(self):
        src = read("audio_guard.h")
        includes = re.findall(r"#include\s*[<\"]([^>\"]+)", src)
        self.assertEqual(sorted(includes), ["cstddef", "cstdint", "cstdio"])


class AudioGuardWiringTest(unittest.TestCase):
    def test_codec_plans_and_read_guard(self):
        codec = read("cyberdeck_audio_codec.h")
        enable_in = body(codec, "void EnableInput(bool enable) override")
        self.assertIn("PlanOpenInput", enable_in)
        self.assertIn("PlanCloseInput", enable_in)
        self.assertIn("power_mutex_", enable_in)
        enable_out = body(codec, "void EnableOutput(bool enable) override")
        self.assertIn("PlanOpenOutput", enable_out)
        self.assertIn("PlanCloseOutput", enable_out)
        self.assertIn("power_mutex_", enable_out)
        run = body(codec, "void RunPlanLocked(const audioguard::Plan& plan)")
        for step in ("kEnsureTx", "kEnsureRx", "kOpenOutput", "kOpenInput", "kCloseInput", "kCloseOutput",
                     "kDeferClose", "kForceOff"):
            self.assertIn("Step::" + step, run)
        # PR #47 force-off still runs from the plan, and still RX before TX.
        self.assertIn("ForceI2sOffIfIdleLocked()", run)
        # The 150 Hz high-pass / limiter reset + DMA silence on every output open.
        self.assertIn("HighPass150(", run)
        self.assertIn("PeakLimiter(", run)
        self.assertIn("BoxAudioCodec::OutputData(silence)", run)
        ensure = body(codec, "void EnsureChannelLocked(i2s_chan_handle_t handle)")
        self.assertIn("i2s_channel_enable(handle)", ensure)
        self.assertIn('esp_log_level_set("i2s_common", ESP_LOG_NONE)', ensure)
        self.assertIn('esp_log_level_set("i2s_common", level)', ensure)
        rd = body(codec, "int Read(int16_t* dest, int samples) override")
        self.assertIn("BoxAudioCodec::Read(dest, samples)", rd)
        self.assertIn("pacer_.OnError()", rd)
        self.assertIn("pacer_.OnRead(", rd)
        self.assertIn("vTaskDelay(audioguard::SleepTicks(", rd)
        self.assertIn("SetKeepOutputWithInput", codec)
        # ES7210 read-back (PR #46) kept.
        self.assertIn("Es7210Ok()", enable_in)
        self.assertIn("lockpwr::Es7210Healthy(", codec)

    def test_box_read_reports_failures(self):
        box = (CODECS / "box_audio_codec.cc").read_text()
        rd = body(box, "int BoxAudioCodec::Read(int16_t* dest, int samples)")
        self.assertIn("if (!input_enabled_)", rd)
        self.assertIn("return 0;", rd)
        self.assertRegex(rd, r"if \(ret != ESP_CODEC_DEV_OK\) \{[^}]*return 0;")
        hdr = (CODECS / "box_audio_codec.h").read_text()
        prot = hdr[hdr.index("protected:"):]
        self.assertIn("virtual int Read(int16_t* dest, int samples) override;", prot)

    def test_keep_output_follows_screen(self):
        power = read("cyberdeck_power.cc")
        aw = body(power, "void CyberdeckPower::SetScreenAwake(")
        self.assertIn("probes_.keep_output(awake)", aw)
        board = read("cyberdeck_board.cc")
        self.assertIn("p.keep_output = [this](bool keep)", board)
        self.assertIn("SetKeepOutputWithInput(keep)", board)
        self.assertIn("audio_codec.SetKeepOutputWithInput(true)", board)  # boot: awake

    def test_sfx_never_blocks_lvgl(self):
        disp = read("cyberdeck_display.cc")
        for setter in ("tama_page_.SetSfx(", "rpg_page_.SetSfx("):
            lam = body(disp, setter)
            self.assertIn("SfxPlayer::GetInstance().Post(sound)", lam)
            self.assertNotIn("PlaySound(", lam)
            self.assertNotIn("Schedule", lam)
            # The early gate stays (rule 23): no sound queued under DND / music / clip.
            for gate in ("StateAllowsSfx", "music_audible", "SdVoice::GetInstance().IsPlaying()", ".dnd"):
                self.assertIn(gate, lam)
        sfx = read("sfx_player.cc")
        post = body(sfx, "bool SfxPlayer::Post(Sound sound)")
        self.assertIn("xTaskNotifyGive(task_)", post)
        self.assertNotIn("PlaySound", post)
        self.assertNotIn("vTaskDelay", post)
        task = body(sfx, "void SfxPlayer::Task()")
        for gate in ("StateAllowsSfx", "music_audible", "SdVoice::GetInstance().IsPlaying()", ".dnd",
                     "IsPlaybackIdle()", "SfxShouldWait", "ExpireOlderThan", "PlaySound("):
            self.assertIn(gate, task)
        start = body(sfx, "void SfxPlayer::Start()")
        self.assertIn("MALLOC_CAP_SPIRAM", start)
        board = read("cyberdeck_board.cc")
        self.assertIn("SfxPlayer::GetInstance().Start()", board)

    def test_priority_boost(self):
        board = read("cyberdeck_board.cc")
        boost = body(board, "void ApplyAudioPriorities()")
        self.assertIn("audioguard::kPrioBoosts", boost)
        self.assertIn("xTaskGetHandle(boost.task)", boost)
        self.assertIn("vTaskPrioritySet(task, boost.priority)", boost)
        self.assertIn("esp_timer_stop(prio_timer_)", boost)
        self.assertIn("static_assert(audioguard::kLvglPriority == LVGL_TASK_PRIORITY", boost)
        start = body(board, "void StartAudioPriorityBoost()")
        self.assertIn("skip_unhandled_events = true", start)
        guard = read("audio_guard.h")
        self.assertIn('{"audio_afe", 5}', guard)
        self.assertIn('{"opus_codec", 4}', guard)
        # The task names exist in the shared audio code.
        afe = (ROOT / "main" / "audio" / "engines" / "afe_audio_engine.cc").read_text()
        self.assertIn('"audio_afe"', afe)
        svc = (ROOT / "main" / "audio" / "audio_service.cc").read_text()
        self.assertIn('"opus_codec"', svc)
        # audio_input stays at 8 on core 0.
        self.assertIn('"audio_input", 2048 * 3, this, 8, &audio_input_task_handle_, 0', svc)

    def test_hidden_anya_and_redraw_gates(self):
        disp = read("cyberdeck_display.cc")
        tick = body(disp, "void CyberdeckDisplay::OnUiTick()")
        gate = tick.index("audioguard::AnyaWorkDue(active_tab_ == kTabAnya, asleep_)")
        self.assertLess(gate, tick.index("sprite_.Render(frame)"))
        self.assertLess(gate, tick.index("1 Hz HUD refresh"))
        show = body(disp, "void CyberdeckDisplay::ShowTab(")
        self.assertIn("if (tab == kTabAnya)", show)
        self.assertIn('LogUiDiag("tab")', show)
        tama = read("tama_page.cc")
        tick = body(tama, "void TamaPage::Tick()")
        self.assertIn("habitat_gate_.Changed(audioguard::HashFrame(frame_", tick)
        self.assertEqual(len(re.findall(r"lv_obj_invalidate\(habitat_img_\)", tick)), 1)
        rpg = read("rpg_page.cc")
        self.assertIn("lane_gate_.Changed(audioguard::HashFrame(frame_", rpg)

    def test_ui_diag(self):
        disp = read("cyberdeck_display.cc")
        diag = body(disp, "void CyberdeckDisplay::LogUiDiag(const char* reason)")
        for field in ("MALLOC_CAP_INTERNAL", "heap_caps_get_minimum_free_size", "GetStateName", "output_enabled()",
                      "sfx.queued()", "habitat_skipped()", "FormatUiDiag(line, sizeof(line), d)"):
            self.assertIn(field, diag)
        self.assertIn("app.Schedule(", diag)  # printed on the main task
        self.assertIn("char line[448]", diag)  # PR #53: + afe_behind; PR #58: + sfx split
        self.assertIn("g_frames_flushed.fetch_add(1", disp)

    def test_sd_clip_index_and_henshin(self):
        sd = read("sd_voice.cc")
        play = body(sd, "bool SdVoice::PlayVoice(const std::string& event)")
        self.assertNotIn("ResolveClip", play)
        self.assertNotIn("FileExists", play)
        self.assertNotIn("fopen", play)
        self.assertIn("HasClip(event)", play)
        self.assertIn("logged once", play)
        self.assertNotIn("ESP_LOGW", play)
        self.assertIn("ScanClips()", body(sd, "bool SdVoice::Mount()"))
        self.assertIn("ResolveClip(req.event)", body(sd, "void SdVoice::Task()"))
        self.assertIn("audioguard::ClipMatches(", sd)
        self.assertIn("MALLOC_CAP_SPIRAM", body(sd, "bool SdVoice::Mount()"))
        # Still no HENSHIN! button (rule 5).
        disp = read("cyberdeck_display.cc")
        self.assertNotIn('"HENSHIN!"', re.sub(r"//[^\n]*", "", disp).split("PlayHenshinAnimation")[0])

    def test_saves_unchanged(self):
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", read("tama_engine.h"))
        self.assertIn("constexpr uint16_t kSaveVersion = 3;", read("rpg_save.h"))
        cfg = read("config.h")
        self.assertIn("#define LCD_SLEEP_ON_LOCK", cfg)
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0")


if __name__ == "__main__":
    unittest.main()

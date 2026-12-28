"""Host tests for PR #58 (from the PR #55 board log and the music voice requests).

- FEED: one sound per EAT / SNACK / USE tap (the chirp on success, else the
  deferred click); other rows keep their immediate click;
- SFX queue: 400 ms until the sfx task first handles a sound, then up to 1.2 s
  while it waits behind the sound that is playing; never later than that;
- UI diag: dropped split into expired / full / blocked + the worst delay, and
  the worst-case line fits its buffer; UI frame lists the top 5 core 0 tasks;
- StateAllowsSfx allows activating (still not voice sessions / errors);
- Radio DJ Host Mode is gone; self.audio.play_music falls back to the microSD
  library without a Music API; self.music.play is the default "play music";
- guardrails: MusicPlayer (rule 10) untouched, the 150 ms gap and queue of 4 kept.
"""

import re
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"
MAIN = ROOT / "main"


def board(name):
    return (BOARD / name).read_text(encoding="utf-8")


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
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def compile_and_run(source):
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        exe = Path(tmp) / "t"
        src.write_text(source, encoding="utf-8")
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", f"-I{MAIN}", str(src),
               "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


CPP_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include "audio_guard.h"
#include "screen_policy.h"

using namespace audioguard;

static void TtlTests() {
    static_assert(kSfxTtlUs == 400000 && kSfxWaitCapUs == 1200000);
    // Not handled yet: the 400 ms TTL.
    SfxQueue q;
    q.Push(1, 0);
    q.ExpireAll(kSfxTtlUs);
    assert(q.size() == 1);
    q.ExpireAll(kSfxTtlUs + 1);
    assert(q.size() == 0 && q.expired() == 1);

    // The PR #55 case: click (popup, 480 ms) playing, chirp posted right after.
    SfxQueue c;
    c.Push(0, 0);           // the click: played at once
    SfxItem it;
    assert(c.Pop(1000, &it) && it.sound == 0);
    c.Push(3, 5000);        // the chirp, 5 ms later
    c.ExpireOlderThan(20000);
    assert(c.Front(&it) && it.sound == 3 && !it.waiting);
    c.MarkWaiting();        // the task saw the speaker busy
    // 480 ms later the click is over: the chirp still plays (it used to expire at 400 ms).
    c.ExpireAll(485000);
    assert(c.size() == 1);
    assert(c.Pop(485000, &it) && it.sound == 3 && it.waiting);
    assert(c.expired() == 0);

    // Waiting is capped at 1.2 s from the post.
    SfxQueue w;
    w.Push(2, 0);
    w.MarkWaiting();
    w.ExpireAll(kSfxWaitCapUs);
    assert(w.size() == 1);
    assert(!w.Pop(kSfxWaitCapUs + 1, &it) && w.expired() == 1);

    // MarkWaiting covers every queued sound, not just the front.
    SfxQueue m;
    m.Push(0, 0);
    m.Push(3, 1000);
    m.MarkWaiting();
    m.ExpireAll(900000);
    assert(m.size() == 2);

    // Full queue still drops its oldest (counted as full, not expired).
    SfxQueue f;
    for (int s = 0; s < kSfxQueueLen + 1; s++) f.Push(static_cast<uint8_t>(s), s);
    assert(f.dropped() == 1 && f.expired() == 0);
}

static void DiagTests() {
    UiDiag d;
    d.tab = "TAMA";
    d.reason = "periodic";
    d.device_state = "wifi_configuring";
    d.sfx_queued = -2147483647;
    d.max_tick_gap_ms = d.free_sram = d.min_sram = d.free_psram = 4294967295u;
    d.fps_x10 = 4294967295u;
    d.sfx_played = d.sfx_dropped = d.input_throttled = d.input_errors = d.habitat_skipped = 4294967295u;
    d.sfx_expired = d.sfx_full = d.sfx_blocked = d.sfx_worst_delay_ms = d.afe_behind = 4294967295u;
    char line[448];
    const int n = FormatUiDiag(line, sizeof(line), d);
    assert(n > 0 && n < static_cast<int>(sizeof(line)));
    UiDiag e;
    e.sfx_queued = 1;
    e.sfx_played = 9;
    e.sfx_dropped = 6;
    e.sfx_expired = 3;
    e.sfx_full = 1;
    e.sfx_blocked = 2;
    e.sfx_worst_delay_ms = 512;
    FormatUiDiag(line, sizeof(line), e);
    assert(std::strstr(line, "sfx 1 queued 9 played 6 dropped (expired 3 full 1 blocked 2) worst 512 ms"));
}

static void StateTests() {
    using cyberdeck::StateAllowsSfx;
    assert(StateAllowsSfx(kDeviceStateActivating));
    assert(StateAllowsSfx(kDeviceStateIdle));
    assert(StateAllowsSfx(kDeviceStateStarting));
    assert(StateAllowsSfx(kDeviceStateWifiConfiguring));
    assert(!StateAllowsSfx(kDeviceStateListening));
    assert(!StateAllowsSfx(kDeviceStateSpeaking));
    assert(!StateAllowsSfx(kDeviceStateConnecting));
    assert(!StateAllowsSfx(kDeviceStateFatalError));
}

int main() {
    TtlTests();
    DiagTests();
    StateTests();
    std::puts("sfx music host test OK");
    return 0;
}
"""


class SfxMusicTest(unittest.TestCase):
    def test_pure_parts(self):
        self.assertIn("sfx music host test OK", compile_and_run(CPP_TEST))

    def test_feed_tap_plays_one_sound(self):
        page = board("tama_page.cc")
        self.assertIn("constexpr bool ClickMayChirp(uint8_t action)", page)
        may = body(page, "constexpr bool ClickMayChirp(uint8_t action)")
        for a in ("kActFeed", "kActSnack", "kActUseSupp", "kActShopGo"):
            self.assertIn(a, may)
        click = code_only(body(page, "void TamaPage::OnRowClicked(lv_event_t* e)"))
        # No unconditional click before the action is known.
        first = click.index("PlaySfx(")
        self.assertGreater(first, click.index("const bool may_chirp = ClickMayChirp(action);"))
        self.assertIn("if (!may_chirp) {\n        self->PlaySfx(Sfx::kButton);", click)
        # After the engine: the chirp, else the deferred click.
        tail = click[click.index("if (FeedChirps(action, res.ok))"):]
        self.assertLess(tail.index("Sfx::kSparkle"), tail.index("else if (may_chirp)"))
        self.assertIn("Sfx::kButton", tail)
        # A grid button with nothing selected still clicks.
        go = click[click.index("if (!self->ShopGoAction(action, arg)) {"):]
        self.assertLess(go.index("PlaySfx(Sfx::kButton)"), go.index("return;"))

    def test_sfx_task_marks_waiting(self):
        task = code_only(body(board("sfx_player.cc"), "void SfxPlayer::Task()"))
        wait = task[task.index("if (audioguard::SfxShouldWait(block))"):]
        self.assertLess(wait.index("queue_.MarkWaiting()"), wait.index("SleepTicks(kRetryMs"))
        self.assertIn("worst_delay_ms_.compare_exchange_weak", task)
        self.assertIn("item.at_us", task)

    def test_diag_wiring(self):
        disp = board("cyberdeck_display.cc")
        self.assertIn("char line[448];", disp)
        for f in ("d.sfx_expired = sfx.expired();", "d.sfx_full = sfx.full();",
                  "d.sfx_blocked = sfx.blocked();", "d.sfx_worst_delay_ms = sfx.TakeWorstDelayMs();"):
            self.assertIn(f, disp)
        self.assertIn("AwakeTaskLine(tasks, sizeof(tasks), 3, 5)", disp)
        self.assertIn("char tasks[360];", disp)
        line = code_only(body(board("cyberdeck_power.cc"), "void CyberdeckPower::AwakeTaskLine("))
        self.assertIn("r->core != 0", line)
        self.assertIn('" | core0:"', line)

    def test_dj_mode_removed(self):
        for name in ("cyberdeck_board.cc", "online_audio.cc", "online_audio.h", "stream_util.cc",
                     "stream_util.h", "mp3_page.cc"):
            src = code_only(board(name))
            for banned in ("start_dj_session", "stop_dj_session", "DjPrompt", "DjCue", "dj_active",
                           "DjSkip", "StartDj", "DjTick", "dj_mode", "[DJ_"):
                self.assertNotIn(banned, src, f"{banned} in {name}")
        # The worker blocks on its queue (no 1 s DJ poll).
        worker = body(board("online_audio.cc"), "void OnlineAudio::WorkerTask()")
        self.assertIn("portMAX_DELAY", worker)
        self.assertNotIn("[DJ_", (ROOT / "CLAUDE.md").read_text(encoding="utf-8").split("## 4.")[1])

    def test_play_music_routing(self):
        # PR #60 replaced PR #58's microSD fallback: without a Music API the
        # tool is not registered at all (online requests go to the voice
        # server's own music service); test_cyberdeck_pr60.py covers it.
        src = board("cyberdeck_board.cc")
        audio = src[src.index('"self.audio.play_music"'):]
        audio = audio[:audio.index("mcp.AddTool(")]
        self.assertNotIn("PlaySdMusic", audio)
        self.assertIn("ONLINE", audio)
        play = src[src.index('"self.music.play"'):]
        play = play[:play.index("mcp.AddTool(")]
        self.assertIn("播放音乐", play)
        self.assertIn("PlaySdMusic(", play)
        fn = body(src, "ReturnValue PlaySdMusic(const std::string& query, int index, bool any_track)")
        self.assertIn('"source", "microsd"', fn)
        self.assertIn("pick < 0 && !any_track", fn)
        self.assertIn("player.Resume();", fn)

    def test_guardrails(self):
        # MusicPlayer (rule 10 / music_out) is untouched by this PR: the voice gate stays.
        mp = board("music_player.cc")
        self.assertIn("void MusicPlayer::ArmVoiceGate(uint32_t timeout_ms)", mp)
        self.assertIn("constexpr int kSfxQueueLen = 4;", board("audio_guard.h"))
        disp = board("cyberdeck_display.cc")
        self.assertIn("TAMA_SFX_MIN_GAP_MS", disp)
        self.assertIn("#define TAMA_SFX_MIN_GAP_MS 150", board("config.h"))


if __name__ == "__main__":
    unittest.main()

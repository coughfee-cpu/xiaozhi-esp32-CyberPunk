"""Host tests for PR #53 (from the PR #51 COM3 log: core 0 at 100 % with Wi-Fi +
the MultiNet wake word on TAMA / RPG / SET, AFE(FEED) warning spam, three IDLE0
task_wdt, silent FEED chirps stuck "queued", and power.last_lock quirks).

- locked step loop: a fixed 1000 ms period (xTaskDelayUntil), re-based after a
  pass that ends a whole period late, so drains land every 3.0 s (the PR #51
  battery locks drifted to ~3.33 s, towards the FIFO's 4.1 s);
- power.last_lock: 40-byte RTC summary (magic LK53) with ema_mv_delta,
  usb_at_lock / usb_at_wake, fifo_full / fifo_late / max_gap_ms; no estimate =
  null + a reason, never -1;
- SFX queue: stale entries expire in Post() / the diag, dedup unchanged;
- AFE: esp-sr's warning level is ERROR, "afe_behind" in UI diag comes from a
  fetch-rate meter (no esp-sr patch);
- audio_afe placement unchanged: IDF's Xtensa port pins any task to its core on
  the first FPU / PIE instruction, so tskNO_AFFINITY can't share it out.
"""

import re
import unittest
from pathlib import Path

from test_cyberdeck_lock_amp import body, compile_and_run

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"
AUDIO = ROOT / "main" / "audio"

CPP_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>
#include "lock_power.h"
#include "audio_guard.h"
#include "AFE_RATE_METER"

using namespace lockpwr;

// The locked 1 Hz loop, simulated in ms ticks. `work` is each pass's cost.
// Returns the longest gap between drains (drain when >= 2950 ms since the last).
static int SimLoop(bool fixed_period, const std::vector<int>& work, int* min_pass_gap) {
    const uint32_t period = 1000;
    uint32_t now = 0, last_wake = 0, last_drain = 0, prev_pass = 0;
    bool valid = false;
    int max_gap = 0;
    *min_pass_gap = 1 << 30;
    for (size_t i = 0; i < work.size(); i++) {
        if (i > 0) {
            int g = static_cast<int>(now - prev_pass);
            if (g < *min_pass_gap) *min_pass_gap = g;
        }
        prev_pass = now;
        const uint32_t pass_start = now;
        if (now - last_drain >= 2950) {
            int g = static_cast<int>(now - last_drain);
            if (g > max_gap) max_gap = g;
            last_drain = now;
        }
        now += static_cast<uint32_t>(work[i]);  // the pass itself
        if (!fixed_period) {
            now += period;  // PR #51: work + vTaskDelay(1000)
            continue;
        }
        if (!valid) {
            last_wake = pass_start;  // the first locked pass anchors the grid
            valid = true;
        } else if (LockLoopLate(last_wake, now, period)) {
            last_wake = now;
        }
        last_wake += period;  // xTaskDelayUntil
        if (static_cast<int32_t>(last_wake - now) > 0) now = last_wake;
    }
    return max_gap;
}

static void LoopTests() {
    // Late detection: wrap-safe, a whole period past the deadline.
    assert(!LockLoopLate(0, 1000, 1000));
    assert(!LockLoopLate(0, 1999, 1000));
    assert(LockLoopLate(0, 2000, 1000));
    assert(LockLoopLate(0xFFFFFF00u, 0xFFFFFF00u + 2500u, 1000));
    assert(!LockLoopLate(0xFFFFFF00u, 0x00000100u, 1000));  // 512 ticks across the wrap

    // The PR #51 battery average: ~110 ms per pass.
    std::vector<int> w(400, 110);
    int min_gap = 0;
    const int old_gap = SimLoop(false, w, &min_gap);
    const int new_gap = SimLoop(true, w, &min_gap);
    assert(old_gap >= 3300);              // the drift PR #51 logged (~3.33 s)
    assert(new_gap >= 2950 && new_gap <= 3000);
    // One slow pass (a TAMA save at 40 MHz) on top: the old loop crossed the
    // FIFO's 4096 ms, the fixed period does not.
    int old_worst = 0, new_worst = 0;
    for (int at = 100; at < 106; at++) {  // every alignment with the drain window
        std::vector<int> v(w);
        v[at] = 900;
        const int o = SimLoop(false, v, &min_gap);
        const int f = SimLoop(true, v, &min_gap);
        if (o > old_worst) old_worst = o;
        if (f > new_worst) new_worst = f;
    }
    assert(old_worst > 32 * 128);
    assert(new_worst <= 3000);
    // A pass two periods late re-bases: no back-to-back catch-up passes.
    std::vector<int> stall(50, 50);
    stall[10] = 2600;
    SimLoop(true, stall, &min_gap);
    assert(min_gap >= 1000);
}

static void SummaryTests() {
    static_assert(sizeof(LockSummary) == 40, "40-byte RTC summary");
    static_assert(kLockSummaryMagic == 0x4C4B3533, "LK53");
    LockSummary s;
    s.locked_s = 579; s.dmv = 186; s.dpct = -32; s.ema_dmv = -170;
    s.usb = kUsbAtWake; s.fifo_full = 0; s.fifo_late = 0; s.max_gap_ms = 3001; s.drains = 174;
    SealLockSummary(s);
    assert(LockSummaryValid(s));
    LockSummary t = s; t.ema_dmv++; assert(!LockSummaryValid(t));
    t = s; t.usb = kUsbAtLock; assert(!LockSummaryValid(t));
    t = s; t.fifo_full = 1; assert(!LockSummaryValid(t));
    t = s; t.fifo_late = 1; assert(!LockSummaryValid(t));
    t = s; t.max_gap_ms = 4200; assert(!LockSummaryValid(t));
    // An old (LK50) summary never validates.
    t = s; t.magic = 0x4C4B3530; assert(!LockSummaryValid(t));

    // No estimate = a reason, never a negative mA.
    DrainEstimate e;
    e.why = Drain::kOk; e.ma = 33;
    assert(PackMa(e) == 33 && std::strcmp(MaReason(PackMa(e)), "ok") == 0);
    e.why = Drain::kTooShort; assert(PackMa(e) < 0 && std::strcmp(MaReason(PackMa(e)), "too_short") == 0);
    e.why = Drain::kCharging; assert(std::strcmp(MaReason(PackMa(e)), "usb") == 0);
    e.why = Drain::kRising; assert(std::strcmp(MaReason(PackMa(e)), "rising") == 0);
    e.why = Drain::kDisagree; assert(std::strcmp(MaReason(PackMa(e)), "disagree") == 0);
    e.why = Drain::kNoDrop; assert(std::strcmp(MaReason(PackMa(e)), "no_drop") == 0);
    assert(std::strcmp(MaReason(-1), "unknown") == 0);  // the default (no wake summary)
    assert(std::strcmp(SleepReason(-1), "no_counter") == 0 && std::strcmp(SleepReason(780), "ok") == 0);

    // USB flags from either end.
    BatteryMark lock, wake;
    assert(UsbFlags(lock, wake) == 0);
    lock.usb = UsbSource::kHost;
    assert(UsbFlags(lock, wake) == kUsbAtLock);
    wake.charging = true;
    assert(UsbFlags(lock, wake) == (kUsbAtLock | kUsbAtWake));
    assert(Clamp16(100000) == 32767 && Clamp16(-100000) == -32768 && ClampU16(70000) == 0xFFFF && ClampU16(-5) == 0);

    // The wake notice still hides a missing estimate.
    LockSummary u; u.locked_s = 1200; u.ma = PackMa(DrainEstimate{Drain::kCharging, 0});
    char n[112];
    FormatLockNotice(n, sizeof(n), u);
    assert(std::strstr(n, "mA") == nullptr);
}

static void SfxTests() {
    using namespace audioguard;
    SfxQueue q;
    q.Push(0, 0);           // popup
    q.Push(3, 100000);      // success
    q.Push(0, 300000);      // popup again: coalesced (fresher than the entry after it)
    assert(q.size() == 2);
    q.ExpireOlderThan(550000);  // front-only: the fresh popup stops it
    assert(q.size() == 2);
    q.ExpireAll(550000);        // the success (100000) is stale wherever it sits
    assert(q.size() == 1 && q.expired() == 1);
    q.ExpireAll(10000000);
    assert(q.size() == 0 && q.expired() == 2);
    // Dedup still holds after expiry.
    q.Push(3, 0); q.Push(3, 1); assert(q.size() == 1);
}

static void AfeTests() {
    // Real time: 512 samples every 32 ms, feed keeps flowing.
    AfeRateMeter m;
    int64_t t = 0;
    for (int i = 0; i < 400; i++, t += 32000) m.OnFetch(512, t, t, 16000);
    assert(m.behind() == 0 && m.windows() >= 10 && m.worst_percent() >= 95);
    // 70 % of real time (the AFE starved on core 0).
    AfeRateMeter s;
    t = 0;
    for (int i = 0; i < 400; i++, t += 46000) s.OnFetch(512, t, t, 16000);
    assert(s.behind() >= 10 && s.worst_percent() < 90);
    // Input paused (no feed for 2 s): the gap restarts the window, never "behind".
    AfeRateMeter p;
    t = 0;
    for (int i = 0; i < 40; i++, t += 32000) p.OnFetch(512, t, t, 16000);
    int64_t last_feed = t;
    t += 2000000;
    p.OnFetch(512, t, last_feed, 16000);
    for (int i = 0; i < 40; i++) { t += 32000; p.OnFetch(512, t, t, 16000); }
    assert(p.behind() == 0);
    // Reset unarms the window.
    p.Reset();
    assert(!p.OnFetch(512, t + 5000000, t + 5000000, 16000));

    audioguard::UiDiag d;
    d.afe_behind = 7;
    char line[400];
    audioguard::FormatUiDiag(line, sizeof(line), d);
    assert(std::strstr(line, ", afe_behind 7") != nullptr);
}

int main() {
    LoopTests();
    SummaryTests();
    SfxTests();
    AfeTests();
    std::puts("core0 diag host test OK");
    return 0;
}
"""


def board(name):
    return (BOARD / name).read_text()


class PureLogicTest(unittest.TestCase):
    def test_pure_logic(self):
        src = CPP_TEST.replace("AFE_RATE_METER", str(AUDIO / "engines" / "afe_rate_meter.h"))
        self.assertIn("core0 diag host test OK", compile_and_run(src))

    def test_rate_meter_is_pure(self):
        text = (AUDIO / "engines" / "afe_rate_meter.h").read_text()
        self.assertNotRegex(text, r"#include\s*<(esp_|freertos)")


class LockLoopWiringTest(unittest.TestCase):
    def test_fixed_period_and_rebase(self):
        task = body(board("anya_behavior.cc"), "void AnyaBehaviorManager::Task()")
        self.assertIn("xTaskDelayUntil(&lock_last_wake_, period)", task)
        self.assertIn("lockpwr::LockLoopLate(lock_last_wake_, now_ticks, period)", task)
        self.assertIn("lock_last_wake_ = now_ticks;", task)
        self.assertIn("lock_last_wake_ = pass_start;", task)
        self.assertNotIn("vTaskDelay(pdMS_TO_TICKS(slow ? LOCK_TICK_MS : 50))", task)

    def test_reset_on_lock_entry(self):
        low = body(board("anya_behavior.cc"), "void AnyaBehaviorManager::SetLowPower(bool low_power)")
        self.assertIn("lock_wake_valid_ = false;", low)

    def test_cadence_unchanged(self):
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define LOCK_TICK_MS\s+1000")
        self.assertRegex(cfg, r"#define LOCK_FIFO_DRAIN_MS\s+3000")
        self.assertIn("(LOCK_FIFO_DRAIN_MS - 50) * 1000LL", board("anya_behavior.cc"))


class LastLockWiringTest(unittest.TestCase):
    def test_summary_fields_written(self):
        b = body(board("cyberdeck_power.cc"), "void CyberdeckPower::BuildWakeSummary(")
        for needle in ("lockpwr::PackMa(est)", "sum.ema_dmv =", "lockpwr::UsbFlags(lock_mark_, mark)",
                       "sum.fifo_full =", "sum.fifo_late =", "sum.max_gap_ms ="):
            self.assertIn(needle, b)

    def test_json_null_and_reasons(self):
        p = board("cyberdeck_power.cc")
        for key in ('"ema_mv_delta"', '"estimated_ma_reason"', '"light_sleep_reason"', '"usb_at_lock"',
                    '"usb_at_wake"', '"fifo_full"', '"fifo_late"', '"max_gap_ms"'):
            self.assertIn(key, p)
        self.assertIn('cJSON_AddNullToObject(l, "estimated_ma")', p)
        self.assertIn('cJSON_AddNullToObject(l, "light_sleep_permille")', p)
        self.assertNotIn('cJSON_AddNumberToObject(l, "estimated_ma", last.ma);\n        cJSON_AddNumberToObject(l, "light',
                         p)

    def test_mcp_description(self):
        b = board("cyberdeck_board.cc")
        self.assertIn("power.last_lock is the last screen lock", b)
        for needle in ("ema_mv_delta", "usb_at_lock", "fifo_full", "max_gap_ms", "null means no estimate",
                       "estimated_ma_reason", "too_short"):
            self.assertIn(needle, b)


class SfxWiringTest(unittest.TestCase):
    def test_post_expires_stale(self):
        s = board("sfx_player.cc")
        self.assertIn("queue_.ExpireAll(now);", body(s, "bool SfxPlayer::Post(Sound sound)"))
        self.assertIn("ExpireAll", body(s, "int SfxPlayer::queued()"))

    def test_gate_and_dedup_unchanged(self):
        g = board("audio_guard.h")
        self.assertIn("items_[i].at_us = now_us;  // coalesce: one entry per sound", g)
        self.assertIn("constexpr int64_t kSfxTtlUs = 400000;", g)
        self.assertIn("cyberdeck::StateAllowsSfx(app.GetDeviceState())", board("sfx_player.cc"))


class AfeWiringTest(unittest.TestCase):
    def test_log_level_error_not_none(self):
        b = board("cyberdeck_board.cc")
        self.assertIn("esp_log_level_set(AFE_LOG_TAG, ESP_LOG_ERROR);", b)
        self.assertNotIn("ESP_LOG_NONE", b)
        self.assertRegex(board("config.h"), r'#define AFE_LOG_TAG\s+"AFE"')

    def test_rate_meter_wired(self):
        e = (AUDIO / "engines" / "afe_audio_engine.cc").read_text()
        self.assertIn("rate_meter_.OnFetch(", body(e, "void AfeAudioEngine::ProcessingTask()"))
        self.assertIn("last_feed_us_.store(esp_timer_get_time());", body(e, "void AfeAudioEngine::Feed("))
        self.assertIn("rate_meter_.Reset();", body(e, "void AfeAudioEngine::ApplyPendingReset()"))
        self.assertIn("AfeBehindSeconds()", (AUDIO / "audio_service.h").read_text())
        self.assertIn("virtual uint32_t AfeBehindSeconds() const { return 0; }",
                      (AUDIO / "audio_engine.h").read_text())
        self.assertIn("d.afe_behind = app.GetAudioService().AfeBehindSeconds();", board("cyberdeck_display.cc"))

    def test_no_esp_sr_patch(self):
        self.assertFalse((ROOT / "components" / "esp-sr").exists())
        self.assertFalse((ROOT / "patches").exists())


class PlacementUnchangedTest(unittest.TestCase):
    """PR #53 keeps audio_afe on core 0: IDF's Xtensa port pins a task to its
    current core on the first FPU / PIE instruction (portasm.S
    _frxt_coproc_exc_hook), so an unpinned AFE would not use both cores."""

    def test_core_plan(self):
        fp = board("frame_policy.h")
        self.assertIn('{"audio_afe", kAudioCore, kAfePriority}', fp)
        self.assertIn("constexpr uint32_t kAfePriority = 5;", fp)
        self.assertIn("constexpr uint32_t kFlushPriority = 6;", fp)
        cores = (AUDIO / "audio_task_cores.h").read_text()
        self.assertRegex(cores, r"#define AUDIO_HEAVY_TASK_CORE 0")
        self.assertRegex(board("config.h"), r"#define LVGL_FLUSH_TASK_CORE\s+0")
        self.assertIn('{"audio_afe", 5}', board("audio_guard.h"))

    def test_guardrails(self):
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0")
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", board("tama_engine.h"))
        self.assertIn("constexpr uint16_t kSaveVersion = 2;", board("rpg_save.h"))
        self.assertNotIn("esp_io_expander_reset", board("tca9554_latch.cc"))
        self.assertIn("RTC_NOINIT_ATTR uint32_t g_last_lock_words[sizeof(lockpwr::LockSummary) / 4];",
                      board("cyberdeck_power.cc"))


if __name__ == "__main__":
    unittest.main()

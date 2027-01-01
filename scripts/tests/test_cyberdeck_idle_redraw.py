"""Host tests for PR #54 (rule 43): with Wi-Fi + the wake word live, the idle
TAMA habitat and RPG lane redraw at ~2 fps (core 0 relief, rule 42). Fights,
RPG combat, a parked wake word (offline, locked, games, music), animations and
the 5 s after a touch keep today's rates; the RPG engine keeps its 40 ms steps.
"""

import re
import unittest
from pathlib import Path

from test_cyberdeck_lock_amp import body, compile_and_run

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

CPP_TEST = r"""
#include <cassert>
#include <cstdio>
#include "frame_policy.h"

using namespace framepolicy;

int main() {
    // Only a listening wake word, 5 s without touch and nothing moving.
    assert(IdleRedraw(true, false, 5000, false));
    assert(IdleRedraw(true, false, 60000, false));
    assert(!IdleRedraw(true, false, 4999, false));  // touched recently
    assert(!IdleRedraw(false, false, 9000, false)); // wake word not running (music, offline boot)
    assert(!IdleRedraw(true, true, 9000, false));   // parked by the board (offline / game / locked)
    assert(!IdleRedraw(true, false, 9000, true));   // an animation runs

    // TAMA period: fights always 40 ms, idle 500 ms, else 125 ms.
    assert(TamaPeriodMs(true, true, 125, 40) == 40);
    assert(TamaPeriodMs(true, false, 125, 40) == 40);
    assert(TamaPeriodMs(false, true, 125, 40) == kIdleRedrawMs);
    assert(TamaPeriodMs(false, false, 125, 40) == 125);
    static_assert(kIdleRedrawMs == 500 && kTouchHoldMs == 5000 && kRpgIdleComposeEvery == 12, "plan values");
    // The 500 ms tick stays under the 1 s gap that cancels page animations (rule 28).
    static_assert(kIdleRedrawMs < 1000, "idle tick below the animation cancel gap");

    // RPG: every tick composes when not idle; idle composes every 12th tick,
    // and leaving idle composes on the very next tick.
    ComposeThrottle c;
    for (int i = 0; i < 20; i++) assert(c.Due(false));
    int composed = 0;
    for (int i = 0; i < 120; i++) composed += c.Due(true) ? 1 : 0;
    assert(composed == 10);  // 120 ticks x 40 ms = 4.8 s -> ~2 fps
    assert(c.Due(false));
    int first = -1;
    for (int i = 0; i < 12; i++) {
        if (c.Due(true)) { first = i; break; }
    }
    assert(first == 11);

    // Time-based blink: 1 s period whatever the tick rate.
    int flips8 = 0, flips2 = 0;
    bool last8 = BlinkOn(0), last2 = BlinkOn(0);
    for (uint32_t t = 0; t <= 10000; t += 125) { bool b = BlinkOn(t); flips8 += b != last8; last8 = b; }
    for (uint32_t t = 0; t <= 10000; t += 500) { bool b = BlinkOn(t); flips2 += b != last2; last2 = b; }
    assert(flips8 == 20 && flips2 == 20);  // 10 s = 10 periods = 20 edges at 8 or 2 fps
    assert(!BlinkOn(0) && !BlinkOn(499) && BlinkOn(500) && BlinkOn(999) && !BlinkOn(1000));
    std::puts("idle redraw host test OK");
    return 0;
}
"""


def board(name):
    return (BOARD / name).read_text()


class PolicyTest(unittest.TestCase):
    def test_pure_logic(self):
        self.assertIn("idle redraw host test OK", compile_and_run(CPP_TEST))


class TamaWiringTest(unittest.TestCase):
    def test_period_from_policy(self):
        h = board("tama_page.h")
        self.assertIn("framepolicy::TamaPeriodMs(fight_shown(), idle_redraw_, kTickMs, kBattleTickMs)", h)
        self.assertIn("static constexpr uint32_t kTickMs = 125;", h)
        self.assertIn("bool anim_busy() const;", h)

    def test_anim_busy_covers_animations(self):
        b = body(board("tama_page.cc"), "bool TamaPage::anim_busy() const")
        for needle in ("hop_ticks_ > 0", "flash_ticks_ > 0", "eat_ticks_ > 0", "coin_ms_ > 0", "Motion::kHop",
                       "flush_.active()", "refuse_.active()", "patrol_.running()", "h.ttl > 0"):
            self.assertIn(needle, b)

    def test_blink_time_based(self):
        t = board("tama_page.cc")
        self.assertIn("alert && framepolicy::BlinkOn(lv_tick_get()) && !fight_shown()", t)
        self.assertIn("uint32_t c = alert && framepolicy::BlinkOn(lv_tick_get()) ? kRed : kCyan;", t)
        self.assertNotIn("alert && (ticks_ & 4)", t)

    def test_display_retimes_and_restores_on_touch(self):
        d = board("cyberdeck_display.cc")
        allowed = body(d, "bool CyberdeckDisplay::WakeWordListening() const")
        self.assertIn("IsWakeWordRunning()", allowed)
        self.assertIn("!CyberdeckPower::GetInstance().mic_parked()", allowed)
        upd = body(d, "void CyberdeckDisplay::UpdateTamaPeriod()")
        # PR #55: only a habitat press counts (not lv_display_get_inactive_time).
        self.assertIn("lv_tick_elaps(tama_page_.scene_touch_ms())", upd)
        self.assertNotIn("lv_display_get_inactive_time", upd)
        self.assertIn("tama_page_.fight_on_screen()", upd)
        self.assertIn("tama_page_.anim_busy()", upd)
        self.assertIn("tama_page_.TakeTickNow()", upd)
        self.assertIn("lv_timer_ready(tama_timer_)", upd)
        self.assertIn("UpdateTamaPeriod();", body(d, "void CyberdeckDisplay::OnUiTick()"))
        self.assertIn("UpdateTamaPeriod();", body(d, "void CyberdeckDisplay::OnTamaTick()"))

    def test_fight_clock_untouched(self):
        h = board("tama_page.h")
        self.assertIn("framepolicy::FixedStepClock battle_clock_{kBattleTickMs, 250};", h)
        self.assertIn("static constexpr uint32_t kBattleTickMs = 40;", h)


class RpgWiringTest(unittest.TestCase):
    def test_engine_steps_every_tick(self):
        r = board("rpg_page.cc")
        tick = body(r, "void RpgPage::Tick()")
        self.assertIn("ms = std::clamp(ms, 0, 120);", tick)
        self.assertLess(tick.index("eng.Update(static_cast<uint32_t>(ms));"), tick.index("compose_.Due(idle_redraw())"))
        self.assertIn("static constexpr uint32_t kTickMs = 40;", board("rpg_page.h"))

    def test_idle_conditions(self):
        tick = body(board("rpg_page.cc"), "void RpgPage::Tick()")
        self.assertIn("framepolicy::IdleBlockOf(wake_ok_, false, since_touch_ms_, combat_, animating, drawer_open_)", tick)
        # PR C: a held D-pad direction / ATTACK, a pressed-skin echo, effects or
        # a map fade-in keep the lane at full rate (PR #72: HoldAt keeps a short tap).
        self.assertIn("walking || input_.HoldAt(now_ms) != 0 || input_.attack_held() || flashing ||", tick)
        self.assertIn("fx_.Busy() || map_fade_.Dim() > 0;", tick)
        # The throttle sits after the drawer early-return: drawer open = no compose anyway.
        self.assertLess(tick.index("if (drawer_open_) return;"), tick.index("compose_.Due(idle_redraw())"))
        self.assertIn("rpg_page_.SetIdleInputs(WakeWordListening(), lv_tick_elaps(rpg_page_.scene_touch_ms()));",
                      body(board("cyberdeck_display.cc"), "void CyberdeckDisplay::OnRpgTick()"))
        busy = body(board("rpg_render.h"), "bool Busy() const")
        self.assertIn("shake_ms > 0", busy)


class DiagAndGuardrailTest(unittest.TestCase):
    def test_ui_frame_field(self):
        diag = body(board("cyberdeck_display.cc"), "void CyberdeckDisplay::LogUiDiag(const char* reason)")
        self.assertIn('"UI frame (%s): %s, wake word %s, redraw idle %s"', diag)
        self.assertIn('"off (%s)", framepolicy::IdleBlockText(b)', diag)
        self.assertIn("char tail[320];", diag)

    def test_unchanged(self):
        fp = board("frame_policy.h")
        self.assertIn('{"audio_afe", kAudioCore, kAfePriority}', fp)
        self.assertIn("constexpr uint32_t kFlushPriority = 6;", fp)
        self.assertIn("kParkGame = 1u << 2", fp)
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0")
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", board("tama_engine.h"))
        self.assertIn("constexpr uint16_t kSaveVersion = 3;", board("rpg_save.h"))
        cfgjson = board("config.json")
        self.assertNotIn("GPIO_RESET_WORKAROUND", cfgjson)
        self.assertIn("CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP=n", cfgjson)


if __name__ == "__main__":
    unittest.main()

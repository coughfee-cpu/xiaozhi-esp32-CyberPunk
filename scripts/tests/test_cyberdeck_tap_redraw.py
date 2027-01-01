"""Host tests for PR #55 (rule 44): menu taps refresh TAMA / RPG once instead
of starting 5 s of full-rate scene redraws; only habitat / lane touches count
as activity; the cosmetic wall patrol doesn't start while calm; the evolution
flash always runs out; `UI frame` says why the idle throttle is off.
"""

import unittest
from pathlib import Path

from test_cyberdeck_lock_amp import body, compile_and_run

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

CPP_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "frame_policy.h"

using namespace framepolicy;

int main() {
    // Reason order: fight > parked > menu > touch > anim > none.
    assert(IdleBlockOf(true, false, 9000, true, true, true) == IdleBlock::kFight);
    assert(IdleBlockOf(false, false, 9000, false, true, true) == IdleBlock::kParked);  // offline / music
    assert(IdleBlockOf(true, true, 9000, false, true, true) == IdleBlock::kParked);    // parked by the board
    assert(IdleBlockOf(true, false, 100, false, true, true) == IdleBlock::kMenu);       // RPG drawer open
    assert(IdleBlockOf(true, false, 4999, false, true) == IdleBlock::kTouch);
    assert(IdleBlockOf(true, false, 5000, false, true) == IdleBlock::kAnim);
    assert(IdleBlockOf(true, false, 5000, false, false) == IdleBlock::kNone);
    // Same verdict as PR #54's IdleRedraw when nothing else applies.
    for (uint32_t t : {0u, 4999u, 5000u, 60000u}) {
        for (int bits = 0; bits < 8; bits++) {
            const bool run = bits & 1, parked = bits & 2, anim = bits & 4;
            assert((IdleBlockOf(run, parked, t, false, anim) == IdleBlock::kNone) == IdleRedraw(run, parked, t, anim));
        }
    }
    assert(std::strcmp(IdleBlockText(IdleBlock::kFight), "fight") == 0);
    assert(std::strcmp(IdleBlockText(IdleBlock::kParked), "parked") == 0);
    assert(std::strcmp(IdleBlockText(IdleBlock::kMenu), "menu") == 0);
    assert(std::strcmp(IdleBlockText(IdleBlock::kTouch), "touch") == 0);
    assert(std::strcmp(IdleBlockText(IdleBlock::kAnim), "anim") == 0);

    // Calm: listening and no scene touch for 5 s (drives the patrol gate).
    assert(Calm(true, false, 5000) && !Calm(true, false, 4999) && !Calm(false, false, 9000) && !Calm(true, true, 9000));

    // RPG: Kick() composes on the very next idle tick (the drawer closed).
    ComposeThrottle c;
    for (int i = 0; i < 5; i++) c.Due(true);
    c.Kick();
    assert(c.Due(true));
    int n = 0;
    for (int i = 0; i < 12; i++) n += c.Due(true) ? 1 : 0;
    assert(n == 1);  // then back to every 12th tick
    std::puts("tap redraw host test OK");
    return 0;
}
"""


def board(name):
    return (BOARD / name).read_text()


class PolicyTest(unittest.TestCase):
    def test_pure_logic(self):
        self.assertIn("tap redraw host test OK", compile_and_run(CPP_TEST))


class TamaTapTest(unittest.TestCase):
    def test_menu_taps_tick_once(self):
        t = board("tama_page.cc")
        for fn in ("void TamaPage::OnRowClicked(lv_event_t* e)", "void TamaPage::OnIconClicked(lv_event_t* e)",
                   "void TamaPage::OnSleepClicked(lv_event_t* e)"):
            b = body(t, fn)
            self.assertIn("tick_now_ = true", b, fn)
            self.assertNotIn("scene_touch_ms_", b, fn)  # a menu tap is not scene activity

    def test_habitat_press_is_scene_touch(self):
        b = body(board("tama_page.cc"), "void TamaPage::OnHabitatPressed(lv_event_t* e)")
        self.assertIn("self->scene_touch_ms_ = lv_tick_get();", b)
        # Recorded before the fight branch: a meter tap counts too.
        self.assertLess(b.index("scene_touch_ms_"), b.index("OnBattleTap()"))

    def test_patrol_off_while_calm(self):
        b = body(board("tama_page.cc"), "void TamaPage::UpdateRoaming()")
        self.assertIn("!fight_shown() && !calm_;", b)

    def test_flash_counts_down_in_tick(self):
        t = board("tama_page.cc")
        tick = body(t, "void TamaPage::Tick()")
        self.assertIn("flash_ticks_--;", tick)
        self.assertNotIn("flash_ticks_--", body(t, "void TamaPage::Render()"))
        # Counted before Render(), so the flash keeps its old frame pattern.
        self.assertLess(tick.index("flash_ticks_--;"), tick.rindex("Render();"))

    def test_display_owner(self):
        upd = body(board("cyberdeck_display.cc"), "void CyberdeckDisplay::UpdateTamaPeriod()")
        self.assertIn("tama_page_.SetCalm(framepolicy::Calm(listening, false, since));", upd)
        self.assertLess(upd.index("tama_page_.SetIdleRedraw("), upd.index("tama_page_.period_ms()"))
        self.assertIn("bool ready = tama_page_.TakeTickNow();", upd)

    def test_fight_rate_unchanged(self):
        h = board("tama_page.h")
        self.assertIn("static constexpr uint32_t kBattleTickMs = 40;", h)
        self.assertIn("framepolicy::FixedStepClock battle_clock_{kBattleTickMs, 250};", h)


class RpgTapTest(unittest.TestCase):
    def test_scene_touches(self):
        r = board("rpg_page.cc")
        lane = body(r, "void RpgPage::OnLaneEvent(lv_event_t* e)")
        # PR C: the controls live in the view; a press on any of them but MENU
        # counts (MENU waits for its release and never starts full rate).
        self.assertIn("self->scene_touch_ms_ = now;", lane)
        self.assertIn("if (self->input_.active() != controls::Control::kMenu)", lane)
        # Drawer open: the view returns before counting a touch.
        self.assertLess(lane.index("if (self->drawer_open_) return;"), lane.index("scene_touch_ms_"))

    def test_drawer_close_kicks_compose(self):
        b = body(board("rpg_page.cc"), "void RpgPage::SetDrawer(bool open, Tab tab)")
        self.assertIn("compose_.Kick();", b)

    def test_engine_clock_unchanged(self):
        self.assertIn("ms = std::clamp(ms, 0, 120);", body(board("rpg_page.cc"), "void RpgPage::Tick()"))
        self.assertIn("static constexpr uint32_t kTickMs = 40;", board("rpg_page.h"))


class DiagTest(unittest.TestCase):
    def test_reason_in_ui_frame(self):
        diag = body(board("cyberdeck_display.cc"), "void CyberdeckDisplay::LogUiDiag(const char* reason)")
        self.assertIn('snprintf(redraw, sizeof(redraw), "off (%s)", framepolicy::IdleBlockText(b));', diag)
        self.assertIn('snprintf(redraw, sizeof(redraw), "n/a");', diag)
        self.assertIn("char redraw[24];", diag)


if __name__ == "__main__":
    unittest.main()

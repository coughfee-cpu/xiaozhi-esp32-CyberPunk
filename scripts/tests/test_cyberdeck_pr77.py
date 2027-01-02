#!/usr/bin/env python3
"""PR #77: no stuck walk after a map change / a slide onto the buttons, and the
hero strip vs the weapon overlay, host-tested.

1. Stuck LEFT / RIGHT (board: Pigeon Rooftops, map_1_2):
   a. A map change (UP at a portal) kept the thumb's direction: the engine's
      EnterZone cleared only the jump carry, and the page never cancelled the
      touch, so a thumb held through the portal and the dark map load kept
      walking on the new map, and the old released direction could still feed
      a jump carry. Now EnterZone drops hold / last direction / push-back and
      the page cancels the touch on the kZone event (lift and press again).
   b. PR #73 kept a LEFT / RIGHT walk anywhere past the pad's right edge, so a
      thumb parked on EVADE / ATTACK after a walk kept the hero walking. Now
      the walk is kept only in the lane up to the end of JUMP (quick bar and
      JUMP are on the way, so slide-to-jump still works); from the EVADE
      column on the hero stops until the thumb is back on the pad.
   c. The pre-step panel read (`fresh`) releases through the mapper, so the
      pad skin and the engine hold clear together (checked below).
   A throttled `RPG hold:` line names slide-outs, holds across a map change
   and holds > 1.5 s with the raw point / state, lane point, zone and dir.
2. Hero art: class tier files (h_<cls>_<1..3>) are single frames sliced from
   tier sheets; at Lv 10+ they were picked before the weaponless 8-frame
   h_<cls>_0 motion strip, so the hero froze on one frame (weapon possibly
   painted in) under the overlay. index::PickHeroCandidate now prefers a full
   strip; a single frame is only the fallback. `UI diag: RPG hero` logs the
   strip, level, class look, weapon and overlay state once per change.
"""

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

PURE = ["rpg_engine.cc", "rpg_save.cc", "rpg_art.cc", "rpg_render.cc", "rpg_sprite_bin.cc", "save_format.cc",
        "tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc", "tama_evo_rules.cc",
        "tama_tables.cc", "tama_vs_flow.cc"]

SOURCE = r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "rpg_controls.h"
#include "rpg_engine.h"
#include "rpg_index.h"
#include "rpg_save.h"

using namespace rpg;
using controls::Dir;
using controls::Mapper;
using controls::PressBit;

static SaveData At(int level, const char* map) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(level);
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, map, sizeof(s.map_id) - 1);
    return s;
}

static void SlideLane() {
    const int ry = controls::DpadKey(Dir::kRight).cy();
    const int rx = controls::DpadKey(Dir::kRight).cx();
    // Walk RIGHT, slide across the quick bar: still walking.
    Mapper m;
    m.Down(rx, ry, 1000);
    assert(m.dir() == Dir::kRight && m.hold() == kHoldRight);
    m.Move(200, ry, 1040);
    assert(m.hold() == kHoldRight);
    m.Move(300, 120, 1080);
    assert(m.hold() == kHoldRight);
    // Slide onto JUMP: one jump, the walk goes on.
    m.Move(440, 110, 1120);
    assert((m.TakePresses() & PressBit(Press::kJump)) != 0);
    assert(m.hold() == kHoldRight);
    m.Move(445, 112, 1160);
    assert((m.TakePresses() & PressBit(Press::kJump)) == 0);
    // On EVADE / ATTACK: stopped (still captured, pad skin off).
    m.Move(520, 110, 1200);
    assert(m.hold() == 0 && m.dir() == Dir::kNone);
    assert(m.active() == controls::Control::kDpad);
    assert(!m.Pressed(controls::Control::kEvade, 1200 + controls::kFlashMs + 1));
    m.Move(600, 110, 1240);
    assert(m.hold() == 0);
    // Back in the lane: stays stopped; back on the pad: follows the thumb.
    m.Move(300, 120, 1280);
    assert(m.hold() == 0);
    m.Move(rx, ry, 1320);
    assert(m.hold() == kHoldRight);
    const int lx = controls::DpadKey(Dir::kLeft).cx();
    m.Move(lx, ry, 1360);
    assert(m.hold() == kHoldLeft);  // slide-to-turn inside the pad kept
    m.Up(1400);
    assert(m.hold() == 0 && m.HoldAt(1400) == 0 && m.dir() == Dir::kNone);
    // No evade / attack fired by sliding across them.
    Mapper m2;
    m2.Down(rx, ry, 2000);
    m2.Move(520, 110, 2040);
    m2.Move(600, 110, 2080);
    const uint8_t p = m2.TakePresses();
    assert((p & PressBit(Press::kEvade)) == 0 && (p & PressBit(Press::kAttack)) == 0);
    // Cancel (map change): later samples of the same touch do nothing.
    Mapper m3;
    m3.Down(rx, ry, 3000);
    m3.Cancel();
    m3.Move(rx, ry, 3040);
    assert(m3.hold() == 0 && m3.HoldAt(3040) == 0 && !m3.Pressed(controls::Control::kDpad, 3040 + 200));
    m3.Up(3080);
    assert(m3.hold() == 0);
    // Diagnostic helpers.
    Mapper m4;
    m4.Down(rx, ry, 5000);
    m4.Move(rx + 1, ry, 6600);
    assert(m4.HeldFor(6600) == 1600 && m4.last_x() == rx + 1 && m4.last_y() == ry);
    m4.Up(6700);
    assert(m4.HeldFor(6700) == 0);
    puts("lane ok");
}

static void ZoneReset() {
    Engine e;
    e.Seed(7);
    e.Load(At(10, "hub_city"));
    const int z0 = e.zone();
    // Walk right to the far portal holding RIGHT.
    int guard = 0;
    while (e.near_portal() != 1 && guard++ < 4000) {
        e.SetHold(kHoldRight);
        e.Update(20);
    }
    assert(e.near_portal() == 1);
    e.PressButton(Press::kInteract);
    e.Update(20);
    assert(e.zone() != z0);
    assert(e.hold() == 0);  // the engine dropped the thumb's direction
    const int x0 = e.player_x();
    for (int i = 0; i < 25; i++) e.Update(20);  // nothing held (the page cancelled)
    assert(e.player_x() == x0);
    // A jump right after arriving carries no old direction.
    e.PressButton(Press::kJump);
    for (int i = 0; i < 40; i++) e.Update(20);
    assert(e.player_x() == x0);
    const MoveStats ms = e.TakeMoveStats();
    assert(ms.idle_carry == 0 && ms.idle_other == 0);
    puts("zone ok");
}

static void HeroPick() {
    using index::HeroCand;
    using assets::LoadState;
    HeroCand strip{LoadState::kReady, 8}, single{LoadState::kReady, 1}, miss{}, loading{LoadState::kLoading, 0};
    {
        HeroCand c[2] = {single, strip};  // tier file single, h_<cls>_0 strip
        assert(index::PickHeroCandidate(c, 2) == 1);
    }
    {
        HeroCand c[2] = {strip, single};
        assert(index::PickHeroCandidate(c, 2) == 0);
    }
    {
        HeroCand c[2] = {single, miss};  // no strip anywhere: the single frame
        assert(index::PickHeroCandidate(c, 2) == 0);
    }
    {
        HeroCand c[2] = {miss, strip};
        assert(index::PickHeroCandidate(c, 2) == 1);
    }
    {
        HeroCand c[2] = {single, loading};  // hold: never flash the single frame first
        assert(index::PickHeroCandidate(c, 2) == 1);
    }
    {
        HeroCand c[2] = {miss, miss};
        assert(index::PickHeroCandidate(c, 2) == -1);
    }
    {
        HeroCand c[1] = {strip};  // Novice: h_novice only
        assert(index::PickHeroCandidate(c, 1) == 0);
    }
    // Candidates: below Lv 10 only h_novice; Lv 10+ tier file then h_<cls>_0.
    char p[96];
    assert(index::HeroCandidate(PlayerClass::kVanguard, 1, 9, 0, p, sizeof(p)) && strstr(p, "hero/h_novice.bin"));
    assert(!index::HeroCandidate(PlayerClass::kVanguard, 1, 9, 1, p, sizeof(p)));
    assert(index::HeroCandidate(PlayerClass::kVanguard, 1, 12, 0, p, sizeof(p)) && strstr(p, "hero/h_van_1.bin"));
    assert(index::HeroCandidate(PlayerClass::kVanguard, 1, 12, 1, p, sizeof(p)) && strstr(p, "hero/h_van_0.bin"));
    // A strip of 8 square 48 px frames fits the cap; frames count as 8.
    assert(index::FramesOf(384, 48) == 8 && index::SpriteCapOk("/sdcard/rpg_assets/hero/h_van_0.bin", 384, 48));
    assert(index::FramesOf(40, 48) == 1 && index::SpriteCapOk("/sdcard/rpg_assets/hero/h_van_1.bin", 40, 48));
    // Unarmed: no weapon path, overlay hidden; armed: an items/ path.
    Engine e;
    e.Load(At(5, "hub_city"));
    const HeroRenderDesc d = GetHeroRenderDesc(e.player_state());
    assert(!d.armed && d.weapon_sprite_path[0] == 0);
    puts("hero ok");
}

int main() {
    SlideLane();
    ZoneReset();
    HeroPick();
    puts("ALL OK");
    return 0;
}
"""


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


def body_of(text, signature):
    i = text.index(signature)
    j = text.index("{", i)
    depth = 0
    for k in range(j, len(text)):
        if text[k] == "{":
            depth += 1
        elif text[k] == "}":
            depth -= 1
            if depth == 0:
                return text[j:k + 1]
    raise AssertionError(signature)


class Pr77NativeTest(unittest.TestCase):
    def test_native(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(SOURCE)
            exe = Path(tmp) / "t"
            r = subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            out = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertIn("ALL OK", out.stdout)




class Pr77WiringTest(unittest.TestCase):
    def test_zone_change_cancels_touch(self):
        page = read("rpg_page.cc")
        tick = body_of(page, "void RpgPage::Tick()")
        self.assertIn("if (ev.type == EventType::kZone) zone_changed = true;", tick)
        i = tick.index("if (zone_changed) {")
        blk = tick[i:i + 400]
        self.assertIn("input_.Cancel();", blk)
        self.assertIn("eng.SetHold(0);", blk)
        self.assertIn('LogHold("held across map change"', blk)
        enter = body_of(read("rpg_engine.cc"), "void Engine::EnterZone(int zone, int spawn_x)")
        for s in ("hold_ = 0;", "last_dir_ = 0;", "since_dir_ms_ = 100000;", "air_carry_ = 0;"):
            self.assertIn(s, enter)

    def test_hold_diagnostic(self):
        page = read("rpg_page.cc")
        body = body_of(page, "void RpgPage::LogHold(")
        self.assertIn("now - hold_log_ms_ < 2000", body)
        self.assertIn("RPG hold: %s: dpad_dir %s, raw x %d y %d %s, lane x %d y %d, held %u ms, zone %s (%s)", body)
        tick = body_of(page, "void RpgPage::Tick()")
        self.assertIn('LogHold("slide-out past the pad"', tick)
        self.assertIn('LogHold("held > 1.5 s"', tick)
        self.assertIn("controls::kLongHoldMs", tick)

    def test_fresh_release_clears_skin_and_hold(self):
        page = read("rpg_page.cc")
        ev = body_of(page, "void RpgPage::OnLaneEvent(")
        self.assertIn("self->input_.Up(now);", ev)
        self.assertIn("self->ApplyInput();", ev)
        tick = body_of(page, "void RpgPage::Tick()")
        # The skin is drawn from the mapper after the pre-step read.
        self.assertLess(tick.index("ReleaseIfLifted(now_ms);"), tick.index("hud.dir = input_.dir();"))
        self.assertIn("lv_indev_read(i);", body_of(page, "void RpgPage::ReleaseIfLifted("))

    def test_hero_pick_and_diag(self):
        page = read("rpg_page.cc")
        fill = body_of(page, "void RpgPage::FillSdArt(")
        self.assertIn("index::PickHeroCandidate(cand, n_cand)", fill)
        self.assertIn("LogHero(eng, hero_path, hero_state", fill)
        hero = body_of(page, "void RpgPage::LogHero(")
        self.assertIn("UI diag: RPG hero: strip %s, alpha %s, Lv %d %s tier %d%s, weapon %s, overlay %s", hero)
        self.assertIn("if (sig == hero_diag_sig_) return;", hero)
        for s in ('"skipped (unarmed)"', '"ok (sd icon)"', '"ok (built-in icon)"', "(motion strip)"):
            self.assertIn(s, hero)
        # Still no index.txt parsing in the page; never a cache pointer kept.
        self.assertNotIn("index.txt", page)

    def test_guardrails_kept(self):
        controls = read("rpg_controls.h")
        for s in ("constexpr Rect kDpadHit{0, 52, 124, 98};", "constexpr Rect kJumpHit{412, 60, 76, 90};",
                  "constexpr Rect kEvadeHit{488, 60, 76, 90};", "constexpr Rect kAttackHit{564, 60, 76, 90};",
                  "static_assert(detail::LayoutValid()", "constexpr int kSlideLaneEndX = kEvadeHit.x;"):
            self.assertIn(s, controls)
        data = read("rpg_data.h")
        for s in ("kKnockback = 90000", "kKnockMs = 110", "kKnockHopVy = 100000", "kKnockSteerMs = 80",
                  "kPostHitGraceMs = 300", "kHurtIframeMs = 800"):
            self.assertIn("constexpr int " + s, data)
        self.assertRegex(read("config.h"), r"#define LCD_SLEEP_ON_LOCK\s+0\b")


if __name__ == "__main__":
    unittest.main()

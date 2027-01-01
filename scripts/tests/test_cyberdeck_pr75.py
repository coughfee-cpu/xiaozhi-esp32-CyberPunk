#!/usr/bin/env python3
"""PR #75: release, stun and volume fixes from the PR #74 board log, host-tested.

1. "The direction feels stuck after release": `no-dir vx carry 11` with
   `carried jumps 0` was the ledge walk-off carry (PR #73/#74 set the carry to
   the held key when the hero walked off a ledge; a lift mid-fall kept
   sliding until the landing), which carried_jumps never counted. The ledge
   carry is gone; carried_jumps counts every arc whose jump carry moved the
   hero with no key held. The page reads the panel right before an engine
   step while the D-pad is held (a lift during a slow frame reaches the engine
   before it steps) and composes at once after a lift.
2. Stunlock: 800 ms blinking i-frames (unchanged), plus a held LEFT / RIGHT
   ends the 150 ms push-back after 80 ms, EVADE ends it at once, and every mob
   waits until the blink + 300 ms before its next contact hit.
3. Volume: the codec owns the live value; every committed change logs
   `Volume changed: old -> new (reason)`; the cfg copy and the SET slider follow
   it; the Wi-Fi path never writes the volume.
"""

import os
import re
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
#include "volume_book.h"

using namespace rpg;
using controls::Control;
using controls::Mapper;

static SaveData At(int level, PlayerClass c, int tier, const char* map, v2::ItemClass wc, int num) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(level);
    s.player_class = static_cast<uint8_t>(c);
    s.job_tier = static_cast<uint8_t>(tier);
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, map, sizeof(s.map_id) - 1);
    s.weapon = static_cast<uint16_t>(v2::ItemKey(v2::ItemId{wc, static_cast<uint8_t>(num)}));
    return s;
}
static int NearestMobDx(const Engine& e) {
    int bd = 1 << 20;
    for (int i = 0; i < kMaxMobs; i++) {
        const Mob& m = e.mob(i);
        if (!m.active || !m.alive) continue;
        const int d = m.x / 1000 - e.player_x();
        if (std::abs(d) < std::abs(bd)) bd = d;
    }
    return bd;
}
// Walk into the nearest mob until it hits. Returns the direction walked.
static int WalkIntoHit(Engine& e) {
    for (int t = 0; t < 60000; t += 20) {
        const int dx = NearestMobDx(e);
        const int dir = dx < 0 ? -1 : 1;
        e.SetHold(dir < 0 ? kHoldLeft : kHoldRight);
        e.Update(20);
        if (e.hurt_iframes() >= kHurtIframeMs - 20) return dir;
    }
    return 0;
}

// ---- test 1: post-hit i-frames stop chain knock-back; every mob waits for
// the blink + grace; the blink alternates.
static void TestNoChainStun() {
    int checked = 0;
    for (int seed = 0; seed < 8 && checked < 3; seed++) {
        Engine e;
        e.Load(At(1, PlayerClass::kNovice, 0, "map_1_1", v2::ItemClass::kVanguard, 1));
        for (int i = 0; i < 75 + seed * 35; i++) e.Update(20);
        const int dir = WalkIntoHit(e);
        if (dir == 0) continue;
        for (int i = 0; i < kMaxMobs; i++) {
            if (e.mob(i).active) assert(e.mob(i).attack_cd >= kHurtIframeMs + kPostHitGraceMs - 20);
        }
        // Keep walking INTO the mob: the next hit comes no sooner than the
        // blink + the grace (PR #74 could chain a hit right as the blink ended).
        const int hp = e.hp();
        bool blink_on = false, blink_off = false;
        int ms = 20;
        for (; ms < kHurtIframeMs + kPostHitGraceMs - 40; ms += 20) {
            const int dx = NearestMobDx(e);
            e.SetHold(dx < 0 ? kHoldLeft : kHoldRight);
            e.Update(20);
            if (e.hurt_iframes() > 0) {
                if (e.hero_anim().fade_alpha < 255) blink_off = true; else blink_on = true;
            }
            assert(e.hp() == hp);
        }
        assert(blink_on && blink_off);  // the i-frames blink
        checked++;
    }
    assert(checked > 0);
    puts("no chain stun ok");
}

// ---- test 1b: LEFT / RIGHT / EVADE respond right after a hit.
static void TestResponsiveAfterHit() {
    int walk_ok = 0, evade_ok = 0;
    for (int seed = 0; seed < 10 && (walk_ok < 2 || evade_ok < 2); seed++) {
        Engine e;
        e.Load(At(1, PlayerClass::kNovice, 0, "map_1_1", v2::ItemClass::kVanguard, 1));
        for (int i = 0; i < 60 + seed * 40; i++) e.Update(20);
        const int dir = WalkIntoHit(e);
        if (dir == 0) continue;
        if (seed % 2 == 0) {
            // Hold AWAY from the mob: after kKnockSteerMs the input steers.
            const int away = NearestMobDx(e) < 0 ? 1 : -1;
            e.SetHold(away < 0 ? kHoldLeft : kHoldRight);
            int t = 20;
            while (e.knocked() && t < kKnockMs + 40) { e.Update(20); t += 20; }
            assert(!e.knocked());
            assert(t <= kKnockSteerMs + 40);
            e.Update(20);
            assert(e.vx() * away > 0);
            walk_ok++;
        } else {
            // EVADE at once: the push-back ends, the dash runs, i-frames stay.
            e.SetHold(0);
            e.PressButton(Press::kEvade);
            e.Update(20);
            assert(!e.knocked());
            assert(std::abs(e.vx()) == kEvadeSpeed);
            assert(e.hurt_iframes() > 0);
            evade_ok++;
        }
    }
    assert(walk_ok > 0 && evade_ok > 0);
    puts("responsive after hit ok");
}

// ---- test 2: the carry only comes from a jump's take-off; carried_jumps
// counts each arc whose carry moved the hero with no key, at most once.
static void TestCarryOnlyFromJumps() {
    Engine e;
    e.Load(At(20, PlayerClass::kVanguard, 1, "map_1_1", v2::ItemClass::kVanguard, 5));
    uint32_t r = 777;
    auto rnd = [&]() { r = r * 1103515245u + 12345u; return (r >> 16) & 0x7FFF; };
    bool jumped_arc = false;
    int last_jump_t = -100000;
    int air_no_jump = 0, arcs = 0, jumps = 0;
    unsigned carried = 0, idle_carry = 0;
    bool was_ground = e.on_ground();
    for (int t = 0; t < 150000; t += 20) {
        const int k = rnd() % 100;
        if (k < 7) e.SetHold(kHoldLeft);
        else if (k < 14) e.SetHold(kHoldRight);
        else if (k < 24) e.SetHold(0);
        else if (k == 40) e.SetHold(kHoldUp);
        else if (k == 41) e.SetHold(kHoldDown);
        if (k == 30 || k == 35) { e.PressButton(Press::kJump); jumped_arc = true; last_jump_t = t; jumps++; }
        if (k == 31) e.PressButton(Press::kEvade);
        if (k == 32) e.PressButton(Press::kDrop);
        e.Update(20);
        if (e.on_ground()) {
            if (!was_ground) arcs++;
            // A jump pressed up to kJumpBufferMs before the landing fires later
            // (jump buffer); the landing step itself may still hold the old
            // carry, which the next step clears (on the ground it never moves).
            jumped_arc = t - last_jump_t <= kJumpBufferMs;
            if (was_ground) assert(e.air_carry() == 0);
        } else if (!jumped_arc) {
            air_no_jump++;
            assert(e.air_carry() == 0);  // ledge walk-off / hit hop / drop: no carry (PR #75)
        }
        if (e.hurt_iframes() >= kHurtIframeMs - 20) assert(e.air_carry() == 0);  // a hit clears it
        was_ground = e.on_ground();
        const MoveStats m = e.TakeMoveStats();
        assert(m.idle_other == 0);
        assert(m.carried_jumps <= 1);
        if (m.carried_jumps) assert(m.idle_carry > 0);
        carried += m.carried_jumps;
        idle_carry += m.idle_carry;
    }
    printf("carry fuzz: arcs %d jumps %d air-no-jump steps %d carried %u idle_carry %u\n", arcs, jumps,
           air_no_jump, carried, idle_carry);
    assert(air_no_jump > 0);
    assert(carried <= static_cast<unsigned>(jumps));
    assert(idle_carry == 0 || carried > 0);  // PR #74 showed carry 11 with carried jumps 0
    puts("carry only from jumps ok");
}

// ---- test 3: a clean release clears the pressed skin and the velocity.
static void TestCleanRelease() {
    Mapper in;
    const int x = controls::kDpadHit.x + 10, y = controls::kDpadHit.y + controls::kDpadHit.h / 2;
    in.Down(x, y, 1000);
    assert(in.hold() == kHoldLeft && in.Pressed(Control::kDpad, 1100));
    in.Up(1300);  // held 300 ms (> kMinWalkMs, > kFlashMs)
    assert(in.hold() == 0 && in.HoldAt(1300) == 0);
    assert(!in.Pressed(Control::kDpad, 1301));
    assert(in.dir() == controls::Dir::kNone);
    // Slide off + PRESS_LOST also ends it (same Up path); Cancel (tab exit) too.
    in.Down(x, y, 2000);
    in.Cancel();
    assert(in.hold() == 0 && in.HoldAt(2500) == 0);

    Engine e;
    e.Load(At(5, PlayerClass::kNovice, 0, "hub_city", v2::ItemClass::kVanguard, 1));
    for (int i = 0; i < 20; i++) e.Update(20);
    e.SetHold(kHoldRight);
    for (int i = 0; i < 25; i++) e.Update(20);
    assert(e.on_ground() && e.vx() > 0);
    e.SetHold(0);  // the page applies the lift before the next step
    e.Update(20);
    assert(e.vx() == 0);
    const int x0 = e.player_x();
    for (int i = 0; i < 10; i++) e.Update(20);
    assert(e.player_x() == x0);
    puts("clean release ok");
}

// ---- test 4: toggling Wi-Fi never changes the volume (single source).
static void TestVolumeBook() {
    volumebook::Book b;
    assert(b.Commit(70));
    assert(b.Sync() && b.copy == 70);
    for (int i = 0; i < 4; i++) {  // Wi-Fi OFF / ON / offline boot: no commit
        assert(!b.Sync());
        assert(b.live == 70 && b.copy == 70);
    }
    assert(!b.Commit(70));  // same value: no "Volume changed" line
    assert(b.Sync() && b.copy == 70);
    assert(b.Commit(63));   // e.g. the assistant's set_volume: logged, the slider follows
    assert(b.Sync() && b.copy == 63);
    assert(volumebook::Clamp(140) == 100 && volumebook::Clamp(-5) == 0);
    assert(strstr(volumebook::ReasonOr(nullptr), "assistant") != nullptr);
    assert(strcmp(volumebook::ReasonOr("SET slider"), "SET slider") == 0);
    puts("volume book ok");
}

int main() {
    TestNoChainStun();
    TestResponsiveAfterHit();
    TestCarryOnlyFromJumps();
    TestCleanRelease();
    TestVolumeBook();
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


class Pr75NativeTest(unittest.TestCase):
    def test_native(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(SOURCE)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True, capture_output=True, text=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout
            self.assertIn("ALL OK", out)


class Pr75WiringTest(unittest.TestCase):
    def test_no_ledge_carry(self):
        engine = read("rpg_engine.cc")
        self.assertNotIn("air_carry_ = dir;", engine)
        self.assertIn("kKnockSteerMs", engine)
        self.assertIn("kPostHitGraceMs", engine)
        self.assertIn("knock_cut_ = true;", engine)

    def test_release_path(self):
        page = read("rpg_page.cc")
        lane = body_of(page, "void RpgPage::OnLaneEvent(")
        self.assertIn("lv_timer_ready(self->timer_)", lane)
        lifted = body_of(page, "void RpgPage::ReleaseIfLifted(")
        self.assertIn("lv_indev_read(i)", lifted)
        self.assertIn("rpg_page_.SetTimer(rpg_timer_)", read("cyberdeck_display.cc"))

    def test_volume_single_source(self):
        codec = read("cyberdeck_audio_codec.h")
        self.assertIn('"Volume changed: %d -> %d (%s)"', codec)
        self.assertIn("void SetOutputVolume(int volume) override", codec)
        display = read("cyberdeck_display.cc")
        self.assertIn('SetOutputVolumeFor(v, "SET slider")', display)
        self.assertIn("SyncVolumeFromCodec();", body_of(display, "void CyberdeckDisplay::OnSleepCheck("))
        board = read("cyberdeck_board.cc")
        self.assertIn('"SD settings restore"', board)
        # The Wi-Fi path never touches the volume.
        for sig in ("void ApplyWifi(bool on)", "void StartNetwork() override"):
            self.assertNotRegex(body_of(board, sig), re.compile("olume"))
        switch = body_of(display, "void CyberdeckDisplay::OnSwitchChanged(")
        self.assertNotIn("olume", switch)

    def test_lcd_sleep_still_off(self):
        config = (BOARD / "config.h").read_text(encoding="utf-8")
        self.assertRegex(config, r"#define\s+LCD_SLEEP_ON_LOCK\s+0")


if __name__ == "__main__":
    unittest.main()

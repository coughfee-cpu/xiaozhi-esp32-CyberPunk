#!/usr/bin/env python3
"""PR #76: lighter knock-back and no save writes under a fight, host-tested.

1. Knock-back: a mob hit pushed the hero at 140 px/s for 150 ms with a
   150 px/s hop (`knock 27-30` per fight window). Now 90 px/s for 110 ms and a
   100 px/s hop, away from the nearest mob touching the hero. Kept: 800 ms
   blinking i-frames, the 80 ms hold-to-break-out, the instant EVADE cancel and
   >= 1.1 s between contact hits.
2. Render spikes (67-85 ms renders while the RPG compose stayed 7-11 ms, right
   before a SaveMirror write): the RPG routine save ran mid-fight. An NVS
   commit pauses the flash cache on both cores, so LVGL's render on core 1
   stalled; its SD mirror write followed. Routine NVS saves (RPG, the TAMA
   periodic save fed by kill credits, steps) and mirror writes now wait while
   a fight is on screen (capped); urgent saves and FlushNow never wait. A
   `UI render spike` line (render >= 50 ms, at most one per 2 s) names the
   frame's dirty areas, RPG effects, the fight flag and the flash / SD writes
   around it.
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

#include "frame_policy.h"
#include "rpg_engine.h"
#include "rpg_save.h"
#include "save_guard.h"

using namespace rpg;

static SaveData At(int level, const char* map) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(level);
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, map, sizeof(s.map_id) - 1);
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
// The test's own "nearest touching mob" (same hit box as the engine).
static int TouchingX(const Engine& e, int fallback) {
    int best = fallback, bd = 1 << 30;
    for (int i = 0; i < kMaxMobs; i++) {
        const Mob& m = e.mob(i);
        if (!m.active || !m.alive) continue;
        const MobInfo& info = kMobTable[e.zone_def().region_id - 1][m.kind];
        const int d = std::abs(e.player_x() - m.x / 1000);
        const int hy = e.player_y();
        if (d <= info.half_w + kHeroHalfW && hy >= m.y - info.h && hy <= m.y + 4 && d < bd) {
            bd = d;
            best = m.x / 1000;
        }
    }
    return best;
}
// Walk into the nearest mob until it hits; the touching mob's x just before.
static int WalkIntoHit(Engine& e, int* hitter_x) {
    for (int t = 0; t < 60000; t += 20) {
        const int dx = NearestMobDx(e);
        e.SetHold(dx < 0 ? kHoldLeft : kHoldRight);
        const int before = TouchingX(e, -1);
        e.Update(20);
        if (e.hurt_iframes() >= kHurtIframeMs - 20) {
            *hitter_x = before >= 0 ? before : TouchingX(e, e.player_x() + dx);
            return dx < 0 ? -1 : 1;
        }
    }
    return 0;
}

static void TestConstants() {
    static_assert(kKnockback >= 80000 && kKnockback <= 100000, "knock-back 80-100 px/s");
    static_assert(kKnockMs >= 100 && kKnockMs <= 120, "knock-back 100-120 ms");
    static_assert(kKnockSteerMs == 80 && kKnockSteerMs < kKnockMs, "the 80 ms break-out still matters");
    static_assert(kHurtIframeMs == 800, "800 ms i-frames");
    static_assert(kHurtIframeMs + kPostHitGraceMs >= 1100, ">= 1.1 s between contact hits");
    static_assert(kKnockHopVy < 150000, "a smaller hit hop");
    puts("constants ok");
}

// 1. The push-back: at most 100 px/s, over in <= 120 ms with no input, away
// from the mob that hit; i-frames blink 800 ms; no second hit within 1.1 s.
static void TestLightKnock() {
    int checked = 0;
    for (int seed = 0; seed < 10 && checked < 4; seed++) {
        Engine e;
        e.Load(At(1, "map_1_1"));
        for (int i = 0; i < 70 + seed * 37; i++) e.Update(20);
        int hitter = 0;
        const int dir = WalkIntoHit(e, &hitter);
        if (dir == 0) continue;
        // Away from the hitter (it was touching: the nearest one).
        const int want = e.player_x() < hitter ? -1 : e.player_x() > hitter ? 1 : e.knock_dir();
        assert(e.knock_dir() == want);
        e.SetHold(0);
        int knock_ms = 20, max_vx = std::abs(e.vx());
        const int hp = e.hp();
        bool blink_on = false, blink_off = false;
        while (e.knocked()) {
            e.Update(20);
            knock_ms += 20;
            if (e.knocked()) max_vx = std::max(max_vx, std::abs(e.vx()));
            assert(knock_ms <= 140);
        }
        assert(knock_ms <= 120 + 20);
        assert(max_vx <= 100000);
        for (int ms = knock_ms; ms < kHurtIframeMs + kPostHitGraceMs - 40; ms += 20) {
            e.Update(20);
            if (e.hurt_iframes() > 0) {
                if (e.hero_anim().fade_alpha < 255) blink_off = true; else blink_on = true;
            }
            assert(e.hp() == hp);  // >= 1.1 s before the next contact hit
        }
        assert(blink_on && blink_off);
        checked++;
    }
    assert(checked > 0);
    puts("light knock ok");
}

// 1b. The 80 ms break-out and the instant EVADE cancel still work.
static void TestBreakOut() {
    int walk_ok = 0, evade_ok = 0;
    for (int seed = 0; seed < 12 && (walk_ok < 2 || evade_ok < 2); seed++) {
        Engine e;
        e.Load(At(1, "map_1_1"));
        for (int i = 0; i < 60 + seed * 41; i++) e.Update(20);
        int hitter = 0;
        if (WalkIntoHit(e, &hitter) == 0) continue;
        if (seed % 2 == 0) {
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
    puts("break-out ok");
}

// 1c. NearestTouchingMobX agrees with an independent scan at every step.
static void TestNearestTouching() {
    Engine e;
    e.Load(At(3, "map_1_2"));
    int touching_steps = 0;
    for (int t = 0; t < 60000; t += 20) {
        const int dx = NearestMobDx(e);
        e.SetHold((t / 3000) % 2 ? 0 : (dx < 0 ? kHoldLeft : kHoldRight));
        e.Update(20);
        const int a = e.NearestTouchingMobX(-12345), b = TouchingX(e, -12345);
        assert(a == b);
        if (a != -12345) touching_steps++;
    }
    assert(touching_steps > 0);
    printf("nearest touching steps %d\n", touching_steps);
    puts("nearest touching ok");
}

// 2. Save pacing during a fight.
static void TestSavePacing() {
    SaveThrottle th;
    assert(th.Due(true, false, 100, true));            // urgent: always
    assert(!th.Due(false, true, 100, true));           // first routine save waits in a fight
    assert(th.Due(false, true, 100, false));
    assert(th.Due(false, true, kCombatRoutineMs, true));
    th.Wrote(1000);
    assert(!th.Due(false, true, 1000 + kRoutineSaveMs, true));  // 30 s not enough in a fight
    assert(th.Due(false, true, 1000 + kRoutineSaveMs, false));
    assert(th.Due(false, true, 1000 + kCombatRoutineMs, true));  // capped
    assert(!th.Due(false, false, 900000, false));
    assert(!th.Due(false, true, 1000 + kRoutineSaveMs - 1, false));  // the 30 s throttle unchanged

    using namespace save_guard;
    assert(CombatDeferMs(false, 0) == 0);
    assert(CombatDeferMs(true, 0) == kCombatDeferPollMs);
    assert(CombatDeferMs(true, kCombatDeferCapMs - 30) == 30);
    assert(CombatDeferMs(true, kCombatDeferCapMs) == 0);
    int waited = 0, polls = 0;
    while (int w = CombatDeferMs(true, waited)) { waited += w; polls++; }
    assert(waited == kCombatDeferCapMs && polls <= kCombatDeferCapMs / kCombatDeferPollMs + 1);
    assert(!RoutineSaveHeld(false, 0));
    assert(RoutineSaveHeld(true, 0));
    assert(RoutineSaveHeld(true, kCombatHoldCapMs - 1));
    assert(!RoutineSaveHeld(true, kCombatHoldCapMs));
    assert(!RoutineSaveHeld(true, -5));  // not due yet: nothing to hold
    assert(DeferMs(true, 0) == kDeferPollMs && DeferMs(false, 0) == 0);  // PR #72 unchanged
    puts("save pacing ok");
}

// 2b. The render-spike diag helpers.
static void TestSpikeDiag() {
    framepolicy::RenderSpikeGate g;
    assert(!g.Allow(49000, 0));
    assert(g.Allow(67300, 1000));
    assert(!g.Allow(85400, 2000));
    assert(g.Allow(85400, 3000));
    framepolicy::DirtyUnion d;
    assert(d.w() == 0 && d.h() == 0);
    d.Add(0, 22, 639, 171);
    d.Add(10, 30, 20, 40);
    assert(d.count == 2 && d.w() == 640 && d.h() == 150);
    d.Add(5, 5, 4, 4);  // empty: ignored
    assert(d.count == 2);
    char b[96];
    framepolicy::DescribeWrite(b, sizeof(b), nullptr, 0, 0, 0, 0, false);
    assert(strcmp(b, "none") == 0);
    framepolicy::DescribeWrite(b, sizeof(b), "rpg", 1000000, 1045000, 1020000, 1090000, false);
    assert(strcmp(b, "rpg during render (took 45 ms)") == 0);
    framepolicy::DescribeWrite(b, sizeof(b), "tama", 500000, 540000, 1000000, 1070000, false);
    assert(strcmp(b, "tama 460 ms before (took 40 ms)") == 0);
    framepolicy::DescribeWrite(b, sizeof(b), "mirror", 1000000, 900000, 1010000, 1080000, true);
    assert(strcmp(b, "mirror running (80 ms in)") == 0);
    framepolicy::DescribeWrite(b, sizeof(b), "rpg", 2000000, 2010000, 1000000, 1070000, false);
    assert(strcmp(b, "rpg 930 ms after") == 0);
    puts("spike diag ok");
}

int main() {
    TestConstants();
    TestLightKnock();
    TestBreakOut();
    TestNearestTouching();
    TestSavePacing();
    TestSpikeDiag();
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


class Pr76NativeTest(unittest.TestCase):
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


class Pr76WiringTest(unittest.TestCase):
    def test_knock_from_nearest_mob(self):
        engine = read("rpg_engine.cc")
        self.assertIn("HurtPlayer(std::max(1, m.atk - defense()), NearestTouchingMobX(mx));", engine)
        self.assertIn("vy_ = -kKnockHopVy;", engine)
        self.assertIn("knock_cut_ = true;", engine)  # PR #75 break-out / EVADE kept

    def test_saves_wait_in_fights_but_never_on_power_off(self):
        mirror = read("save_mirror.cc")
        task = body_of(mirror, "void SaveMirror::Task(")
        self.assertIn("save_guard::CombatDeferMs(combat(), waited)", task)
        self.assertIn("RpgCache::GetInstance().busy()", task)  # PR #72 kept
        flush = body_of(mirror, "void SaveMirror::FlushNow(")
        self.assertNotIn("Defer", flush)
        self.assertIn("WritePending(true)", flush)
        self.assertIn("SaveMirror::GetInstance().combat()", body_of(read("rpg_game.cc"), "int RpgGame::Service("))
        # FlushNow paths write without the throttle.
        self.assertNotIn("save_throttle_", body_of(read("rpg_game.cc"), "void RpgGame::FlushNow("))
        tama = read("tama_game.cc")
        self.assertIn("!save_now_ && save_guard::RoutineSaveHeld(", tama)
        self.assertNotIn("RoutineSaveHeld", body_of(tama, "void TamaGame::FlushNow("))
        self.assertIn("RoutineSaveHeld(SaveMirror::GetInstance().combat()", read("anya_behavior.cc"))
        display = read("cyberdeck_display.cc")
        self.assertIn("SaveMirror::GetInstance().SetCombat(on);",
                      body_of(display, "void CyberdeckDisplay::UpdateGameRealtime("))

    def test_flash_writes_marked(self):
        for f, tag in (("rpg_game.cc", '"rpg"'), ("tama_game.cc", '"tama"'), ("cyberdeck_settings.cc", '"settings"'),
                       ("anya_behavior.cc", '"steps"')):
            self.assertIn(f"NoteFlashWrite({tag}", read(f), f)

    def test_render_spike_line(self):
        display = read("cyberdeck_display.cc")
        self.assertIn("LV_EVENT_INVALIDATE_AREA", display)
        spike = body_of(display, "void CyberdeckDisplay::LogRenderSpike(")
        for part in ("UI render spike: %lu ms (%s), dirty %d area(s) union %ldx%ld", "rpg fx %d particles %d",
                     "fight %s", "nvs %s, sd %s", "Schedule("):
            self.assertIn(part, spike)
        flush = body_of(display, "void CyberdeckDisplay::FlushCallback(")
        self.assertIn("framepolicy::kRenderSpikeUs", flush)
        self.assertNotIn("ESP_LOG", flush)  # logged from the main task only

    def test_lock_untouched(self):
        config = read("config.h")
        self.assertRegex(config, r"#define LCD_SLEEP_ON_LOCK\s+0\b")


if __name__ == "__main__":
    unittest.main()

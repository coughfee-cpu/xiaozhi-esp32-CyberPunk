#!/usr/bin/env python3
"""PR #73: RPG v2 board fixes from the PR #72 COM3 log, host-tested.

1. Ranged weapons (reach >= 100: bow / gun / focus) fire a real projectile
   from the hand in the facing direction; it flies (not instant), hits the
   first mob on its path (swept), deals damage, and despawns on a hit, at its
   range or the map edge. Fixed pool of 4, the oldest replaced.
2. "LEFT keeps going right" with `lost releases 0`: the PR #72 eased
   look-ahead camera panned ~128 px left on every turn, faster than the hero
   walks, so the hero slid right on screen. A dead-zone camera never moves
   against the walk; holding LEFT never leaves vx > 0, release stops at once.
3. Jump carry: a JUMP tapped right after LEFT / RIGHT keeps that direction
   through the arc; a thumb sliding from the D-pad onto JUMP jumps and keeps
   its direction.
4. The frame hash runs only in the idle throttle or after 1 s still; Blit's
   scale-1 fast path draws exactly what the general loop drew.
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
#include <vector>

#include "rpg_controls.h"
#include "rpg_engine.h"
#include "rpg_profile.h"
#include "rpg_render.h"

using namespace rpg;
using controls::Control;
using controls::Dir;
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

// Engine::Update clamps one call to kMaxFrameMs: advance long spans in steps.
static void Run(Engine& e, int ms) {
    for (; ms > 0; ms -= 20) e.Update(20);
}

// The nearest living mob on the hero's line, or -1.
static int NearestMob(const Engine& e, int* dx_out) {
    int best = -1, bd = 1 << 20;
    for (int i = 0; i < kMaxMobs; i++) {
        const Mob& m = e.mob(i);
        if (!m.active || !m.alive || std::abs(m.y - e.player_y()) > kShotHitY) continue;
        const int d = m.x / 1000 - e.player_x();
        if (std::abs(d) < std::abs(bd)) {
            bd = d;
            best = i;
        }
    }
    if (dx_out) *dx_out = bd;
    return best;
}

// Walk (holding the key) until a mob is 60..reach px away on the side faced.
static int Approach(Engine& e, int want_min, int want_max) {
    for (int t = 0; t < 30000; t += 20) {
        int dx = 0;
        const int i = NearestMob(e, &dx);
        if (i >= 0 && std::abs(dx) >= want_min && std::abs(dx) <= want_max) {
            e.SetHold(0);
            e.Update(20);
            return i;
        }
        e.SetHold(i >= 0 && dx < 0 ? kHoldLeft : kHoldRight);
        if (i >= 0 && std::abs(dx) < want_min) e.SetHold(dx < 0 ? kHoldRight : kHoldLeft);
        e.Update(20);
    }
    return -1;
}

// ---- 1. ranged projectiles
static void TestRanged() {
    Engine e;
    e.Load(At(30, PlayerClass::kStriker, 2, "map_1_1", v2::ItemClass::kStriker, 5));
    assert(e.ranged_weapon() && e.reach() >= kRangedReach);
    Run(e, 2000);  // mobs spawn
    const int target = Approach(e, 70, e.reach() - 10);
    assert(target >= 0);
    int dx = 0;
    NearestMob(e, &dx);
    // Face the mob, then fire.
    e.SetHold(dx < 0 ? kHoldLeft : kHoldRight);
    e.Update(20);
    e.SetHold(0);
    const int dir = e.facing() == Facing::kLeft ? -1 : 1;
    assert(dir == (dx < 0 ? -1 : 1));
    const int hp0 = e.mob(target).hp;
    Event ev;
    while (e.TakeEvent(ev)) {}
    e.PressButton(Press::kAttack);
    e.Update(20);
    bool shot_ev = false;
    while (e.TakeEvent(ev)) {
        if (ev.type == EventType::kShot) {
            shot_ev = true;
            assert(ev.b == dir);
        }
        assert(ev.type != EventType::kHit && ev.type != EventType::kCrit);  // not hitscan
    }
    assert(shot_ev && e.shots_active() == 1);
    int si = -1;
    for (int i = 0; i < kMaxShots; i++) if (e.shot(i).on) si = i;
    assert(si >= 0 && e.shot(si).dir == dir);
    const int x0 = e.shot(si).x;
    assert((x0 / 1000 - e.player_x()) * dir > 0);  // leaves from the hand side
    assert(e.mob(target).hp == hp0);               // no damage yet: it must fly
    bool hit = false;
    int last_x = x0;
    for (int t = 0; t < 1000 && !hit; t += 20) {
        e.Update(20);
        if (e.shot(si).on) {
            assert((e.shot(si).x - last_x) * dir > 0);  // keeps flying the same way
            last_x = e.shot(si).x;
        }
        while (e.TakeEvent(ev)) {
            if (ev.type == EventType::kHit || ev.type == EventType::kCrit) {
                assert((ev.b & kEvShotBit) != 0 && (ev.b & ~kEvShotBit) == target && ev.a > 0);
                hit = true;
            }
        }
    }
    assert(hit);
    assert(!e.shot(si).on);  // despawned on the hit
    assert(e.mob(target).hp < hp0 || !e.mob(target).alive);
    puts("ranged hit ok");

    // A shot at empty air despawns at its range; pool of 4, oldest replaced.
    Engine f;
    f.Load(At(30, PlayerClass::kStriker, 2, "hub_city", v2::ItemClass::kStriker, 5));
    for (int k = 0; k < 6; k++) {
        f.PressButton(Press::kAttack);
        Run(f, kAttackCooldownMs + 20);
        assert(f.shots_active() <= kMaxShots);
    }
    Run(f, 3000);
    assert(f.shots_active() == 0);  // range + map edge: all gone
    // Facing left fires left.
    f.SetHold(kHoldLeft);
    f.Update(40);
    f.SetHold(0);
    f.PressButton(Press::kAttack);
    f.Update(20);
    bool left_shot = false;
    for (int i = 0; i < kMaxShots; i++) if (f.shot(i).on) left_shot = f.shot(i).dir == -1;
    assert(left_shot);
    // Melee weapons never spawn shots.
    Engine g;
    g.Load(At(30, PlayerClass::kVanguard, 2, "map_1_1", v2::ItemClass::kVanguard, 5));
    assert(!g.ranged_weapon());
    g.PressButton(Press::kAttack);
    g.Update(20);
    assert(g.shots_active() == 0);
    puts("ranged pool ok");
}

// ---- 2. LEFT never keeps going right
static void TestLeftNeverRight() {
    Engine e;
    e.Load(At(12, PlayerClass::kVanguard, 1, "hub_city", v2::ItemClass::kVanguard, 5));
    // Walk right a while (camera at its right window edge), then LEFT.
    e.SetHold(kHoldRight);
    Run(e, 1500);
    (void)e.TakeMoveStats();
    e.SetHold(kHoldLeft);
    int px = e.player_x(), sx = e.player_x() - e.camera_x(), cam = e.camera_x();
    for (int i = 0; i < 100; i++) {
        e.Update(20);
        assert(e.vx() <= 0);                              // never a rightward velocity
        assert(e.player_x() <= px);                       // world: left or still (map edge)
        const int nsx = e.player_x() - e.camera_x();
        assert(nsx <= sx);                                // screen: never slides right
        assert(e.camera_x() <= cam);                      // the world never scrolls right
        px = e.player_x();
        sx = nsx;
        cam = e.camera_x();
    }
    MoveStats m = e.TakeMoveStats();
    assert(m.left_steps == 100 && m.right_steps == 0 && m.turns == 1);
    assert(m.vx_against == 0 && m.screen_against == 0);
    // Release: stops on the next step, no drift either way.
    e.SetHold(0);
    e.Update(20);
    const int stop = e.player_x();
    Run(e, 1000);
    assert(e.player_x() == stop && e.vx() == 0);
    // Rapid LEFT / RIGHT taps through the Mapper (60 ms short-tap walks).
    Mapper mp;
    const controls::Rect L = controls::DpadKey(Dir::kLeft), R = controls::DpadKey(Dir::kRight);
    uint32_t now = 10000;
    for (int k = 0; k < 10; k++) {
        const controls::Rect& key = (k % 2) ? R : L;
        mp.Down(key.cx(), key.cy(), now);
        e.SetHold(mp.HoldAt(now));
        e.Update(20);
        mp.Up(now + 20);
        for (int t = 20; t < 120; t += 20) {
            e.SetHold(mp.HoldAt(now + t));
            const int before = e.player_x();
            e.Update(20);
            const int moved = e.player_x() - before;
            assert(moved == 0 || (moved < 0) == ((k % 2) == 0));  // only the tapped way
        }
        now += 200;
    }
    e.SetHold(mp.HoldAt(now + 1000));
    assert(mp.HoldAt(now + 1000) == 0);
    m = e.TakeMoveStats();
    assert(m.screen_against == 0 && m.vx_against == 0);
    // Slide RIGHT -> LEFT without lifting: the engine flips on the next step.
    mp.Down(R.cx(), R.cy(), 20000);
    e.SetHold(mp.hold());
    Run(e, 200);
    mp.Move(L.cx(), L.cy(), 20200);
    e.SetHold(mp.hold());
    e.Update(20);
    assert(e.vx() < 0 && e.facing() == Facing::kLeft);
    mp.Up(20400);
    e.SetHold(mp.HoldAt(20400));
    e.Update(20);
    assert(e.vx() == 0);
    puts("left never right ok");
}

// Auto-turn never overrides a held direction (melee).
static void TestNoAutoTurnWhileHeld() {
    Engine e;
    e.Load(At(30, PlayerClass::kVanguard, 2, "map_1_1", v2::ItemClass::kVanguard, 5));
    Run(e, 2000);
    const int i = Approach(e, 12, 30);
    assert(i >= 0);
    int dx = 0;
    NearestMob(e, &dx);
    // Hold AWAY from the mob and attack: the hero keeps facing the held way.
    e.SetHold(dx < 0 ? kHoldRight : kHoldLeft);
    e.PressButton(Press::kAttack);
    e.Update(20);
    assert(e.facing() == (dx < 0 ? Facing::kRight : Facing::kLeft));
    e.SetHold(0);
    puts("no auto-turn while held ok");
}

// ---- 3. jump carry
static void TestJumpCarry() {
    for (int dir : {-1, 1}) {
        Engine e;
        e.Load(At(12, PlayerClass::kVanguard, 1, "hub_city", v2::ItemClass::kVanguard, 5));
        e.Update(100);
        e.SetHold(dir < 0 ? kHoldLeft : kHoldRight);
        Run(e, 300);
        e.SetHold(0);      // the thumb leaves the D-pad ...
        e.Update(100);     // ... 100 ms to reach JUMP
        const int x0 = e.player_x();
        e.PressButton(Press::kJump);
        e.Update(20);
        assert(!e.on_ground() && e.air_carry() == dir);
        int t = 0;
        while (!e.on_ground() && t < 3000) {
            e.Update(20);
            t += 20;
        }
        const int dx = e.player_x() - x0;
        assert(dx * dir > 40);  // an arc, not a straight hop
        assert(e.air_carry() == 0 || e.on_ground());
        MoveStats m = e.TakeMoveStats();
        assert(m.carried_jumps == 1);
        // Stopped, then a jump long after: straight up.
        Run(e, 500);
        const int x1 = e.player_x();
        e.PressButton(Press::kJump);
        e.Update(20);
        assert(e.air_carry() == 0);
        while (!e.on_ground()) e.Update(20);
        assert(e.player_x() == x1);
        // Opposite key in the air takes over while held; PR #74: it cancels
        // the carry, so releasing it in the air stops (no latch).
        e.SetHold(dir < 0 ? kHoldLeft : kHoldRight);
        e.Update(100);
        e.SetHold(0);
        e.PressButton(Press::kJump);
        e.Update(60);
        e.SetHold(dir < 0 ? kHoldRight : kHoldLeft);
        e.Update(20);
        assert(e.air_carry() == 0 && e.vx() * -dir > 0);
        e.SetHold(0);
        e.Update(20);
        assert(e.on_ground() || e.vx() == 0);
        while (!e.on_ground()) e.Update(20);
    }
    // Released too long ago (> kJumpCarryMs): no carry.
    Engine e;
    e.Load(At(12, PlayerClass::kVanguard, 1, "hub_city", v2::ItemClass::kVanguard, 5));
    e.SetHold(kHoldRight);
    Run(e, 300);
    e.SetHold(0);
    Run(e, kJumpCarryMs + 60);
    e.PressButton(Press::kJump);
    e.Update(20);
    assert(e.air_carry() == 0);
    puts("jump carry ok");
}

// Slide from the D-pad onto JUMP: one jump per entry, direction kept.
static void TestSlideToJump() {
    Mapper m;
    const controls::Rect L = controls::DpadKey(Dir::kLeft);
    m.Down(L.cx(), L.cy(), 1000);
    assert(m.hold() == kHoldLeft);
    (void)m.TakePresses();
    m.Move(200, 120, 1040);  // across the quick bar, past the pad
    assert(m.hold() == kHoldLeft && m.TakePresses() == 0);
    m.Move(controls::kJumpHit.cx(), controls::kJumpHit.cy(), 1080);
    assert(m.TakePresses() == controls::PressBit(Press::kJump));
    assert(m.hold() == kHoldLeft);  // still walking left through the arc
    assert(m.Pressed(Control::kJump, 1080));
    m.Move(controls::kJumpHit.cx() + 3, controls::kJumpHit.cy(), 1100);
    assert(m.TakePresses() == 0);  // once per entry
    m.Move(300, 120, 1120);
    m.Move(controls::kJumpHit.cx(), controls::kJumpHit.cy(), 1140);
    assert(m.TakePresses() == controls::PressBit(Press::kJump));  // re-entry jumps again
    m.Up(1200);
    assert(m.hold() == 0 && m.HoldAt(1200) == 0);
    // Inside the pad the direction still follows the thumb (slide-to-turn).
    m.Down(L.cx(), L.cy(), 2000);
    const controls::Rect R = controls::DpadKey(Dir::kRight);
    m.Move(R.cx(), R.cy(), 2040);
    assert(m.hold() == kHoldRight);
    m.Up(2100);
    // Engine: slide-to-jump while walking keeps the walk through the arc.
    Engine e;
    e.Load(At(12, PlayerClass::kVanguard, 1, "hub_city", v2::ItemClass::kVanguard, 5));
    e.SetHold(kHoldLeft);
    Run(e, 200);
    e.PressButton(Press::kJump);
    e.Update(20);
    assert(e.air_carry() == -1 && e.vx() < 0);
    puts("slide to jump ok");
}

// ---- 4. hash policy + Blit fast path
static void BlitRef(uint16_t* frame, int fw, int fh, const render::Img& img, int x, int y, bool mirror, uint16_t flash) {
    for (int sy = 0; sy < img.h; sy++)
        for (int sx = 0; sx < img.w; sx++) {
            uint16_t c = img.px[sy * img.w + (mirror ? img.w - 1 - sx : sx)];
            if (c == art::kKey) continue;
            if (flash) c = flash;
            const int px = x + sx, py = y + sy;
            if (px >= 0 && px < fw && py >= 0 && py < fh) frame[py * fw + px] = c;
        }
}

static void TestBlitAndHash() {
    std::vector<uint16_t> px(13 * 9);
    for (size_t i = 0; i < px.size(); i++) px[i] = (i % 5 == 0) ? art::kKey : static_cast<uint16_t>(i * 97 + 3);
    render::Img img;
    img.px = px.data();
    img.w = 13;
    img.h = 9;
    const int fw = 40, fh = 20;
    for (int x = -15; x <= 42; x += 3)
        for (int y = -10; y <= 22; y += 4)
            for (int mir = 0; mir < 2; mir++)
                for (uint16_t flash : {uint16_t(0), uint16_t(0xF800)}) {
                    std::vector<uint16_t> a(fw * fh, 0x1234), b(fw * fh, 0x1234);
                    render::Blit(a.data(), fw, fh, img, x, y, 1, mir != 0, flash);
                    BlitRef(b.data(), fw, fh, img, x, y, mir != 0, flash);
                    assert(a == b);
                }
    // Hash: never during play, yes in the idle throttle / after 1 s still.
    assert(!profile::NeedHash(false, 0) && !profile::NeedHash(false, profile::kHashAfterStillTicks - 1));
    assert(profile::NeedHash(false, profile::kHashAfterStillTicks) && profile::NeedHash(true, 0));
    puts("blit + hash ok");
}

int main() {
    TestRanged();
    TestLeftNeverRight();
    TestNoAutoTurnWhileHeld();
    TestJumpCarry();
    TestSlideToJump();
    TestBlitAndHash();
    puts("pr73 ok");
    return 0;
}
"""


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


class Pr73NativeTest(unittest.TestCase):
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
                check=True,
            )
            out = subprocess.run([str(exe)], check=False, capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout[-1500:] + out.stderr[-1500:])
            self.assertIn("pr73 ok", out.stdout)


class Pr73WiringTest(unittest.TestCase):
    def test_shots_drawn_from_engine_with_caps(self):
        r = read("rpg_render.cc")
        self.assertIn("const Shot& s = e.shot(i);", r)
        self.assertIn("tama::ProjectileFlip(img.faces_left, s.dir)", r)
        self.assertIn("case EventType::kShot:", r)
        h = read("rpg_render.h")
        self.assertIn("static constexpr int kMax = 12;", h)   # effects
        self.assertIn("static constexpr int kMax = 16;", h)   # particles
        self.assertIn("constexpr int kMaxShots = 4;", read("rpg_engine.h"))

    def test_page_diag_and_sfx(self):
        page = read("rpg_page.cc")
        self.assertIn("case EventType::kShot:", page)
        self.assertIn("eng.shots_active() > 0", page)
        self.assertIn("eng.TakeMoveStats()", page)
        d = read("cyberdeck_display.cc")
        self.assertIn("move L %u R %u turns %u against vx %u screen %u, carried jumps %u", d)

    def test_camera_is_dead_zone(self):
        eng = read("rpg_engine.cc")
        self.assertIn("constexpr int kCamWinL = 240, kCamWinR = 400;", eng)
        self.assertNotIn("kCamLookAheadLeft", eng)
        self.assertNotIn("kCamEase", eng)


if __name__ == "__main__":
    unittest.main()

#!/usr/bin/env python3
"""PR #74: RPG v2 fixes from the PR #73 COM3 log, host-tested.

1. "The hero keeps moving with no direction held" (`against vx 14 screen
   14`): the hit's hop is airborne, and PR #73 copied any key held in the air
   into the jump carry, so a release after a knock-back kept sliding the hero.
   Now only a jump's take-off or walking off a ledge sets the carry; a hit or
   a ladder clears it. Knock-back / EVADE steps no longer count as
   screen-against, and every step that moves with no direction held is
   counted by source (carry / knock / evade / tap / other, other must be 0).
2. NPC art: the Gatekeeper alias resolves to the slicer's n_009 (never n_033);
   an NPC whose file may still load draws nothing (no built-in flash); a
   confirmed missing file logs `UI diag: RPG asset npc_<key> -> built-in`.
3. HashPolicy: the hash backs off for 1 s after 3 changed "still" frames
   outside the idle throttle (most PR #73 still-hashes saved nothing).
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
#include "rpg_profile.h"

using namespace rpg;
using controls::Mapper;

extern const char* kIndexTxt;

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
static void Run(Engine& e, int ms) {
    for (; ms > 0; ms -= 20) e.Update(20);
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

// ---- 1a. a release after a knock-back stops the hero (no carried drift)
static void TestNoDriftAfterHit() {
    int checked = 0;
    for (int seed = 0; seed < 6 && checked < 3; seed++) {
        Engine e;
        e.Load(At(1, PlayerClass::kNovice, 0, "map_1_1", v2::ItemClass::kVanguard, 1));
        Run(e, 1500 + seed * 700);
        // Walk into the nearest mob until it hits us.
        bool hurt = false;
        for (int t = 0; t < 40000 && !hurt; t += 20) {
            const int dx = NearestMobDx(e);
            e.SetHold(dx < 0 ? kHoldLeft : kHoldRight);
            e.Update(20);
            hurt = e.hurt_iframes() == kHurtIframeMs - 20 || e.hurt_iframes() == kHurtIframeMs;
        }
        if (!hurt) continue;
        // Keep holding through the knock-back window (the finger was down),
        // then lift while the hop is still airborne.
        while (e.hurt_iframes() > kHurtIframeMs - 160) e.Update(20);
        e.SetHold(0);
        (void)e.TakeMoveStats();
        for (int i = 0; i < 30; i++) {
            e.Update(20);
            if (e.hurt_iframes() > kHurtIframeMs - 150) continue;
            assert(e.vx() == 0);  // PR #73 kept vx = dir * walk * 85 % until landing
        }
        const MoveStats m = e.TakeMoveStats();
        assert(m.idle_carry == 0 && m.idle_other == 0);
        checked++;
    }
    assert(checked > 0);
    puts("no drift after hit ok");
}

// ---- 1b. fuzzed single-touch input: nothing moves the hero with no
// direction held except knock-back, EVADE and a jump / ledge carry; on the
// ground with no direction and no knock / evade, vx is always 0.
static void TestFuzzSources() {
    Engine e;
    e.Load(At(20, PlayerClass::kVanguard, 1, "map_1_1", v2::ItemClass::kVanguard, 5));
    uint32_t r = 12345;
    auto rnd = [&]() { r = r * 1103515245u + 12345u; return (r >> 16) & 0x7FFF; };
    MoveStats sum;
    bool was_ground = true;
    for (int t = 0; t < 120000; t += 20) {
        const int k = rnd() % 100;
        if (k < 6) e.SetHold(kHoldLeft);
        else if (k < 12) e.SetHold(kHoldRight);
        else if (k < 20) e.SetHold(0);
        if (k == 30) e.PressButton(Press::kJump);
        if (k == 31) e.PressButton(Press::kEvade);
        if (k == 32 || k == 33) e.PressButton(Press::kAttack);
        e.Update(20);
        const bool landed_now = e.on_ground() && !was_ground;  // that step still flew
        was_ground = e.on_ground();
        if (!landed_now && e.on_ground() && e.hurt_iframes() <= kHurtIframeMs - 150 &&
            (e.hold() & (kHoldLeft | kHoldRight)) == 0) {
            // EVADE dash is the only other ground mover.
            if (!(e.vx() == 0 || std::abs(e.vx()) == kEvadeSpeed)) {
                printf("t %d vx %d hurt %d\n", t, e.vx(), e.hurt_iframes());
                assert(false);
            }
        }
        const MoveStats m = e.TakeMoveStats();
        sum.idle_carry += m.idle_carry;
        sum.idle_knock += m.idle_knock;
        sum.idle_evade += m.idle_evade;
        sum.idle_other += m.idle_other;
        sum.screen_against += m.screen_against;
        sum.knock_steps += m.knock_steps;
        assert(m.idle_other == 0);
    }
    printf("fuzz: carry %u knock %u evade %u other %u screen %u knock_steps %u\n", unsigned(sum.idle_carry),
           unsigned(sum.idle_knock), unsigned(sum.idle_evade), unsigned(sum.idle_other),
           unsigned(sum.screen_against), unsigned(sum.knock_steps));
    assert(sum.idle_evade > 0);
    puts("fuzz sources ok");
}

// ---- 1c. dead-zone camera: walking / turning never slides the hero on
// screen against the key (screen == 0), also through a knock-back.
static void TestScreenZero() {
    Engine e;
    e.Load(At(12, PlayerClass::kVanguard, 1, "hub_city", v2::ItemClass::kVanguard, 5));
    (void)e.TakeMoveStats();
    const uint8_t pattern[] = {kHoldRight, kHoldRight, kHoldLeft, kHoldRight, kHoldLeft, kHoldLeft, 0, kHoldRight};
    for (int rep = 0; rep < 6; rep++) {
        for (uint8_t h : pattern) {
            e.SetHold(h);
            Run(e, 400 + 60 * rep);
        }
    }
    const MoveStats m = e.TakeMoveStats();
    assert(m.screen_against == 0 && m.vx_against == 0 && m.idle_other == 0);
    // Release: stops on the next step, and stays stopped.
    e.SetHold(kHoldRight);
    Run(e, 500);
    e.SetHold(0);
    e.Update(20);
    const int x = e.player_x(), sx = e.player_x() - e.camera_x();
    for (int i = 0; i < 100; i++) {
        e.Update(20);
        assert(e.vx() == 0 && e.player_x() == x && e.player_x() - e.camera_x() == sx);
    }
    puts("screen zero ok");
}

// ---- 1d. mapper: a short tap walks at most kMinWalkMs; a long hold stops
// at the release; a new press elsewhere never keeps the old direction.
static void TestMapperRelease() {
    const controls::Rect R = controls::DpadKey(controls::Dir::kRight);
    struct { int x, y; } c{R.cx(), R.cy()};
    Mapper m;
    m.Down(c.x, c.y, 1000);
    m.Up(1010);
    assert(m.HoldAt(1020) == kHoldRight && m.HoldAt(1000 + controls::kMinWalkMs) == 0);
    assert(m.HoldAt(5000) == 0);
    m.Down(c.x, c.y, 2000);
    m.Move(c.x, c.y, 2400);
    m.Up(2500);
    assert(m.HoldAt(2500) == 0 && m.HoldAt(2501) == 0);
    m.Down(c.x, c.y, 3000);
    m.Up(3010);
    m.Down(controls::kJumpHit.cx(), controls::kJumpHit.cy(), 3020);  // a new press replaces the tap walk
    assert(m.HoldAt(3030) == 0);
    puts("mapper release ok");
}

// ---- 2. Gatekeeper NPC alias (the slicer's index.txt)
static void TestGatekeeperAlias() {
    static index::Alias store[160];
    index::AliasTable t(store, 160);
    const index::AliasReport rep = t.Parse(kIndexTxt, strlen(kIndexTxt));
    assert(rep.bad == 0 && rep.entries > 20);
    int gk = -1;
    for (int i = 0; i < kNpcRoles; i++) {
        if (kNpcRoleTable[i].role == v2::kNpcGateKeeper) gk = i;
    }
    assert(gk >= 0);
    char path[v2::kPathMax];
    assert(index::NpcSpritePath(gk, path, sizeof(path)));
    assert(strcmp(path, "/sdcard/rpg_assets/npcs/npc_gatekeeper.bin") == 0);
    char cand[48];
    assert(index::FileCandidate("npcs/npc_gatekeeper.bin", &t, 0, cand, sizeof(cand)));
    assert(strcmp(cand, "npcs/n_009.bin") == 0);  // the alias is tried first
    assert(index::FileCandidate("npcs/npc_gatekeeper.bin", &t, 1, cand, sizeof(cand)));
    assert(strcmp(cand, "npcs/npc_gatekeeper.bin") == 0);
    // Every role resolves through an alias, and none uses n_033 (alcohol).
    for (int i = 0; i < kNpcRoles; i++) {
        char rel[40];
        snprintf(rel, sizeof(rel), "npcs/npc_%s.bin", kNpcRoleTable[i].key);
        assert(index::FileCandidate(rel, &t, 0, cand, sizeof(cand)));
        assert(strncmp(cand, "npcs/n_", 7) == 0 && strcmp(cand, "npcs/n_033.bin") != 0);
    }
    puts("gatekeeper alias ok");
}

// ---- 3. hash policy
static void TestHashPolicy() {
    profile::HashPolicy p;
    assert(!p.Want(false, 0));
    assert(p.Want(true, 0));
    p.Result(true, true);
    p.Result(true, true);
    p.Result(true, true);
    assert(p.Want(true, 0) && p.backoff() == 0);  // the idle throttle always hashes
    // Still but changing: 3 misses, then 25 ticks without a hash.
    for (int i = 0; i < profile::kHashMissRun; i++) {
        assert(p.Want(false, profile::kHashAfterStillTicks));
        p.Result(false, true);
    }
    int skipped = 0;
    while (!p.Want(false, profile::kHashAfterStillTicks)) skipped++;
    assert(skipped == profile::kHashBackoffTicks);
    // Truly still (unchanged frames): hashes every tick, no backoff.
    for (int i = 0; i < 50; i++) {
        p.Result(false, false);
        assert(p.Want(false, profile::kHashAfterStillTicks));
    }
    // Moving again resets it.
    assert(!p.Want(false, 0) && p.backoff() == 0);
    puts("hash policy ok");
}

int main() {
    TestNoDriftAfterHit();
    TestFuzzSources();
    TestScreenZero();
    TestMapperRelease();
    TestGatekeeperAlias();
    TestHashPolicy();
    puts("pr74 ok");
    return 0;
}
"""


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


def slicer_tables():
    """MOB_SLOTS / NPC_SLOTS / NPC_EXCLUDED straight from the slicer's source
    (no import: the slicer needs Pillow, which CI doesn't install)."""
    import ast
    tree = ast.parse((ROOT / "scripts" / "slice_rpg_sheets.py").read_text(encoding="utf-8"))
    out = {}
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name = node.targets[0].id
            if name in ("MOB_SLOTS", "NPC_SLOTS", "NPC_EXCLUDED"):
                out[name] = ast.literal_eval(node.value)
    return out


def index_txt():
    """The NPC / mob part of what slice_rpg_sheets.index_txt() writes."""
    t = slicer_tables()
    lines = ["# test copy of the slicer's renames"]
    lines += [f"{k}=mobs/m_{v:03d}.bin" for k, v in t["MOB_SLOTS"].items()]
    lines += [f"{k}=npcs/n_{v:03d}.bin" for k, v in t["NPC_SLOTS"].items()]
    return "\n".join(lines) + "\n"


def c_string(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"').replace("\n", '\\n"\n"') + '"'


class Pr74NativeTest(unittest.TestCase):
    def test_native(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        src_text = SOURCE + "\nconst char* kIndexTxt = " + c_string(index_txt()) + ";\n"
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(src_text)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=False, capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout[-1500:] + out.stderr[-1500:])
            self.assertIn("pr74 ok", out.stdout)


class Pr74WiringTest(unittest.TestCase):
    def test_slicer_gatekeeper_not_excluded(self):
        t = slicer_tables()
        self.assertEqual(t["NPC_SLOTS"]["npc_gatekeeper"], 9)
        self.assertIn(33, t["NPC_EXCLUDED"])
        self.assertNotIn(33, t["NPC_SLOTS"].values())
        self.assertIn("npc_gatekeeper=npcs/n_009.bin", index_txt())
        # The slicer writes its index lines with the same format.
        src = (ROOT / "scripts" / "slice_rpg_sheets.py").read_text(encoding="utf-8")
        self.assertIn('lines += [f"{k}=npcs/n_{v:03d}.bin" for k, v in NPC_SLOTS.items()]', src)

    def test_carry_rules(self):
        eng = read("rpg_engine.cc")
        self.assertIn("else if (dir != 0 && dir != air_carry_) air_carry_ = 0;", eng)
        self.assertNotIn("else if (dir != 0) air_carry_ = dir;", eng)
        self.assertIn("air_carry_ = 0;  // PR #74: the hit's hop", eng)
        self.assertIn("!forced_move_ && (sx - prev_sx_) * hd < 0", eng)

    def test_diag_lines(self):
        d = read("cyberdeck_display.cc")
        self.assertIn("no-dir vx carry %u knock %u evade %u tap %u other %u, knock %u", d)
        page = read("rpg_page.cc")
        self.assertIn("RPG move: vx %d px/s with no direction held (source %s", page)
        self.assertIn("UI diag: RPG asset npc_%s (%s) -> built-in NPC art", page)
        self.assertIn("assets_.npc_wait[r] = st != assets::LoadState::kMissing;", page)
        self.assertIn("if (!img.ok() && a.npc_wait[n.role]) continue;", read("rpg_render.cc"))
        self.assertIn("hash_policy_.Want(idle_redraw(), still_ticks_)", page)
        self.assertIn("hash_policy_.Result(idle_redraw(), changed);", page)


if __name__ == "__main__":
    unittest.main()

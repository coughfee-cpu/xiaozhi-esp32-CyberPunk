#!/usr/bin/env python3
"""PR #72: RPG v2 board fixes from the PR #71 COM3 log, host-tested.

1. D-pad LEFT / RIGHT switching and release clearing (no stuck walking), a
   short tap still walks, a lost release is recovered; the camera eases on a
   turn instead of jumping the view 128 px (which read as moving backwards).
2. A quick ATTACK tap survives a slow tick (press + release between two engine
   steps) and a tap early in the cooldown still fires when it ends.
3. The weapon points the way the hero faces on both sides: item art defaults
   to right (up-right icons), the swing frame's grip sits on the hand, mirrored
   symmetrically; 8-frame strips use the hand of the frame on screen.
4. No built-in map flash while an indexed SD map streams in; SaveMirror waits
   (bounded) for the RPG's SD reads; the map loads before mobs / NPCs.
5. The 8-frame hero animation (0 idle, 1-4 walk, 5 wind-up, 6 strike, 7 hurt)
   and h_novice below Lv 10.
Plus the page tick profile line and the slicer's strips / safe-zone maps.
"""

import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"
sys.path.insert(0, str(ROOT / "scripts"))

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
#include "rpg_render.h"
#include "save_guard.h"
#include "sprite_facing.h"

using namespace rpg;
using controls::Control;
using controls::Dir;
using controls::Mapper;

static const controls::Rect kL = controls::DpadKey(Dir::kLeft), kR = controls::DpadKey(Dir::kRight);

static SaveData At(int level, PlayerClass c, int tier, const char* map) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(level);
    s.player_class = static_cast<uint8_t>(c);
    s.job_tier = static_cast<uint8_t>(tier);
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, map, sizeof(s.map_id) - 1);
    return s;
}

// ---- 1. D-pad
static void TestDpad() {
    Mapper m;
    m.Down(kR.cx(), kR.cy(), 1000);
    assert(m.hold() == kHoldRight);
    m.Move(kL.cx(), kL.cy(), 1040);  // roll the thumb to LEFT without lifting
    assert(m.hold() == kHoldLeft && (m.hold() & kHoldRight) == 0);
    m.Move(kR.cx(), kR.cy(), 1080);
    assert(m.hold() == kHoldRight);
    m.Up(1300);
    assert(m.hold() == 0 && m.HoldAt(1300) == 0 && m.active() == Control::kNone);
    // Slide off the pad toward the buttons: PR #73 keeps the walk's direction.
    m.Down(kL.cx(), kL.cy(), 2000);
    m.Move(300, 20, 2100);  // far up-right, off the pad
    assert(m.hold() == kHoldLeft);
    m.Up(2200);
    assert(m.HoldAt(2200) == 0);
    // Focus loss (drawer / tab): Cancel clears everything.
    m.Down(kL.cx(), kL.cy(), 3000);
    m.Cancel();
    assert(m.hold() == 0 && m.HoldAt(3000) == 0 && m.TakePresses() == 0);
    // A LEFT tap shorter than one slow touch gap still walks kMinWalkMs from
    // its press, in ITS direction only, then stops; a new press replaces it.
    m.Down(kL.cx(), kL.cy(), 4000);
    m.Up(4020);
    assert(m.HoldAt(4021) == kHoldLeft && m.HoldAt(4000 + controls::kMinWalkMs - 1) == kHoldLeft);
    assert(m.HoldAt(4000 + controls::kMinWalkMs) == 0 && m.HoldAt(9000) == 0);
    m.Down(kL.cx(), kL.cy(), 5000);
    m.Up(5010);
    m.Down(kR.cx(), kR.cy(), 5020);
    assert(m.HoldAt(5021) == kHoldRight);
    m.Up(5400);  // a long press leaves no tap tail
    assert(m.HoldAt(5401) == 0);
    puts("dpad ok");
}

// Engine: LEFT walks left from the same tick, release stops it, no drift.
static void TestEngineWalkAndCamera() {
    Engine e;
    e.Load(At(12, PlayerClass::kVanguard, 1, "hub_city"));
    const int x0 = e.player_x();
    e.SetHold(kHoldRight);
    e.Update(400);
    assert(e.player_x() > x0 && e.facing() == Facing::kRight);
    const int x1 = e.player_x();
    e.Update(600);  // let the camera settle
    const int cam_r = e.camera_x();
    e.SetHold(kHoldLeft);
    int prev_cam = e.camera_x(), max_jump = 0;
    for (int i = 0; i < 40; i++) {
        e.Update(20);
        max_jump = std::max(max_jump, std::abs(e.camera_x() - prev_cam));
        prev_cam = e.camera_x();
    }
    assert(e.facing() == Facing::kLeft && e.player_x() < x1 + 30);
    // Turning used to move the view 128 px in one frame; PR #73: it never
    // moves toward the old side at all (dead zone).
    assert(max_jump <= 30);
    assert(e.camera_x() <= cam_r);
    e.SetHold(0);
    const int x2 = e.player_x();
    e.Update(500);
    assert(e.player_x() == x2);  // released: not a pixel more
    e.Update(1500);
    assert(std::abs(e.camera_x() * 1000 - e.CameraTarget()) <= 1000);  // converged
    // The hero never leaves the view while walking.
    e.SetHold(kHoldRight);
    for (int i = 0; i < 100; i++) {
        e.Update(20);
        const int sx = e.player_x() - e.camera_x();
        assert(sx >= 0 && sx <= 640);
    }
    puts("walk + camera ok");
}

// ---- 2. ATTACK taps
static void TestAttackTaps() {
    // Press + release between two ticks: the press is latched.
    Mapper m;
    const controls::Rect a = controls::kAttackHit;
    m.Down(a.cx(), a.cy(), 100);
    m.Up(130);
    assert(m.TakePresses() & controls::PressBit(Press::kAttack));
    assert(m.TakePresses() == 0);
    Engine e;
    e.Load(At(12, PlayerClass::kVanguard, 1, "map_1_1"));
    e.PressButton(Press::kAttack);
    e.Update(20);
    assert(e.attack_cooldown() > 0);  // swing 1
    // A tap 60 ms into the 420 ms cooldown (the old 200 ms buffer expired
    // before it ended) still swings as soon as it ends.
    e.Update(60);
    e.PressButton(Press::kAttack);
    int swings = 0, prev = e.attack_cooldown();
    for (int t = 0; t < 700; t += 20) {
        e.Update(20);
        if (e.attack_cooldown() > prev) swings++;
        prev = e.attack_cooldown();
    }
    assert(swings == 1);
    // One slow 120 ms tick (touch gap) with the tap inside still fires.
    Engine f;
    f.Load(At(12, PlayerClass::kVanguard, 1, "map_1_1"));
    f.PressButton(Press::kAttack);
    f.Update(120);
    assert(f.attack_cooldown() > 0);
    puts("attack taps ok");
}

// ---- 3. weapon orientation + grip
static HeroRenderDesc Desc(Facing f, int attack_ms, PlayerClass cls = PlayerClass::kVanguard,
                           v2::ItemClass weapon_cls = v2::ItemClass::kVanguard) {
    PlayerState p;
    p.level = 20;
    p.tier = 1;
    p.cls = cls;
    p.attack_ms = attack_ms;
    p.facing = f;
    p.weapon = static_cast<uint16_t>(v2::ItemKey(v2::ItemId{weapon_cls, 5}));
    return GetHeroRenderDesc(p);
}

static void TestWeapon() {
    using index::AssetKind;
    using index::FacingTag;
    // Item icons point up-right: no flip by default, so frame 1 (0 deg) is the
    // art as drawn and the swing frames never point backwards.
    assert(!index::FacesLeft(FacingTag::kUnset, FacingTag::kUnset, AssetKind::kItem));
    // Grip per frame: up (-45) = bottom, art (0) = bottom-left, level (45) =
    // left, down (90) = top-left.
    int gx, gy;
    render::GripOf(0, &gx, &gy); assert(gx == 0 && gy == 10);
    render::GripOf(1, &gx, &gy); assert(gx == render::kGripX && gy == render::kGripY);
    render::GripOf(2, &gx, &gy); assert(gx == -10 && gy == 0);
    render::GripOf(3, &gx, &gy); assert(gx == -7 && gy == -7);
    for (int hero_h : {32, 48}) {
        for (int atk : {0, kAttackAnimMs, kAttackAnimMs / 4}) {
            const HeroRenderDesc r = Desc(Facing::kRight, atk), l = Desc(Facing::kLeft, atk);
            const render::WeaponPlacement pr = render::PlaceWeapon(r, 200, 112, hero_h);
            const render::WeaponPlacement pl = render::PlaceWeapon(l, 200, 112, hero_h);
            assert(!pr.mirror && pl.mirror && pr.frame == pl.frame);
            // Facing right the weapon sits on the right of the feet, facing
            // left on the left, mirror images of each other around x 200.
            render::GripOf(pr.frame, &gx, &gy);
            const int grip_r = pr.x + render::kSwingCell / 2 + gx;   // drawn grip, facing right
            const int grip_l = pl.x + render::kSwingCell / 2 - gx;   // mirrored frame
            assert(grip_r > 200 && grip_l < 200);
            assert(grip_r - 200 == 200 - grip_l);
            assert(pr.y == pl.y);
            // The icon's middle is ahead of the grip (it points forward / up).
            assert(pr.x + render::kSwingCell / 2 >= grip_r - 1 || pr.frame == 0);
        }
    }
    // A 48 px SD hero holds at hip height (the 32 px anchors scaled up).
    const HeroRenderDesc r = Desc(Facing::kRight, 0);
    const render::WeaponPlacement p32 = render::PlaceWeapon(r, 200, 112, 32);
    const render::WeaponPlacement p48 = render::PlaceWeapon(r, 200, 112, 48);
    assert(p48.y < p32.y);
    // 8-frame strips: the strike frame's hand is ahead of and above the idle one.
    int ix, iy, sx, sy;
    render::StripHand(r, 0, 48, &ix, &iy);
    render::StripHand(r, 6, 48, &sx, &sy);
    assert(sx > ix && sy < iy && ix > 0);
    const HeroRenderDesc l = Desc(Facing::kLeft, 0);
    int lx, ly;
    render::StripHand(l, 6, 48, &lx, &ly);
    assert(lx == -sx && ly == sy);
    // Guns / bows (Striker) aim level: the 45 deg frame, whose art points right.
    const HeroRenderDesc g = Desc(Facing::kRight, 0, PlayerClass::kStriker, v2::ItemClass::kStriker);
    assert(render::SwingFrameOf(g.weapon_swing_deg) == 2);
    // Unequipped: hidden the same frame.
    PlayerState bare;
    bare.facing = Facing::kLeft;
    assert(!render::PlaceWeapon(GetHeroRenderDesc(bare), 200, 112, 48).visible);
    puts("weapon ok");
}

// ---- 4. map fade + save deferral
static void TestMapFade() {
    using render::Backdrop;
    render::MapFade f;
    f.Begin(3);
    // File found on the card, still streaming: dark past the old 300 ms.
    for (int t = 0; t < 1400; t += 40) {
        assert(f.Pick(false, false, true) == Backdrop::kDark);
        f.Advance(40);
    }
    assert(f.Pick(true, false, true) == Backdrop::kSd);
    assert(f.Dim() > 0);  // fades in after the dark hold
    // A stalled card: procedural only after the safety cap.
    render::MapFade s;
    s.Begin(4);
    s.Advance(render::MapFade::kHoldFoundMaxMs);
    assert(s.Pick(false, false, true) == Backdrop::kProcedural);
    // Missing file / no card: built-in art at once (no wait).
    render::MapFade m;
    m.Begin(5);
    assert(m.Pick(false, true, false) == Backdrop::kProcedural);
    // Not found yet (index lookup pending): dark <= 300 ms, never built-in first.
    render::MapFade u;
    u.Begin(6);
    assert(u.Pick(false, false, false) == Backdrop::kDark);
    u.Advance(render::MapFade::kHoldMaxMs - 1);
    assert(u.Pick(false, false, false) == Backdrop::kDark);
    // SaveMirror: waits while the RPG reads the card, in short polls, at most
    // kDeferCapMs in total; never when idle.
    assert(save_guard::DeferMs(false, 0) == 0);
    assert(save_guard::DeferMs(true, 0) == save_guard::kDeferPollMs);
    assert(save_guard::DeferMs(true, save_guard::kDeferCapMs - 10) == 10);
    assert(save_guard::DeferMs(true, save_guard::kDeferCapMs) == 0);
    int waited = 0;
    while (int w = save_guard::DeferMs(true, waited)) waited += w;
    assert(waited == save_guard::kDeferCapMs);
    puts("map fade ok");
}

// ---- 5. hero strip frames + Lv 10 look
static void TestHeroStrip() {
    using index::HeroAct;
    assert(index::FramesOf(384, 48) == 8);  // the slicer's strip: 8 square frames
    assert(index::SpriteCapOk("/sdcard/rpg_assets/hero/h_novice.bin", 384, 48));
    assert(index::HeroFrameFor(8, HeroAct::kIdle, 0) == 0);
    for (int s = 0; s < 4; s++) assert(index::HeroFrameFor(8, HeroAct::kWalk, s) == 1 + s);
    assert(index::HeroFrameFor(8, HeroAct::kAttackWindup, 0) == 5);
    assert(index::HeroFrameFor(8, HeroAct::kAttackStrike, 0) == 6);
    assert(index::HeroFrameFor(8, HeroAct::kHurt, 0) == 7);
    // The engine's desc drives those acts over one swing.
    assert(Desc(Facing::kRight, kAttackAnimMs).hero_act == HeroAct::kAttackWindup);
    assert(Desc(Facing::kRight, kAttackAnimMs / 4).hero_act == HeroAct::kAttackStrike);
    // Below Lv 10 only h_novice, whatever class byte a save holds.
    char path[96];
    for (int lv = 1; lv < 10; lv++) {
        for (int c = 0; c < kPlayerClasses; c++) {
            assert(index::HeroCandidate(static_cast<PlayerClass>(c), 1, lv, 0, path, sizeof(path)));
            assert(strstr(path, "hero/h_novice.bin") != nullptr);
            assert(!index::HeroCandidate(static_cast<PlayerClass>(c), 1, lv, 1, path, sizeof(path)));
        }
    }
    assert(index::HeroCandidate(PlayerClass::kStriker, 1, 10, 0, path, sizeof(path)));
    assert(strstr(path, "hero/h_str_1.bin") != nullptr);
    assert(index::HeroCandidate(PlayerClass::kStriker, 1, 10, 1, path, sizeof(path)));
    assert(strstr(path, "hero/h_str_0.bin") != nullptr);
    puts("hero strip ok");
}

static void TestProfile() {
    profile::TickProfile p;
    p.CountTick();
    p.Add(profile::kLane, 6200);
    p.Add(profile::kLane, 9100);
    p.Add(profile::kHud, 1500);
    p.CountHashSkip();
    char buf[160];
    p.Format(buf, sizeof(buf));
    assert(strstr(buf, "lane 7.6/10") != nullptr);
    assert(strstr(buf, "hud 1.5/2") != nullptr);
    assert(strstr(buf, "hash -") != nullptr && strstr(buf, "(hash skip 1/1)") != nullptr);
    assert(p.count(profile::kLane) == 0);  // a new window
    assert(!profile::NeedHash(false, 0) && profile::NeedHash(true, 0));
    assert(profile::NeedHash(false, profile::kHashAfterStillTicks));
    puts("profile ok");
}

int main() {
    TestDpad();
    TestEngineWalkAndCamera();
    TestAttackTaps();
    TestWeapon();
    TestMapFade();
    TestHeroStrip();
    TestProfile();
    puts("pr72 ok");
    return 0;
}
"""


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


def body(src, signature):
    i = src.index(signature)
    j = src.index("{", i)
    depth = 0
    for k in range(j, len(src)):
        depth += src[k] == "{"
        depth -= src[k] == "}"
        if depth == 0:
            return src[j:k + 1]
    raise AssertionError(signature)


class Pr72NativeTest(unittest.TestCase):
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
            self.assertIn("pr72 ok", out.stdout)


class Pr72WiringTest(unittest.TestCase):
    def test_map_loads_first_and_in_tier1(self):
        loader = body(read("rpg_cache.cc"), "void RpgCache::LoaderTask()")
        # The saved zone's map is queued with Tier 1 ...
        self.assertIn("const int zone = rpg::ZoneIndex(id);", loader)
        # ... and a wanted map goes before every non-priority sprite.
        self.assertIn("if (map_due && (s == nullptr || !s->priority))", loader)
        self.assertIn("busy_.store(", loader)
        load_map = body(read("rpg_cache.cc"), "void RpgCache::LoadMap(int zone)")
        self.assertIn("if (map_want_ == zone) map_found_ = true;", load_map)
        page = read("rpg_page.cc")
        self.assertIn("c.MapFound()", page)

    def test_save_mirror_defers(self):
        task = body(read("save_mirror.cc"), "void SaveMirror::Task()")
        self.assertIn("save_guard::DeferMs(RpgCache::GetInstance().busy()", task)
        # Power-off never waits.
        self.assertNotIn("DeferMs", body(read("save_mirror.cc"), "void SaveMirror::FlushNow()"))

    def test_input_release_paths(self):
        page = read("rpg_page.cc")
        shown = body(page, "void RpgPage::OnShown()")
        self.assertIn("input_.Cancel();", shown)
        self.assertIn("eng.SetHold(0)", shown)
        lifted = body(page, "void RpgPage::ReleaseIfLifted(uint32_t now)")
        self.assertIn("lv_indev_get_state(i) == LV_INDEV_STATE_RELEASED", lifted)
        tick = body(page, "void RpgPage::Tick()")
        self.assertLess(tick.index("ReleaseIfLifted(now_ms);"), tick.index("ApplyInput();"))
        self.assertIn("input_.HoldAt(lv_tick_get())", body(page, "void RpgPage::ApplyInput()"))
        # Drawer / press-lost still release (PR C rules kept).
        self.assertIn("code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST", page)

    def test_camera_from_engine(self):
        cam = body(read("rpg_render.cc"), "int CameraX(const Engine& e)")
        self.assertIn("e.camera_x()", cam)
        self.assertNotIn("facing()", cam)

    def test_hash_skipped_while_animating(self):
        tick = body(read("rpg_page.cc"), "void RpgPage::Tick()")
        self.assertIn("if (!rpg::profile::NeedHash(idle_redraw(), still_ticks_))", tick)
        self.assertIn("profile_.Add(rpg::profile::kLane", tick)
        self.assertIn("RpgArtDiag(rpg_page_)", read("cyberdeck_display.cc"))

    def test_guardrails_kept(self):
        c = read("rpg_controls.h")
        for rect in ("kDpadHit{0, 52, 124, 98}", "kJumpHit{412, 60, 76, 90}", "kEvadeHit{488, 60, 76, 90}",
                     "kAttackHit{564, 60, 76, 90}", "kSlotX0 = 226, kSlotStep = 46, kSlotHitY = 100, kSlotHitH = 50"):
            self.assertIn(rect, c)
        self.assertIn("static_assert(detail::LayoutValid()", c)
        r = read("rpg_render.h")
        self.assertIn("static constexpr int kMax = 16;", r)
        self.assertIn("constexpr int kHoldMaxMs = 300;", r)
        self.assertIn("constexpr int kSwingDeg[kSwingFrames] = {-45, 0, 45, 90};", r)
        self.assertRegex(read("rpg_engine.h") + read("rpg_data.h"), r"kGroundY\s*=\s*112")


class Pr72SlicerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            import PIL  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        import rpg_v2_format
        import slice_rpg_sheets
        cls.fmt, cls.sl = rpg_v2_format, slice_rpg_sheets

    def test_hero_strip(self):
        from PIL import Image, ImageDraw
        sl, fmt = self.sl, self.fmt
        # 8 frames of 300 x 300 on a dark background; the subject moves and
        # frame 6 reaches forward, like the strike frame.
        sheet = Image.new("RGB", (2400, 300), (30, 34, 46))
        d = ImageDraw.Draw(sheet)
        for i in range(8):
            x = i * 300 + 110 + (i % 3) * 4
            d.rectangle((x, 60, x + 70, 270), fill=(170, 120, 80))
            if i == 6:
                d.rectangle((x + 70, 120, x + 150, 140), fill=(170, 120, 80))
        strip = sl.slice_strip(sheet, 8, 26)
        self.assertEqual(strip.size, (384, 48))
        w, h, _, op = fmt.decode_sprite(sl.encode_rpgs(strip))
        self.assertEqual((w, h), (384, 48))
        for f in range(8):
            rows = [y for y in range(48) if any(op[y * 384 + f * 48 + x] for x in range(48))]
            cols = [x for x in range(48) if any(op[y * 384 + f * 48 + x] for y in range(48))]
            self.assertEqual(max(rows), 47, f"frame {f}: feet on the bottom row")
            self.assertLessEqual(max(cols) - min(cols) + 1, 40)
        heights = {max(y for y in range(48) if any(op[y * 384 + f * 48 + x] for x in range(48)))
                   - min(y for y in range(48) if any(op[y * 384 + f * 48 + x] for x in range(48))) for f in range(8)}
        self.assertEqual(len(heights), 1, "one shared scale: the body never changes size")

    def test_fit_ground(self):
        from PIL import Image
        sl = self.sl
        src = Image.new("RGB", (4096, 1024), (20, 20, 40))
        src.paste((255, 255, 255), (0, 866, 4096, 875))  # walkway band centred on 0.85
        m = sl.fit_ground(src, 870 / 1024)
        self.assertEqual(m.size, (640, 150))
        row = max(range(150), key=lambda y: sum(m.getpixel((x, y))[0] for x in range(0, 640, 8)))
        self.assertLessEqual(abs(row - sl.FEET_Y), 1)
        self.assertEqual(len(sl.encode_map(m)), 192000)

    def test_index_uses_own_safe_maps(self):
        sl = self.sl
        txt = sl.index_txt({"hub_city", "camp_1", "camp_2", "camp_3", "camp_4"})
        for z in ("hub_city", "camp_1", "camp_2", "camp_3", "camp_4"):
            self.assertIn(f"{z}=maps/{z}.bin", txt)
        self.assertIn("camp_5=maps/map_5_1.bin", txt)
        self.assertIn("camp_6=maps/map_6_1.bin", txt)
        self.assertNotIn("hub_city=maps/map_1_1.bin", txt)
        self.assertNotIn("n_033", txt)
        self.assertEqual({z for _, z, _ in sl.SAFE_MAPS}, {"hub_city", "camp_1", "camp_2", "camp_3", "camp_4"})
        self.assertEqual({n for _, n in sl.HERO_STRIPS}, {"h_novice", "h_van_0", "h_str_0", "h_cip_0", "h_gho_0"})

    def test_checker_accepts_strips_and_safe_maps(self):
        from PIL import Image
        sl, fmt = self.sl, self.fmt
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "hero").mkdir()
            (root / "maps").mkdir()
            (root / "hero" / "h_novice.bin").write_bytes(sl.encode_rpgs(Image.new("RGBA", (384, 48), (9, 9, 9, 255))))
            (root / "maps" / "hub_city.bin").write_bytes(sl.encode_map(Image.new("RGB", (640, 150))))
            (root / "index.txt").write_text(sl.index_txt({"hub_city"}), encoding="utf-8")
            notes = []
            ok, problems = fmt.check_tree(root, notes)
            self.assertEqual(problems, [])
            self.assertEqual(ok, 2)  # the hero strip + the hub map (index.txt is not a sprite)


if __name__ == "__main__":
    unittest.main()

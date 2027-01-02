#!/usr/bin/env python3
"""RPG v2 D.2: fixes after the PR #80 board photos (map_1_1, Lv 11), host-tested.

1 Hero see-through: the hero sheets sit on a dark slate background and the
  slicer keyed everything within --tol 26 of it, so dark hair / trousers /
  boots vanished. Those gaps reach the cell edge, so D.1's solid_subject (which
  fills only enclosed holes) could not close them. hero_mask keys with the
  background's own noise + 6 and drops the drop shadow only in the feet band.
  The firmware draw path was fine (hero_alpha showed 0 enclosed holes: the
  missing pixels were exterior ones).
2 SKILL slot "dead": presses reached the engine, but a tap during the
  cooldown was silently ignored and a cast that hit nothing only showed the
  attack's swish. Every tap now answers (cast burst + name, WAIT / NO MP), and
  the slot shows the seconds left.
3 "< HUB" over the ribbon: an LVGL label in the board font is taller / wider
  than the 56 x 15 ribbon body and overflowed onto the tails. The label is
  baked into the ribbon pixels (2x pixel glyphs), inside the body.
4 Drawer spikes: every drawer tap cleared and rebuilt ~50 widgets (431-486
  refresh requests). The drawer is rebuilt only when DrawerSignature changes,
  while hidden (one invalidation), with its layout done in the tick.
"""

import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"
SCRIPTS = ROOT / "scripts"

PURE = ["rpg_engine.cc", "rpg_save.cc", "rpg_art.cc", "rpg_render.cc", "rpg_sprite_bin.cc", "save_format.cc",
        "tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc", "tama_evo_rules.cc",
        "tama_tables.cc", "tama_vs_flow.cc"]

SOURCE = r"""
#include <cassert>
#include <cstdio>
#include <cstring>

#include "hub_ribbon.h"
#include "rpg_drawer_layout.h"
#include "rpg_engine.h"
#include "rpg_save.h"

using namespace rpg;

static SaveData At(int level, const char* map) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(level);
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, map, sizeof(s.map_id) - 1);
    return s;
}

// Presses SKILL once and returns the kSkill event's a (0 = none), the event's
// b in *b, and whether a kMiss came with it.
static int Tap(Engine& e, int* b, bool* miss) {
    Event ev;
    while (e.TakeEvent(ev)) {}
    e.PressButton(Press::kSkill);
    e.Update(20);
    int a = 0;
    *miss = false;
    while (e.TakeEvent(ev)) {
        if (ev.type == EventType::kSkill) {
            a = ev.a;
            *b = ev.b;
        }
        if (ev.type == EventType::kMiss) *miss = true;
    }
    return a;
}

static void TestSkillTap() {
    static_assert(SkillTapOf(0, 10, 4) == SkillTap::kCast, "ready");
    static_assert(SkillTapOf(500, 10, 4) == SkillTap::kRecharging, "cooldown first");
    static_assert(SkillTapOf(0, 3, 4) == SkillTap::kNoMp, "mp");
    static_assert(SkillTapOf(500, 0, 4) == SkillTap::kRecharging, "cooldown wins over MP");

    for (const char* map : {"map_1_1", "hub_city"}) {
        Engine e;
        e.Load(At(11, map));
        const int mp0 = e.mp();
        const SkillInfo sk = e.active_skill();
        assert(sk.mp > 0 && sk.cooldown_ms > 0 && mp0 >= sk.mp);
        int b = 0;
        bool miss = false;
        // Cast: MP spent, cooldown running, a kSkill cast event (never the
        // attack's swish), and the skill's name in the message.
        assert(Tap(e, &b, &miss) == kSkillEvCast);
        assert(!miss);
        assert(e.mp() == mp0 - sk.mp);
        assert(e.skill_cooldown() > 0);
        assert(strstr(e.message(), sk.name) != nullptr);
        // Tap again at once: answered (WAIT), nothing spent, the time left in b.
        const int mp1 = e.mp();
        const uint32_t seq = e.message_seq();
        assert(Tap(e, &b, &miss) == kSkillEvWait);
        assert(b > 0 && b <= static_cast<int>(sk.cooldown_ms));
        assert(e.mp() == mp1 && e.message_seq() != seq);
        assert(strstr(e.message(), "ready in") != nullptr);
        // After the cooldown it casts again.
        for (int t = 0; t < 400 && e.skill_cooldown() > 0; t++) e.Update(20);
        if (e.mp() >= sk.mp) assert(Tap(e, &b, &miss) == kSkillEvCast);
    }
    // Not enough MP: NO MP with the cost, nothing spent.
    Engine e;
    SaveData s = At(11, "map_1_1");
    s.mp = 1;  // 0 means full
    e.Load(s);
    const SkillInfo sk = e.active_skill();
    if (e.mp() < sk.mp) {
        int b = 0;
        bool miss = false;
        assert(Tap(e, &b, &miss) == kSkillEvNoMp);
        assert(b == sk.mp && e.skill_cooldown() == 0);
        assert(strstr(e.message(), "MP") != nullptr);
    }
}

static void TestRibbon() {
    using namespace hub;
    static_assert(RibbonTextInsideBody(kRibbonHubText) && RibbonTextInsideBody(kRibbonBackText), "fits");
    const RibbonCell body_cells[] = {kCellBody, kCellLight, kCellShade};
    for (const char* t : {kRibbonHubText, kRibbonBackText}) {
        int lit = 0;
        for (int y = 0; y < kRibbonH; y++) {
            for (int x = 0; x < kRibbonW; x++) {
                const bool text = RibbonTextAt(t, x, y);
                const bool shadow = !text && RibbonTextAt(t, x - 1, y - 1);
                if (!text && !shadow) continue;
                lit += text;
                // Text and its shadow only on the red body: never a tail, the
                // notch, the fold or the outline.
                bool on_body = false;
                for (RibbonCell c : body_cells) on_body |= RibbonCellAt(x, y) == c;
                assert(on_body);
            }
        }
        assert(lit >= 20);
    }
    // The three baked copies share the ribbon; only the label differs.
    int diff_hub = 0, diff_alert = 0;
    for (int i = 0; i < kRibbonW * kRibbonH; i++) {
        diff_hub += kRibbonHubPx[i] != kRibbonPx[i];
        diff_alert += kRibbonBackAlertPx[i] != kRibbonBackPx[i];
        const int x = i % kRibbonW, y = i / kRibbonW;
        if (!RibbonTextAt(kRibbonBackText, x, y)) assert(kRibbonBackAlertPx[i] == kRibbonBackPx[i]);
    }
    assert(diff_hub > 0 && diff_alert > 0);
    assert(kRibbonBackPx[0] == Rgb565(kBarColor));
}

static void TestDrawerSig() {
    SaveData s = At(11, "map_1_1");
    const int live[] = {100, 100, 20, 20, 11};
    drawer::DrawerView v;
    const auto sig = [&](const drawer::DrawerView& view, const SaveData& sd) {
        return drawer::DrawerSignature(view, live, 5, reinterpret_cast<const uint8_t*>(&sd), sizeof(sd));
    };
    const uint32_t a = sig(v, s);
    assert(a != 0 && a == sig(v, s));  // same inputs: no rebuild
    drawer::DrawerView v2 = v;
    v2.sel = 3;
    assert(sig(v2, s) != a);  // a selection rebuilds
    v2 = v;
    v2.tab = 4;
    assert(sig(v2, s) != a);
    SaveData s2 = s;
    s2.ap = static_cast<uint16_t>(s2.ap + 1);
    assert(sig(v, s2) != a);  // a stat / bag / quest change rebuilds
    const int live2[] = {99, 100, 20, 20, 11};
    assert(drawer::DrawerSignature(v, live2, 5, reinterpret_cast<const uint8_t*>(&s), sizeof(s)) != a);
}

int main() {
    TestSkillTap();
    TestRibbon();
    TestDrawerSig();
    puts("pr_d2 ok");
    return 0;
}
"""


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


def body_of(text, signature):
    start = text.index(signature)
    brace = text.index("{", start)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[brace:i + 1]
    raise AssertionError("unbalanced " + signature)


class PrD2NativeTest(unittest.TestCase):
    def test_native(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            exe = Path(tmp) / "t"
            src.write_text(SOURCE)
            r = subprocess.run(
                compiler + ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            out = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertIn("pr_d2 ok", out.stdout)


class PrD2WiringTest(unittest.TestCase):
    def test_skill_feedback_wired(self):
        render = read("rpg_render.cc")
        on_event = body_of(render, "void FxList::OnEvent(const Event& ev, const Engine& e)")
        self.assertIn("case EventType::kSkill:", on_event)
        self.assertIn("kSkillEvCast", on_event)
        self.assertIn('"NO MP"', on_event)
        self.assertIn('"WAIT"', on_event)
        hud = body_of(render, "void ComposeHud(")
        self.assertIn('"%d.%dS"', hud)  # seconds left on the slot while recharging
        page = read("rpg_page.cc")
        self.assertIn("case EventType::kSkill: sfx_(", page)
        # The slot still maps to the engine's SKILL press on press-down.
        self.assertIn("case Control::kSkill: presses_ |= PressBit(Press::kSkill); break;", read("rpg_controls.h"))

    def test_ribbon_label_baked(self):
        disp = read("cyberdeck_display.cc")
        back = body_of(disp, "void CyberdeckDisplay::BuildHubBackButton()")
        self.assertIn("hub::kRibbonBackPx.data()", back)
        self.assertIn("hub::kRibbonBackAlertPx.data()", back)
        rib = body_of(disp, "lv_obj_t* CyberdeckDisplay::MakeRibbon(lv_obj_t* parent, const lv_image_dsc_t* dsc)")
        self.assertNotIn("MakeLabel", rib)  # no LVGL label over the ribbon any more
        self.assertNotIn("OVERFLOW_VISIBLE", rib)
        alert = body_of(disp, "void CyberdeckDisplay::UpdateHubAlertLocked(bool alert)")
        self.assertIn("lv_image_set_src(hub_back_sign_, alert ? &ribbon_alert_dsc_ : &ribbon_back_dsc_);", alert)
        self.assertNotIn("hub_back_label_", disp + read("cyberdeck_display.h"))
        # The back hitbox and depth are unchanged (hub_layout.h).
        self.assertIn("lv_obj_set_size(hub_back_, hub::kBackHitW, hub::kBarH);", back)

    def test_drawer_rebuild_batched(self):
        page = read("rpg_page.cc")
        rebuild = body_of(page, "void RpgPage::RebuildDrawer()")
        hide = rebuild.index("lv_obj_add_flag(drawer_, LV_OBJ_FLAG_HIDDEN);")
        clean = rebuild.index("lv_obj_clean(drawer_);")
        show = rebuild.index("lv_obj_remove_flag(drawer_, LV_OBJ_FLAG_HIDDEN);")
        layout = rebuild.index("lv_obj_update_layout(drawer_);")
        canvas = rebuild.index("ComposeDrawerCanvas();")
        self.assertTrue(hide < clean < show < layout < canvas)
        tick = body_of(page, "void RpgPage::Tick()")
        self.assertIn("const uint32_t sig = DrawerSigNow();", tick)
        self.assertIn("if (sig != drawer_sig_)", tick)
        set_drawer = body_of(page, "void RpgPage::SetDrawer(bool open, Tab tab)")
        self.assertIn("drawer_sig_ = 0;", set_drawer)
        self.assertIn("(build %d ms, %d skipped)", read("cyberdeck_display.cc"))

    def test_guardrails(self):
        controls = read("rpg_controls.h")
        for rect in ("kDpadHit{0, 52, 124, 98}", "kJumpHit{412, 60, 76, 90}", "kEvadeHit{488, 60, 76, 90}",
                     "kAttackHit{564, 60, 76, 90}", "kSlotX0 = 226, kSlotStep = 46, kSlotHitY = 100, kSlotHitH = 50"):
            self.assertIn(rect, controls)
        self.assertRegex(read("config.h"), r"#define LCD_SLEEP_ON_LOCK\s+0\b")
        self.assertIn("kSaveVersion = 3", read("rpg_save.h"))


class PrD2SlicerTest(unittest.TestCase):
    def setUp(self):
        try:
            from PIL import Image, ImageDraw  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        sys.path.insert(0, str(SCRIPTS))
        try:
            import slice_rpg_sheets as sl
        finally:
            sys.path.pop(0)
        self.sl = sl

    def sheet(self):
        """Two frames on a dark slate sheet: a tan torso, dark hair and dark
        trousers 16 levels from the background (both reach the outline, and
        the trousers' leg gap opens to the bottom), and a drop shadow (a
        darker shade of the background) under the feet."""
        from PIL import Image, ImageDraw
        bg, dark, tan, shadow = (34, 41, 49), (50, 44, 40), (170, 130, 95), (20, 24, 29)
        fw, fh, frames = 288, 300, 2
        im = Image.new("RGB", (fw * frames, fh), bg)
        d = ImageDraw.Draw(im)
        for f in range(frames):
            x0 = f * fw
            d.ellipse((x0 + 60, 270, x0 + 228, 296), fill=shadow)          # shadow under the feet
            d.rectangle((x0 + 110, 20, x0 + 178, 70), fill=dark)           # hair
            d.rectangle((x0 + 100, 70, x0 + 188, 170), fill=tan)           # torso
            d.rectangle((x0 + 104, 170, x0 + 136, 284), fill=dark)         # left leg
            d.rectangle((x0 + 152, 170, x0 + 184, 284), fill=dark)         # right leg (gap between)
        return im, bg

    def test_tight_tolerance(self):
        im, bg = self.sheet()
        cell = im.crop((0, 0, im.width // 2, im.height))
        self.assertLessEqual(self.sl.border_noise(cell, bg), 2)
        tol = self.sl.hero_tol(cell, bg, 26)
        self.assertLess(tol, 16)   # below the hair / trousers distance
        self.assertGreaterEqual(tol, 6)

    def test_hero_mask_keeps_dark_parts(self):
        im, bg = self.sheet()
        cell = im.crop((0, 0, im.width // 2, im.height))
        m = self.sl.hero_mask(cell, bg, 26)
        self.assertEqual(m.getpixel((144, 40)), 255)   # hair
        self.assertEqual(m.getpixel((120, 230)), 255)  # trousers
        self.assertEqual(m.getpixel((144, 230)), 0)    # the leg gap stays open
        self.assertEqual(m.getpixel((80, 285)), 0)     # the drop shadow is background
        old = self.sl.foreground_mask(cell, bg, 26)    # the D.1 key lost them
        self.assertEqual(old.getpixel((144, 40)), 0)

    def test_strip_keeps_dark_parts(self):
        im, _ = self.sheet()
        strip = self.sl.slice_strip(im, 2, 26)
        a = strip.getchannel("A")
        frame = self.sl.HERO_FRAME
        for f in range(2):
            fr = a.crop((f * frame, 0, (f + 1) * frame, frame))
            box = fr.getbbox()
            self.assertIsNotNone(box)
            opaque = sum(1 for v in fr.tobytes() if v)
            # hair + torso + legs: well over half the figure's box
            self.assertGreater(opaque, (box[2] - box[0]) * (box[3] - box[1]) // 2)
            # the top rows (hair) and the bottom rows (boots) are drawn
            self.assertGreater(sum(1 for x in range(frame) if fr.getpixel((x, box[1]))), 3)
            self.assertGreater(sum(1 for x in range(frame) if fr.getpixel((x, box[3] - 1))), 3)

    def test_other_assets_unchanged(self):
        text = (SCRIPTS / "slice_rpg_sheets.py").read_text(encoding="utf-8")
        cell = body_of_py(text, "def slice_cell(")
        self.assertIn("hero_mask(cell, bg, tol)", cell)
        self.assertIn("foreground_mask(cell, bg, tol)", cell)  # mobs / NPCs / items keep the old key
        self.assertIn("hero_mask(c, border_color(c), tol)", body_of_py(text, "def slice_strip("))


def body_of_py(text, head):
    start = text.index(head)
    nxt = text.find("\ndef ", start + 1)
    return text[start:nxt if nxt > 0 else len(text)]


if __name__ == "__main__":
    unittest.main()

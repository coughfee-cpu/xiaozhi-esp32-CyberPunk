#!/usr/bin/env python3
"""PR D.1: RPG v2 drawer / HUD fixes after the PR #78 board test, host-tested.

A1 hero washed out: the slicer keyed every pixel matching the sheet's border
   colour, including enclosed areas inside the body (a navy coat on a navy
   sheet) -> slice_rpg_sheets.solid_subject fills every enclosed hole.
   `UI diag: RPG hero` adds the mask state (opaque px, enclosed holes).
A2 ON SKILL looked dead: the innate skill is the SKILL fallback, so its bind
   button was dim and re-binding it said nothing. Every refusal is now named,
   EQUIPPED unbinds (back to the innate skill), and the SKILL tab is a 2 x 2
   page of 40 px cells (nothing clipped).
A3/A4 the UI kit's 24 pieces are drawn (pf_* stay for a later PR), the GEAR
   tab is a 4 x 3 grid of kit slots with the real items/w_*.bin sprites.
B5 render spikes: the drawer is a canvas (chrome drawn once per rebuild into
   the view image); `UI render spike` counts FULL-mode refresh requests.
B6 SaveMirror storm: drawer taps are debounced 2.5 s (rpg::DrawerSaveGate).
B7 `RPG hold:` held 4294967294 ms: controls::Since clamps a start ahead of now.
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

#include "frame_policy.h"
#include "rpg_controls.h"
#include "rpg_drawer_layout.h"
#include "rpg_engine.h"
#include "rpg_progress.h"
#include "rpg_render.h"
#include "rpg_save.h"
#include "rpg_sprite_cache.h"
#include "rpg_ui_kit.h"

using namespace rpg;
namespace pg = rpg::progress;

static SaveData At(int level, PlayerClass c, int tier) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(level);
    s.player_class = static_cast<uint8_t>(c);
    s.job_tier = static_cast<uint8_t>(tier);
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, "hub_city", sizeof(s.map_id) - 1);
    return s;
}

static void TestBind() {
    SaveData s = At(35, PlayerClass::kVanguard, 2);
    s.sp = 10;
    Engine e;
    e.Load(s);
    const int innate = e.active_skill_node();
    assert(innate >= 0);
    // The innate skill: EQUIPPED, can't unbind, tapping it says so (never silent).
    assert(pg::BindStateOf(e.progress(), e.cls(), e.tier(), innate) == pg::BindState::kEquipped);
    assert(!pg::CanUnbind(e.progress(), e.cls(), e.tier(), innate));
    const uint32_t seq0 = e.message_seq();
    assert(!e.EquipSkill(innate));
    assert(e.message_seq() != seq0);
    // Another active node: LEARN FIRST (named), then SET ON SKILL binds at once.
    int other = -1, passive = -1;
    for (int n = 0; n < pg::kNodes; n++) {
        const pg::SkillNode* node = pg::NodeOf(PlayerClass::kVanguard, n);
        if (node == nullptr || node->tier > 2) continue;
        if (node->kind == pg::NodeKind::kActive && n != innate && !node->innate && e.SkillRank(n) == 0 && other < 0)
            other = n;
        if (node->kind != pg::NodeKind::kActive && passive < 0) passive = n;
    }
    assert(other >= 0 && passive >= 0);
    assert(pg::BindStateOf(e.progress(), e.cls(), e.tier(), other) == pg::BindState::kLearnFirst);
    const uint32_t seq1 = e.message_seq();
    assert(!e.EquipSkill(other) && e.message_seq() != seq1);
    const pg::SkillNode* on = pg::NodeOf(PlayerClass::kVanguard, other);
    if (on->prereq >= 0 && e.SkillRank(on->prereq) < 1) assert(e.LearnSkill(on->prereq));
    assert(e.LearnSkill(other));
    assert(pg::BindStateOf(e.progress(), e.cls(), e.tier(), other) == pg::BindState::kSet);
    assert(strcmp(pg::BindLabel(pg::BindState::kSet, false), "SET ON SKILL") == 0);
    e.ClearSaveWanted();
    assert(e.EquipSkill(other));
    assert(e.active_skill_node() == other && e.save_urgent() && !e.save_immediate());
    assert(pg::BindStateOf(e.progress(), e.cls(), e.tier(), other) == pg::BindState::kEquipped);
    assert(pg::CanUnbind(e.progress(), e.cls(), e.tier(), other));
    assert(strcmp(pg::BindLabel(pg::BindState::kEquipped, true), "EQUIPPED (tap: unset)") == 0);
    // Tap again: back to the innate skill.
    assert(e.EquipSkill(other) && e.active_skill_node() == innate);
    // Passive: named, never bound.
    assert(pg::BindStateOf(e.progress(), e.cls(), e.tier(), passive) == pg::BindState::kNotActive);
    assert(!pg::BindLit(pg::BindState::kNotActive) && !pg::BindLit(pg::BindState::kLearnFirst));
    // RESET SKILLS refunds and restores the innate binding.
    assert(e.EquipSkill(other));
    assert(e.ResetSkills() >= 1 && e.active_skill_node() == innate && e.save().sp == 10);
}

static void TestLayout() {
    namespace d = rpg::drawer;
    static_assert(d::detail::LayoutValid(), "drawer layout");
    assert(d::GearPages(0) == 1 && d::GearPages(12) == 1 && d::GearPages(13) == 2 && d::GearPages(40) == 4);
    assert(d::ClampPage(9, 2) == 1 && d::ClampPage(-1, 2) == 0 && d::NextPage(1, 2) == 0 && d::NextPage(0, 1) == 0);
    assert(d::SkillPages(2) == 1 && d::SkillPages(8) == 2);
    for (int i = 0; i < d::kSkillPerPage; i++) {
        const controls::Rect c = d::SkillCell(i);
        assert(c.y + c.h <= d::kListY + d::kListH && c.h >= 40);  // two lines + the kit frame: no clipped row
    }
    for (int i = 0; i < d::kGearPerPage; i++) {
        const controls::Rect s = d::GearSlot(i);
        assert(s.w == 36 && s.h == 36 && s.y + s.h <= 150);
    }
    // Bag order: rarity descending, empty slots skipped.
    SaveData s = NewSave();
    for (auto& it : s.inv) it.key = kNoItem;
    s.inv[3].key = static_cast<uint16_t>(v2::ItemKey(v2::ItemId{v2::ItemClass::kVanguard, 5}));    // common
    s.inv[7].key = static_cast<uint16_t>(v2::ItemKey(v2::ItemId{v2::ItemClass::kVanguard, 98}));   // mythic
    s.inv[9].key = static_cast<uint16_t>(v2::ItemKey(v2::ItemId{v2::ItemClass::kConsumable, 60})); // epic
    int order[kInvSlots];
    assert(d::SortBag(s, order) == 3 && order[0] == 7 && order[1] == 9 && order[2] == 3);
}

static void TestKitAndDraw() {
    static_assert(uikit::kWiredCount == 24, "24 kit pieces in use");
    for (int i = 0; i < uikit::kCount; i++) {
        const bool pf = strncmp(uikit::kEntries[i].file, "ui/pf_", 6) == 0;
        assert(uikit::kEntries[i].wired == !pf);
    }
    // Box scale: a 24 x 24 icon into 18 x 18, key kept where most of a cell is key.
    static uint16_t src[24 * 24], dst[18 * 18];
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 24; x++) src[y * 24 + x] = (x >= 6 && x < 18 && y >= 6 && y < 18) ? 0x07E0 : art::kKey;
    render::Img in;
    in.px = src;
    in.w = in.h = in.stride = 24;
    const render::Img out = render::ScaleBox(in, dst, 18, 18);
    assert(out.ok() && out.w == 18 && dst[0] == art::kKey && dst[9 * 18 + 9] == 0x07E0);
    int dw = 0, dh = 0;
    render::FitSize(24, 24, 26, 18, &dw, &dh);
    assert(dw == 18 && dh == 18);
    render::FitSize(92, 20, 92, 10, &dw, &dh);
    assert(dw == 46 && dh == 10);
    // Bar fill: exact ratio between the caps.
    assert(render::BarFillColumn(92, 0, 100) == render::BarFillX0(92));
    assert(render::BarFillColumn(92, 100, 100) == render::BarFillX1(92));
    const int half = render::BarFillColumn(92, 50, 100);
    assert(half == render::BarFillX0(92) + (render::BarFillX1(92) - render::BarFillX0(92)) / 2);
    // Red <-> blue swap (MP potion from the HP one), key untouched.
    uint16_t px[2] = {0xF800, art::kKey};
    render::SwapRedBlue(px, 2);
    assert(px[0] == 0x001F && px[1] == art::kKey);
    // Drawer chrome draws without the kit (fallbacks) and stays in the frame.
    static uint16_t frame[640 * 150];
    render::DrawSteel(frame, render::Img{}, 4, 118, 100, 30, render::Chrome::kSelected, 0xFFFF);
    render::DrawGridFrame(frame, render::Img{}, 4, 34, 154, 116);
    render::DrawSlot(frame, render::Img{}, 6, 36, render::Chrome::kEquipped, 0xF800);
    render::DrawBanner(frame, render::Img{}, 200, 20, 200);
    assert(frame[118 * 640 + 4] != 0);
}

static void TestHold() {
    // A press stamped after the tick's own `now` used to read 4294967294 ms.
    assert(controls::Since(1000, 1002) == 0);
    assert(controls::Since(1002, 1000) == 2);
    assert(controls::Since(5, 0xFFFFFFFEu) == 7);  // across the tick wrap
    controls::Mapper m;
    const controls::Rect k = controls::DpadKey(controls::Dir::kLeft);
    m.Down(k.cx(), k.cy(), 2002);
    assert(m.HeldFor(2000) == 0 && m.HeldFor(2502) == 500);
}

static void TestDrawerSave() {
    DrawerSaveGate g;
    // Closed drawer: nothing is held.
    assert(!g.Hold(true, false, 100));
    g.SetOpen(true);
    g.Action(1000);
    assert(g.Hold(true, false, 1500));                  // a tap 0.5 s ago: wait
    assert(!g.Hold(true, true, 1500));                  // immediate (zone / advance / KO / turn-in): never
    assert(!g.Hold(true, false, 1000 + kDrawerIdleMs)); // 2.5 s idle: write
    g.Action(4000);
    assert(g.Hold(true, false, 4100));
    g.SetOpen(false);                                   // closing flushes at once
    assert(g.flush && !g.Hold(true, false, 4100));
    g.Wrote();
    assert(!g.flush);
    // Engine: drawer actions are urgent but not immediate; advancement / zone are immediate.
    SaveData s = At(12, PlayerClass::kNovice, 0);
    s.ap = 3;
    Engine e;
    e.Load(s);
    e.ClearSaveWanted();
    assert(e.AddStat(Stat::kStr) && e.save_urgent() && !e.save_immediate());
    e.ClearSaveWanted();
    assert(!e.save_immediate());
}

static void TestDirty() {
    framepolicy::DirtyUnion u;
    assert(u.count == 0 && !u.full);
    u.AddFullScreen(640, 172);
    assert(u.count == 1 && u.full && u.w() == 640 && u.h() == 172);
    u.Clear();
    assert(!u.full && u.w() == 0);
}

static void TestAlpha() {
    // FrameAlpha: enclosed key pixels count, the gap between the legs doesn't.
    static uint16_t f[8 * 8];
    for (auto& p : f) p = art::kKey;
    for (int y = 1; y < 7; y++)
        for (int x = 1; x < 7; x++) f[y * 8 + x] = 0x1111;
    f[3 * 8 + 3] = art::kKey;  // a hole inside the body
    const cache::AlphaStats a = cache::FrameAlpha(f, 8, 0, 8, 8, art::kKey);
    assert(a.holes == 1 && a.opaque == 35);
}

int main() {
    TestBind();
    TestLayout();
    TestKitAndDraw();
    TestHold();
    TestDrawerSave();
    TestDirty();
    TestAlpha();
    puts("pr_d1 ok");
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


class PrD1NativeTest(unittest.TestCase):
    def test_native(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            exe = Path(tmp) / "t"
            src.write_text(SOURCE)
            r = subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            out = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertIn("pr_d1 ok", out.stdout)


class PrD1WiringTest(unittest.TestCase):
    def test_drawer_canvas(self):
        page = read("rpg_page.cc")
        rebuild = body_of(page, "void RpgPage::RebuildDrawer()")
        self.assertIn("ComposeDrawerCanvas();", rebuild)
        canvas = body_of(page, "void RpgPage::ComposeDrawerCanvas()")
        for part in ("cache.Hold()", "win_px_", "render::DrawSteel", "render::DrawSlot", "render::DrawGridFrame",
                     "render::DrawBanner", "drawer_pending_ = true", "UI diag: RPG items"):
            self.assertIn(part, canvas)
        # No SD reads in the LVGL callbacks (rule 16): sprites only through RpgCache.
        for banned in ("fopen", "fread", "nvs_"):
            self.assertNotIn(banned, page)
        # Rows: no radius, no fill.
        row = body_of(page, "lv_obj_t* RpgPage::DrawerRow(")
        self.assertNotIn("set_style_radius", row)
        self.assertNotIn("bg_opa(row, LV_OPA_COVER", row)
        tick = body_of(page, "void RpgPage::Tick()")
        self.assertIn("if (drawer_open_) return;  // the drawer covers the view", tick)
        self.assertIn("BuildHudKit();", tick)

    def test_gear_uses_sd_items(self):
        page = read("rpg_page.cc")
        gear = body_of(page, "void RpgPage::BuildGear()")
        for part in ("drawer::SortBag", "drawer::GearSlot", "CKind::kItem,", "CKind::kItemBig", "kActGearPage"):
            self.assertIn(part, gear)
        self.assertNotIn("IconFor(", page)

    def test_skill_bind_labels(self):
        page = read("rpg_page.cc")
        skill = body_of(page, "void RpgPage::BuildSkill()")
        for part in ("progress::BindLabel", "progress::CanUnbind", "drawer::SkillCell", "kActSkillPage",
                     "RESET SKILLS"):
            self.assertIn(part, skill)
        self.assertNotIn('"ON SKILL"', skill)
        engine = read("rpg_engine.cc")
        eq = body_of(engine, "bool Engine::EquipSkill(int node)")
        self.assertIn("BindStateOf", eq)
        self.assertIn("is passive", eq)
        self.assertIn("Learn %s first", eq)

    def test_save_debounce_wiring(self):
        game = read("rpg_game.cc")
        self.assertIn("drawer_gate_.Hold(engine_.save_urgent(), engine_.save_immediate(), now_ms)", game)
        page = read("rpg_page.cc")
        self.assertIn("RpgGame::GetInstance().NoteDrawerAction();", body_of(page, "void RpgPage::OnDrawer("))
        self.assertIn("SetDrawerOpen(open)", body_of(page, "void RpgPage::SetDrawer("))
        engine = read("rpg_engine.cc")
        for fn in ("void Engine::Defeat()", "void Engine::EnterZone(", "bool Engine::Advance(", "bool Engine::TurnInQuest("):
            self.assertIn("save_immediate_ = true", body_of(engine, fn), fn)
        # FlushNow (power-off / shutdown) never waits for the debounce.
        flush = body_of(game, "void RpgGame::FlushNow()")
        self.assertNotIn("drawer_gate_", flush)

    def test_render_spike_full_mode(self):
        display = read("cyberdeck_display.cc")
        self.assertIn("LV_EVENT_REFR_REQUEST", display)
        self.assertIn("AddFullScreen", body_of(display, "void CyberdeckDisplay::OnInvalidateArea("))
        self.assertIn("drawer %s", body_of(display, "void CyberdeckDisplay::LogRenderSpike("))

    def test_hud_kit(self):
        render = read("rpg_render.cc")
        hud = body_of(render, "void ComposeHud(uint16_t* frame, const HudState& h, const LaneAssets& a)")
        for part in ("DrawKitBar", "a.hud_slot[i]", "a.hud_act[0]", "a.wallet_coin", "h.banner"):
            self.assertIn(part, hud)
        cache = read("rpg_cache.cc")
        self.assertIn("(of %d in use)", cache)

    def test_hero_diag_alpha(self):
        page = read("rpg_page.cc")
        self.assertIn("cache::FrameAlpha", body_of(page, "void RpgPage::LogHero("))

    def test_guardrails(self):
        controls = read("rpg_controls.h")
        for rect in ("kDpadHit{0, 52, 124, 98}", "kJumpHit{412, 60, 76, 90}", "kEvadeHit{488, 60, 76, 90}",
                     "kAttackHit{564, 60, 76, 90}", "kSlotX0 = 226, kSlotStep = 46, kSlotHitY = 100, kSlotHitH = 50"):
            self.assertIn(rect, controls)
        cfg = read("config.h")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0\b")
        self.assertIn("kSaveVersion = 3", read("rpg_save.h"))


class PrD1SlicerTest(unittest.TestCase):
    def test_solid_subject(self):
        try:
            from PIL import Image  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        sys.path.insert(0, str(SCRIPTS))
        try:
            import slice_rpg_sheets as sl
        finally:
            sys.path.pop(0)
        from PIL import Image
        # A ring with an enclosed hole: the hole becomes opaque, the outside stays keyed.
        m = Image.new("L", (20, 20), 0)
        for y in range(4, 16):
            for x in range(4, 16):
                if not (8 <= x < 12 and 8 <= y < 12):
                    m.putpixel((x, y), 255)
        out = sl.solid_subject(m)
        self.assertEqual(out.getpixel((10, 10)), 255)
        self.assertEqual(out.getpixel((1, 1)), 0)

    def test_strip_has_no_holes_after_reduce(self):
        # A body with a thin gap open to the outside at full size (3 px channel):
        # the 6x reduce closes the channel; the final alpha must still be solid.
        try:
            from PIL import Image, ImageDraw
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        sys.path.insert(0, str(SCRIPTS))
        try:
            import slice_rpg_sheets as sl
        finally:
            sys.path.pop(0)
        frames, fw, fh = 2, 288, 300
        sheet = Image.new("RGB", (fw * frames, fh), (20, 24, 60))
        d = ImageDraw.Draw(sheet)
        for f in range(frames):
            x0 = f * fw
            d.rectangle((x0 + 60, 20, x0 + 228, 290), fill=(200, 160, 120))
            d.rectangle((x0 + 100, 80, x0 + 180, 200), fill=(20, 24, 60))   # sheet-coloured pocket
            d.rectangle((x0 + 139, 20, x0 + 141, 80), fill=(20, 24, 60))    # 3 px channel to the top
        strip = sl.slice_strip(sheet, frames, 26)
        a = strip.getchannel("A")
        for f in range(frames):
            fr = a.crop((f * sl.HERO_FRAME, 0, (f + 1) * sl.HERO_FRAME, sl.HERO_FRAME))
            filled = sl.solid_subject(fr)
            self.assertEqual(list(fr.getdata()), list(filled.getdata()), "frame %d has enclosed holes" % f)

    def test_hero_strips_use_solid(self):
        text = (SCRIPTS / "slice_rpg_sheets.py").read_text(encoding="utf-8")
        self.assertIn("def solid_subject(", text)
        self.assertIn("solid_subject(keep_main_subject(", text)


if __name__ == "__main__":
    unittest.main()

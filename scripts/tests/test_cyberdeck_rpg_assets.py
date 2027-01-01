#!/usr/bin/env python3
"""RPG v2 SD asset audit fixes (PR C follow-up), host-tested:

- hero strips play their own attack / hurt frames (index::HeroFrameFor), a
  one-frame hero leans / steps with the swing (render::HeroNudgeFor);
- the hero body flips exactly like the weapon overlay (right-facing art by
  default, index.txt / facing.txt override);
- below Lv 10 the hero is always h_novice.bin;
- mobs / NPCs are also found under numbered names (m_NNN / n_NNN) and under
  index.txt renames; maps load raw or RPGS-framed;
- every failure has a readable reason (size cap, header, byte count).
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
sys.path.insert(0, str(ROOT / "scripts"))

PURE = ["rpg_engine.cc", "rpg_save.cc", "rpg_art.cc", "rpg_render.cc", "rpg_sprite_bin.cc", "save_format.cc",
        "tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc", "tama_evo_rules.cc",
        "tama_tables.cc", "tama_vs_flow.cc"]

SOURCE = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include "rpg_engine.h"
#include "rpg_index.h"
#include "rpg_render.h"
#include "rpg_sprite_bin.h"
#include "sprite_facing.h"

using namespace rpg;
using index::HeroAct;
using index::HeroFrameFor;

static std::string g_dir;

static void TestHeroFrames() {
    // 8-frame strip: 0 idle, 1-4 walk, 5 wind-up, 6 strike, 7 hurt.
    assert(HeroFrameFor(8, HeroAct::kIdle, 0) == 0);
    for (int s = 0; s < 8; s++) assert(HeroFrameFor(8, HeroAct::kWalk, s) == 1 + s % 4);
    assert(HeroFrameFor(8, HeroAct::kAttackWindup, 0) == 5 && HeroFrameFor(8, HeroAct::kAttackStrike, 0) == 6);
    assert(HeroFrameFor(8, HeroAct::kHurt, 0) == 7);
    // 7 frames: no hurt frame -> the wind-up frame; 6 frames: one attack frame.
    assert(HeroFrameFor(7, HeroAct::kHurt, 0) == 5 && HeroFrameFor(7, HeroAct::kAttackStrike, 0) == 6);
    assert(HeroFrameFor(6, HeroAct::kAttackWindup, 0) == 5 && HeroFrameFor(6, HeroAct::kAttackStrike, 0) == 5);
    // Idle + walk only (2..5 frames): attacks use walk frame 1, never a missing index.
    for (int f = 2; f <= 5; f++) {
        assert(HeroFrameFor(f, HeroAct::kAttackStrike, 0) == 1 && HeroFrameFor(f, HeroAct::kHurt, 0) == 0);
        for (int s = 0; s < 9; s++) {
            const int w = HeroFrameFor(f, HeroAct::kWalk, s);
            assert(w >= 1 && w < f);
        }
    }
    // One frame: always 0.
    for (int a = 0; a <= 4; a++) assert(HeroFrameFor(1, static_cast<HeroAct>(a), 3) == 0);
    puts("frames ok");
}

static HeroRenderDesc DescOf(int level, int tier, PlayerClass cls, int attack_ms, bool hurt, Facing f) {
    PlayerState p;
    p.level = static_cast<uint8_t>(level);
    p.tier = static_cast<uint8_t>(tier);
    p.cls = cls;
    p.attack_ms = attack_ms;
    p.hurt = hurt;
    p.facing = f;
    p.weapon = static_cast<uint16_t>((static_cast<int>(v2::ItemClass::kVanguard) << 8) | 5);
    return GetHeroRenderDesc(p);
}

static void TestHeroDescActs() {
    HeroRenderDesc d = DescOf(5, 0, PlayerClass::kNovice, kAttackAnimMs, false, Facing::kRight);
    assert(d.attacking && d.hero_act == HeroAct::kAttackWindup);
    d = DescOf(5, 0, PlayerClass::kNovice, kAttackAnimMs / 4, false, Facing::kRight);
    assert(d.hero_act == HeroAct::kAttackStrike);
    d = DescOf(5, 0, PlayerClass::kNovice, kAttackAnimMs, true, Facing::kRight);
    assert(d.hero_act == HeroAct::kHurt);  // the flinch wins over the swing
    d = DescOf(5, 0, PlayerClass::kNovice, 0, false, Facing::kRight);
    assert(d.hero_act == HeroAct::kIdle);
    // The engine feeds the flinch: a fresh hit sets PlayerState::hurt.
    Engine e;
    e.Seed(7);
    assert(!e.player_state().hurt);
    puts("acts ok");
}

static void TestNoviceRule() {
    for (int lv = 1; lv < 10; lv++) {
        for (int tier = 0; tier <= 3; tier++) {
            const HeroRenderDesc d = DescOf(lv, tier, PlayerClass::kGhost, 0, false, Facing::kRight);
            assert(d.novice_look && strcmp(d.hero_sprite_path, "/sdcard/rpg_assets/hero/h_novice.bin") == 0);
        }
    }
    HeroRenderDesc d = DescOf(10, 0, PlayerClass::kNovice, 0, false, Facing::kRight);
    assert(d.novice_look);  // Lv 10 but not advanced yet: still the Novice
    d = DescOf(10, 1, PlayerClass::kGhost, 0, false, Facing::kRight);
    assert(!d.novice_look && strcmp(d.hero_sprite_path, "/sdcard/rpg_assets/hero/h_gho_1.bin") == 0);
    d = DescOf(64, 3, PlayerClass::kStriker, 0, false, Facing::kRight);
    assert(strcmp(d.hero_sprite_path, "/sdcard/rpg_assets/hero/h_str_3.bin") == 0);
    char path[64];
    assert(!index::HeroCandidate(PlayerClass::kNovice, 0, 3, 1, path, sizeof(path)));  // no class fallback
    puts("novice ok");
}

static void TestFacing() {
    using index::AssetKind;
    using index::FacingTag;
    // Defaults: hero / mobs / npcs and (PR #72) item icons face right; item
    // art points up-right, so the swing frames never flip it backwards.
    assert(!index::FacesLeft(FacingTag::kUnset, FacingTag::kUnset, AssetKind::kHero));
    assert(!index::FacesLeft(FacingTag::kUnset, FacingTag::kUnset, AssetKind::kMob));
    assert(!index::FacesLeft(FacingTag::kUnset, FacingTag::kUnset, AssetKind::kNpc));
    assert(!index::FacesLeft(FacingTag::kUnset, FacingTag::kUnset, AssetKind::kItem));
    assert(index::FacesLeft(FacingTag::kLeft, FacingTag::kUnset, AssetKind::kItem));
    // facing.txt beats the default, an index.txt flag beats facing.txt.
    assert(index::FacesLeft(FacingTag::kUnset, FacingTag::kLeft, AssetKind::kHero));
    assert(!index::FacesLeft(FacingTag::kRight, FacingTag::kLeft, AssetKind::kHero));
    assert(index::ParseFacingWord("\xEF\xBB\xBF  LEFT\r\n") == FacingTag::kLeft);
    assert(index::ParseFacingWord("right") == FacingTag::kRight);
    assert(index::ParseFacingWord("leftish") == FacingTag::kUnset);
    // Body and weapon flip together: right-facing hero art mirrors exactly when
    // the weapon overlay mirrors (both point right natively).
    for (int f = 0; f < 2; f++) {
        const Facing face = f ? Facing::kLeft : Facing::kRight;
        const HeroRenderDesc d = DescOf(20, 1, PlayerClass::kVanguard, 0, false, face);
        const render::WeaponPlacement wp = render::PlaceWeapon(d, 100, 112);
        const bool body = tama::MirrorFor(d.facing_left,
                                          index::FacesLeft(FacingTag::kUnset, FacingTag::kUnset, AssetKind::kHero));
        assert(body == wp.mirror && body == (face == Facing::kLeft));
        // Left-facing art (facing.txt left) flips the other way, still toward the facing.
        const bool body_l = tama::MirrorFor(d.facing_left, true);
        assert(body_l == (face == Facing::kRight));
    }
    // A one-frame hero moves with its swing; a strip with attack frames doesn't.
    HeroRenderDesc w = DescOf(20, 1, PlayerClass::kVanguard, kAttackAnimMs, false, Facing::kRight);
    HeroRenderDesc s = DescOf(20, 1, PlayerClass::kVanguard, kAttackAnimMs / 4, false, Facing::kLeft);
    assert(render::HeroNudgeFor(1, w).dx < 0 && render::HeroNudgeFor(1, s).dx < 0);  // back right, in left
    assert(render::HeroNudgeFor(1, s).dx == -3 && render::HeroNudgeFor(1, s).dy == -1);
    assert(render::HeroNudgeFor(8, s).dx == 0 && render::HeroNudgeFor(8, s).dy == 0);
    HeroRenderDesc idle = DescOf(20, 1, PlayerClass::kVanguard, 0, false, Facing::kRight);
    assert(render::HeroNudgeFor(1, idle).dx == 0);
    puts("facing ok");
}

static void TestNames() {
    char out[48];
    assert(index::NumberedName("mobs/mob_1_1.bin", out, sizeof(out)) && strcmp(out, "mobs/m_001.bin") == 0);
    assert(index::NumberedName("mobs/mob_6_3.bin", out, sizeof(out)) && strcmp(out, "mobs/m_018.bin") == 0);
    assert(!index::NumberedName("mobs/mob_7_1.bin", out, sizeof(out)));
    assert(index::NumberedName("npcs/npc_merchant.bin", out, sizeof(out)));
    assert(strncmp(out, "npcs/n_0", 8) == 0);
    assert(!index::NumberedName("hero/h_novice.bin", out, sizeof(out)));

    static index::Alias store[8];
    index::AliasTable t(store, 8);
    const char text[] =
        "\xEF\xBB\xBF# renames\r\n"
        "mob_1_1=mobs/m_004.bin left\r\n"
        "mobs/mob_1_2.bin = /sdcard/rpg_assets/mobs/m_077.bin\n"
        "\n"
        "map_1_1=maps/zone_1.bin\n"
        "wpn_00=weapons/wpn_00.bin left\n"   // Phase 4 line: accepted, never asked for
        "broken line\n"
        "npc_merchant=../secret.bin\n"
        "mob_2_1=mobs/m_010.bin sideways\n"
        "mob_1_1=mobs/m_005.bin\n";          // later line wins
    const index::AliasReport rep = t.Parse(text, sizeof(text) - 1);
    assert(rep.entries == 5 && rep.bad == 3 && rep.first_bad_line == 7 && !rep.truncated);
    assert(strcmp(t.Find("mob_1_1")->rel, "mobs/m_005.bin") == 0);
    assert(strcmp(t.Find("mob_1_2")->rel, "mobs/m_077.bin") == 0);
    assert(t.Find("npc_merchant") == nullptr);

    index::FacingTag tag;
    assert(index::FileCandidate("mobs/mob_1_2.bin", &t, 0, out, sizeof(out), &tag) &&
           strcmp(out, "mobs/m_077.bin") == 0);
    assert(index::FileCandidate("mobs/mob_1_2.bin", &t, 1, out, sizeof(out)) && strcmp(out, "mobs/mob_1_2.bin") == 0);
    assert(index::FileCandidate("mobs/mob_1_2.bin", &t, 2, out, sizeof(out)) && strcmp(out, "mobs/m_002.bin") == 0);
    assert(!index::FileCandidate("mobs/mob_1_2.bin", &t, 3, out, sizeof(out)));
    // No table: canonical, then numbered.
    assert(index::FileCandidate("mobs/mob_3_2.bin", nullptr, 0, out, sizeof(out)) && strcmp(out, "mobs/mob_3_2.bin") == 0);
    assert(index::FileCandidate("mobs/mob_3_2.bin", nullptr, 1, out, sizeof(out)) && strcmp(out, "mobs/m_008.bin") == 0);
    assert(index::FileCandidate("maps/map_1_1.bin", &t, 0, out, sizeof(out)) && strcmp(out, "maps/zone_1.bin") == 0);
    // A flag on the rename travels with it.
    static index::Alias s2[2];
    index::AliasTable t2(s2, 2);
    const char one[] = "mob_4_1=mobs/m_050.bin right\nmob_4_2=mobs/m_051.bin\nmob_4_3=mobs/m_052.bin\n";
    const index::AliasReport r2 = t2.Parse(one, sizeof(one) - 1);
    assert(r2.entries == 2 && r2.truncated);
    assert(index::FileCandidate("mobs/mob_4_1.bin", &t2, 0, out, sizeof(out), &tag) &&
           tag == index::FacingTag::kRight);
    puts("names ok");
}

static void WriteFile(const char* name, const std::string& data) {
    FILE* f = fopen((g_dir + "/" + name).c_str(), "wb");
    assert(f);
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
}

static void TestMapsAndLogs() {
    // Raw 640 x 150 RGB565.
    std::string raw(v2::kMapBytes, '\0');
    raw[0] = 0x34; raw[1] = 0x12;
    WriteFile("raw.bin", raw);
    // RPGS framed 640 x 150 (header + pixels + mask).
    std::string framed = std::string("RPGS\x01\x00", 6) + std::string("\x80\x02\x96\x00", 4);
    std::string px(v2::kMapBytes, '\0');
    px[0] = 0x78; px[1] = 0x56;
    framed += px + std::string((640 * 150 + 7) / 8, '\xFF');
    assert(framed.size() == v2::kFramedMapBytes);
    WriteFile("framed.bin", framed);
    WriteFile("short.bin", std::string(1000, '\0'));
    uint16_t row[640];
    v2::MapReader r;
    assert(r.Open((g_dir + "/raw.bin").c_str()) == v2::BinError::kOk && !r.framed());
    assert(r.ReadRow(0, row, 640) == v2::BinError::kOk && row[0] == 0x1234);
    r.Close();
    assert(r.Open((g_dir + "/framed.bin").c_str()) == v2::BinError::kOk && r.framed());
    assert(r.ReadRow(0, row, 640) == v2::BinError::kOk && row[0] == 0x5678);
    r.Close();
    assert(r.Open((g_dir + "/short.bin").c_str()) == v2::BinError::kTruncated && r.file_bytes() == 1000);
    assert(r.Open((g_dir + "/none.bin").c_str()) == v2::BinError::kMissingFile);

    char why[128];
    // A Phase 4 TMA1 sheet is named for what it is.
    WriteFile("old.bin", std::string("TMA1\x20\x00\x20\x00", 8) + std::string(2048, '\0'));
    v2::DescribeBinFile((g_dir + "/old.bin").c_str(), why, sizeof(why));
    assert(strstr(why, "magic \"TMA1\"") && strstr(why, "2056 bytes"));
    // RPGS with the wrong length.
    WriteFile("cut.bin", std::string("RPGS\x01\x00\x30\x00\x30\x00", 10) + std::string(100, '\0'));
    v2::DescribeBinFile((g_dir + "/cut.bin").c_str(), why, sizeof(why));
    assert(strstr(why, "RPGS 48x48") && strstr(why, "110 bytes") && strstr(why, "expected 4906"));
    v2::DescribeBinFile((g_dir + "/none.bin").c_str(), why, sizeof(why));
    assert(strcmp(why, "missing") == 0);
    // Size cap text: actual vs max.
    index::DescribeCap("/sdcard/rpg_assets/mobs/m_001.bin", 384, 96, why, sizeof(why));
    assert(strstr(why, "384x96 = 4 frames of 96x96") && strstr(why, "mobs max 3 frame(s) of 64x64"));
    index::DescribeCap("/sdcard/rpg_assets/hero/h_novice.bin", 64, 64, why, sizeof(why));
    assert(strstr(why, "64x64 (1 frame)") && strstr(why, "hero max 8 frame(s) of 48x48"));
    // Caps: a 48 x 48 single hero frame or an 8-frame strip fit; 64 px doesn't.
    assert(index::SpriteCapOk("/sdcard/rpg_assets/hero/h_novice.bin", 48, 48));
    assert(index::SpriteCapOk("/sdcard/rpg_assets/hero/h_novice.bin", 32, 48));
    assert(!index::SpriteCapOk("/sdcard/rpg_assets/hero/h_novice.bin", 64, 64));
    assert(index::SpriteCapOk("/sdcard/rpg_assets/mobs/m_001.bin", 192, 64));
    assert(index::SpriteCapOk("/sdcard/rpg_assets/npcs/n_001.bin", 32, 48));
    assert(!index::SpriteCapOk("/sdcard/rpg_assets/npcs/n_001.bin", 48, 48));
    puts("maps ok");
}

int main(int argc, char** argv) {
    assert(argc > 1);
    g_dir = argv[1];
    TestHeroFrames();
    TestHeroDescActs();
    TestNoviceRule();
    TestFacing();
    TestNames();
    TestMapsAndLogs();
    puts("rpg assets ok");
    return 0;
}
"""


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


class RpgAssetNativeTest(unittest.TestCase):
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
            out = subprocess.run([str(exe), tmp], check=False, capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout[-1500:] + out.stderr[-1500:])
            self.assertIn("rpg assets ok", out.stdout)


class RpgAssetWiringTest(unittest.TestCase):
    def test_render_uses_hero_frames_and_matching_flip(self):
        render = read("rpg_render.cc")
        self.assertIn("index::HeroFrameFor(strip_frames, desc.hero_act, desc.walk_step)", render)
        self.assertIn("tama::MirrorFor(desc.facing_left, img.faces_left)", render)
        self.assertNotIn("desc.walk_frame % frames", render)

    def test_cache_logs_every_failure(self):
        cache = read("rpg_cache.cc")
        for text in ("UI diag: RPG asset missing:", "UI diag: RPG asset too big:", "UI diag: RPG asset bad:",
                     "UI diag: RPG map missing:", "UI diag: RPG map bad:", "UI diag: RPG map %s: loaded",
                     "UI diag: RPG index.txt"):
            self.assertIn(text, cache)
        self.assertIn("out->faces_left = s->faces_left;", cache)
        self.assertIn("HeroCandidate(cls, sv.job_tier, sv.level, n", cache)
        # index.txt is read on the loader task, never in an LVGL callback.
        self.assertIn("LoadIndex();", cache.split("void RpgCache::LoaderTask()")[1])
        self.assertNotIn("index.txt", read("rpg_page.cc"))
        self.assertIn("RpgArtDiag(rpg_page_)", read("cyberdeck_display.cc"))

    def test_page_passes_level(self):
        self.assertIn("index::HeroCandidate(eng.cls(), eng.tier(), eng.level(), n", read("rpg_page.cc"))


class TestSlicer(unittest.TestCase):
    """scripts/slice_rpg_sheets.py writes what the firmware reads."""

    @classmethod
    def setUpClass(cls):
        try:
            import PIL  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        sys.path.insert(0, str(ROOT / "scripts"))
        import rpg_v2_format
        import slice_rpg_sheets
        cls.fmt, cls.sl = rpg_v2_format, slice_rpg_sheets

    def test_sprite_round_trip_and_caps(self):
        from PIL import Image
        sl, fmt = self.sl, self.fmt
        im = Image.new("RGBA", (5, 3), (0, 0, 0, 0))
        im.putpixel((2, 1), (255, 128, 0, 255))
        w, h, px, op = fmt.decode_sprite(sl.encode_rpgs(im))
        self.assertEqual((w, h), (5, 3))
        self.assertEqual(sum(op), 1)
        self.assertEqual(px[7], fmt.rgb565(255, 128, 0))
        # Export sizes stay inside the firmware's per-folder caps (rpg_index.h).
        self.assertLessEqual(max(sl.HERO_SIZE), 48)
        self.assertLessEqual(max(sl.BOSS_SIZE), 64)
        self.assertLessEqual(max(sl.MOB_SIZE), 64)
        self.assertLessEqual(sl.NPC_SIZE[0], 32)
        self.assertLessEqual(sl.NPC_SIZE[1], 48)
        self.assertEqual(sl.ITEM_SIZE, (24, 24))

    def test_map_and_crisp_fit(self):
        from PIL import Image
        sl = self.sl
        strip = Image.new("RGB", (2600, 330), (30, 60, 90))
        m = sl.fit_map(strip)
        self.assertEqual(m.size, (640, 150))
        self.assertEqual(len(sl.encode_map(m)), 192000)
        # A figure on a flat background: no halo pixels, feet on the last row,
        # at most the palette's colours.
        cell = Image.new("RGB", (400, 600), (26, 28, 44))
        cell.paste((200, 60, 60), (150, 100, 250, 560))
        cell.paste((240, 220, 90), (170, 140, 230, 200))
        cell.paste((200, 60, 60), (3, 300, 9, 306))   # a speck near the edge
        spr = sl.slice_cell(cell, sl.HERO_SIZE, 26, 40, "bottom")
        self.assertEqual(spr.size, sl.HERO_SIZE)
        alpha = spr.getchannel("A")
        self.assertEqual(alpha.getbbox()[3], sl.HERO_SIZE[1])
        self.assertEqual(set(alpha.tobytes()) - {0, 255}, set())
        raw = spr.tobytes()
        opaque = [raw[i:i + 3] for i in range(0, len(raw), 4) if raw[i + 3]]
        self.assertTrue(all(abs(c[0] - 26) > 40 or abs(c[2] - 44) > 40 for c in opaque))
        self.assertLessEqual(alpha.getbbox()[2] - alpha.getbbox()[0], 30)  # speck dropped

    def test_checker_knows_numbered_and_index_names(self):
        fmt = self.fmt
        with tempfile.TemporaryDirectory() as d:
            for sub in ("mobs", "npcs", "maps"):
                os.makedirs(os.path.join(d, sub))
            spr = fmt.encode_sprite(2, 2, [1, 2, 3, 4], [True] * 4)
            for n in ("mobs/m_001.bin", "mobs/m_050.bin", "npcs/n_003.bin", "npcs/n_040.bin"):
                with open(os.path.join(d, n), "wb") as f:
                    f.write(spr)
            with open(os.path.join(d, "maps/map_1_1.bin"), "wb") as f:
                f.write(b"\0" * fmt.MAP_BYTES)
            with open(os.path.join(d, "index.txt"), "w") as f:
                f.write("mob_1_1=mobs/m_050.bin left\n")
            notes = []
            ok, problems = fmt.check_tree(d, notes)
        self.assertEqual((ok, problems), (5, []))
        self.assertEqual(notes, ["npcs/n_040.bin: unused (no index.txt line points at it)"])

    def test_index_uses_live_names(self):
        sl = self.sl
        text = sl.index_txt()
        data = read("rpg_data.h")
        for key in sl.NPC_SLOTS:
            self.assertIn('"' + key[4:] + '"', data, key)
        self.assertEqual(len(sl.MOB_SLOTS), 18)
        self.assertNotIn("n_033", text)   # the tankard innkeeper: no alcohol
        for zone in ("hub_city", "camp_1", "camp_6"):
            self.assertIn(zone + "=maps/", text)


if __name__ == "__main__":
    unittest.main()

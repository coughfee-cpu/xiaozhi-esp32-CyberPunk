"""PR #42 host tests: house furniture (FURN) replaces the pet-head accessories
(art, glow pixels, safe placement, SHOP / HOME / EXPLORE rules, legacy wearable
/ accessory ids mapped in a binary-compatible save v8 for NVS and the microSD
frame) and the LOVE / RELATIONS fixes (mate guards, furniture kept, egg picker
right after mating, no truncated rows)."""

import os
import re
import shlex
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

PURE = ["tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc",
        "tama_evo_rules.cc", "tama_tables.cc", "tama_vs_flow.cc", "tama_voice.cc", "save_format.cc"]

PR42_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <set>
    #include <vector>
    #include "save_format.h"
    #include "tama_art.h"
    #include "tama_engine.h"
    #include "tama_outing.h"
    #include "tama_season.h"
    #include "tama_shop.h"
    #include "tama_voice.h"
    #include "ui_icons.h"

    using namespace tama;
    using shop::Category;

    static void Settle(Engine& e) {
        Result ev;
        while (e.TakeEvent(ev)) {}
    }

    static Engine Reload(const PetState& s) {
        Engine out;
        assert(out.Load(&s, sizeof(s)));
        return out;
    }

    static Engine PetAt(Stage stage) {
        Engine e;
        e.ChooseEgg(0);
        e.SetDaycare(true);
        while (e.stage() != stage) e.TickMinute();
        e.SetDaycare(false);
        Settle(e);
        PetState s = e.state();
        s.credits = 5000;
        s.sleep = 0;
        s.lights_off = 0;
        s.sick = 0;
        s.poop = 0;
        s.hunger = 4;
        s.happy = 4;
        return Reload(s);
    }

    struct Rect {
        int x0, y0, x1, y1;  // inclusive
    };
    static bool Overlap(Rect a, Rect b) { return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1; }

    static void CatalogueTests() {
        static_assert(kFurniture == 12 && kSeasonalFurniture == 6, "6 seasonal + 6 everyday pieces");
        static_assert(kFurniture <= 16, "acc_owned is a uint16_t bit set");
        std::set<std::string> names;
        for (int k = 0; k < kFurniture; k++) {
            assert(IsFurniturePiece(k) && FurnPrice(k) > 0 && names.insert(FurnName(k)).second);
            assert((kFurnTable[k].festival != 0) == (k < kSeasonalFurniture));
            assert(FurnFromStored(FurnToStored(k)) == k && FurnToStored(k) >= kWearables);
        }
        assert(!IsFurniturePiece(-1) && !IsFurniturePiece(kFurniture) && FurnFromStored(-1) == -1);
        // Every festival has exactly one piece, guaranteed in its window.
        for (int f = 1; f <= season::kFestivals; f++) {
            const int piece = FestivalFurniture(f);
            assert(piece >= 0 && kFurnTable[piece].festival == f);
        }
        assert(std::strcmp(FurnName(FestivalFurniture(1)), "Mini Fireplace") == 0);  // Christmas
        const char* everyday[] = {"Mini Arcade", "Potted Plant", "Beanbag Cushion", "Retro TV", "Floor Lamp", "Bookshelf"};
        for (const char* n : everyday) assert(names.count(n));
        // Legacy wearables 0..29 all map onto everyday pieces.
        for (int w = 0; w < kWearables; w++) {
            const int p = LegacyWearFurniture(w);
            assert(p >= kSeasonalFurniture && p < kFurniture);
        }
    }

    static void ArtTests() {
        static uint16_t f[art::kFurnW * art::kFurnH], g[art::kFurnW * art::kFurnH];
        bool glows[kFurniture] = {};
        for (int k = 0; k < kFurniture; k++) {
            art::DrawFurniture(f, g, k);
            int solid = 0, lit = 0, bottom = 0;
            for (int i = 0; i < art::kFurnW * art::kFurnH; i++) {
                solid += f[i] != art::kKey;
                lit += g[i] != art::kKey;
                if (i / art::kFurnW == art::kFurnH - 1) bottom += f[i] != art::kKey;
            }
            assert(solid > 80 && art::FurnitureGlowOk(f, g));
            assert(bottom > 0);  // stands on the floor line
            glows[k] = lit > 0;
        }
        // Lamps, flames and screens glow; the plant / beanbag / bookshelf don't.
        for (FurnKind k : {FurnKind::kFireplace, FurnKind::kLanternStand, FurnKind::kPelitaStand,
                           FurnKind::kPumpkinLamp, FurnKind::kDiyaRack, FurnKind::kArcade, FurnKind::kRetroTv,
                           FurnKind::kFloorLamp}) {
            assert(glows[static_cast<int>(k)]);
        }
        for (FurnKind k : {FurnKind::kPlant, FurnKind::kBeanbag, FurnKind::kBookshelf}) {
            assert(!glows[static_cast<int>(k)]);
        }
        art::DrawFurniture(f, g, -1);
        for (uint16_t v : f) assert(v == art::kKey);
        // Placement: on the floor, inside the habitat, clear of the bed (24..104),
        // the festival tree (kTreeX 250 +- 30), the map pin / light button column
        // (x >= kHabW - 44) and the wallet / log line on top (y < 30).
        const Rect furn{art::kFurnX, art::kFurnY, art::kFurnX + art::kFurnScale * art::kFurnW - 1,
                        art::kFurnY + art::kFurnScale * art::kFurnH - 1};
        assert(furn.y1 == art::kFloorY && furn.x0 >= 0 && furn.x1 < art::kHabitatW);
        assert(!Overlap(furn, Rect{24, 0, 104, art::kHabitatH - 1}));
        assert(!Overlap(furn, Rect{220, 0, 280, art::kHabitatH - 1}));
        assert(!Overlap(furn, Rect{art::kHabitatW - 44, 0, art::kHabitatW - 1, art::kHabitatH - 1}));
        assert(furn.y0 >= 30);
        // Night: tinted furniture pixels differ from their glow (so RelightFurniture has work to do).
        art::DrawFurniture(f, g, static_cast<int>(FurnKind::kFloorLamp));
        for (int i = 0; i < art::kFurnW * art::kFurnH; i++) {
            if (g[i] == art::kKey) continue;
            uint16_t dim = f[i];
            art::NightTint(&dim, 1);
            assert(dim != g[i]);
        }
        // The FURN tab icon is new art, not the old crown.
        int ink = 0;
        for (int y = 0; y < ui_icons::kGrid; y++)
            for (int x = 0; x < ui_icons::kGrid; x++) ink += ui_icons::Ink(ui_icons::kShopFurn, x, y);
        assert(ink > 20);
    }

    static void ShopHomeTests() {
        for (int k = 0; k < kFurniture; k++) {
            const shop::ItemIcon ic = shop::ItemIconOf(Category::kFurn, k);
            assert(ic.kind == shop::IconKind::kFurn && ic.index == k);
        }
        assert(shop::ItemCount(Category::kFurn) == kFurniture);
        assert(std::strcmp(shop::CategoryName(Category::kFurn), "FURN") == 0);
        assert(std::strcmp(shop::ActionVerb(Category::kFurn, true), "BUY") == 0);
        assert(std::strcmp(shop::ActionVerb(Category::kFurn, false), "PLACE") == 0);
        // Each festival's piece is featured on every day of its window; never outside.
        shop::Owned none;
        int seen[season::kFestivals + 1] = {};
        for (int m = 1; m <= 12; m++) {
            for (int d = 1; d <= 28; d++) {
                const int32_t date = 20260000 + m * 100 + d;
                const season::Festival fest = season::FestivalOn(date);
                const shop::Shelf sh = shop::ShelfFor(Category::kFurn, shop::SeedDay(date, 0), fest, none);
                assert(sh.count >= 1 && sh.count <= shop::kShelfSize);
                const int f = static_cast<int>(fest);
                if (f != 0) {
                    assert(sh.featured == FestivalFurniture(f) && sh.item[0] == sh.featured);
                    seen[f]++;
                } else {
                    assert(sh.featured == -1);
                }
                for (int i = 0; i < sh.count; i++) {
                    const int fe = kFurnTable[sh.item[i]].festival;
                    assert(fe == 0 || fe == f);
                }
            }
        }
        for (int f = 1; f <= season::kFestivals; f++) assert(seen[f] > 0);
        // Owned pieces leave the shelf; all owned: an empty (all-owned) shelf.
        shop::Owned some;
        some.furn = 0x0FC0;  // all 6 everyday
        const shop::Shelf xs = shop::ShelfFor(Category::kFurn, shop::SeedDay(20261225, 0), season::Festival::kChristmas, some);
        assert(xs.count == 1 && xs.item[0] == 0);
        some.furn = 0x0FFF;
        assert(shop::ShelfFor(Category::kFurn, shop::SeedDay(20261225, 0), season::Festival::kChristmas, some).count == 0);
        // HOME > FURN: NONE + owned pieces only.
        int ids[32];
        shop::Owned o;
        assert(shop::HomeItems(shop::HomeTab::kFurn, o, ids, 32) == 1 && ids[0] == shop::kHomeNone);
        o.furn = (1u << 0) | (1u << 9);
        assert(shop::HomeItems(shop::HomeTab::kFurn, o, ids, 32) == 3 && ids[1] == 0 && ids[2] == 9);

        // Engine: buy (on today's shelf) places it; PLACE swaps; REMOVE clears; one piece at a time.
        Engine e = PetAt(Stage::kBaby2);
        const uint32_t cr = e.state().credits;
        assert(e.OnShelf(Category::kFurn, 0, 20261225) && !e.OnShelf(Category::kFurn, 0, 20260610));
        assert(e.BuyFurniture(0).ok && e.placed_furniture() == 0 && e.state().credits == cr - FurnPrice(0));
        const uint32_t cr1 = e.state().credits;
        assert(e.BuyFurniture(0).ok && e.placed_furniture() == -1 && e.state().credits == cr1);  // owned: toggles, free
        assert(e.BuyFurniture(0).ok && e.placed_furniture() == 0 && e.state().credits == cr1);
        assert(e.BuyFurniture(9).ok && e.placed_furniture() == 9);
        assert(e.PlaceFurniture(0).ok && e.placed_furniture() == 0);
        assert(e.PlaceFurniture(-1).ok && e.placed_furniture() == -1);
        assert(!e.PlaceFurniture(5).ok && e.placed_furniture() == -1);  // not owned
        assert(e.owned().furn == ((1u << 0) | (1u << 9)) && e.state().wear_owned == 0);
        PetState poor = e.state();
        poor.credits = 1;
        Engine p = Reload(poor);
        assert(!p.BuyFurniture(7).ok && !p.owns_furniture(7));
    }

    static void ExploreTests() {
        // A claim adds at most one furniture bit, never a wearable, never touches the placed piece.
        int drops = 0;
        for (int i = 0; i < 1500; i++) {
            Engine e = PetAt(Stage::kAdult);
            PetState s = e.state();
            s.rng = 0x1234u + static_cast<uint32_t>(i) * 2654435761u;
            s.pending_foe = 0;
            s.acc_owned = 1u << 8;
            s.wear_equipped = static_cast<int8_t>(FurnToStored(8));
            e = Reload(s);
            e.SetToday(20260701);  // no festival
            assert(e.Explore(i % kDestinations).ok);
            for (int k = 0; k < outing::kOutingMinutes; k++) e.TickMinute();
            assert(e.ClaimOuting().ok);
            const uint16_t added = static_cast<uint16_t>(e.state().acc_owned & ~s.acc_owned);
            assert((added & (added - 1)) == 0 && (e.state().acc_owned >> kFurniture) == 0);
            if (added) {
                drops++;
                int bit = 0;
                while (!((added >> bit) & 1u)) bit++;
                assert(kFurnTable[bit].festival == 0);
            }
            assert(e.state().wear_owned == 0 && e.placed_furniture() == 8);
        }
        assert(drops > 0);
    }

    static Engine Lover() {
        Engine e = PetAt(Stage::kAdult);
        PetState s = e.state();
        s.hearts[2] = kMaxHearts;
        s.hearts[5] = 3;
        s.npc_met = 0x0024;
        s.acc_owned = 1u << 6;
        s.wear_equipped = static_cast<int8_t>(FurnToStored(6));
        return Reload(s);
    }

    static void MateTests() {
        Engine e = Lover();
        const uint8_t gen = e.state().gen;
        // Sick / injured: refused, nothing changes.
        PetState s = e.state();
        s.sick = 1;
        Engine sick = Reload(s);
        Result r = sick.Mate(2);
        assert(!r.ok && std::strstr(r.msg, "unwell") && sick.state().hearts[2] == kMaxHearts && !sick.state().choosing_egg);
        // Asleep.
        s = e.state();
        s.sleep = 1;
        Engine zz = Reload(s);
        r = zz.Mate(2);
        assert(!r.ok && std::strstr(r.msg, "asleep"));
        // Out exploring, then back with an unclaimed find.
        Engine out = Lover();
        assert(out.Explore(0).ok && out.outing() == outing::State::kAway);
        r = out.Mate(2);
        assert(!r.ok && std::strstr(r.msg, "exploring"));
        for (int k = 0; k < outing::kOutingMinutes; k++) out.TickMinute();
        assert(out.outing() == outing::State::kBack);
        r = out.Mate(2);
        assert(!r.ok && std::strstr(r.msg, "CLAIM"));
        // Not 5/5 hearts.
        assert(!e.Mate(5).ok);
        // OK: GEN + 1, egg picker, furniture and other hearts kept.
        r = e.Mate(2);
        assert(r.ok && e.state().choosing_egg && e.state().gen == gen + 1);
        assert(e.placed_furniture() == 6 && e.owns_furniture(6));
        assert(e.state().hearts[2] == 0 && e.state().hearts[5] == 3 && e.state().npc_met == 0x0024);
        assert(e.state().has_accent);
        assert(!e.Mate(2).ok);  // choosing an egg
        e.ChooseEgg(3);
        assert(!e.state().choosing_egg && e.placed_furniture() == 6 && e.state().gen == gen + 1);
    }

    static void CheckSame(const PetState& a, const PetState& b) {
        assert(a.version == kSaveVersion && b.version == kSaveVersion);
        assert(a.egg == b.egg && a.local == b.local && a.gen == b.gen && a.credits == b.credits);
        assert(std::memcmp(a.hearts, b.hearts, sizeof(a.hearts)) == 0 && a.npc_met == b.npc_met);
        assert(a.glitch_night == b.glitch_night && a.solar_day == b.solar_day);
        assert(a.accent == b.accent && a.has_accent == b.has_accent);
        assert(a.outing == b.outing && a.outing_dest == b.outing_dest && a.outing_steps == b.outing_steps);
        assert(a.explore_cd == b.explore_cd && a.earn_explore == b.earn_explore);
        assert(a.acc_owned == b.acc_owned && a.wear_equipped == b.wear_equipped && a.wear_owned == b.wear_owned);
        assert(a.bg_owned == b.bg_owned && a.bg_equipped == b.bg_equipped && a.trophy_bits == b.trophy_bits);
    }

    static Engine LoadVia(int path, const PetState& s) {
        Engine m;
        if (path == 0) {
            assert(m.Load(&s, sizeof(s)));
        } else {
            const std::vector<uint8_t> framed = save_format::FrameBlob(&s, sizeof(s));
            const uint8_t* payload = nullptr;
            size_t len = 0;
            assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len) && len == sizeof(s));
            assert(m.Load(payload, static_cast<uint32_t>(len)));
        }
        return m;
    }

    static void SaveTests() {
        static_assert(kSaveVersion == 8, "PR #42 keeps save v8 (binary compatible)");
        // Every v8 field survives NVS and the SD frame, furniture included.
        Engine e = Lover();
        assert(e.Explore(3).ok);
        PetState s = e.state();
        s.hearts[7] = 4;
        s.npc_met = 0x0FFF;
        s.glitch_night = 20261224;
        s.solar_day = 20261223;
        s.accent = 0x123456;
        s.has_accent = 1;
        s.outing_steps = 150;
        s.earn_explore = 25;
        s.acc_owned = 0x0A41;
        s.wear_equipped = static_cast<int8_t>(FurnToStored(11));
        for (int path = 0; path < 2; path++) {
            Engine m = LoadVia(path, s);
            CheckSame(m.state(), s);
            assert(m.placed_furniture() == 11 && m.outing() == outing::State::kAway);
            Engine again = LoadVia(path, m.state());  // idempotent
            assert(std::memcmp(&again.state(), &m.state(), sizeof(PetState)) == 0);
        }
        // A PR #41 save: legacy wearables 5 + 13 owned, 5 worn, PR #37 accessories
        // 0 (Christmas) and 8 owned -> pieces 7 (worn), 10, 0, 8.
        PetState old = s;
        old.wear_owned = (1u << 5) | (1u << 13);
        old.wear_equipped = 5;
        old.acc_owned = (1u << 0) | (1u << 8);
        for (int path = 0; path < 2; path++) {
            Engine m = LoadVia(path, old);
            assert(m.state().wear_owned == 0 && m.placed_furniture() == LegacyWearFurniture(5));
            assert(m.state().acc_owned == ((1u << 0) | (1u << 8) | (1u << LegacyWearFurniture(5)) |
                                           (1u << LegacyWearFurniture(13))));
            assert(m.state().hearts[7] == 4 && m.state().outing_steps == 150);  // the rest untouched
            Engine again = LoadVia(path, m.state());
            assert(std::memcmp(&again.state(), &m.state(), sizeof(PetState)) == 0);
        }
        // A worn PR #37 accessory (Bow, id 38) stays placed as piece 8.
        old.wear_owned = 0;
        old.wear_equipped = static_cast<int8_t>(kWearables + 8);
        assert(LoadVia(0, old).placed_furniture() == 8);
        // Garbage: an unowned or out-of-range placed piece clears.
        old.acc_owned = 0;
        assert(LoadVia(1, old).placed_furniture() == -1);
        old.acc_owned = 0xFFFF;
        old.wear_equipped = static_cast<int8_t>(kWearables + 14);
        Engine g = LoadVia(0, old);
        assert(g.placed_furniture() == -1 && (g.state().acc_owned >> kFurniture) == 0);
    }

    static void VoiceTests() {
        assert(tama_voice::MatchFurniture("Retro TV") == 9 && tama_voice::MatchFurniture("television") == 9);
        assert(tama_voice::MatchFurniture("christmas") == 0 && tama_voice::MatchFurniture("pelita") == 3);
        assert(tama_voice::MatchFurniture("pumpkin") == 4 && tama_voice::MatchFurniture("diya") == 5);
        assert(tama_voice::MatchFurniture("beanbag") == 8 && tama_voice::MatchFurniture("12") == 11);
        assert(tama_voice::MatchFurniture("santa hat") == -1 && tama_voice::MatchFurniture("") == -1);
    }

    int main() {
        CatalogueTests();
        ArtTests();
        ShopHomeTests();
        ExploreTests();
        MateTests();
        SaveTests();
        VoiceTests();
        std::puts("tama pr42 ok");
        return 0;
    }
    """
)


class TamaPr42Test(unittest.TestCase):
    def test_pr42(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(PR42_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama pr42 ok", out.stdout)


def _body(text, start, end):
    i = text.find(start)
    assert i >= 0, start
    j = text.find(end, i + len(start))
    return text[i:j if j >= 0 else len(text)]


class TamaPr42WiringTest(unittest.TestCase):
    """Source checks for the LVGL / ESP side (not host-compiled)."""

    @classmethod
    def setUpClass(cls):
        cls.page = (BOARD / "tama_page.cc").read_text()
        cls.page_h = (BOARD / "tama_page.h").read_text()
        cls.game = (BOARD / "tama_game.cc").read_text()
        cls.engine = (BOARD / "tama_engine.cc").read_text()
        cls.board = (BOARD / "cyberdeck_board.cc").read_text()
        cls.sources = {p.name: p.read_text() for p in BOARD.iterdir() if p.suffix in (".cc", ".h")}

    def test_no_head_overlays_anywhere(self):
        for name, text in self.sources.items():
            for sym in ("DrawAccessory", "DrawWear", "UnderlayHead", "HeadAnchorOf", "kWearAnchor", "kAccTable",
                        "BuyWear", "EquipWear", "owns_wear", "MatchWear", "MatchAccessory", "kShopAcc"):
                self.assertNotIn(sym, text, f"{sym} in {name}")
        self.assertNotIn('"wear"', (BOARD / "tama_cache.cc").read_text())

    def test_render_stack(self):
        render = _body(self.page, "void TamaPage::Render() {", "\nvoid TamaPage::DrawFurnitureLayer")
        fest = render.find("art::FestivalOverlay")
        layer = render.find("DrawFurnitureLayer();")
        poop = render.find("piles")
        self.assertGreater(layer, fest)
        self.assertGreater(poop, layer)  # furniture behind the poop and the pet
        tint = render.find("art::NightTint")
        self.assertGreater(render.find("RelightFurniture();", tint), tint)
        sleeper = _body(self.page, "void TamaPage::RenderSleeper", "\nvoid TamaPage::")
        stint = sleeper.find("art::NightTint")
        self.assertGreater(sleeper.find("RelightFurniture();", stint), stint)
        battle = _body(self.page, "void TamaPage::RenderBattle", "\nvoid TamaPage::")
        self.assertNotIn("Furniture", battle)  # VS overlays never show room furniture

    def test_shop_and_home_furn(self):
        self.assertIn("ui_icons::kShopFurn", self.page)
        self.assertIn('"HOME: FURN (owned)"', self.page)
        self.assertIn("All furniture is yours", self.page)
        go = _body(self.page, "bool TamaPage::ShopGoAction", "// One button for the selected slot")
        self.assertIn("kActPlaceFurn", go)
        self.assertIn("kActBuyFurn", go)
        self.assertIn('"REMOVE"', self.page)

    def test_love_screen(self):
        love = _body(self.page, "void TamaPage::BuildLove() {", "\nvoid TamaPage::BuildCare()")
        self.assertNotIn("...", love)
        self.assertNotIn("LV_LABEL_LONG_DOT", love)
        self.assertIn("LV_LABEL_LONG_CLIP", love)
        self.assertIn("kActLoveSel", love)
        self.assertIn('"MATE %s"', love)
        self.assertIn("LoveHeart(", love)
        self.assertIn("kYellow", love)  # hidden characters
        self.assertIn("FastRow(row)", love)  # drags scroll the list (rule 16)
        sel = re.search(r"if \(action == kActLoveSel\) \{(.*?)\n    \}", self.page, re.S)
        self.assertIsNotNone(sel)
        self.assertIn("panel_dirty_ = true", sel.group(1))
        self.assertNotIn("RebuildPanel", sel.group(1))
        rebuild = _body(self.page, "void TamaPage::RebuildPanel", "\nvoid TamaPage::")
        self.assertIn("st_.choosing_egg && screen_ != Screen::kItem", rebuild)

    def test_status_and_voice(self):
        for key in ('"furniture"', '"furniture_id"', '"accessory"', '"furniture_today"', '"owned_furniture"'):
            self.assertIn(key, self.game)
        self.assertIn("furniture %s (%d)", self.game)
        self.assertIn('cat == "furn"', self.game)
        self.assertIn('cat == "accessory"', self.game)  # old voice category still works
        self.assertIn("furn", self.board)

    def test_mate_guards_in_engine(self):
        mate = _body(self.engine, "Result Engine::Mate(int npc) {", "\nResult Engine::Pet(")
        self.assertIn("s_.sick", mate)
        self.assertIn("outing::State::kAway", mate)
        self.assertIn("outing::State::kBack", mate)
        self.assertNotIn("wear_equipped = -1", mate)

    def test_no_banned_words(self):
        franchise = re.compile(r"digimon|bandai|godzilla|ver\.20|megahit", re.I)
        halal = re.compile(r"pork|bacon|gelatin|alcohol|beer|wine", re.I)  # comments may say "no pork"
        for name in ("tama_data.h", "tama_art.cc", "tama_shop.cc", "tama_engine.cc", "tama_voice.cc",
                     "tama_page.cc", "tama_game.cc"):
            text = (BOARD / name).read_text()
            self.assertIsNone(franchise.search(text), name)
            code = "\n".join(l for l in text.splitlines() if not l.strip().startswith("//"))
            self.assertIsNone(halal.search(code), name)


if __name__ == "__main__":
    unittest.main()

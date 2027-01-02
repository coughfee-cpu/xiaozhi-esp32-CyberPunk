"""Host tests for PR #65: the pixel ribbon top bar, the tuned / unstretched CITY
HUB art, and the four retired TAMA slots (egg1_04, egg1_12, egg2_04, egg2_12).

Slot IDs only: no creature names here (the local SD names.txt is the user's).
"""

import importlib.util
import re
import unittest

from test_cyberdeck_pr59 import PURE
from test_cyberdeck_pr60 import BOARD, board, body, compile_and_run

ROOT = BOARD.parents[3]

RIBBON_TEST = r"""
#include <cassert>
#include <cstdio>
#include "hub_layout.h"
#include "hub_ribbon.h"
using namespace hub;

int main() {
    static_assert(kRibbonW == kBackSignW && kRibbonH == kBackSignH, "the sign keeps its size");
    static_assert(kRibbonPx.size() == static_cast<size_t>(kRibbonW * kRibbonH), "size");
    static_assert(Rgb565(0xFF0000) == 0xF800 && Rgb565(0x00FF00) == 0x07E0 && Rgb565(0x0000FF) == 0x001F,
                  "native RGB565 order");
    const uint16_t bar = Rgb565(kBarColor);
    // Corners above the tails are the bar colour (no alpha needed).
    assert(kRibbonPx[0] == bar && kRibbonPx[kRibbonW - 1] == bar);
    // Mirror-symmetric.
    for (int y = 0; y < kRibbonH; y++)
        for (int x = 0; x < kRibbonW; x++) assert(RibbonCellAt(x, y) == RibbonCellAt(kRibbonW - 1 - x, y));
    // Swallowtail: the tail's middle row is notched, its first row is not.
    const int mid = (kRibbonTailTop + kRibbonH - 1) / 2;
    assert(RibbonFill(0, mid) == kCellBg && RibbonFill(kRibbonNotch - 1, mid) == kCellBg);
    assert(RibbonFill(0, kRibbonTailTop) != kCellBg);
    // Tails hang below the body; a fold pixel where each tucks behind.
    assert(RibbonFill(kRibbonW / 2, kRibbonH - 2) == kCellBg);
    assert(RibbonFill(kRibbonBodyX0, kRibbonH - 2) == kCellFold);
    // A 1 px dark outline around every edge; a lit body in the middle.
    int outline = 0, body = 0;
    for (int y = 0; y < kRibbonH; y++)
        for (int x = 0; x < kRibbonW; x++) {
            outline += RibbonCellAt(x, y) == kCellOutline;
            body += RibbonCellAt(x, y) == kCellBody;
        }
    assert(outline > 100 && body > 400);
    assert(RibbonCellAt(kRibbonW / 2, kRibbonBodyTop) == kCellOutline);
    assert(RibbonCellAt(kRibbonW / 2, kRibbonBodyTop + 1) == kCellLight);
    // The label sits on the body, above the image centre (the tails are lower).
    assert(kRibbonLabelDy < 0 && kRibbonLabelDy >= -2);
    std::puts("ok");
    return 0;
}
"""

RETIRED_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include "tama_engine.h"
#include "tama_evo_rules.h"
#include "tama_tables.h"
using namespace tama;

static bool Retired(int species) {
    return species >= 0 && SlotRetired(species / kLocalSpecies, species % kLocalSpecies);
}

// A fresh egg of line `egg`, ticked until it reaches `st`.
static Engine Grow(int egg, Stage st, int stage_cm) {
    Engine e;
    assert(e.ChooseEgg(egg).ok);
    for (int guard = 0; e.stage() != st; guard++) {
        assert(guard < 200000 && !e.state().choosing_egg);
        // A well-kept pet (no neglect, so it never returns to an egg), with the
        // branch input for the next evolution set from Stage II on.
        PetState s = e.state();
        s.hunger = s.happy = kMaxStat;
        s.poop = 0;
        s.sick = 0;
        if (AtLeast(e.stage(), Stage::kBaby2)) {
            s.stage_cm = static_cast<uint8_t>(stage_cm);
            s.stage_steps = 0;
            s.trainings = 0;
        }
        assert(e.Load(&s, sizeof(s)));
        e.TickMinute();
    }
    return e;
}

int main() {
    // Exactly the four slots, everything else live.
    int retired = 0;
    for (int i = 0; i < kSpeciesTotal; i++) retired += Retired(i) ? 1 : 0;
    assert(retired == kRetiredSlots && kRetiredSlots == 4 && kSpeciesLive == 136);
    assert(SlotRetired(0, 4) && SlotRetired(0, 12) && SlotRetired(1, 4) && SlotRetired(1, 12));
    assert(!SlotRetired(2, 4) && !SlotRetired(6, 12) && !SlotRetired(0, 3) && !SlotRetired(1, 11));
    // Nearest live slot of the same stage.
    assert(LiveLocal(0, 4) == 3 && LiveLocal(1, 4) == 3 && LiveLocal(0, 12) == 11 && LiveLocal(1, 12) == 11);
    assert(StageOf(3) == StageOf(4) && StageOf(11) == StageOf(12));
    assert(LiveLocal(2, 4) == 4 && LiveSpecies(-1) == -1 && LiveSpecies(24) == 23 && LiveSpecies(32) == 31);
    for (int egg = 0; egg < kEggTypes; egg++)
        for (int st = 0; st <= static_cast<int>(Stage::kSuper); st++)
            for (uint32_t p = 0; p < 20; p++)
                assert(!SlotRetired(egg, LiveSlotOfStage(egg, static_cast<Stage>(st), p)));

    // Evolution: the Stage III branch for a careless baby was slot 04.
    for (int egg = 0; egg < 2; egg++) {
        Engine teen = Grow(egg, Stage::kTeen, 9);
        assert(teen.state().local == 3);
    }
    // An SD rule pointing at a retired slot lands on the live neighbour.
    {
        static EvoRules rules;
        const char text[] = "1,3,12,-1,-1,-1,-1,-1,-1,-1,-1,0\n";
        rules.Parse(text, sizeof(text) - 1);
        Engine e = Grow(0, Stage::kTeen, 9);
        e.SetEvoRules(&rules);
        for (int guard = 0; e.stage() == Stage::kTeen; guard++) {
            assert(guard < 200000);
            PetState s = e.state();
            s.hunger = s.happy = kMaxStat;
            s.poop = 0;
            s.sick = 0;
            assert(e.Load(&s, sizeof(s)));
            e.TickMinute();
        }
        assert(e.stage() == Stage::kAdult && e.state().local == 11);
    }
    // Every built-in branch from every live teen lands on a live adult.
    for (int egg = 0; egg < 2; egg++)
        for (int cm : {0, 9})
            for (int t = kTeenFirst; t < kTeenFirst + 3; t++) {
                if (SlotRetired(egg, t)) continue;
                for (uint32_t steps : {0u, kActiveSteps})
                    assert(!SlotRetired(egg, LiveLocal(egg, AdultFor(t, cm, steps))));
            }

    // Random foes, cup / adventure foes and the 2v2 ally never name a retired slot.
    {
        Engine e = Grow(0, Stage::kTeen, 0);
        for (int st = static_cast<int>(Stage::kTeen); st <= static_cast<int>(Stage::kUltimate); st++) {
            for (int i = 0; i < 3000; i++) assert(!Retired(e.WildFoe()));
        }
        PetState s = e.state();
        s.egg = 6;
        s.local = 4;  // egg7_04's ally is egg1's slot 04 -> 03
        assert(e.Load(&s, sizeof(s)) && e.tag_ally() == 3);
        s.local = 12;
        assert(e.Load(&s, sizeof(s)) && e.tag_ally() == 11);
    }
    for (int a = 1; a <= kAreas; a++)
        for (int w = 1; w <= kAreaWaves; w++) {
            const AdventureFoe f = BuiltinAdventureFoe(a, w);
            assert(!SlotRetired(f.egg - 1, f.local));
        }
    for (int c = 1; c <= kCupsAll; c++)
        for (int r = 1; r <= BuiltinCupRounds(c); r++) {
            const CupRound cr = BuiltinCupRound(c, r);
            assert(!SlotRetired(cr.egg1 - 1, cr.local1));
            if (cr.mode == 2) assert(!SlotRetired(cr.egg2 - 1, cr.local2));
        }
    {
        static BattleTables tables;
        const char adv[] = "1,1,1,4,0,50\n1,2,2,12,0,50\n1,3,1,5,1,60\n";
        tables.adventure.Parse(adv, sizeof(adv) - 1);
        Engine e;
        e.SetTables(&tables);
        assert(e.AdventureFoeOf(1, 1).local == 3 && e.AdventureFoeOf(1, 2).local == 11);
        assert(e.AdventureFoeOf(1, 3).local == 5);
    }

    // tama.sav v8: a save on a retired slot migrates (same size, nothing lost).
    static_assert(kSaveVersion == 8, "tama.sav stays v8");
    for (int egg = 0; egg < 2; egg++)
        for (int local : {4, 12}) {
            Engine a = Grow(egg, StageOf(local), 0);
            PetState s = a.state();
            s.local = static_cast<uint8_t>(local);
            s.credits = 1234;
            s.battles_total = 17;
            s.total_cm = 2;
            s.pending_foe = static_cast<int16_t>(1 * kLocalSpecies + 12);
            std::memset(s.guide_seen, 0, sizeof(s.guide_seen));
            std::memset(s.guide_beaten, 0, sizeof(s.guide_beaten));
            s.guide_seen[0] = 1u << 4;             // egg1_04 seen
            s.guide_beaten[32 / 8] = 1u << (32 % 8);  // egg2_12 beaten
            uint8_t blob[sizeof(PetState)];
            std::memcpy(blob, &s, sizeof(s));
            Engine b;
            assert(b.Load(blob, sizeof(blob)));
            const PetState& m = b.state();
            assert(m.egg == egg && m.local == LiveLocal(egg, local) && b.stage() == StageOf(local));
            assert(m.credits == 1234 && m.battles_total == 17 && m.total_cm == 2 && m.version == 8);
            assert(m.pending_foe == 1 * kLocalSpecies + 11);
            assert(((m.guide_seen[0] >> 4) & 1) == 0 && ((m.guide_seen[0] >> 3) & 1) == 1);
            assert(((m.guide_beaten[4] >> 0) & 1) == 0 && ((m.guide_beaten[31 / 8] >> (31 % 8)) & 1) == 1);
            // Loading the migrated state again changes nothing.
            Engine c;
            assert(c.Load(&m, sizeof(m)) && std::memcmp(&c.state(), &m, sizeof(m)) == 0);
        }
    std::puts("pr65 tama ok");
    return 0;
}
"""


def load_hub_art():
    spec = importlib.util.spec_from_file_location("hub_art", ROOT / "tools" / "hub_art.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class RibbonTest(unittest.TestCase):
    def test_ribbon_geometry(self):
        self.assertIn("ok", compile_and_run(RIBBON_TEST))

    def test_top_bar_uses_ribbons(self):
        src = board("cyberdeck_display.cc")
        self.assertNotIn('"CITY HUB"', src)
        bar = body(src, "void CyberdeckDisplay::BuildStatusBar(lv_obj_t* screen)")
        self.assertIn("StylePlain(top_bar_, hub::kBarColor);", bar)
        self.assertIn("CYBERDECK_HUB_UI ? kColorBarSeam : kColorCyan", bar)
        # Indicators keep their order: DND, Wi-Fi, BT, mute, battery, temp, clock, steps.
        order = ["dnd_badge_ =", "network_label_ =", "bt_label_ =", "mute_label_ =", "battery_label_ =",
                 "temp_label_ =", "status_label_ =", "steps_label_ ="]
        pos = [bar.index(k) for k in order]
        self.assertEqual(pos, sorted(pos))
        back = body(src, "void CyberdeckDisplay::BuildHubBackButton()")
        # D.2: the labels are baked into the ribbon pixels (hub_ribbon.h).
        self.assertIn("hub_title_ = MakeRibbon(top_bar_, &ribbon_hub_dsc_);", back)
        self.assertIn("hub_back_sign_ = MakeRibbon(hub_back_, &ribbon_back_dsc_);", back)
        self.assertIn("hub::kRibbonHubPx.data()", back)  # flash tables: no heap
        self.assertIn("hub::kRibbonBackPx.data()", back)
        self.assertIn("lv_obj_set_size(hub_back_, hub::kBackHitW, hub::kBarH);", back)  # hitbox unchanged
        rib = body(src, "lv_obj_t* CyberdeckDisplay::MakeRibbon(lv_obj_t* parent, const lv_image_dsc_t* dsc)")
        for banned in ("heap_caps_malloc", "malloc(", "lv_timer", "lv_anim"):
            self.assertNotIn(banned, rib)
        self.assertIn("inline constexpr std::array<uint16_t, kRibbonW * kRibbonH> kRibbonPx", board("hub_ribbon.h"))


class HubArtToolTest(unittest.TestCase):
    def setUp(self):
        try:
            from PIL import Image  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        self.tool = load_hub_art()

    def _picture(self, w, h):
        from PIL import Image
        img = Image.new("RGB", (w, h), (60, 60, 80))
        for x in range(0, w, 6):
            for y in range(0, h, 6):
                img.putpixel((x, y), (230, 40, 90))
        return img

    def test_crop_must_not_stretch(self):
        with self.assertRaises(ValueError):
            self.tool.convert(self._picture(2000, 450))  # PR #64's crop: 4 % squeezed
        idx, pal, _ = self.tool.convert(self._picture(1920, 450))  # exactly 3x
        self.assertEqual(len(idx), 640 * 150)
        self.assertEqual(len(pal), 256)
        self.tool.convert(self._picture(2000, 450), allow_stretch=True)

    def test_levels_darken_shadows_and_midtones(self):
        lut = self.tool.levels_lut(16, 1.2)
        self.assertEqual(lut[0], 0)
        self.assertEqual(lut[16], 0)
        self.assertEqual(lut[255], 255)
        self.assertEqual(lut, sorted(lut))
        self.assertLess(lut[128], 128)

    def test_rgb565_order(self):
        self.assertEqual(self.tool.rgb565(255, 0, 0), 0xF800)
        self.assertEqual(self.tool.rgb565(0, 255, 0), 0x07E0)
        self.assertEqual(self.tool.rgb565(0, 0, 255), 0x001F)

    def test_defaults_are_tuned(self):
        d = self.tool.DEFAULTS
        self.assertEqual(d["filt"], "box")
        self.assertGreater(d["black"], 0)
        self.assertGreater(d["gamma"], 1.0)
        self.assertGreater(d["saturation"], 1.0)

    def test_committed_art_is_darker_than_pr64(self):
        # PR #64's asset averaged ~106 on 0..255; the tuned one must be darker.
        src = board("hub_art_data.cc")
        pal = [int(v, 16) for v in re.findall(r"0x([0-9A-F]{4})", src[src.index("kArtPalette"):src.index("kArtIndex")])]
        idx = src[src.index("kArtIndex[kArtW * kArtH] = {"):]
        vals = [int(v) for v in re.findall(r"\b\d+\b", idx[idx.index("{"):idx.index("};")])]
        total = 0
        for i in vals[::7]:
            c = pal[i]
            total += ((c >> 11) << 3) + (((c >> 5) & 63) << 2) + ((c & 31) << 3)
        mean = total / (3 * len(vals[::7]))
        self.assertLess(mean, 100)
        self.assertGreater(mean, 40)


class RetiredSlotTest(unittest.TestCase):
    def test_engine(self):
        self.assertIn("pr65 tama ok", compile_and_run(RETIRED_TEST, PURE))

    def test_wiring(self):
        eng = board("tama_engine.cc")
        self.assertIn("return LiveLocal(s_.egg, RawNextLocal());", eng)
        self.assertIn("MigrateRetired(in);", body(eng, "bool Engine::Load(const void* blob, uint32_t size)"))
        self.assertIn("LiveSlotOfStage(egg, st,", body(eng, "int Engine::RandomOfStage(Stage st)"))
        self.assertIn("LiveSlotOfStage(egg, st,", board("tama_tables.cc"))
        self.assertIn("kSpeciesLive", board("tama_page.cc"))
        self.assertIn("tama::kSpeciesLive", board("tama_game.cc"))
        # The table layout stays 140 rows (tools/tama_assets.py, save slot numbers).
        self.assertIn("kSpeciesTotal = kEggTypes * kLocalSpecies", board("tama_data.h"))


if __name__ == "__main__":
    unittest.main()

"""Host tests for the Cyberdeck [ TAMA ] pet: the pure simulation engine, the
procedural art, and tools/tama_assets.py's SD-card asset format."""

import os
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

ENGINE_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <set>
    #include "tama_art.h"
    #include "tama_engine.h"
    using namespace tama;

    static uint16_t sprite[32 * 32];
    static uint16_t room[art::kHabitatW * art::kHabitatH];

    int main() {
        // All 8 adults of each line are reachable through the branch table.
        std::set<int> adults;
        for (int teen = kTeenFirst; teen < kAdultFirst; teen++)
            for (int cm = 0; cm < 6; cm++)
                for (uint32_t steps : {0u, kActiveSteps}) adults.insert(AdultFor(teen, cm, steps));
        assert(adults.size() == kAdults);

        Engine e;
        assert(e.state().choosing_egg && !e.Feed(0).ok);
        assert(e.ChooseEgg(1).ok);
        for (uint32_t i = 0; i < kEggMinutes; i++) e.TickMinute();
        Result ev;
        assert(e.TakeEvent(ev) && e.state().local == 1);  // hatched

        // Perfect baby care -> first teen.
        for (uint32_t m = 0; m < kBabyMinutes; m++) {
            e.TickMinute();
            if (e.state().hunger < 3) e.Feed(0);
            if (e.state().happy < 3) e.Play();
            if (e.state().poop) e.CleanPoop();
        }
        assert(e.state().local == kTeenFirst);
        while (e.TakeEvent(ev)) {}

        // Steps -> credits + Solar-Kitsune; neglect -> care mistakes.
        uint32_t cr = e.state().credits;
        e.FeedSteps(kActiveSteps + 500, 20261213);
        assert(e.state().credits == cr + (kActiveSteps + 500) / kStepsPerCredit);
        assert(e.met(kNpcSolarKitsune));
        while (e.stage() != Stage::kAdult) e.TickMinute();
        assert(e.state().total_cm > kGoodCareMaxCm && e.alert());

        // Explore until 5 hearts, then mate -> GEN 2 egg choice with an accent.
        int npc = -1;
        for (int i = 0; i < 1000 && npc < 0; i++) {
            e.Feed(0);
            e.Explore(0);
            for (int k = 0; k < kExploreCooldownMinutes; k++) e.TickMinute();
            if (e.can_mate(0)) npc = 0;
            if (e.can_mate(1)) npc = 1;
        }
        assert(npc >= 0 && e.Mate(npc).ok);
        assert(e.state().choosing_egg && e.state().gen == 2 && e.state().has_accent);

        // RTC catch-up: anchors first, replays minutes, caps at 7 days.
        Engine c;
        c.ChooseEgg(0);
        assert(c.CatchUpTo(1000) == 0 && c.CatchUpTo(1000 + 125) == 2 && c.state().last_epoch == 1120);
        assert(c.CatchUpTo(1120 + 30LL * 86400) == kMaxCatchUpMinutes);

        // Day care keeps a pet mistake-free for days, offline.
        Engine d;
        d.ChooseEgg(0);
        d.SetDaycare(true);
        for (int i = 0; i < 3 * 1440; i++) d.TickMinute();
        assert(d.state().total_cm == 0 && !d.alert() && d.state().daycare_actions > 0);

        // Glitch-Phantom: once per night, only 22:00-04:00.
        assert(d.OnMotionEvent(23, 20261213) && !d.OnMotionEvent(1, 20261213) && !d.OnMotionEvent(12, 20261214));

        // Shop + save blob round trip.
        Engine s;
        s.ChooseEgg(0);
        assert(s.BuyWear(0).ok && s.state().wear_equipped == 0 && !s.BuyBackground(9).ok);
        Engine l;
        assert(l.Load(&s.state(), sizeof(PetState)) && l.state().wear_owned == 1u);
        PetState bad = s.state();
        bad.version++;
        assert(!l.Load(&bad, sizeof(bad)));

        // Every sprite, wearable and room renders with opaque pixels.
        for (int egg = 0; egg < kEggTypes; egg++)
            for (int local = 0; local < kLocalSpecies; local++)
                for (int f = 0; f < 2; f++) {
                    art::DrawPet(sprite, egg, local, f, f == 1, false, 0);
                    int solid = 0;
                    for (uint16_t p : sprite) solid += p != art::kKey;
                    assert(solid > 60);
                    art::DrawWear(sprite, (egg * 13 + local + f) % kWearables, art::PetAnchor(egg, local));
                }
        for (int b = 0; b < kBackgrounds; b++) art::DrawBackground(room, art::kHabitatW, art::kHabitatH, b);
        std::puts("tama engine ok");
        return 0;
    }
    """
)


class TamaEngineTest(unittest.TestCase):
    def test_engine_and_art(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(ENGINE_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_engine.cc"), str(BOARD / "tama_art.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama engine ok", out.stdout)


class TamaAssetsScriptTest(unittest.TestCase):
    def test_writes_sd_layout(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([sys.executable, str(ROOT / "tools" / "tama_assets.py"), "--out", tmp], check=True,
                           capture_output=True)
            root = Path(tmp) / "tama"
            expect = {"pet": (26, 64, 32), "wear": (30, 32, 32), "bg": (10, 400, 116)}
            for folder, (count, w, h) in expect.items():
                files = sorted((root / folder).glob("*.bin"))
                self.assertEqual(len(files), count, folder)
                for f in files:
                    data = f.read_bytes()
                    self.assertEqual(data[:4], b"TMA1")
                    self.assertEqual(struct.unpack("<HH", data[4:8]), (w, h))
                    self.assertEqual(len(data), 8 + w * h * 2)
            self.assertTrue((root / "pet" / "pet_1_12.bin").exists())
            self.assertTrue((root / "wear" / "wear_30.bin").exists())
            self.assertTrue((root / "bg" / "bg_10.bin").exists())


if __name__ == "__main__":
    unittest.main()

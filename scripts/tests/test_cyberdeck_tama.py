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

        // Perfect baby care -> a nap after 1 h awake -> first teen on waking.
        bool napped = false;
        for (uint32_t m = 0; m < kBabyMinutes + kBabyNapMinutes + 5 && e.state().local == 1; m++) {
            e.TickMinute();
            napped = napped || e.sleep() == Sleep::kNap;
            if (e.state().hunger < 3) e.Feed(0);
            if (e.state().happy < 3) e.Play();
            if (e.state().poop) e.CleanPoop();
        }
        assert(napped && e.state().local == kTeenFirst && !e.asleep());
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

        // Sleep cycle on the clock: a teen sleeps 21:00-07:30.
        auto teen = []() {
            Engine t;
            t.ChooseEgg(0);
            while (t.stage() != Stage::kTeen) t.TickMinute();
            Result drop;
            while (t.TakeEvent(drop)) {}
            return t;
        };
        auto mod = [](int h, int m) { return h * 60 + m; };
        {
            // Lights left on: bedtime alert, still decaying, one care mistake per night.
            Engine t = teen();
            t.Feed(0);
            uint16_t cm = t.state().total_cm;
            t.TickMinute(mod(20, 59));
            assert(!t.asleep());
            t.TickMinute(mod(21, 0));
            assert(t.sleep() == Sleep::kNight && t.bedtime() && t.alert() && !t.resting());
            assert(!t.Feed(0).ok && !t.Play().ok);
            for (int m = 1; m < 120; m++) t.TickMinute(mod(21, 0) + m);
            assert(t.state().total_cm == cm + 1);
            // Lights off: no decay or poop until the morning, then lights on again.
            assert(t.SetLights(true).ok && t.resting() && !t.bedtime());
            PetState night = t.state();
            for (int m = mod(23, 0); m < 1440 + mod(7, 30); m++) t.TickMinute(m % 1440);
            assert(t.state().hunger == night.hunger && t.state().happy == night.happy);
            assert(t.state().poop == night.poop && t.state().total_cm == cm + 1);
            t.TickMinute(mod(7, 30));
            assert(!t.asleep() && !t.state().lights_off);
        }
        {
            // Day care turns the lights off itself: offline nights cost nothing.
            Engine t = teen();
            t.SetDaycare(true);
            const int64_t start = 1765713600;  // 2025-12-14 12:00:00 UTC
            CatchUpReport rep;
            t.CatchUpTo(start);  // anchor
            assert(t.CatchUpTo(start + 3 * 86400, 0, &rep) == 3 * 1440);
            assert(rep.minutes == 3 * 1440 && rep.care_mistakes == 0 && rep.daycare_actions > 0);
            // 3 nights (teen 21:00-07:30, then adult hours), all with the lights off.
            assert(rep.slept_minutes == rep.resting_minutes && rep.slept_minutes >= 3 * 570);  // shortest night: owls 23:30-09:00
            assert(rep.had_pet && rep.stage_before == static_cast<uint8_t>(Stage::kTeen));
            assert(rep.stage_after == static_cast<uint8_t>(Stage::kAdult) && t.state().total_cm == 0);
            // The time zone shifts the bedtime: UTC 12:00 is 21:00 at +9 h.
            Engine z = teen();
            z.CatchUpTo(start - 60);
            z.CatchUpTo(start, 9 * 3600);
            assert(z.sleep() == Sleep::kNight);
        }
        {
            // A late adult keeps owl hours; evolution waits until it wakes.
            SleepWindow w;
            assert(!SleepWindowFor(0, 0, w));
            assert(SleepWindowFor(1, 1, w) && w.start == mod(20, 0) && w.end == mod(7, 0));
            int owls = 0;
            for (int egg = 0; egg < kEggTypes; egg++)
                for (int l = kAdultFirst; l < kLocalSpecies; l++) {
                    assert(SleepWindowFor(egg, l, w));
                    owls += w.start == mod(23, 30) && w.end == mod(9, 0);
                    assert(InWindow(w, mod(23, 45)) && InWindow(w, mod(7, 59)) && !InWindow(w, mod(9, 0)));
                }
            assert(owls == 3);
            Engine t = teen();
            t.SetLights(true);
            while (t.state().stage_min + 1 < kTeenMinutes) t.TickMinute(mod(12, 0));
            for (int m = mod(22, 0); m < 1440; m++) t.TickMinute(m);  // due at night
            assert(t.stage() == Stage::kTeen && t.asleep());
            for (int m = 0; m <= mod(7, 30); m++) t.TickMinute(m);
            assert(t.stage() == Stage::kAdult && !t.asleep());
        }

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

        // A v1 save (4 meals + 3 snacks) migrates with its inventory intact.
        PetStateV1 v1 = {};
        v1.magic = kSaveMagic;
        v1.version = 1;
        v1.local = 3;
        v1.gen = 4;
        v1.credits = 777;
        v1.food_inv[2] = 5;
        v1.snack_inv[1] = 6;
        v1.wear_owned = 0x15;
        v1.wear_equipped = 2;
        v1.hearts[11] = 3;
        v1.last_epoch = 123456789;
        Engine m;
        assert(m.Load(&v1, sizeof(v1)));
        assert(m.state().version == kSaveVersion && m.state().local == 3 && m.state().gen == 4);
        assert(m.state().credits == 777 && m.state().food_inv[2] == 5 && m.state().snack_inv[1] == 6);
        assert(m.state().food_inv[9] == 0 && m.state().wear_owned == 0x15 && m.state().wear_equipped == 2);
        assert(m.state().hearts[11] == 3 && m.state().last_epoch == 123456789);
        assert(!m.state().lights_off && m.state().sleep == 0);

        // A v2 save (no sleep fields) loads as v3: awake, lights on.
        PetStateV2 v2 = {};
        v2.magic = kSaveMagic;
        v2.version = 2;
        v2.local = 6;
        v2.gen = 2;
        v2.credits = 321;
        v2.food_inv[9] = 4;
        v2.daycare = 1;
        v2.last_epoch = 987654321;
        v2.daycare_actions = 42;
        Engine m2;
        assert(m2.Load(&v2, sizeof(v2)));
        assert(m2.state().version == kSaveVersion && m2.state().local == 6 && m2.state().credits == 321);
        assert(m2.state().food_inv[9] == 4 && m2.state().daycare && m2.state().daycare_actions == 42);
        assert(m2.state().last_epoch == 987654321 && !m2.state().lights_off && !m2.asleep());
        Engine m3;
        assert(m3.Load(&m2.state(), sizeof(PetState)) && m3.state().credits == 321);

        // 10 meals + 10 snacks; every hatched character has a favourite of each.
        static_assert(kFoods == 10 && kSnacks == 10, "menu size");
        for (int i = 0; i < kSpeciesTotal; i++) {
            const Favorite& fv = kFavorites[i];
            bool egg = i % kLocalSpecies == 0;
            assert(egg ? (fv.meal < 0 && fv.snack < 0)
                       : (fv.meal >= 0 && fv.meal < kFoods && fv.snack >= 0 && fv.snack < kSnacks));
        }
        // Favourite food: extra happiness, a celebration and the food icon.
        Engine fe;
        fe.ChooseEgg(0);
        for (uint32_t i = 0; i < kEggMinutes; i++) fe.TickMinute();
        while (fe.TakeEvent(ev)) {}
        int fav = fe.favorite().meal;
        int other = fav == 1 ? 2 : 1;
        fe.BuyFood(fav);
        fe.BuyFood(other);
        uint8_t h0 = fe.state().happy;
        Result plain = fe.Feed(other);
        assert(plain.ok && !plain.celebrate && plain.food_icon == other && fe.state().happy == h0);
        while (fe.state().hunger >= kMaxStat) fe.TickMinute();  // room to eat again
        h0 = fe.state().happy;
        Result yum = fe.Feed(fav);
        assert(yum.ok && yum.celebrate && yum.food_icon == fav && fe.state().happy == h0 + 1);
        int fs = fe.favorite().snack;
        Result sn = fe.Snack(fs);
        assert(sn.ok && sn.celebrate && sn.food_icon == kFoods + fs);

        // Petting: +1 happiness only when the caller grants it.
        uint8_t h1 = fe.state().happy;
        Result pet = fe.Pet(false);
        assert(pet.ok && pet.hop && fe.state().happy == h1);
        Result pet2 = fe.Pet(true);
        assert(pet2.ok && fe.state().happy == (h1 < kMaxStat ? h1 + 1 : kMaxStat));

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
        static uint16_t food[art::kFoodSize * art::kFoodSize];
        for (int i = 0; i < kFoodIcons; i++) {
            art::DrawFood(food, i);
            int solid = 0;
            for (uint16_t p : food) solid += p != art::kKey;
            assert(solid > 30);
        }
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


# Dumps the firmware's pets (26 x 2 frames, 32 x 32) and food icons (20 x 20)
# so the Python generator can be checked against it pixel by pixel.
DUMP = textwrap.dedent(
    r"""
    #include <cstdio>
    #include "tama_art.h"
    using namespace tama;
    int main(int, char** argv) {
        FILE* f = std::fopen(argv[1], "wb");
        static uint16_t b[32 * 32];
        for (int i = 0; i < kSpeciesTotal; i++)
            for (int fr = 0; fr < 2; fr++) {
                art::DrawPet(b, i / kLocalSpecies, i % kLocalSpecies, fr, false, false, 0);
                std::fwrite(b, 2, 32 * 32, f);
            }
        for (int i = 0; i < kFoodIcons; i++) {
            art::DrawFood(b, i);
            std::fwrite(b, 2, art::kFoodSize * art::kFoodSize, f);
        }
        std::fclose(f);
        return 0;
    }
    """
)


class TamaAssetsScriptTest(unittest.TestCase):
    def test_writes_sd_layout(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([sys.executable, str(ROOT / "tools" / "tama_assets.py"), "--out", tmp], check=True,
                           capture_output=True)
            root = Path(tmp) / "tama"
            expect = {"pet": (26, 64, 32), "wear": (30, 32, 32), "bg": (10, 400, 116), "food": (20, 20, 20)}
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
            self.assertTrue((root / "food" / "meal_10.bin").exists())
            self.assertTrue((root / "food" / "snack_10.bin").exists())

    def test_matches_firmware_art(self):
        """The SD pets and food icons are pixel-identical to the built-in renderer."""
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "d.cc").write_text(DUMP)
            subprocess.run(compiler + ["-std=c++17", "-O1", f"-I{BOARD}", str(tmp / "d.cc"),
                                       str(BOARD / "tama_art.cc"), "-o", str(tmp / "d")], check=True)
            subprocess.run([str(tmp / "d"), str(tmp / "fw.bin")], check=True)
            subprocess.run([sys.executable, str(ROOT / "tools" / "tama_assets.py"), "--out", str(tmp / "sd")],
                           check=True, capture_output=True)
            data = (tmp / "fw.bin").read_bytes()
            fw = struct.unpack("<%dH" % (len(data) // 2), data)

            def load(path):
                raw = path.read_bytes()
                w, h = struct.unpack("<HH", raw[4:8])
                return w, struct.unpack("<%dH" % (w * h), raw[8:])

            off = 0
            for i in range(26):
                w, px = load(tmp / "sd" / "tama" / "pet" / ("pet_%d_%02d.bin" % divmod(i, 13)))
                for fr in range(2):
                    sd = [px[y * w + fr * 32 + x] for y in range(32) for x in range(32)]
                    self.assertEqual(list(fw[off:off + 1024]), sd, "pet %d frame %d" % (i, fr))
                    off += 1024
            for i in range(20):
                name = "meal_%02d.bin" % (i + 1) if i < 10 else "snack_%02d.bin" % (i - 9)
                _, px = load(tmp / "sd" / "tama" / "food" / name)
                self.assertEqual(list(fw[off:off + 400]), list(px), name)
                off += 400


VOICE_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include "tama_voice.h"
    using namespace tama_voice;

    int main() {
        assert(MatchFood("Synth Noodles") == 1);
        assert(MatchFood("cyber-ration") == 0);
        assert(MatchFood("wagyu") == 9);
        assert(MatchFood("katsu don") == 5);
        assert(MatchFood("3") == 2);
        assert(MatchFood("pizza") == -1);
        assert(MatchSnack("Neon-Boba") == 0);
        assert(MatchSnack("yuzu fizz") == 9);
        assert(MatchSnack("mochi") == 4);
        assert(MatchBackground("server garden") == 8);
        assert(MatchBackground("Neon Loft") == 0);
        assert(MatchDestination("akiba") == 1);
        assert(MatchDestination("the undercity sewer") == 4);
        assert(MatchNpc("Byte Neko") == 0);
        assert(MatchNpc("slime king") == 9);
        assert(MatchNpc("solar kitsune") == 11);
        assert(MatchEgg("neon_bio") == 0 && MatchEgg("Chrome Core-Egg") == 1);
        assert(MatchEgg("bio egg") == 0 && MatchEgg("core") == 1 && MatchEgg("pizza") == -1);
        int k, c;
        assert(MatchWear("neon visor", k, c) && k == 0 && c == 0);
        assert(MatchWear("Gold Crown", k, c) && k == 6 && c == 2);
        assert(MatchWear("chrome cyber ears", k, c) && k == 1 && c == 1);
        assert(MatchWear("headphones", k, c) && k == 7 && c == -1);
        assert(MatchWear("the holo badge", k, c) && k == 5 && c == -1);
        assert(MatchWear("7", k, c) && k == 2 && c == 0);
        assert(!MatchWear("sword", k, c));
        std::puts("tama voice ok");
        return 0;
    }
    """
)


class TamaVoiceTest(unittest.TestCase):
    def test_name_matching(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "v.cc"
            src.write_text(VOICE_TEST)
            exe = Path(tmp) / "v"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_voice.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama voice ok", out.stdout)


if __name__ == "__main__":
    unittest.main()

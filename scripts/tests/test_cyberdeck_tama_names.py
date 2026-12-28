"""Host tests for PR #52: the optional cosmetic names.txt (tama_names.h), the
optional per-slot shot2.bin for a DOUBLE's second projectile, and the
.gitignore rules that keep local microSD overrides out of the repository.

Only generic placeholders are used here (egg1_01, CustomName, shot2.bin)."""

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
ENGINE_SOURCES = ["tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_evo_rules.cc",
                  "tama_tables.cc", "tama_vs_flow.cc"]


def read(name):
    return (BOARD / name).read_text()


def compile_and_run(source, extra=()):
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        exe = Path(tmp) / "t"
        src.write_text(source)
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
               *[str(BOARD / s) for s in extra], "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("run failed:\n" + run.stdout + run.stderr)
        return run.stdout


PARSER_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <string>
    #include "tama_names.h"
    using namespace tama;

    static NamesReport P(SpeciesNames& n, const std::string& s) { return n.Parse(s.data(), s.size()); }

    int main() {
        static SpeciesNames n;
        // Ids: egg<E>_<NN>, E 1..7, NN two digits 00..19.
        assert(SpeciesNames::IndexOfId("egg1_00", 7) == 0);
        assert(SpeciesNames::IndexOfId("egg1_19", 7) == 19);
        assert(SpeciesNames::IndexOfId("egg2_01", 7) == kLocalSpecies + 1);
        assert(SpeciesNames::IndexOfId("egg7_19", 7) == kSpeciesTotal - 1);
        assert(SpeciesNames::IndexOfId("egg0_01", 7) == -1);
        assert(SpeciesNames::IndexOfId("egg8_01", 7) == -1);
        assert(SpeciesNames::IndexOfId("egg1_20", 7) == -1);
        assert(SpeciesNames::IndexOfId("egg1_1", 6) == -1);
        assert(SpeciesNames::IndexOfId("Egg1_01", 7) == -1);

        // Format: comments, blanks, CRLF, trimming, '=' split on the first one.
        NamesReport r = P(n, "# my local names\n"
                             "\n"
                             "egg1_01=CustomName\r\n"
                             "  egg1_02 =  Custom Two  \n"
                             "\tegg1_03=a=b\n"
                             "egg2_05=CustomName2");
        assert(r.names == 4 && r.bad_lines == 0 && r.first_bad_line == 0);
        assert(strcmp(n.Get(1), "CustomName") == 0);
        assert(strcmp(n.Get(2), "Custom Two") == 0);
        assert(strcmp(n.Get(3), "a=b") == 0);
        assert(strcmp(n.Get(kLocalSpecies + 5), "CustomName2") == 0);
        assert(n.Get(0) == nullptr && n.Get(4) == nullptr);
        assert(n.Get(-1) == nullptr && n.Get(kSpeciesTotal) == nullptr);

        // Bad lines are counted, the first one reported, good lines kept.
        r = P(n, "egg1_01=CustomName\n"
                 "no equals sign\n"           // line 2
                 "egg9_01=CustomName\n"       // bad egg
                 "egg1_02=\n"                 // empty name
                 "egg1_03=123456789012345678901234\n"  // 24 bytes > 23
                 "egg1_04=12345678901234567890123\n"   // 23 bytes: ok
                 "egg1_05=tab\there\n");      // control character
        assert(r.names == 2 && r.bad_lines == 5 && r.first_bad_line == 2);
        assert(strlen(n.Get(4)) == 23 && n.Get(3) == nullptr && n.Get(5) == nullptr);

        // A later line for the same id replaces it (counted once).
        r = P(n, "egg1_01=Old\negg1_01=New\n");
        assert(r.names == 1 && strcmp(n.Get(1), "New") == 0);

        // Re-parsing replaces the table; empty / null text = no custom names.
        r = P(n, "");
        assert(r.names == 0 && n.Get(1) == nullptr && n.size() == 0);
        assert(n.Parse(nullptr, 10).names == 0);

        // All 140 slots fit; nothing is read past kMaxFileBytes.
        std::string all;
        char line[32];
        for (int e = 1; e <= kEggTypes; e++)
            for (int l = 0; l < kLocalSpecies; l++) {
                snprintf(line, sizeof(line), "egg%d_%02d=CustomName%d\n", e, l, (e - 1) * kLocalSpecies + l);
                all += line;
            }
        assert(all.size() <= SpeciesNames::kMaxFileBytes);
        r = P(n, all);
        assert(r.names == SpeciesNames::kMaxEntries && r.names == 140 && r.bad_lines == 0);
        std::string big(SpeciesNames::kMaxFileBytes, '#');
        big += "\negg1_01=PastTheCap\n";
        r = P(n, big);
        assert(r.names == 0 && n.Get(1) == nullptr);
        std::puts("names parser ok");
    }
    """
)


ENGINE_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <string>
    #include "tama_engine.h"
    using namespace tama;

    int main() {
        // A night-owl adult (23:30 bedtime) and an ordinary adult (22:00).
        int owl = -1, plain = -1;
        for (int i = 0; i < kSpeciesTotal; i++) {
            SleepWindow w;
            if (!SleepWindowFor(i / kLocalSpecies, i % kLocalSpecies, w) || StageOf(i % kLocalSpecies) < Stage::kAdult)
                continue;
            if (w.start == 23 * 60 + 30 && owl < 0) owl = i;
            if (w.start == 22 * 60 && plain < 0) plain = i;
        }
        assert(owl >= 0 && plain >= 0);
        char id_owl[32], id_plain[32];
        snprintf(id_owl, sizeof(id_owl), "egg%d_%02d", owl / kLocalSpecies + 1, owl % kLocalSpecies);
        snprintf(id_plain, sizeof(id_plain), "egg%d_%02d", plain / kLocalSpecies + 1, plain % kLocalSpecies);
        // Swap their names in names.txt: the owl becomes "CustomName", the
        // plain adult takes the owl's built-in name. Bedtimes must not move.
        std::string text = std::string(id_owl) + "=CustomName\n" + id_plain + "=" + kSpecies[owl].name + "\n" +
                           "egg1_00=CustomEgg\n";
        static SpeciesNames names;
        assert(names.Parse(text.data(), text.size()).names == 3);
        SleepWindow w;
        assert(SleepWindowFor(owl / kLocalSpecies, owl % kLocalSpecies, w) && w.start == 23 * 60 + 30);
        assert(SleepWindowFor(plain / kLocalSpecies, plain % kLocalSpecies, w) && w.start == 22 * 60);

        // Display names: custom when set, else built-in; out of range is clamped.
        Engine e;
        e.Reset();
        assert(strcmp(e.NameOf(owl), kSpecies[owl].name) == 0);  // no table yet
        e.SetNames(&names);
        assert(strcmp(e.NameOf(owl), "CustomName") == 0);
        assert(strcmp(e.NameOf(plain), kSpecies[owl].name) == 0);
        assert(strcmp(e.NameOf(1), kSpecies[1].name) == 0);
        assert(e.NameOf(-5) != nullptr && e.NameOf(9999) != nullptr);

        // Messages use the display name; the save holds slot numbers only.
        PetState before;
        Engine plain_engine;
        plain_engine.Reset();
        Result r0 = plain_engine.ChooseEgg(0);
        Result r1 = e.ChooseEgg(0);
        assert(r0.ok && r1.ok);
        assert(strstr(r1.msg, "CustomEgg") != nullptr && strstr(r0.msg, "CustomEgg") == nullptr);
        assert(strcmp(e.display_name(), "CustomEgg") == 0);
        memcpy(&before, &plain_engine.state(), sizeof(before));
        assert(memcmp(&before, &e.state(), sizeof(before)) == 0);
        // A copy keeps the (never freed) table, like the evo rules.
        Engine copy = e;
        assert(strcmp(copy.display_name(), "CustomEgg") == 0);
        std::puts("names engine ok");
    }
    """
)


SHOT_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include "tama_vs_flow.h"
    using namespace tama;

    int main() {
        vs::PlayVolley single, dbl, crit;
        single.zone = battle::Zone::kSingle; single.shots = 1;
        dbl.zone = battle::Zone::kDouble; dbl.shots = 2;
        crit.zone = battle::Zone::kCritical; crit.shots = 1; crit.crit = true;
        // DOUBLE: projectile 1 = shot A, projectile 2 = shot2 (B) when present.
        assert(!vs::UsesShotB(dbl, 0, true));
        assert(vs::UsesShotB(dbl, 1, true));
        // Missing shot2.bin: both projectiles keep shot A.
        assert(!vs::UsesShotB(dbl, 0, false) && !vs::UsesShotB(dbl, 1, false));
        // SINGLE and CRITICAL always use shot A.
        assert(!vs::UsesShotB(single, 0, true) && !vs::UsesShotB(crit, 0, true));
        std::puts("shot2 ok");
    }
    """
)

IGNORED_DIRS = ["out_sd", "sdcard", "sd_staging", "tama_sprites", "rpg_assets"]
IGNORED_FILES = ["names.txt", "evo_rules.txt", "battle_stats.txt", "adventure.txt", "colosseum.txt"]


class NamesParserTest(unittest.TestCase):
    def test_parser(self):
        self.assertIn("names parser ok", compile_and_run(PARSER_TEST))

    def test_engine_display_only(self):
        self.assertIn("names engine ok", compile_and_run(ENGINE_TEST, ENGINE_SOURCES))

    def test_nocturnal_keeps_builtin_name(self):
        src = read("tama_engine.cc")
        self.assertIn("Nocturnal(Species(egg, local).name)", src)
        self.assertNotRegex(src, r"Nocturnal\([^)]*(display_name|NameOf)")
        # Every engine message goes through the display name.
        self.assertNotRegex(src, r"species\(\)\.name")
        self.assertEqual(src.count("kSpecies[i].name"), 1)  # NameOf's fallback only

    def test_loader_wiring(self):
        cache = read("tama_cache.cc")
        load = cache[cache.index("void TamaCache::Load()"):]
        self.assertLess(load.index("LoadEvoRules();"), load.index("LoadNames();"))
        self.assertIn('ReadText("names.txt"', cache)
        self.assertIn("SpeciesNames::kMaxFileBytes", cache)
        game = read("tama_game.cc")
        self.assertIn("tama::NamesReport TamaGame::LoadNames", game)
        self.assertIn("engine_.SetNames(names)", game)
        names = read("tama_names.h")
        self.assertIn("kMaxNameBytes = 23", names)
        self.assertIn("kMaxFileBytes = 8 * 1024", names)
        self.assertIn("kMaxEntries = kSpeciesTotal", names)
        # Pure: no ESP-IDF / LVGL.
        self.assertNotRegex(names, r"#include <(esp_|lvgl|freertos)")

    def test_no_save_or_nvs_change(self):
        data = read("tama_data.h") + read("tama_engine.h")
        self.assertIn("kSaveVersion = 8", data)
        for name in ["tama_names.h"]:
            text = read(name)
            self.assertNotIn("nvs_", text)
            self.assertNotIn("PetState", text)
        self.assertNotIn("names", re.search(r"struct PetState : PetStateV7 \{.*?\};", data, re.S).group(0))


class Shot2Test(unittest.TestCase):
    def test_choice(self):
        self.assertIn("shot2 ok", compile_and_run(SHOT_TEST))

    def test_loader_and_page(self):
        cache = read("tama_cache.cc")
        self.assertIn('"/%s/shot2.bin"', cache)
        self.assertIn("const uint16_t* TamaCache::shot2(int slot, int species_index) const", cache)
        # pack.bin (TPK1) is unchanged: shot2 is a loose file only.
        self.assertNotIn("shot2", cache[cache.index("bool TamaCache::LoadPack"):cache.index("void TamaCache::LoadSprites")])
        self.assertNotIn("shot2", read("asset_state.h"))
        # The per-slot shot.bin override is still loaded (PR #60: shot1.bin too).
        self.assertIn('{"shot.bin", "shot1.bin"}', cache)
        page = read("tama_page.cc")
        self.assertIn("vs::UsesShotB(v, k, shot_b != nullptr) ? shot_b : shot;", page)
        self.assertIn("TintShot(shot_buf_, shot_art, ink", page)


class RepoHygieneTest(unittest.TestCase):
    def _git(self, *args):
        if shutil.which("git") is None or not (ROOT / ".git").exists():
            raise unittest.SkipTest("not a git checkout")
        # CI checks out as another user: allow this checkout explicitly
        # (git refuses "dubious ownership" repositories otherwise).
        res = subprocess.run(["git", "-c", f"safe.directory={ROOT}", "-C", str(ROOT), *args],
                             capture_output=True, text=True)
        if res.returncode not in (0, 1) or "dubious ownership" in res.stderr:
            raise unittest.SkipTest("git can't read this checkout: " + res.stderr.strip()[:200])
        return res

    def test_gitignore_rules(self):
        lines = (ROOT / ".gitignore").read_text().splitlines()
        for d in IGNORED_DIRS:
            self.assertIn(d + "/", lines)
        for f in IGNORED_FILES + ["*.sav", "*.bin"]:
            self.assertIn(f, lines)

    def test_sd_override_paths_untracked(self):
        tracked = self._git("ls-files").stdout.splitlines()
        self.assertTrue(tracked)
        bad = [p for p in tracked
               if any(part in IGNORED_DIRS for part in Path(p).parts[:-1])
               or Path(p).name in IGNORED_FILES or p.endswith(".sav")]
        self.assertEqual(bad, [])

    def test_samples_ignored_and_keepers_not(self):
        samples = ["out_sd/tama_sprites/egg1_01/shot2.bin", "sdcard/tama_sprites/names.txt",
                   "tama_sprites/names.txt", "names.txt", "sd_staging/egg1_01/idle_0.bin",
                   "rpg_assets/index.txt", "save/tama.sav"]
        res = self._git("check-ignore", *samples)
        self.assertEqual(sorted(res.stdout.split()), sorted(samples))
        # Tracked images in the repo stay tracked and are not newly ignored.
        keep = ["tools/tama_preview.png", "docs/v1/otto-robot.png", "scripts/p3_tools/img/img.png"]
        self.assertEqual(self._git("check-ignore", "--no-index", *keep).stdout.strip(), "")


if __name__ == "__main__":
    unittest.main()

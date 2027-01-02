"""Host tests for the microSD save guard (save_guard.h, save_file_io.*): a
brand-new NVS pet / RPG character never wins over a card save with progress,
missing / corrupt card files fall back to a fresh save, reads fall back to
.tmp / .bak, and the first replace of a file per boot keeps a .bak."""

import shlex
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

SOURCES = ["save_file_io.cc", "save_format.cc", "rpg_save.cc", "rpg_engine.cc", "rpg_art.cc", "rpg_render.cc",
           "tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc",
           "tama_evo_rules.cc", "tama_tables.cc", "tama_vs_flow.cc"]

TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <string>
    #include <vector>
    #include <sys/stat.h>
    #include "rpg_save.h"
    #include "save_file_io.h"
    #include "save_format.h"
    #include "save_guard.h"
    #include "tama_engine.h"

    using save_guard::Have;
    using save_guard::Pick;
    using save_guard::PickSave;

    static std::string dir;
    static std::string P(const char* name) { return dir + "/" + name; }

    static std::vector<uint8_t> Slurp(const std::string& p) {
        std::vector<uint8_t> v;
        FILE* f = fopen(p.c_str(), "rb");
        if (f == nullptr) return v;
        int c;
        while ((c = fgetc(f)) != EOF) v.push_back(static_cast<uint8_t>(c));
        fclose(f);
        return v;
    }
    static void Put(const std::string& p, const std::vector<uint8_t>& v) {
        FILE* f = fopen(p.c_str(), "wb");
        assert(f != nullptr);
        fwrite(v.data(), 1, v.size(), f);
        fclose(f);
    }
    static bool Exists(const std::string& p) {
        FILE* f = fopen(p.c_str(), "rb");
        if (f == nullptr) return false;
        fclose(f);
        return true;
    }

    static bool ValidTama(const uint8_t* d, size_t n) {
        const uint8_t* p = nullptr;
        size_t len = 0;
        return save_format::UnframeBlob(d, n, &p, &len);
    }
    static bool ValidRpg(const uint8_t* d, size_t n) {
        rpg::SaveData s;
        return rpg::UnframeSave(d, n, s);
    }

    // Boot decision exactly as TamaGame::Load runs it: NVS blob (or none), then
    // the card file through ReadValid + UnframeBlob + Engine::Load.
    static Pick BootPet(const tama::PetState* nvs, const std::string& card, tama::Engine& out) {
        tama::Engine e;
        bool nvs_ok = nvs != nullptr && e.Load(nvs, sizeof(*nvs));
        const Have nvs_have = save_guard::HavePet(nvs_ok, e.state());
        Have sd_have = Have::kNone;
        std::vector<uint8_t> data;
        if (nvs_have != Have::kProgress &&
            save_io::ReadValid(card.c_str(), save_format::kBlobHeader + save_format::kMaxBlob, ValidTama, data)) {
            const uint8_t* payload = nullptr;
            size_t len = 0;
            assert(save_format::UnframeBlob(data.data(), data.size(), &payload, &len));
            sd_have = save_guard::HavePet(e.Load(payload, static_cast<uint32_t>(len)), e.state());
        }
        const Pick pick = PickSave(nvs_have, sd_have);
        if (pick == Pick::kNvs && sd_have != Have::kNone) e.Load(nvs, sizeof(*nvs));
        out = e;
        return pick;
    }
    static Pick BootRpg(const rpg::SaveData* nvs, const std::string& card, rpg::SaveData& out) {
        rpg::SaveData s = rpg::NewSave();
        const bool nvs_ok = nvs != nullptr && rpg::ParseSave(nvs, sizeof(*nvs), s);
        std::vector<uint8_t> data;
        rpg::SaveData sd;
        const bool sd_ok =
            save_io::ReadValid(card.c_str(), save_format::kBlobHeader + save_format::kMaxBlob, ValidRpg, data) &&
            rpg::UnframeSave(data.data(), data.size(), sd);
        const Pick pick = PickSave(save_guard::HaveRpg(nvs_ok, s), save_guard::HaveRpg(sd_ok, sd));
        out = pick == Pick::kSd ? sd : s;
        return pick;
    }

    static void Write(const std::string& p, const std::vector<uint8_t>& v) {
        assert(save_io::WriteReplace(p.c_str(), v.data(), v.size(), false) != save_io::WriteResult::kFailed);
    }

    int main(int argc, char** argv) {
        assert(argc == 2);
        dir = argv[1];

        // --- PickSave table --------------------------------------------------
        assert(PickSave(Have::kProgress, Have::kProgress) == Pick::kNvs);
        assert(PickSave(Have::kProgress, Have::kNone) == Pick::kNvs);
        assert(PickSave(Have::kFresh, Have::kProgress) == Pick::kSd);
        assert(PickSave(Have::kNone, Have::kProgress) == Pick::kSd);
        assert(PickSave(Have::kNone, Have::kFresh) == Pick::kSd);
        assert(PickSave(Have::kFresh, Have::kFresh) == Pick::kNvs);
        assert(PickSave(Have::kFresh, Have::kNone) == Pick::kNvs);
        assert(PickSave(Have::kNone, Have::kNone) == Pick::kNew);

        // --- what counts as fresh --------------------------------------------
        tama::Engine fresh;
        assert(save_guard::IsFreshPet(fresh.state()));
        // A card-less boot spent walking / idling at the egg choice stays fresh.
        tama::Engine walker;
        for (int m = 0; m < 600; m++) walker.TickMinute(m % 1440);
        walker.FeedSteps(8000, 20270101);
        assert(save_guard::IsFreshPet(walker.state()));
        tama::Engine hatched;
        assert(hatched.ChooseEgg(0).ok);
        assert(!save_guard::IsFreshPet(hatched.state()));
        rpg::SaveData r0 = rpg::NewSave();
        assert(save_guard::IsFreshRpg(r0));
        r0.athletics_xp = 500;  // step XP alone is passive (save v3)
        r0.last_rpg_steps = 8000;
        r0.steps_day = 20270101;
        r0.hp = 60;
        r0.facing = 1;
        assert(save_guard::IsFreshRpg(r0));
        rpg::SaveData r4 = rpg::NewSave();
        r4.ap = 5;  // a level's AP waiting = progress
        assert(!save_guard::IsFreshRpg(r4));
        r4 = rpg::NewSave();
        r4.player_class = 1;
        r4.job_tier = 1;
        assert(!save_guard::IsFreshRpg(r4));
        rpg::SaveData r1 = rpg::NewSave();
        r1.level = 7;
        r1.exp = 1234;
        r1.kills = 90;
        assert(!save_guard::IsFreshRpg(r1));
        rpg::SaveData r2 = rpg::NewSave();
        r2.inv[0].key = 401;  // a Common consumable picked up
        assert(!save_guard::IsFreshRpg(r2));

        const tama::PetState fresh_nvs = fresh.state();
        const tama::PetState progress = hatched.state();
        const std::string tama_card = P("tama.sav");
        const std::string rpg_card = P("rpg.sav");

        // --- (a) blank NVS + valid card save restores from the card ----------
        Write(tama_card, save_format::FrameBlob(&progress, sizeof(progress)));
        Write(rpg_card, rpg::FrameSave(r1));
        tama::Engine got;
        assert(BootPet(nullptr, tama_card, got) == Pick::kSd);
        assert(!got.state().choosing_egg && !save_guard::IsFreshPet(got.state()));
        rpg::SaveData rgot;
        assert(BootRpg(nullptr, rpg_card, rgot) == Pick::kSd && rgot.level == 7 && rgot.kills == 90);
        // The log's case: NVS already holds a NEW egg / Lv 1 character (saved by
        // a card-less boot): the card's progress still wins, nothing is lost.
        assert(BootPet(&fresh_nvs, tama_card, got) == Pick::kSd);
        assert(!got.state().choosing_egg);
        const rpg::SaveData r_new = rpg::NewSave();
        assert(BootRpg(&r_new, rpg_card, rgot) == Pick::kSd && rgot.level == 7);
        // NVS progress stays the main store even if the card differs.
        tama::Engine other;
        assert(other.ChooseEgg(1).ok);
        const tama::PetState nvs_progress = other.state();
        assert(BootPet(&nvs_progress, tama_card, got) == Pick::kNvs);
        assert(got.state().egg == nvs_progress.egg);
        rpg::SaveData r3 = rpg::NewSave();
        r3.level = 3;
        r3.exp = 10;
        assert(BootRpg(&r3, rpg_card, rgot) == Pick::kNvs && rgot.level == 3);
        // A fresh card copy never replaces a fresh NVS save.
        Write(P("fresh.sav"), save_format::FrameBlob(&fresh_nvs, sizeof(fresh_nvs)));
        assert(BootPet(&fresh_nvs, P("fresh.sav"), got) == Pick::kNvs);

        // --- (b) blank NVS + missing / corrupt card save = a fresh default ---
        assert(BootPet(nullptr, P("missing.sav"), got) == Pick::kNew);
        assert(save_guard::IsFreshPet(got.state()));
        assert(BootRpg(nullptr, P("missing.sav"), rgot) == Pick::kNew && rgot.level == 1);
        assert(BootPet(nullptr, dir + "/no_such_dir/tama.sav", got) == Pick::kNew);
        std::vector<uint8_t> bad = save_format::FrameBlob(&progress, sizeof(progress));
        bad[bad.size() / 2] ^= 0x5A;
        Put(P("bad_tama.sav"), bad);
        assert(BootPet(nullptr, P("bad_tama.sav"), got) == Pick::kNew);
        std::vector<uint8_t> rbad = rpg::FrameSave(r1);
        rbad.resize(rbad.size() - 7);  // truncated
        Put(P("bad_rpg.sav"), rbad);
        assert(BootRpg(nullptr, P("bad_rpg.sav"), rgot) == Pick::kNew && rgot.level == 1);
        Put(P("empty.sav"), {});
        assert(BootPet(nullptr, P("empty.sav"), got) == Pick::kNew);
        std::vector<uint8_t> huge(save_format::kBlobHeader + save_format::kMaxBlob + 1, 0xAB);
        Put(P("huge.sav"), huge);
        std::vector<uint8_t> out;
        assert(!save_io::ReadValid(P("huge.sav").c_str(), save_format::kBlobHeader + save_format::kMaxBlob,
                                   ValidTama, out) && out.empty());
        assert(!save_io::ReadValid(nullptr, 100, nullptr, out));
        assert(!save_io::ReadValid("", 100, nullptr, out));

        // --- (c) populated NVS mirrors normally and keeps one .bak ------------
        const std::string m = P("mirror.sav");
        const std::vector<uint8_t> v1 = save_format::FrameBlob(&fresh_nvs, sizeof(fresh_nvs));
        const std::vector<uint8_t> v2 = save_format::FrameBlob(&progress, sizeof(progress));
        const std::vector<uint8_t> v3 = save_format::FrameBlob(&nvs_progress, sizeof(nvs_progress));
        // No file yet: written, nothing to back up.
        assert(save_io::WriteReplace(m.c_str(), v1.data(), v1.size(), true) == save_io::WriteResult::kWritten);
        assert(Slurp(m) == v1 && !Exists(m + ".bak") && !Exists(m + ".tmp"));
        // First replace this boot: the old file becomes .bak.
        assert(save_io::WriteReplace(m.c_str(), v2.data(), v2.size(), true) == save_io::WriteResult::kWrittenBak);
        assert(Slurp(m) == v2 && Slurp(m + ".bak") == v1 && !Exists(m + ".tmp"));
        // Later writes in the same boot keep that .bak.
        assert(save_io::WriteReplace(m.c_str(), v3.data(), v3.size(), false) == save_io::WriteResult::kWritten);
        assert(Slurp(m) == v3 && Slurp(m + ".bak") == v1);
        // Next boot: rotated again, one generation only.
        assert(save_io::WriteReplace(m.c_str(), v2.data(), v2.size(), true) == save_io::WriteResult::kWrittenBak);
        assert(Slurp(m) == v2 && Slurp(m + ".bak") == v3);
        // Bad arguments never touch the files.
        assert(save_io::WriteReplace(m.c_str(), nullptr, 4, true) == save_io::WriteResult::kFailed);
        assert(save_io::WriteReplace(m.c_str(), v1.data(), 0, true) == save_io::WriteResult::kFailed);
        assert(save_io::WriteReplace((dir + "/no_such_dir/x.sav").c_str(), v1.data(), v1.size(), true) ==
               save_io::WriteResult::kFailed);
        assert(Slurp(m) == v2 && Slurp(m + ".bak") == v3);
        // Reads: a corrupt main falls back to .bak; a leftover .tmp comes first.
        save_io::Source from = save_io::Source::kNone;
        std::vector<uint8_t> main_bad = v2;
        main_bad[20] ^= 0xFF;
        Put(m, main_bad);
        assert(save_io::ReadValid(m.c_str(), 8192, ValidTama, out, &from) && out == v3 &&
               from == save_io::Source::kBak);
        Put(m + ".tmp", v1);
        assert(save_io::ReadValid(m.c_str(), 8192, ValidTama, out, &from) && out == v1 &&
               from == save_io::Source::kTmp);
        Put(m, v2);
        assert(save_io::ReadValid(m.c_str(), 8192, ValidTama, out, &from) && out == v2 &&
               from == save_io::Source::kMain);
        // A card whose main file was overwritten by a fresh save still restores
        // the progress from .bak only if the main is unreadable (the guard
        // itself prevents the overwrite; .bak is the manual safety copy).
        std::printf("save guard ok\n");
        return 0;
    }
    """
)


class CyberdeckSaveGuardTest(unittest.TestCase):
    def test_guard_and_file_io(self):
        cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(TEST)
            exe = Path(tmp) / "t"
            files = Path(tmp) / "card"
            files.mkdir()
            subprocess.run(
                shlex.split(cxx) + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / s) for s in SOURCES] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe), str(files)], check=True, capture_output=True, text=True)
            self.assertIn("save guard ok", out.stdout)

    def test_pure(self):
        allowed = r'#include (<c\w+>|<vector>|<unistd.h>|"save_file_io.h"|"save_guard.h"|"rpg_save.h"|"rpg_progress.h"|"tama_engine.h")'
        for name in ("save_guard.h", "save_file_io.h", "save_file_io.cc"):
            text = (BOARD / name).read_text(encoding="utf-8")
            for line in text.splitlines():
                if line.startswith("#include"):
                    self.assertRegex(line, allowed, f"{name} must stay host-testable: {line}")
            self.assertNotIn("ESP_LOG", text)

    def test_wiring(self):
        tama = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        load = tama.split("void TamaGame::Load() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("save_guard::PickSave(", load)
        self.assertIn("save_guard::HavePet(", load)
        rpg = (BOARD / "rpg_game.cc").read_text(encoding="utf-8")
        rload = rpg.split("void RpgGame::Load() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("save_guard::PickSave(", rload)
        self.assertIn("save_guard::HaveRpg(", rload)
        mirror = (BOARD / "save_mirror.cc").read_text(encoding="utf-8")
        # Every card read is validated and every write goes through WriteReplace.
        for fn in ("ValidSettings", "ValidTama", "ValidRpg"):
            self.assertIn(fn + ")", mirror)
        self.assertIn("save_io::WriteReplace(", mirror)
        self.assertNotIn("rename(", mirror)
        for flag in ("bak_settings_", "bak_tama_", "bak_rpg_"):
            self.assertIn(flag, mirror)
        # The blank engine is still never backed up before the save loaded.
        self.assertEqual(mirror.count("if (!game.loaded())"), 2)


if __name__ == "__main__":
    unittest.main()

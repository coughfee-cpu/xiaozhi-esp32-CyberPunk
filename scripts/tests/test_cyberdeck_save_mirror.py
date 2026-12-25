"""Host tests for the Cyberdeck microSD save mirror formats (save_format.*,
PR #31): settings.txt with a CRC line and the framed TAMA blob, plus the
wiring rules (restore before the pet loads, mirror after every NVS save)."""

import shlex
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <string>
    #include "save_format.h"
    #include "tama_engine.h"

    using namespace save_format;

    int main() {
        // CRC-32 (IEEE) check value.
        assert(Crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u);

        SettingsMirror m;
        m.brightness = 55; m.volume = 80; m.timeout_s = 15; m.dnd = 1; m.lock_voice = 0;
        m.mp3_repeat = 2; m.mp3_viz = 1; m.affection = 73;
        std::string text = FormatSettings(m);
        SettingsMirror r;
        assert(ParseSettings(text.data(), text.size(), r));
        assert(r.brightness == 55 && r.volume == 80 && r.timeout_s == 15 && r.dnd == 1 && r.lock_voice == 0 &&
               r.mp3_repeat == 2 && r.mp3_viz == 1 && r.affection == 73);
        // CRLF line ends (edited on a PC) still parse if the CRC matches the bytes.
        // A changed byte, a missing crc line or a truncated file is rejected.
        std::string bad = text;
        bad[bad.find("55")] = '6';
        assert(!ParseSettings(bad.data(), bad.size(), r) && !r.any());
        std::string torn = text.substr(0, text.size() / 2);
        assert(!ParseSettings(torn.data(), torn.size(), r));
        assert(!ParseSettings("", 0, r) && !ParseSettings(nullptr, 0, r));
        // Out-of-range values are dropped (kept from NVS), the rest still restore.
        {
            std::string body = "brightness=5\nvolume=101\ntimeout_s=45\ndnd=2\naffection=40\nwhatever=1\n";
            char crc[24];
            snprintf(crc, sizeof(crc), "crc=%08lx\n",
                     static_cast<unsigned long>(Crc32(reinterpret_cast<const uint8_t*>(body.data()), body.size())));
            std::string f = body + crc;
            assert(ParseSettings(f.data(), f.size(), r));
            assert(r.brightness == -1 && r.volume == -1 && r.timeout_s == -1 && r.dnd == -1 && r.affection == 40);
            body = "timeout_s=0\r\n";  // NEVER
            snprintf(crc, sizeof(crc), "crc=%08lx\r\n",
                     static_cast<unsigned long>(Crc32(reinterpret_cast<const uint8_t*>(body.data()), body.size())));
            f = body + crc;
            assert(ParseSettings(f.data(), f.size(), r) && r.timeout_s == 0);
        }
        // Nothing valid at all: rejected even with a good CRC.
        {
            SettingsMirror none;
            std::string f = FormatSettings(none);
            assert(!ParseSettings(f.data(), f.size(), r));
        }

        // The TAMA blob round-trips through the frame and Engine::Load.
        tama::Engine e;
        e.ChooseEgg(3);
        for (int i = 0; i < 200; i++) e.TickMinute();
        tama::PetState st = e.state();
        auto framed = FrameBlob(&st, sizeof(st));
        assert(framed.size() == kBlobHeader + sizeof(st));
        const uint8_t* p = nullptr;
        size_t n = 0;
        assert(UnframeBlob(framed.data(), framed.size(), &p, &n) && n == sizeof(st));
        tama::Engine back;
        assert(back.Load(p, n) && memcmp(&back.state(), &st, sizeof(st)) == 0);
        // Corruption / truncation / wrong magic are refused.
        auto broken = framed;
        broken[kBlobHeader + 7] ^= 0x40;
        assert(!UnframeBlob(broken.data(), broken.size(), &p, &n));
        assert(!UnframeBlob(framed.data(), framed.size() - 1, &p, &n));
        broken = framed;
        broken[0] = 'X';
        assert(!UnframeBlob(broken.data(), broken.size(), &p, &n));
        assert(!UnframeBlob(framed.data(), 4, &p, &n));
        printf("save mirror ok\n");
        return 0;
    }
    """
)


class CyberdeckSaveMirrorTest(unittest.TestCase):
    def test_formats(self):
        cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                shlex.split(cxx) + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                                    str(BOARD / "save_format.cc"), str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_tables.cc"), str(BOARD / "tama_vs_flow.cc"),
                                    str(BOARD / "tama_engine.cc"), str(BOARD / "tama_season.cc"), str(BOARD / "tama_shop.cc"), str(BOARD / "tama_battle.cc"),
                                    str(BOARD / "tama_art.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("save mirror ok", out.stdout)

    def test_save_format_is_pure(self):
        for name in ("save_format.h", "save_format.cc"):
            includes = [l for l in (BOARD / name).read_text(encoding="utf-8").splitlines()
                        if l.startswith("#include")]
            for line in includes:
                self.assertRegex(line, r'#include (<c\w+>|<string>|<vector>|"save_format.h")',
                                 f"{name} must stay pure: {line}")

    def test_wiring(self):
        board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        late = board.split("void LateInitialize() {", 1)[1].split("\n    }\n", 1)[0]
        # Restore before the behavior task loads the pet and the affection.
        self.assertLess(late.index("SaveMirror::GetInstance().RestoreAndStart("),
                        late.index("AnyaBehaviorManager::GetInstance().Start("))
        self.assertLess(late.index("SdVoice::GetInstance().Mount()"),
                        late.index("SaveMirror::GetInstance().RestoreAndStart("))
        off = board.split("void PowerOffTask() {", 1)[1].split("\n    }\n", 1)[0]
        self.assertLess(off.index("TamaGame::GetInstance().FlushNow()"), off.index("SaveMirror::GetInstance().FlushNow()"))
        self.assertLess(off.index("SaveMirror::GetInstance().FlushNow()"), off.index("HoldPowerOffUntilReleased"))
        game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        save = game.split("void TamaGame::SaveLocked() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("SaveMirror::GetInstance().RequestTama()", save)
        load = game.split("void TamaGame::Load() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("sd_fallback_", load)
        self.assertLess(load.index("nvs_get_blob"), load.index("engine_.Load(sd_fallback_"))
        settings = (BOARD / "cyberdeck_settings.cc").read_text(encoding="utf-8")
        flush = settings.split("void CyberdeckSettings::FlushNow() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("SaveMirror::GetInstance().RequestSettings()", flush)
        mirror = (BOARD / "save_mirror.cc").read_text(encoding="utf-8")
        # Settings come back only when NVS was empty; the blank engine is never backed up.
        self.assertIn("settings.nvs_was_empty()", mirror)
        self.assertIn("if (!game.loaded())", mirror)


if __name__ == "__main__":
    unittest.main()

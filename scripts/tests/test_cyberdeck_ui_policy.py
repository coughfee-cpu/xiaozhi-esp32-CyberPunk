"""Host tests for the Cyberdeck UI policies (PR #31): which device states keep
the screen awake (screen_policy.h: the auto-lock must run while starting /
pairing), the pixel icon set (ui_icons.h) and the layout rules around them."""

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
MAIN = ROOT / "main"

TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <vector>
    #include "screen_policy.h"
    #include "ui_icons.h"

    using cyberdeck::StateHoldsScreenAwake;

    int main() {
        // Only an active voice session (or an OTA) holds the auto-lock off.
        assert(StateHoldsScreenAwake(kDeviceStateConnecting));
        assert(StateHoldsScreenAwake(kDeviceStateListening));
        assert(StateHoldsScreenAwake(kDeviceStateSpeaking));
        assert(StateHoldsScreenAwake(kDeviceStateUpgrading));
        // Before Wi-Fi / pairing / activation the screen still locks.
        assert(!StateHoldsScreenAwake(kDeviceStateUnknown));
        assert(!StateHoldsScreenAwake(kDeviceStateStarting));
        assert(!StateHoldsScreenAwake(kDeviceStateWifiConfiguring));
        assert(!StateHoldsScreenAwake(kDeviceStateActivating));
        assert(!StateHoldsScreenAwake(kDeviceStateIdle));
        assert(!StateHoldsScreenAwake(kDeviceStateNotifying));
        assert(!StateHoldsScreenAwake(kDeviceStateAudioTesting));
        assert(!StateHoldsScreenAwake(kDeviceStateFatalError));

        // Icons: 12 x 12 of '.' / '#', not empty, all different.
        for (int i = 0; i < ui_icons::kCount; i++) {
            int ink = 0;
            for (int y = 0; y < ui_icons::kGrid; y++) {
                const char* row = ui_icons::kArt[i][y];
                assert(strlen(row) == static_cast<size_t>(ui_icons::kGrid));
                for (int x = 0; x < ui_icons::kGrid; x++) {
                    assert(row[x] == '.' || row[x] == '#');
                    ink += row[x] == '#';
                }
            }
            assert(ink >= 12 && ink <= 120);
            for (int j = 0; j < i; j++) {
                bool same = true;
                for (int y = 0; y < ui_icons::kGrid && same; y++) {
                    same = strcmp(ui_icons::kArt[i][y], ui_icons::kArt[j][y]) == 0;
                }
                assert(!same);
            }
        }
        // RenderIcon: 2x scale, opaque ink, transparent elsewhere.
        std::vector<uint32_t> px(24 * 24, 0x12345678u);
        ui_icons::RenderIcon(ui_icons::kLove, px.data(), 2, 0xFF2E97);
        int opaque = 0;
        for (int y = 0; y < 24; y++) {
            for (int x = 0; x < 24; x++) {
                const uint32_t p = px[y * 24 + x];
                const bool ink = ui_icons::Ink(ui_icons::kLove, x / 2, y / 2);
                assert(p == (ink ? 0xFFFF2E97u : 0u));
                opaque += ink;
            }
        }
        assert(opaque > 0 && opaque % 4 == 0);
        assert(!ui_icons::Ink(ui_icons::kLove, -1, 0) && !ui_icons::Ink(ui_icons::kLove, 12, 0));
        printf("ui ok\n");
        return 0;
    }
    """
)


def compiler():
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    return shlex.split(cxx) if cxx else None


class CyberdeckUiPolicyTest(unittest.TestCase):
    def test_policy_and_icons(self):
        cxx = compiler()
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                cxx + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", f"-I{MAIN}", str(src),
                       "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("ui ok", out.stdout)

    def test_display_uses_the_policy(self):
        display = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        check = display.split("void CyberdeckDisplay::OnSleepCheck() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("cyberdeck::StateHoldsScreenAwake(state)", check)
        # The old rule (anything but idle held the screen awake) must not return.
        self.assertNotIn("state != kDeviceStateIdle ||", check)

    def test_anya_header_doesnt_overlap_the_subtitles(self):
        display = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        page = display.split("void CyberdeckDisplay::BuildAnyaPage(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("lv_font_get_line_height", page)
        self.assertIn("lv_obj_set_height(mood_label_, badge_h)", page)
        self.assertIn("1 + badge_h + 4", page)
        self.assertNotIn("lv_obj_set_pos(chat_scroll_, 6, 24)", page)

    def test_tama_icon_bar_and_wake_button(self):
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        bar = page.split("void TamaPage::BuildIconBar(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("IconDsc(static_cast<ui_icons::Icon>(i)", bar)
        self.assertNotIn("lv_label_set_text(label, kIconNames[i]);\n        lv_obj_center(label);\n        lv_obj_set_user_data",
                         bar)
        self.assertIn("eng.WakeUp()", page)
        self.assertIn("kActWake", page)
        # Icon order follows tama::Screen.
        names = re.search(r"enum Icon : uint8_t \{(.*?)\};", (BOARD / "ui_icons.h").read_text(), re.S).group(1)
        order = re.findall(r"\b(k[A-Z]\w*)\b", names)
        self.assertEqual(order[:9], ["kStat", "kFeed", "kClean", "kAlert", "kExplore", "kItem", "kLove", "kCare",
                                     "kVersus"])


if __name__ == "__main__":
    unittest.main()

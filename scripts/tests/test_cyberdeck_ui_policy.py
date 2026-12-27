"""Host tests for the Cyberdeck UI policies (PR #31): which device states keep
the screen awake (screen_policy.h: the auto-lock must run while starting /
pairing), the pixel icon set (ui_icons.h) and the layout rules around them.
PR #32: TAMA sound effects while starting / pairing (StateAllowsSfx), SD frame
set facing (sprite_facing.h), the calmer ANYA mood badge and Wi-Fi OFF."""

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
    #include "sprite_facing.h"
    #include "ui_icons.h"

    using cyberdeck::StateAllowsSfx;
    using cyberdeck::StateHoldsScreenAwake;
    using tama::Facing;

    static Facing P(const char* s) { return tama::ParseFacing(s, strlen(s)); }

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

        // TAMA sounds need a free speaker, not a server: idle, starting, pairing.
        assert(StateAllowsSfx(kDeviceStateIdle));
        assert(StateAllowsSfx(kDeviceStateStarting));
        assert(StateAllowsSfx(kDeviceStateWifiConfiguring));
        assert(!StateAllowsSfx(kDeviceStateConnecting));
        assert(!StateAllowsSfx(kDeviceStateListening));
        assert(!StateAllowsSfx(kDeviceStateSpeaking));
        assert(StateAllowsSfx(kDeviceStateActivating));  // PR #58: TAMA sounds while activating
        assert(!StateAllowsSfx(kDeviceStateNotifying));
        assert(!StateAllowsSfx(kDeviceStateUpgrading));
        assert(!StateAllowsSfx(kDeviceStateAudioTesting));
        assert(!StateAllowsSfx(kDeviceStateFatalError));
        assert(!StateAllowsSfx(kDeviceStateUnknown));

        // facing.txt: first word, case ignored, BOM / blanks skipped.
        assert(P("right\n") == Facing::kRight);
        assert(P("  LEFT\r\n") == Facing::kLeft);
        assert(P("\xEF\xBB\xBFRight") == Facing::kRight);
        assert(P("l") == Facing::kLeft && P("R") == Facing::kRight);
        assert(P("left-facing") == Facing::kLeft);
        assert(P("") == Facing::kUnknown && P("up") == Facing::kUnknown && P("lefty") == Facing::kUnknown);
        assert(P("rightward") == Facing::kUnknown);
        assert(tama::ParseFacing(nullptr, 0) == Facing::kUnknown);
        // Folder marker, else root marker, else left (pre-PR #32 conversions).
        assert(tama::FacesLeft(Facing::kRight, Facing::kLeft) == false);
        assert(tama::FacesLeft(Facing::kLeft, Facing::kRight) == true);
        assert(tama::FacesLeft(Facing::kUnknown, Facing::kRight) == false);
        assert(tama::FacesLeft(Facing::kUnknown, Facing::kUnknown) == true);
        // Mirror only when the art faces the other way.
        assert(!tama::MirrorFor(false, false) && tama::MirrorFor(true, false));
        assert(tama::MirrorFor(false, true) && !tama::MirrorFor(true, true));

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
        self.assertIn("lv_obj_set_height(mood_label_, LV_SIZE_CONTENT)", page)
        self.assertIn("lv_obj_get_height(mood_label_)", page)
        self.assertIn("1 + badge_h + 4", page)
        self.assertNotIn("lv_obj_set_pos(chat_scroll_, 6, 24)", page)

    def test_mood_badge_is_calm(self):
        display = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        page = display.split("void CyberdeckDisplay::BuildAnyaPage(", 1)[1].split("\n}\n", 1)[0]
        # Back-and-forth scroll at a slow, configured speed (no fast circular loop).
        self.assertIn("lv_label_set_long_mode(mood_label_, LV_LABEL_LONG_SCROLL);", page)
        self.assertNotIn("lv_label_set_long_mode(mood_label_, LV_LABEL_LONG_SCROLL_CIRCULAR)", page)
        self.assertIn("MOOD_SCROLL_PX_PER_S", page)
        # Each mood is held a minimum time before the badge changes.
        self.assertIn("MOOD_BADGE_DWELL_MS", display)
        self.assertIn("mood_changed_us_ = now;", display)
        config = (BOARD / "config.h").read_text(encoding="utf-8")
        speed = int(re.search(r"#define MOOD_SCROLL_PX_PER_S (\d+)", config).group(1))
        dwell = int(re.search(r"#define MOOD_BADGE_DWELL_MS (\d+)", config).group(1))
        per_px = int(re.search(r"#define SUBTITLE_SCROLL_MS_PER_PX (\d+)", config).group(1))
        self.assertLessEqual(speed, 20)
        self.assertGreaterEqual(dwell, 1000)
        self.assertGreaterEqual(per_px, 60)  # <= ~16 px/s subtitle glide (was 25 px/s)
        self.assertIn("SUBTITLE_SCROLL_MS_PER_PX", display)

    def test_tama_sfx_not_idle_only(self):
        display = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        sfx = display.split("tama_page_.SetSfx(", 1)[1].split("\n    });\n", 1)[0]
        self.assertIn("cyberdeck::StateAllowsSfx(app.GetDeviceState())", sfx)
        self.assertNotIn("!= kDeviceStateIdle", sfx)
        self.assertNotIn("SetChirp", display)
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        for kind in ("Sfx::kPet", "Sfx::kButton", "Sfx::kAlert", "Sfx::kHit", "Sfx::kWin", "Sfx::kLose"):
            self.assertIn(kind, page)

    def test_tama_art_facing(self):
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        # Habitat: art faces face_left_ (the side food is drawn on).
        self.assertIn("MirrorFor(face_left_, pet_art_left_)", page)
        # Battle (PR #36 DrawActor): the pet side faces right toward the foes,
        # the foes face left toward the pet, whichever way their art faces.
        actor = page.split("void TamaPage::DrawActor(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("art_left = pet_art_left_;", actor)
        self.assertIn("art_left = foe_art_left_;", actor)
        self.assertIn("MirrorFor(!mine, art_left)", actor)
        self.assertIn("const bool mine = actor == vs::kPet || actor == vs::kAlly;", actor)
        cache = (BOARD / "tama_cache.cc").read_text(encoding="utf-8")
        self.assertIn('"/%s/facing.txt"', cache)
        self.assertIn('TAMA_SPRITE_ROOT "/facing.txt"', cache)
        purity = [l for l in (BOARD / "sprite_facing.h").read_text().splitlines() if l.startswith("#include")]
        self.assertEqual(purity, ["#include <cctype>", "#include <cstddef>"])

    def test_wifi_off_pauses_pairing_and_hides_icon(self):
        board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        apply = board.split("void ApplyWifi(bool on) {", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("esp_timer_stop(connect_timer_)", apply)
        self.assertIn("wifi.StopConfigAp()", apply)
        self.assertIn("in_config_mode_ = false;", apply)
        self.assertIn("wifi.StopStation()", apply)
        self.assertIn("TryWifiConnect()", apply)  # ON resumes (reconnect or pairing portal)
        icon = board.split("const char* GetNetworkStateIcon() override {", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("wifi_enabled", icon)
        self.assertIn('return "";', icon)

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

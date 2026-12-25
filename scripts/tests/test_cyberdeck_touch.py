"""Host tests for the Cyberdeck touch path and TAMA icon bar (PR #33):
touch_filter.h (ghost (0, 0) / out-of-range points, failed reads, two-sample
press confirmation at 100 Hz, single-sample confirmation at the 80 ms locked
poll, jump hold) and the icon bar's non-overlapping, non-bubbling hitboxes."""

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

TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include "touch_filter.h"

    using cyberdeck::TouchFilter;
    using S = TouchFilter::Sample;

    static void Frame(uint8_t* b, int n, int x, int y) {
        for (int i = 0; i < 32; i++) b[i] = 0;
        b[1] = static_cast<uint8_t>(n);
        b[2] = static_cast<uint8_t>((x >> 8) & 0x0f);
        b[3] = static_cast<uint8_t>(x & 0xff);
        b[4] = static_cast<uint8_t>((y >> 8) & 0x0f);
        b[5] = static_cast<uint8_t>(y & 0xff);
    }

    int main() {
        uint8_t b[32];
        int x = -1, y = -1;
        // Decode: a real point, no touch, ghosts.
        Frame(b, 1, 300, 140);
        assert(TouchFilter::Decode(true, b, x, y) == S::kTouch && x == 300 && y == 140);
        Frame(b, 0, 0, 0);
        assert(TouchFilter::Decode(true, b, x, y) == S::kNone);
        Frame(b, 1, 0, 0);
        assert(TouchFilter::Decode(true, b, x, y) == S::kGlitch);   // (0, 0) = the ANYA tab corner
        Frame(b, 1, 700, 50);
        assert(TouchFilter::Decode(true, b, x, y) == S::kGlitch);   // X past 639
        Frame(b, 1, 100, 200);
        assert(TouchFilter::Decode(true, b, x, y) == S::kGlitch);   // Y past 171
        Frame(b, 9, 100, 100);
        assert(TouchFilter::Decode(true, b, x, y) == S::kGlitch);   // garbage count
        Frame(b, 1, 100, 100);
        assert(TouchFilter::Decode(false, b, x, y) == S::kGlitch);  // failed read
        assert(TouchFilter::Decode(true, nullptr, x, y) == S::kGlitch);

        // 100 Hz: a press needs two close samples (one ghost frame never presses).
        {
            TouchFilter f;
            uint32_t t = 0;
            assert(!f.Step(t, S::kNone).pressed);
            assert(!f.Step(t += 10, S::kTouch, 30, 10).pressed);  // lone sample on the tab bar
            assert(!f.Step(t += 10, S::kNone).pressed);
            assert(!f.Step(t += 10, S::kTouch, 100, 150).pressed);
            TouchFilter::Out o = f.Step(t += 10, S::kTouch, 102, 151);
            assert(o.pressed && o.x == 102 && o.y == 151);
            // Ghosts mid-press keep the press and its point.
            o = f.Step(t += 10, S::kGlitch);
            assert(o.pressed && o.x == 102);
            o = f.Step(t += 10, S::kGlitch);
            assert(o.pressed);
            o = f.Step(t += 10, S::kTouch, 104, 151);
            assert(o.pressed && o.x == 104);
            // A one-sample jump across the screen is held; it never moves the point.
            o = f.Step(t += 10, S::kTouch, 600, 8);
            assert(o.pressed && o.x == 104 && o.y == 151);
            o = f.Step(t += 10, S::kTouch, 106, 152);
            assert(o.pressed && o.x == 106);
            // ... but a real fast move (confirmed by the next sample) is followed.
            assert(f.Step(t += 10, S::kTouch, 400, 60).x == 106);
            o = f.Step(t += 10, S::kTouch, 404, 62);
            assert(o.pressed && o.x == 404 && o.y == 62);
            // Release, then three failed reads in a row also end a press.
            assert(!f.Step(t += 10, S::kNone).pressed);
            f.Step(t += 10, S::kTouch, 200, 100);
            assert(f.Step(t += 10, S::kTouch, 200, 100).pressed);
            assert(f.Step(t += 10, S::kGlitch).pressed);
            assert(f.Step(t += 10, S::kGlitch).pressed);
            assert(!f.Step(t += 10, S::kGlitch).pressed);
            // Two far-apart single samples don't confirm each other.
            TouchFilter g;
            g.Step(0, S::kNone);
            assert(!g.Step(10, S::kTouch, 30, 10).pressed);
            assert(!g.Step(20, S::kTouch, 300, 150).pressed);
            assert(g.Step(30, S::kTouch, 301, 150).pressed);
        }
        // Locked poll (80 ms): one sample presses, so ~80 ms taps still unlock.
        {
            TouchFilter f;
            uint32_t t = 0;
            f.Step(t, S::kNone);
            TouchFilter::Out o = f.Step(t += 80, S::kTouch, 320, 90);
            assert(o.pressed && o.x == 320);
            assert(!f.Step(t += 80, S::kNone).pressed);
            assert(f.Step(t += 80, S::kTouch, 322, 92).pressed);
            assert(!f.Step(t += 80, S::kNone).pressed);
        }
        printf("touch ok\n");
        return 0;
    }
    """
)


def compiler():
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    return shlex.split(cxx) if cxx else None


class CyberdeckTouchTest(unittest.TestCase):
    def test_touch_filter(self):
        cxx = compiler()
        if cxx is None:
            self.skipTest("no C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(TEST)
            exe = Path(tmp) / "t"
            subprocess.run(cxx + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src), "-o",
                                  str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("touch ok", out.stdout)

    def test_filter_is_pure_and_wired(self):
        incs = [l for l in (BOARD / "touch_filter.h").read_text().splitlines() if l.startswith("#include")]
        self.assertEqual(incs, ["#include <cstdint>", "#include <cstdlib>"])
        board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        cb = board.split("static void TouchReadCallback(", 1)[1].split("\n    }\n", 1)[0]
        self.assertIn("cyberdeck::TouchFilter::Decode(ok, buf, raw_x, raw_y)", cb)
        self.assertIn("filter.Step(", cb)
        # A failed read no longer forces a release (that split a press in two).
        self.assertNotIn("data->state = LV_INDEV_STATE_RELEASED;\n            return;", cb)

    def test_icon_bar_hitboxes(self):
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        w = int(re.search(r"constexpr int kIconW = (\d+);", page).group(1))
        ext = page.split("constexpr int kIconExtClick = ", 1)[1].split(";", 1)[0]
        self.assertEqual(ext.strip(), "(kIconW - (kIconW - 2)) / 2")
        # tile (kIconW - 2) + 2 * ext == the 44 px pitch: columns meet, never overlap.
        self.assertEqual((w - 2) + 2 * ((w - (w - 2)) // 2), w)
        self.assertGreaterEqual(w, 44)
        bar = page.split("void TamaPage::BuildIconBar(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("lv_obj_set_ext_click_area(btn, kIconExtClick)", bar)
        self.assertNotIn("lv_obj_set_ext_click_area(btn, 6)", bar)
        for flag in ("LV_OBJ_FLAG_GESTURE_BUBBLE", "LV_OBJ_FLAG_SCROLL_CHAIN"):
            self.assertIn(f"lv_obj_remove_flag(btn, {flag})", bar)
        build = page.split("void TamaPage::Build(lv_obj_t* page) {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("lv_obj_remove_flag(page, LV_OBJ_FLAG_GESTURE_BUBBLE)", build)
        self.assertIn("lv_obj_remove_flag(panel_list_, LV_OBJ_FLAG_SCROLL_CHAIN)", build)
        # The bar fills the page under the habitat (116 + 34 = 150).
        bar_y = int(re.search(r"constexpr int kBarY = (\d+);", page).group(1))
        icon_h = int(re.search(r"constexpr int kIconH = (\d+);", page).group(1))
        self.assertEqual(bar_y + icon_h, 150)

    def test_panel_switch_is_light(self):
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        # No whole-screen layout per row; rows measure their info text instead.
        add = page.split("lv_obj_t* TamaPage::AddButton(", 1)[1].split("\n}\n", 1)[0]
        self.assertNotIn("lv_obj_update_layout", add)
        self.assertIn("lv_text_get_size", add)
        # The icon highlight renders before the (deferred) panel rebuild.
        show = page.split("void TamaPage::ShowScreen(Screen screen) {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("lv_async_call", show)
        self.assertIn("rebuild_queued_", show)


if __name__ == "__main__":
    unittest.main()

"""Host tests for the Cyberdeck touch path and TAMA icon bar (PRs #33 / #34):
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
    #include "lock_gesture.h"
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

    // One locked poll (80 ms) through Decode + Step + the double-tap detector,
    // the way the board read callback and OnWakeCatcherPressed chain them.
    struct LockedRig {
        TouchFilter f;
        DoubleTapDetector d{500000, 45, 50000, 800000};
        bool was = false;
        int unlocks = 0, firsts = 0;
        void Poll(int64_t t_ms, bool ok, int n, int x, int y) {
            uint8_t b[32];
            Frame(b, n, x, y);
            int rx = 0, ry = 0;
            S s = TouchFilter::Decode(ok, b, rx, ry, true);
            TouchFilter::Out o = f.Step(s, rx, ry, true);
            if (o.pressed && !was) d.Down(t_ms * 1000, o.x, o.y);
            if (!o.pressed && was) {
                auto r = d.Up(t_ms * 1000);
                if (r == DoubleTapDetector::kDoubleTap) unlocks++;
                if (r == DoubleTapDetector::kFirstTap) firsts++;
            }
            was = o.pressed;
        }
    };

    int main() {
        uint8_t b[32];
        int x = -1, y = -1;
        // Decode, unlocked: a real point, no touch, ghosts.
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
        // Decode, locked: pass-through like the pre-PR #33 read.
        Frame(b, 1, 0, 0);
        assert(TouchFilter::Decode(true, b, x, y, true) == S::kTouch && x == 0 && y == 0);
        Frame(b, 1, 700, 200);
        assert(TouchFilter::Decode(true, b, x, y, true) == S::kTouch && x == 639 && y == 171);
        Frame(b, 9, 100, 100);
        assert(TouchFilter::Decode(true, b, x, y, true) == S::kNone);
        assert(TouchFilter::Decode(false, b, x, y, true) == S::kNone);

        // Unlocked (10 ms poll): a press needs two close samples.
        {
            TouchFilter f;
            assert(!f.Step(S::kNone).pressed);
            assert(!f.Step(S::kTouch, 30, 10).pressed);  // lone sample on the tab bar
            assert(!f.Step(S::kNone).pressed);
            assert(!f.Step(S::kTouch, 100, 150).pressed);
            TouchFilter::Out o = f.Step(S::kTouch, 102, 151);
            assert(o.pressed && o.x == 102 && o.y == 151);
            // A (0, 0) ghost mid-press keeps the press and its point (never the ANYA tab).
            Frame(b, 1, 0, 0);
            int gx = 0, gy = 0;
            o = f.Step(TouchFilter::Decode(true, b, gx, gy), gx, gy);
            assert(o.pressed && o.x == 102 && o.y == 151);
            o = f.Step(S::kGlitch);
            assert(o.pressed);
            o = f.Step(S::kTouch, 104, 151);
            assert(o.pressed && o.x == 104);
            // A one-sample jump across the screen is held; it never moves the point.
            o = f.Step(S::kTouch, 600, 8);
            assert(o.pressed && o.x == 104 && o.y == 151);
            o = f.Step(S::kTouch, 106, 152);
            assert(o.pressed && o.x == 106);
            // ... but a real fast move (confirmed by the next sample) is followed.
            assert(f.Step(S::kTouch, 400, 60).x == 106);
            o = f.Step(S::kTouch, 404, 62);
            assert(o.pressed && o.x == 404 && o.y == 62);
            // Release, then three failed reads in a row also end a press.
            assert(!f.Step(S::kNone).pressed);
            f.Step(S::kTouch, 200, 100);
            assert(f.Step(S::kTouch, 200, 100).pressed);
            assert(f.Step(S::kGlitch).pressed);
            assert(f.Step(S::kGlitch).pressed);
            assert(!f.Step(S::kGlitch).pressed);
            // An unlocked lone (0, 0) frame never presses.
            TouchFilter g;
            Frame(b, 1, 0, 0);
            for (int i = 0; i < 3; i++) {
                int zx = 0, zy = 0;
                assert(!g.Step(TouchFilter::Decode(true, b, zx, zy), zx, zy).pressed);
            }
            // Two far-apart single samples don't confirm each other.
            assert(!g.Step(S::kNone).pressed);
            assert(!g.Step(S::kTouch, 30, 10).pressed);
            assert(!g.Step(S::kTouch, 300, 150).pressed);
            assert(g.Step(S::kTouch, 301, 150).pressed);
        }
        // Locked: press and release on the sample that shows them; no hold.
        {
            TouchFilter f;
            TouchFilter::Out o = f.Step(S::kTouch, 320, 90, true);
            assert(o.pressed && o.x == 320);
            assert(!f.Step(S::kNone, 0, 0, true).pressed);  // a failed read decodes to kNone
            assert(f.Step(S::kTouch, 322, 92, true).pressed);
            // Unlocking resets the state: the next unlocked sample alone doesn't press.
            assert(!f.Step(S::kTouch, 322, 92, false).pressed);
            assert(f.Step(S::kTouch, 322, 92, false).pressed);
            // Locking again resets too.
            assert(!f.Step(S::kNone, 0, 0, true).pressed);
        }
        // Double-tap unlock at the 80 ms locked poll, end to end.
        {
            LockedRig r;  // clean taps
            r.Poll(0, true, 0, 0, 0);
            r.Poll(80, true, 1, 300, 90);
            r.Poll(160, true, 0, 0, 0);
            r.Poll(240, true, 1, 305, 92);
            r.Poll(320, true, 0, 0, 0);
            assert(r.firsts == 1 && r.unlocks == 1);
        }
        {
            LockedRig r;  // a failed read in the gap between tap 1 and tap 2 (the PR #33 regression)
            r.Poll(0, true, 1, 300, 90);
            r.Poll(80, false, 0, 0, 0);     // read failed right after the lift
            r.Poll(160, true, 1, 302, 91);  // tap 2
            r.Poll(240, true, 0, 0, 0);
            assert(r.unlocks == 1);
        }
        {
            LockedRig r;  // garbage count after the lift, then tap 2
            r.Poll(0, true, 1, 300, 90);
            r.Poll(80, true, 9, 0, 0);
            r.Poll(160, true, 1, 300, 90);
            r.Poll(240, false, 0, 0, 0);
            assert(r.unlocks == 1);
        }
        {
            LockedRig r;  // a (0, 0) frame while a locked tap is down still counts as the touch
            r.Poll(0, true, 1, 300, 90);
            r.Poll(80, true, 1, 0, 0);
            r.Poll(160, true, 0, 0, 0);
            r.Poll(240, true, 1, 301, 90);
            r.Poll(320, true, 0, 0, 0);
            assert(r.unlocks == 1);
        }
        {
            LockedRig r;  // a single tap never unlocks
            r.Poll(0, true, 1, 300, 90);
            r.Poll(80, true, 0, 0, 0);
            r.Poll(1000, true, 0, 0, 0);
            assert(r.unlocks == 0 && r.firsts == 1);
        }
        {
            // Why PR #33 broke it: the UI filter's glitch hold at 80 ms kept tap 1
            // "down" through the gap, so the two taps merged into one press.
            TouchFilter f;
            DoubleTapDetector d{500000, 45, 50000, 800000};
            bool was = false;
            int unlocks = 0;
            const S seq[] = {S::kTouch, S::kTouch, S::kGlitch, S::kTouch, S::kTouch, S::kGlitch,
                             S::kGlitch, S::kGlitch};
            int64_t t = 0;
            for (S s : seq) {
                TouchFilter::Out o = f.Step(s, 300, 90, false);
                if (o.pressed && !was) d.Down(t * 1000, o.x, o.y);
                if (!o.pressed && was && d.Up(t * 1000) == DoubleTapDetector::kDoubleTap) unlocks++;
                was = o.pressed;
                t += 80;
            }
            assert(unlocks == 0);
        }
        // Reject reasons for the serial log.
        {
            DoubleTapDetector d{500000, 45, 50000, 800000};
            assert(d.Up(0) == DoubleTapDetector::kNone && d.why() == DoubleTapDetector::kWhyNoPress);
            d.Down(0, 10, 10);
            assert(d.Up(900000) == DoubleTapDetector::kNone && d.why() == DoubleTapDetector::kWhyHeldTooLong);
            d.Down(1000000, 10, 10);
            assert(d.Up(1080000) == DoubleTapDetector::kFirstTap && d.why() == DoubleTapDetector::kWhyFresh);
            d.Down(1200000, 300, 10);
            assert(d.Up(1280000) == DoubleTapDetector::kFirstTap && d.why() == DoubleTapDetector::kWhyTooFar);
            d.Down(2000000, 300, 10);
            assert(d.Up(2080000) == DoubleTapDetector::kFirstTap && d.why() == DoubleTapDetector::kWhyTooLate);
            d.Down(2200000, 300, 10);
            assert(d.Up(2280000) == DoubleTapDetector::kDoubleTap && d.why() == DoubleTapDetector::kWhyDouble);
            assert(DoubleTapDetector::WhyName(DoubleTapDetector::kWhyBounce)[0] != '-');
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
        self.assertIn("cyberdeck::TouchFilter::Decode(ok, buf, raw_x, raw_y, locked)", cb)
        self.assertIn("filter.Step(sample, raw_x, raw_y, locked)", cb)
        # The lock flag is the display's real state, not a guess from the poll gap.
        self.assertIn("CyberdeckPower::GetInstance().touch_locked()", cb)
        self.assertIn("Touch(locked): press", cb)
        self.assertIn("Touch(locked): release", cb)
        self.assertNotIn("kSlowPollMs", (BOARD / "touch_filter.h").read_text())
        disp = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        enter = disp.split("void CyberdeckDisplay::EnterSleep(", 1)[1].split("\n}\n", 1)[0]
        self.assertLess(enter.index("SetTouchLocked(true)"), enter.index("SetTouchReadPeriod(LOCK_TOUCH_READ_MS)"))
        exit_ = disp.split("void CyberdeckDisplay::ExitSleepLocked(", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("SetTouchLocked(false)", exit_)
        self.assertIn("Lock: tap rejected (%s)", disp)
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

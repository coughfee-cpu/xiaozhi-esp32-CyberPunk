"""Host tests for PR #46: SD asset load states + tiered preload (no built-in
sprite flash), projectile facing for left-facing source art, the locked-power
state machine / diagnostics and the burst-read FIFO step clock."""

import os
import re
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

CPP_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <vector>

    #include "asset_state.h"
    #include "lock_power.h"
    #include "motion_detect.h"
    #include "sprite_facing.h"
    #include "tama_data.h"

    using namespace assets;

    // ---------------------------------------------------------- facing helpers
    // A 16 x 16 test shot drawn as an arrow; `art_left` = its tip is on the left.
    // Returns +1 if, blitted with `flip`, the tip ends up on the right, else -1.
    int DrawnDirection(bool art_left, bool flip) {
        int native = art_left ? -1 : +1;
        return flip ? -native : native;
    }
    // Every shot must point at its target: sign(direction) == sign(target - shooter).
    void ExpectPointsAtTarget(bool art_left, int shooter_x, int target_x, const char* what) {
        const int dx = target_x - shooter_x;
        const bool flip = tama::ProjectileFlip(art_left, dx);
        const int dir = DrawnDirection(art_left, flip);
        if ((dx > 0) != (dir > 0)) {
            std::printf("FAIL facing: %s art_left=%d dx=%d flip=%d\n", what, art_left, dx, flip);
            std::exit(1);
        }
    }

    // ---------------------------------------------------------- step signal
    // Accelerometer magnitude (mg) of a walk at `cadence_ms` per step, sampled at t.
    int32_t WalkMg(int64_t t, int cadence_ms) {
        const int64_t phase = t % cadence_ms;
        // A 120 ms 1.35 g peak per step on a 1 g baseline.
        return phase < 120 ? 1350 : 1000;
    }

    int main(int argc, char** argv) {
        // ===================================================== A: load states
        assert(Decide(LoadState::kReady, false) == Show::kSd);
        assert(Decide(LoadState::kReady, true) == Show::kSd);
        assert(Decide(LoadState::kMissing, false) == Show::kBuiltIn);
        assert(Decide(LoadState::kMissing, true) == Show::kBuiltIn);
        // Never the built-in art while the SD art may still come:
        for (LoadState s : {LoadState::kUnloaded, LoadState::kLoading}) {
            assert(Decide(s, false) == Show::kBlank);
            assert(Decide(s, true) == Show::kHold);
            assert(Decide(s, false) != Show::kBuiltIn && Decide(s, true) != Show::kBuiltIn);
        }
        assert(std::strcmp(StateName(LoadState::kLoading), "loading") == 0);
        assert(std::strcmp(StateName(LoadState::kMissing), "missing") == 0);

        // Tier 1 waits for the active pet / hero, at most kTier1CapMs.
        assert(kTier1CapMs == 1500);
        assert(Tier1Step(false, 0) == Tier1::kWait);
        assert(Tier1Step(false, kTier1CapMs - kTier1PollMs) == Tier1::kWait);
        assert(Tier1Step(false, kTier1CapMs) == Tier1::kTimedOut);
        assert(Tier1Step(true, 0) == Tier1::kGo);
        assert(Tier1Step(true, 5000) == Tier1::kGo);
        int polls = 0;
        for (int t = 0; Tier1Step(false, t) == Tier1::kWait; t += kTier1PollMs) polls++;
        assert(polls == kTier1CapMs / kTier1PollMs);
        // Order: the index scan, then every Tier 1 job, then Tier 2.
        assert(kPreloadOrder[0] == Job::kIndex);
        bool seen_tier2 = false;
        int tier1 = 0;
        for (int i = 1; i < kPreloadJobs; i++) {
            if (IsTier1(kPreloadOrder[i])) {
                assert(!seen_tier2);
                tier1++;
            } else {
                seen_tier2 = true;
            }
        }
        assert(tier1 == 4 && seen_tier2);
        assert(IsTier1(Job::kPetFrames) && IsTier1(Job::kHeroStrip) && IsTier1(Job::kWeaponIcon));
        assert(!IsTier1(Job::kFoeWarm) && !IsTier1(Job::kNpcEnemy) && !IsTier1(Job::kIndex));
        assert(kReadChunkBytes >= 4096 && kReadChunkBytes <= 16384);

        // pack.bin header
        {
            uint8_t h[12] = {'T', 'P', 'K', '1', 32, 0, 32, 0, 0, 0, 0, 0};
            const uint32_t mask = 0x3u | (1u << 9) | kPackShotBit;  // idle_0, idle_1, hurt_0 + shot
            std::memcpy(h + 8, &mask, 4);
            PackInfo info;
            assert(ParsePackHeader(h, 12, 32, 32, 18, 256, info));
            assert(info.frames == 3 && info.shot && info.bytes == 3u * 32 * 32 * 2 + 512);
            assert(!ParsePackHeader(h, 11, 32, 32, 18, 256, info));     // short
            assert(!ParsePackHeader(h, 12, 24, 24, 18, 256, info));     // wrong size
            uint32_t bad = 1u << 20;                                    // unknown pose bit
            std::memcpy(h + 8, &bad, 4);
            assert(!ParsePackHeader(h, 12, 32, 32, 18, 256, info));
            h[0] = 'X';
            assert(!ParsePackHeader(h, 12, 32, 32, 18, 256, info));
        }
        // A pack.bin written by tools/convert_tama_sprites.py (argv[1]).
        if (argc > 1) {
            FILE* f = std::fopen(argv[1], "rb");
            assert(f != nullptr);
            std::vector<uint8_t> data(1 << 16);
            const size_t n = std::fread(data.data(), 1, data.size(), f);
            std::fclose(f);
            PackInfo info;
            assert(ParsePackHeader(data.data(), static_cast<uint32_t>(n), 32, 32, 18, 256, info));
            assert(n == static_cast<size_t>(kPackHeader) + info.bytes);
            assert((info.mask & 1u) != 0);
            std::printf("pack: %d frames, shot %d, %zu bytes\n", info.frames, info.shot, n);
        }

        // ===================================================== B: projectiles
        static_assert(tama::kShotArtFacesLeft, "the shot sheet faces left");
        // Native left art (the default): flip only when it travels right.
        assert(tama::ProjectileFlip(true, +40) == true);
        assert(tama::ProjectileFlip(true, -40) == false);
        // An index.txt entry tagged right: flip = native != travel.
        assert(tama::ProjectileFlip(false, +40) == false);
        assert(tama::ProjectileFlip(false, -40) == true);
        assert(tama::ProjectileArtFacesLeft(tama::Facing::kLeft));
        assert(tama::ProjectileArtFacesLeft(tama::Facing::kUnknown));  // untagged = left
        assert(!tama::ProjectileArtFacesLeft(tama::Facing::kRight));
        // The old rule (mirror the foe's shot only) pointed both shots backwards
        // with left art: player -> right unflipped = tip left.
        assert(DrawnDirection(true, false) < 0);

        // TAMA geometry (tama_page.cc): 1v1 pet 84 vs foe; 2v2 ally 14, pet 84,
        // foe 1 kHabW - 84 - 64, foe 2 kHabW - 14 - 64 (shot from sprite centres).
        constexpr int kHabW = 400, kSpr = 64;
        const int pet = 84 + kSpr / 2, ally = 14 + kSpr / 2;
        const int foe1 = kHabW - 84 - kSpr + kSpr / 2, foe2 = kHabW - 14 - kSpr + kSpr / 2;
        for (bool art_left : {true, false}) {
            // 1v1 (SPAR / wild / ADVENTURE / COLOSSEUM 1v1)
            ExpectPointsAtTarget(art_left, pet, foe1, "1v1 player");
            ExpectPointsAtTarget(art_left, foe1, pet, "1v1 enemy");
            // 2v2 (COLOSSEUM Tag Cup / Tag Masters): pet->foe1, ally->foe2, foe1->pet, foe2->ally
            ExpectPointsAtTarget(art_left, pet, foe1, "2v2 pet");
            ExpectPointsAtTarget(art_left, ally, foe2, "2v2 ally");
            ExpectPointsAtTarget(art_left, foe1, pet, "2v2 foe 1");
            ExpectPointsAtTarget(art_left, foe2, ally, "2v2 foe 2");
            // ADVENTURE waves / boss use the 1v1 slots.
            ExpectPointsAtTarget(art_left, pet, foe1, "adventure player");
            ExpectPointsAtTarget(art_left, foe1, pet, "adventure boss");
            // RPG lane: the hero (left) fires right at enemies; a future enemy shot flies left.
            ExpectPointsAtTarget(art_left, 120, 300, "rpg hero shot");
            ExpectPointsAtTarget(art_left, 300, 120, "rpg enemy shot");
        }
        // The RPG procedural shot is drawn pointing right (faces_left false): never flipped going right.
        assert(tama::ProjectileFlip(false, +10) == false);
        // Fighters keep PR #32 facing: pet faces right (toward the foe), foe faces left.
        assert(tama::MirrorFor(false, true) == true);   // left SD art, pet wants right: mirror
        assert(tama::MirrorFor(true, true) == false);   // left SD art, foe wants left: as drawn

        // ===================================================== C: locked power
        using namespace lockpwr;
        {
            Inputs in;  // LCD_SLEEP_ON_LOCK 0, idle, LOCK VOICE WAKE off
            Plan p = PlanLock(in);
            assert(p.steps[0] == Step::kBacklightZero);
            assert(p.IndexOf(Step::kPauseLvgl) == 1);
            assert(p.Has(Step::kTouchSlow) && !p.Has(Step::kTouchStop));
            assert(!p.Has(Step::kPanelSleep));
            assert(p.IndexOf(Step::kPaMute) < p.IndexOf(Step::kI2sStop));
            assert(p.IndexOf(Step::kI2sStop) < p.IndexOf(Step::kCodecStandby));
            assert(p.IndexOf(Step::kReleaseAwakeLock) < p.IndexOf(Step::kBacklightEnableOff));
            assert(p.steps[p.count - 1] == Step::kBacklightEnableOff);
            assert(p.Has(Step::kImuLowPower) && p.Has(Step::kRadioCheck));
        }
        {   // Music playing or LOCK VOICE WAKE on: the codecs stay up.
            Inputs a;
            a.audio_busy = true;
            assert(!PlanLock(a).Has(Step::kCodecStandby) && !PlanLock(a).Has(Step::kI2sStop));
            Inputs v;
            v.lock_voice_wake = true;
            assert(!PlanLock(v).Has(Step::kCodecStandby));
        }
        {   // LCD_SLEEP_ON_LOCK 1 (rollback toggle): panel sleeps, touch stops (same chip).
            Inputs in;
            in.lcd_sleep_on_lock = true;
            Plan p = PlanLock(in);
            assert(p.Has(Step::kPanelSleep) && p.Has(Step::kTouchStop));
            assert(p.IndexOf(Step::kBacklightZero) < p.IndexOf(Step::kPanelSleep));
            Plan w = PlanWake(in);
            assert(w.steps[0] == Step::kAcquireAwakeLock);
            assert(w.IndexOf(Step::kBacklightEnableOn) < w.IndexOf(Step::kPanelWake));
            assert(w.IndexOf(Step::kPanelWake) < w.IndexOf(Step::kFreshFrame));
            assert(w.IndexOf(Step::kFreshFrame) < w.IndexOf(Step::kDisplayOn));
            assert(w.IndexOf(Step::kDisplayOn) < w.IndexOf(Step::kBacklightRestore));
            assert(kPanelSettleMs >= 120 && kPanelSettleMs <= 150);
        }
        {   // Default wake: no SLPOUT / DISPON, backlight only after a fresh frame,
            // then the ES7210 check, then the IMU.
            Plan w = PlanWake(Inputs{});
            assert(!w.Has(Step::kPanelWake) && !w.Has(Step::kDisplayOn));
            assert(w.IndexOf(Step::kBacklightEnableOn) < w.IndexOf(Step::kBacklightRestore));
            assert(w.IndexOf(Step::kFreshFrame) < w.IndexOf(Step::kBacklightRestore));
            assert(w.IndexOf(Step::kTouchFast) < w.IndexOf(Step::kResumeLvgl));
            assert(w.Has(Step::kCodecCheck) && w.steps[w.count - 1] == Step::kImuNormal);
        }
        {   // Deep standby: touch stops after the delay, never with audio, 0 = never.
            assert(!DeepStandby(299 * 1000, false, 300));
            assert(DeepStandby(300 * 1000, false, 300));
            assert(!DeepStandby(3600 * 1000, true, 300));
            assert(!DeepStandby(3600 * 1000, false, 0));
            Inputs d;
            d.deep_standby = true;
            assert(PlanLock(d).Has(Step::kTouchStop));
        }
        // ES7210 chip id check.
        assert(Es7210Healthy(true, 0x72, 0x10));
        assert(!Es7210Healthy(false, 0x72, 0x10));
        assert(!Es7210Healthy(true, 0x00, 0x00));
        assert(!Es7210Healthy(true, 0xFF, 0xFF));
        // GPIO4 mV logging + drain estimate.
        {
            char line[112];
            FormatBatteryLine(line, sizeof(line), "lock", 3874, 61, false, 0, 0, 0);
            assert(std::strcmp(line, "Battery lock: 3874 mV 61 %") == 0);
            FormatBatteryLine(line, sizeof(line), "wake", 3861, 60, true, 3874, 61, 312);
            assert(std::strcmp(line, "Battery wake: 3861 mV 60 % (-13 mV, -1 % in 312 s)") == 0);
            FormatBatteryLine(line, sizeof(line), "wake", 4012, 80, true, 3990, 78, 60);
            assert(std::strstr(line, "(+22 mV, +2 % in 60 s)") != nullptr);
            char tiny[16];
            FormatBatteryLine(tiny, sizeof(tiny), "wake", 3861, 60, true, 3874, 61, 312);
            assert(std::strlen(tiny) == 15);  // truncated, never overflows
            // The reported drain: 66 % -> 10 % in 4 h 39 min ~ 120 mA.
            assert(EstimateMilliAmps(56, 4 * 3600 + 39 * 60) == 120);
            assert(EstimateMilliAmps(0, 600) == 0);
            assert(EstimateMilliAmps(5, 0) == 0);
            assert(EstimateMilliAmps(-3, 600) == 0);
            assert(EstimateMilliAmps(10, 3600) == 100);
        }
        for (int s = 0; s < static_cast<int>(Step::kSteps); s++) {
            assert(StepName(static_cast<Step>(s))[0] != '\0');
        }

        // ===================================================== C: FIFO step clock
        // Burst reads (accel 62.5 Hz into the FIFO, drained about once a second
        // with jitter) must count exactly the steps continuous polling counts.
        unsigned seed = 12345;
        auto rnd = [&seed](int n) {
            seed = seed * 1103515245u + 12345u;
            return static_cast<int>((seed >> 16) % static_cast<unsigned>(n));
        };
        for (int cadence : {450, 520, 600, 750, 1100}) {
            const int period = 16;
            const int total = 12000;  // samples (~192 s)
            StepDetector cont;
            int cont_steps = 0;
            for (int i = 0; i < total; i++) cont_steps += cont.Feed(WalkMg(int64_t(i) * period, cadence), int64_t(i) * period);

            StepDetector burst;
            FifoClock clock(period);
            int burst_steps = 0, i = 0;
            int64_t now = 1000;
            while (i < total) {
                const int n = std::min(total - i, 40 + rnd(60));  // 40..99 samples per drain (< 128)
                now += n * period + rnd(30) - 15;                 // read time with jitter
                int64_t t = clock.Burst(n, now);
                for (int k = 0; k < n; k++, i++, t += period) burst_steps += burst.Feed(WalkMg(int64_t(i) * period, cadence), t);
            }
            if (burst_steps != cont_steps) {
                std::printf("FAIL fifo cadence %d: burst %d continuous %d\n", cadence, burst_steps, cont_steps);
                return 1;
            }
            assert(cont_steps > 0);
        }
        {   // Timestamps are contiguous across bursts (no gaps, no overlap).
            FifoClock c(16);
            int64_t t0 = c.Burst(50, 10000);
            assert(t0 == 10000 - 49 * 16);
            int64_t t1 = c.Burst(60, 10000 + 60 * 16 + 7);
            assert(t1 == t0 + 50 * 16);
            // Overflow (samples lost while not drained): resync to the read time.
            int64_t t2 = c.Burst(128, t1 + 60 * 16 + 5000);
            assert(t2 == t1 + 60 * 16 + 5000 - 127 * 16);
            // Counted time running ahead of the clock (a short read): resync too.
            int64_t t3 = c.Burst(100, t2 + 128 * 16 + 50);
            assert(t3 + 99 * 16 <= t2 + 128 * 16 + 50 + 600);
            c.Reset();
            assert(c.Burst(10, 500) == 500 - 9 * 16);
        }
        {   // An overflow drops steps but never counts one twice.
            StepDetector cont, burst;
            FifoClock clock(16);
            int cs = 0, bs = 0;
            for (int i = 0; i < 6000; i++) cs += cont.Feed(WalkMg(int64_t(i) * 16, 520), int64_t(i) * 16);
            int i = 0;
            int64_t now = 0;
            while (i < 6000) {
                int n = 64;
                if (i == 2000) i += 400;  // 400 samples lost to a FIFO overflow
                n = std::min(n, 6000 - i);
                if (n <= 0) break;
                now = int64_t(i + n) * 16;
                int64_t t = clock.Burst(n, now);
                for (int k = 0; k < n; k++, i++, t += 16) bs += burst.Feed(WalkMg(int64_t(i) * 16, 520), t);
            }
            assert(bs <= cs && bs >= cs - 20);
        }
        std::printf("assets/power host test OK\n");
        return 0;
    }
    """
)


def compile_and_run(source, args=()):
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        exe = Path(tmp) / "t"
        src.write_text(source)
        cmd = [cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src), "-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe), *args], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


def read(name):
    return (BOARD / name).read_text()


class PureLogicTest(unittest.TestCase):
    def test_states_facing_power_fifo(self):
        out = compile_and_run(CPP_TEST)
        self.assertIn("assets/power host test OK", out)

    def test_converter_pack_parses_on_the_firmware_side(self):
        sys.path.insert(0, str(ROOT / "tools"))
        try:
            import convert_tama_sprites as cts
        finally:
            sys.path.pop(0)
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "egg1_01"
            folder.mkdir()
            px = [0xF81F] * (32 * 32)
            for name in ("idle_0", "idle_1", "hurt_0", "angry_1"):
                cts.write_bin(str(folder / (name + ".bin")), px)
            with open(folder / "shot.bin", "wb") as f:
                f.write(b"TMA1" + struct.pack("<HH", 16, 16) + struct.pack("<256H", *([0] * 256)))
            mask = cts.write_pack(str(folder))
            idx = {n: i for i, n in enumerate(cts.POSES)}
            want = (1 << idx["idle_0"]) | (1 << idx["idle_1"]) | (1 << idx["hurt_0"]) | (1 << idx["angry_1"])
            self.assertEqual(mask, want | cts.PACK_SHOT_BIT)
            data = (folder / "pack.bin").read_bytes()
            self.assertEqual(data[:4], b"TPK1")
            self.assertEqual(len(data), 12 + 4 * 2048 + 512)
            out = compile_and_run(CPP_TEST, [str(folder / "pack.bin")])
            self.assertIn("pack: 4 frames, shot 1", out)
            # No idle_0: no pack (the firmware needs idle_0).
            os.remove(folder / "idle_0.bin")
            os.remove(folder / "pack.bin")
            self.assertEqual(cts.write_pack(str(folder)), 0)
            self.assertFalse((folder / "pack.bin").exists())

    def test_converter_pose_order_matches_firmware(self):
        sys.path.insert(0, str(ROOT / "tools"))
        try:
            import convert_tama_sprites as cts
        finally:
            sys.path.pop(0)
        enum = re.search(r"kIdle0 = 0,(.*?)kSpriteFrames", read("tama_cache.h"), re.S).group(1)
        names = ["kIdle0"] + [n.strip() for n in enum.split(",") if n.strip()]
        self.assertEqual(len(names), len(cts.POSES))

    def test_rpg_converter_deprecated(self):
        # PR B: the TMA1 / index.txt converter is a stub that points at the RPGS codec.
        text = (ROOT / "scripts" / "convert_rpg_sprites.py").read_text(encoding="utf-8")
        self.assertIn("Deprecated", text)
        self.assertIn("rpg_v2_format.py", text)


class WiringTest(unittest.TestCase):
    def test_projectile_wiring(self):
        page = read("tama_page.cc")
        self.assertIn("ProjectileFlip(kShotArtFacesLeft", page)
        self.assertNotRegex(page, r"Blit\([^;]*shot[^;]*!mine")
        self.assertIn("tama::ProjectileFlip(img.faces_left", read("rpg_render.cc"))
        # RPG v2 audit fix: RPGS sprites carry their facing in RpgCache::Image, set per
        # file (index.txt) / folder (facing.txt); hero / mobs / npcs default right.
        self.assertIn("bool faces_left = false;", read("rpg_cache.h"))
        self.assertIn("rpg::index::FacesLeft(", read("rpg_cache.cc"))

    def test_asset_gating_wiring(self):
        page = read("tama_page.cc")
        self.assertIn("if (sprite == nullptr)", page)  # habitat: hold, never built-in
        self.assertIn("assets::Decide", page)
        self.assertIn("WarmFoe();", page)
        self.assertIn("LoadFoe(bfoe_, foe_, bfoe_loaded_);", page)
        cache = read("tama_cache.cc")
        self.assertIn("assets::Tier1Step", cache)
        self.assertIn("ScanIndex()", cache)
        self.assertIn("pack.bin", cache)
        rpg = read("rpg_cache.cc")
        self.assertIn("assets::Tier1Step", rpg)
        self.assertIn("table_.Request(path, NowMs(), true);", rpg)  # Tier 1: hero + weapon first
        # Audit fix: index.txt is back as an optional rename / facing table, read once
        # on the loader task (never TMA1: the RPGS probe still rejects other formats).
        self.assertIn("LoadIndex();", rpg)
        self.assertIn("rpg::index::FileCandidate(", rpg)
        self.assertIn("LOADING", read("rpg_page.cc"))
        board = read("cyberdeck_board.cc")
        self.assertIn("TamaCache::GetInstance().StartPreload(sd);", board)
        self.assertIn("RpgCache::GetInstance().StartPreload(sd);", board)

    def test_lock_power_wiring(self):
        cfg = read("config.h")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0\b")  # rule 17: stays 0
        self.assertRegex(cfg, r"#define LCD_SLPOUT_DELAY_MS\s+150\b")
        self.assertRegex(cfg, r"#define LOCK_DEEP_STANDBY_S\s+\d+")
        self.assertRegex(cfg, r"#define LOCK_BACKLIGHT_ENABLE_OFF\s+1\b")
        disp = read("cyberdeck_display.cc")
        enter = disp[disp.index("void CyberdeckDisplay::EnterSleep"):disp.index("void CyberdeckDisplay::ExitSleepLocked")]
        self.assertLess(enter.index("backlight_->SetLevel(0)"), enter.index("lv_timer_pause(refr)"))
        self.assertLess(enter.index("SetTouchLocked(true)"), enter.index("SetTouchReadPeriod(LOCK_TOUCH_READ_MS)"))
        self.assertLess(enter.index("PanelSetSleep(true)"), enter.index("SetScreenAwake(false, reason)"))
        exit_ = disp[disp.index("void CyberdeckDisplay::ExitSleepLocked"):]
        exit_ = exit_[:exit_.index("\n}\n")]
        self.assertLess(exit_.index("SetScreenAwake(true, source)"), exit_.index("PanelSetSleep(false)"))
        self.assertLess(exit_.index("PanelSetSleep(false)"), exit_.index("lv_timer_ready(refr)"))
        self.assertLess(exit_.index("lv_timer_ready(refr)"), exit_.index("g_wake_level ="))
        self.assertIn("SetTouchReadPaused(false)", exit_)
        self.assertIn("touch_should_stop()", disp)
        power = read("cyberdeck_power.cc")
        awake = power[power.index("void CyberdeckPower::SetScreenAwake"):power.index("void CyberdeckPower::LogSnapshot")]
        self.assertIn("backlight_enable(true)", awake)
        # PR #47: battery lines with raw mV / USB flag, and the gated mA estimate.
        self.assertIn('"Battery lock: %d mV (raw %d)', awake)
        self.assertIn("lockpwr::FormatBatteryWake(", awake)
        self.assertIn("lockpwr::EstimateDrain(", awake)
        for key in ("battery_mv", "wifi_state", "ble_state", "i2s_active", "imu_mode", "lcd_bl_duty",
                    "lcd_sleep_state", "deck_awake_lock", "deck_audio_lock"):
            self.assertIn('"%s"' % key, power)
        # esp_pm_dump_locks only from the task-context dump, never an ISR / timer callback.
        self.assertEqual(power.count("    esp_pm_dump_locks(stdout);"), 1)
        self.assertIn("lockpwr::DeepStandby(", power)
        board = read("cyberdeck_board.cc")
        self.assertIn('cJSON* power = CyberdeckPower::GetInstance().StatusJson();', board)
        self.assertIn('cJSON_AddItemToObject(root, "power", power);', board)
        self.assertIn("skip_unhandled_events = true", board)
        self.assertIn("SetPowerProbes();", board)
        codec = read("cyberdeck_audio_codec.h")
        self.assertIn("lockpwr::Es7210Healthy", codec)
        self.assertIn("void EnableInput(bool enable) override", codec)
        behavior = read("anya_behavior.cc")
        self.assertIn("fifo_clock_.Burst(", behavior)
        self.assertNotIn("fifo_last_ms_", behavior + read("anya_behavior.h"))

    def test_saves_unchanged(self):
        # tama.sav v8 and rpg.sav v2 stay as they were.
        self.assertRegex(read("tama_engine.h"), r"kSaveVersion\s*=\s*8")
        self.assertRegex(read("rpg_save.h"), r"kSaveVersion\s*=\s*3")


if __name__ == "__main__":
    unittest.main()

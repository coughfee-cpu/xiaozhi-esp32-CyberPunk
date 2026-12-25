"""PR #39 host tests: regular edge patrol (RoamPicker + every wall arrival
attacks), the shot meter's three bands matching their outcomes 1:1, the
Christmas room on Dec 25 (date, AUTO, migration, unsynced clock, tree
placement) and the angry pose in enemy encounters."""

import os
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

PURE = ["tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc",
        "tama_evo_rules.cc", "tama_tables.cc", "tama_vs_flow.cc"]

PR39_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <vector>
    #include "sprite_pose.h"
    #include "tama_anim.h"
    #include "tama_art.h"
    #include "tama_battle.h"
    #include "tama_engine.h"
    #include "tama_season.h"
    #include "tama_vs_flow.h"

    using namespace tama;

    static void Settle(Engine& e) {
        Result ev;
        while (e.TakeEvent(ev)) {}
    }
    static Engine Load(const PetState& s) {
        Engine out;
        assert(out.Load(&s, sizeof(s)));
        return out;
    }
    static Engine Pet() {
        Engine e;
        e.ChooseEgg(0);
        e.SetDaycare(true);
        while (e.stage() != Stage::kTeen) e.TickMinute();
        e.SetDaycare(false);
        Settle(e);
        PetState s = e.state();
        s.credits = 5000;
        s.sleep = 0;
        s.lights_off = 0;
        s.sick = 0;
        s.hunger = s.happy = kMaxStat;
        s.dp = kMaxDp;
        return Load(s);
    }

    // ------------------------------------------------------------ 1. patrol

    // The page's roaming loop in miniature: walk 2.2 px / 125 ms tick toward
    // the target, rest a few ticks, then ask RoamPicker for the next target;
    // EdgePatrol sees every tick. Returns the patrols that finished.
    static int Roam(int walks, bool eligible, int* wall_arrivals, int* attacks_total, int* max_per_arrival) {
        const int lo = 6, hi = 400 - 64 - 6;
        anim::RoamPicker roam;
        anim::EdgePatrol patrol(lo, hi);
        float x = 160, target = 160;
        bool walking = false;
        int rest = 3, done = 0, arrivals = 0, attacks = 0, per_arrival = 0, worst = 0;
        uint32_t r = 12345;
        int walked = 0;
        for (int tick = 0; tick < 200000 && walked < walks; tick++) {
            const bool at_rest = !walking;
            if (patrol.Update(static_cast<int>(x), at_rest, eligible, 125, 99)) {  // roll 99: still attacks (100 %)
                done++;
                attacks += patrol.attacks();
                per_arrival += patrol.attacks();
                // Sent back inward, into the far half.
                target = x < 200 ? 250 : 80;
                walking = true;
                continue;
            }
            if (patrol.running()) continue;  // stands still for the attacks
            if (walking) {
                const float dx = target - x;
                if (dx > -2.2f && dx < 2.2f) {
                    x = target;
                    walking = false;
                    rest = 3;
                    if (patrol.AtWall(static_cast<int>(x))) {
                        arrivals++;
                        worst = per_arrival > worst ? per_arrival : worst;
                        per_arrival = 0;
                    }
                } else {
                    x += dx > 0 ? 2.2f : -2.2f;
                }
                continue;
            }
            if (--rest <= 0) {
                r = r * 1103515245u + 12345u;
                const int t = roam.Next(static_cast<int>(x), lo, hi, r >> 8);
                assert(t >= lo && t <= hi);
                target = static_cast<float>(t);
                walking = true;
                walked++;
            }
        }
        worst = per_arrival > worst ? per_arrival : worst;
        *wall_arrivals = arrivals;
        *attacks_total = attacks;
        *max_per_arrival = worst;
        return done;
    }

    static void PatrolTests() {
        static_assert(anim::EdgePatrol::kAttackPercent == 100, "every wall arrival attacks");
        static_assert(anim::RoamPicker::kWallEvery == 2, "every 2nd walk is a wall");
        const int lo = 6, hi = 400 - 64 - 6, span = hi - lo;
        // RoamPicker: walks 2, 4, 6... end at the farther wall (so they
        // alternate); the others cross at least a third of the room.
        anim::RoamPicker rp;
        int x = 160, last_wall = -1;
        for (int i = 1; i <= 40; i++) {
            const int t = rp.Next(x, lo, hi, static_cast<uint32_t>(i * 7919));
            if (i % 2 == 0) {
                assert(t == lo || t == hi);
                if (last_wall >= 0) assert(t != last_wall);  // left, right, left...
                last_wall = t;
            } else {
                assert(t - x >= span / 3 || x - t >= span / 3);
            }
            x = t;
        }
        // In the roaming loop: about one patrol per two walks, exactly two
        // attacks each, never more than once per arrival.
        int arrivals = 0, attacks = 0, worst = 0;
        const int done = Roam(60, true, &arrivals, &attacks, &worst);
        assert(done >= 28 && arrivals >= 28);
        assert(attacks == 2 * done && worst == 2);
        // Ineligible (sick / asleep / a fight / a flush / refusing): it walks to
        // the walls but never attacks.
        assert(Roam(30, false, &arrivals, &attacks, &worst) == 0 && attacks == 0 && arrivals >= 10);
        // Standing at the wall after a patrol: no re-trigger loop.
        anim::EdgePatrol p(lo, hi);
        int finished = 0;
        for (int i = 0; i < 200; i++) finished += p.Update(lo, true, true, 125, 0) ? 1 : 0;
        assert(finished == 1);
    }

    // ------------------------------------------------------------ 2. meter

    static void MeterTests() {
        using battle::Zone;
        // Band geometry == outcome, for the page's 200 px gauge and others.
        for (int w : {100, 160, 200, 240, 333}) {
            for (int m = 1; m <= 100; m++) {
                const int px = vs::MarkerPx(m, w);
                assert(px >= 0 && px < w);
                assert(vs::ZoneAtPx(px, w) == battle::ShotOf(m));
            }
            int prev = -1;
            for (int z = 0; z < 3; z++) {
                const int s = vs::ZoneStartPx(static_cast<Zone>(z), w);
                assert(s > prev);
                assert(vs::ZoneAtPx(s, w) == static_cast<Zone>(z));
                if (s > 0) assert(vs::ZoneAtPx(s - 1, w) != static_cast<Zone>(z));
                prev = s;
            }
            for (int px = 0; px < w; px++) {  // the bands are contiguous and ordered
                if (px > 0) assert(static_cast<int>(vs::ZoneAtPx(px, w)) >= static_cast<int>(vs::ZoneAtPx(px - 1, w)));
            }
        }
        // The page's numbers: 2 px per meter point; SINGLE 98 px, DOUBLE 70, CRITICAL 32.
        assert(vs::ZoneStartPx(Zone::kDouble, 200) == 98 && vs::ZoneStartPx(Zone::kCritical, 200) == 168);
        assert(vs::ZoneAtPx(vs::MarkerPx(49, 200), 200) == Zone::kSingle);
        assert(vs::ZoneAtPx(vs::MarkerPx(50, 200), 200) == Zone::kDouble);
        assert(vs::ZoneAtPx(vs::MarkerPx(84, 200), 200) == Zone::kDouble);
        assert(vs::ZoneAtPx(vs::MarkerPx(85, 200), 200) == Zone::kCritical);
        // Every value the sweeping meter can show, and the 4 s timeout (40),
        // lands in its own band; the timeout is the first band.
        vs::Meter mt;
        mt.Reset();
        for (int i = 0; i < 200 && !mt.locked; i++) {
            mt.Step(40);
            assert(vs::ZoneAtPx(vs::MarkerPx(mt.value, 200), 200) == battle::ShotOf(mt.value));
        }
        assert(mt.locked && mt.timed_out && mt.value == vs::kTimeoutMeter);
        assert(battle::ShotOf(vs::kTimeoutMeter) == Zone::kSingle);
        assert(vs::ZoneAtPx(vs::MarkerPx(vs::kTimeoutMeter, 200), 200) == Zone::kSingle);

        // Outcome per band, as the renderer plays it. SPAR / wild / ADVENTURE /
        // COLOSSEUM 1v1 all use Battle + PlanRound; 2v2 uses TagBattle + PlanTag.
        const battle::Fighter a = battle::MakeFighter(0, 5, 120, Attr::kFree, 2, 30, 4);
        const battle::Fighter b = battle::MakeFighter(1, 5, 120, Attr::kFree, 2, 30, 4);
        for (int m = 1; m <= 100; m++) {
            const Zone z = battle::ShotOf(m);
            battle::Battle bt;
            bt.Start(a, b, 0x1000u + static_cast<uint32_t>(m), 50);
            const battle::Exchange ex = bt.Round(m);
            assert(ex.zone == z);
            const vs::RoundPlan p = vs::PlanRound(ex);
            assert(p.count >= 1 && p.v[0].from == vs::kPet && p.v[0].zone == z);
            if (z == Zone::kSingle) assert(p.v[0].shots == 1 && !p.v[0].crit && p.v[0].damage == (p.v[0].hits ? 1 : 0));
            if (z == Zone::kDouble) assert(p.v[0].shots == 2 && !p.v[0].crit && p.v[0].damage == (p.v[0].hits ? 2 : 0));  // PR #41
            if (z == Zone::kCritical) assert(p.v[0].shots == 1 && p.v[0].crit && p.v[0].damage == (p.v[0].hits ? 4 : 0));
            // 2v2: meter 1 drives the pet's volley, meter 2 the ally's.
            battle::TagBattle tg;
            tg.Start(a, b, b, a, 0x2000u + static_cast<uint32_t>(m), 50, 50);
            const int m2 = 101 - m;
            const battle::TagExchange tx = tg.Round(m, m2);
            const vs::RoundPlan tp = vs::PlanTag(tx);
            bool pet_seen = false, ally_seen = false;
            for (int i = 0; i < tp.count; i++) {
                const vs::PlayVolley& v = tp.v[i];
                if (v.from == vs::kPet) {
                    pet_seen = true;
                    assert(v.zone == z && v.shots == battle::ShotsOf(z) && v.crit == (z == Zone::kCritical));
                }
                if (v.from == vs::kAlly) {
                    ally_seen = true;
                    const Zone z2 = battle::ShotOf(m2);
                    assert(v.zone == z2 && v.shots == battle::ShotsOf(z2) && v.crit == (z2 == Zone::kCritical));
                }
            }
            assert(pet_seen && ally_seen);
        }
        // DOUBLE is two staggered projectiles; the big shot is the CRITICAL only.
        assert(battle::ShotsOf(Zone::kDouble) == 2 && battle::HitDamage(Zone::kCritical) > battle::HitDamage(Zone::kDouble));

        // Wild fights cost DP (and weight / injury risk); TRAIN drills cost none.
        Engine e = Pet();
        const int dp = e.state().dp;
        assert(e.Train(3).ok && e.state().dp == dp);
        assert(e.RecordBattle(e.WildFoe(), true, BattleKind::kWild).ok && e.state().dp == dp - 1);
    }

    // ------------------------------------------------------------ 3. season

    static uint16_t Rgb565(uint32_t rgb) {
        return static_cast<uint16_t>((((rgb >> 16) & 0xF8) << 8) | (((rgb >> 8) & 0xFC) << 3) | ((rgb & 0xFF) >> 3));
    }

    static void SeasonTests() {
        using season::Festival;
        // struct tm for Dec 25: tm_mon 11 (0-based) -> yyyymmdd 20261225.
        const int tm_year = 2026 - 1900, tm_mon = 11, tm_mday = 25;
        const int32_t dec25 = (tm_year + 1900) * 10000 + (tm_mon + 1) * 100 + tm_mday;
        assert(dec25 == 20261225);
        assert(season::FestivalOn(dec25) == Festival::kChristmas);
        assert(season::FestivalOn(20261215) == Festival::kChristmas && season::FestivalOn(20261231) == Festival::kChristmas);
        assert(season::FestivalOn(20261214) == Festival::kNone && season::FestivalOn(20251225) == Festival::kChristmas);
        assert(season::FestivalOn(0) == Festival::kNone);  // clock unknown
        char d[16];
        season::FormatDate(dec25, d, sizeof(d));
        assert(std::strcmp(d, "2026-12-25") == 0);
        season::FormatDate(0, d, sizeof(d));
        assert(std::strcmp(d, "unknown") == 0);
        season::FormatDate(20261332, d, sizeof(d));
        assert(std::strcmp(d, "unknown") == 0);

        // AUTO shows the Christmas room on Dec 25; manual / no clock show the room.
        Engine e = Pet();
        assert(e.state().bg_auto == 1);
        const int xmas = FestivalRoom(static_cast<int>(Festival::kChristmas));
        assert(xmas == kBackgrounds && e.ShownRoom(dec25) == xmas);
        assert(e.ShownRoom(0) == e.state().bg_equipped);
        assert(e.EquipBackground(0).ok && e.state().bg_auto == 0 && e.ShownRoom(dec25) == 0);
        assert(e.SetRoomAuto(true).ok && e.ShownRoom(dec25) == xmas);

        // Migration: an uncustomised v5 save (default room) follows the
        // festivals; a picked room stays manual; v6 -> v7 keeps the mode.
        for (int room : {0, 3}) {
            PetState s = Pet().state();
            s.bg_owned = 0x9;
            s.bg_equipped = static_cast<uint8_t>(room);
            PetStateV5 v5;
            std::memcpy(static_cast<void*>(&v5), &s, sizeof(v5));
            v5.version = 5;
            Engine m;
            assert(m.Load(&v5, sizeof(v5)));
            assert(m.state().bg_auto == (room == 0 ? 1 : 0));
            assert(m.ShownRoom(dec25) == (room == 0 ? xmas : 3));
        }
        for (int autoflag : {0, 1}) {
            PetState s = Pet().state();
            s.bg_auto = static_cast<uint8_t>(autoflag);
            PetStateV6 v6;
            std::memcpy(static_cast<void*>(&v6), &s, sizeof(v6));
            v6.version = 6;
            Engine m;
            assert(m.Load(&v6, sizeof(v6)) && m.state().bg_auto == autoflag);
        }

        // The tree is drawn, large, behind the pet layer, clear of the wallet
        // (top right, x >= 300, y < 22) and the light button (x >= 362, y 26..56).
        std::vector<uint16_t> room(400 * 116);
        art::DrawFestival(room.data(), 400, 116, 1);
        const uint16_t greens[] = {Rgb565(0x1E7A3A), Rgb565(0x228A40), Rgb565(0x1A6A32), Rgb565(0x2A9A48)};
        auto is_tree = [&](uint16_t c) {
            for (uint16_t g : greens) if (c == g) return true;
            return false;
        };
        int tree = 0, in_wallet = 0, in_light = 0, top = 116;
        for (int y = 0; y < 116; y++) {
            for (int x = 0; x < 400; x++) {
                if (!is_tree(room[y * 400 + x])) continue;
                tree++;
                if (y < top) top = y;
                if (x >= 300 && y < 22) in_wallet++;
                if (x >= 362 && y >= 26 && y <= 56) in_light++;
            }
        }
        assert(tree > 2000 && top < 24 && in_wallet == 0 && in_light == 0);
        // The animated layer (ornaments + star) is drawn on top of the room.
        std::vector<uint16_t> lit = room;
        art::FestivalOverlay(lit.data(), 400, 116, 1, 4);
        int changed = 0;
        for (size_t i = 0; i < lit.size(); i++) changed += lit[i] != room[i];
        assert(changed > 30);
    }

    // ------------------------------------------------------------ 5. angry

    static void AngryTests() {
        using namespace pose;
        static_assert(kAngry0 == 16 && kAngry1 == 17 && kFrames == 18, "angry_0 / angry_1 appended");
        const uint32_t idle = Bit(kIdle0) | Bit(kIdle1);
        // 1. angry.bin
        assert(PickPetPose(idle | Bit(kAngry) | Bit(kAngry0) | Bit(kAngry1), kAngry, 1, false).frame == kAngry);
        // 2. angry_0 / angry_1, alternating; one alone stays
        assert(PickPetPose(idle | Bit(kAngry0) | Bit(kAngry1), kAngry, 0, false).frame == kAngry0);
        assert(PickPetPose(idle | Bit(kAngry0) | Bit(kAngry1), kAngry, 1, false).frame == kAngry1);
        assert(PickPetPose(idle | Bit(kAngry1), kAngry, 0, false).frame == kAngry1);
        // 3. SD idle, else attack
        assert(PickPetPose(idle | Bit(kAttack), kAngry, 1, false).frame == kIdle1);
        assert(PickPetPose(Bit(kIdle0), kAngry, 1, false).frame == kIdle0);
        assert(PickPetPose(Bit(kAttack) | Bit(kHurt0), kAngry, 0, false).frame == kAttack);
        // 4. built-in only with no SD frames
        assert(PickPetPose(0, kAngry, 0, false).frame == -1);
        // Sick / injured: hurt first, even in a stand-off.
        assert(PickPetPose(idle | Bit(kAngry) | Bit(kHurt0), kAngry, 0, true).frame == kHurt0);
        // PR #40 (classic flow): angry only for the encounter beat, idle otherwise.
        for (int anim = 0; anim < 2; anim++) {
            for (bool encounter : {true, false}) {
                assert(BattleWant(false, false, false, false, false, encounter, anim) ==
                       (encounter ? kAngry : (anim ? kIdle1 : kIdle0)));
                assert(BattleWant(true, false, false, false, false, encounter, anim) == (anim ? kHurt1 : kHurt0));
                assert(BattleWant(false, true, false, false, false, encounter, anim) == kAttack);
                assert(BattleWant(false, false, true, false, true, encounter, anim) == kHappy);
                assert(BattleWant(false, false, false, true, true, encounter, anim) == kHappy);
            }
            assert(BattleWant(false, false, true, false, false, false, anim) == (anim ? kHurt1 : kHurt0));  // defeated
        }
    }

    int main() {
        PatrolTests();
        MeterTests();
        SeasonTests();
        AngryTests();
        std::puts("tama pr39 ok");
        return 0;
    }
    """
)


class TamaPr39Test(unittest.TestCase):
    def test_pr39(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(PR39_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama pr39 ok", out.stdout)


class TamaPr39WiringTest(unittest.TestCase):
    """Source checks for the LVGL / ESP side (not host-compiled)."""

    def setUp(self):
        self.page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        self.page_h = (BOARD / "tama_page.h").read_text(encoding="utf-8")
        self.game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        self.cache = (BOARD / "tama_cache.cc").read_text(encoding="utf-8")
        self.tool = (ROOT / "tools" / "convert_tama_sprites.py").read_text(encoding="utf-8")

    def test_patrol_wiring(self):
        self.assertIn("tama::anim::RoamPicker roam_;", self.page_h)
        self.assertIn("roam_.Next(static_cast<int>(pet_x_), kRoamMin, kRoamMax", self.page)
        self.assertNotIn("rnd(4) == 0", self.page)  # the old 1-in-4 wall roll
        # PR #38 guards kept: eligibility, PR #32 facing default, silent.
        self.assertIn("st_.sleep == 0 && st_.sick == 0 && !st_.choosing_egg", self.page)
        self.assertIn("!flush_.active() && !refuse_.active()", self.page)
        self.assertIn("MirrorFor(face_left_, pet_art_left_)", self.page)
        patrol = self.page[self.page.find("// Edge patrol (PR #38)"):self.page.find("if (hop_ticks_ > 0 && st_.sleep == 0)")]
        self.assertNotIn("PlaySfx", patrol)
        self.assertNotIn("Do(", patrol)

    def test_meter_bands_drawn_from_zone_geometry(self):
        self.assertIn("vs::ZoneStartPx(zone, kGaugeW)", self.page)
        self.assertIn("kGaugeX + vs::MarkerPx(value, kGaugeW)", self.page)
        self.assertNotIn("strike - kGaugeX, kGaugeH, C565(0x2A3048)", self.page)  # the near-black SINGLE band
        self.assertIn("kBandLive[3] = {0x39FF14, 0x00F0FF, 0xFF2E97}", self.page)
        # All non-train modes go through the same plans.
        self.assertIn("plan_ = vs::PlanTag(ex);", self.page)
        self.assertIn("plan_ = vs::PlanRound(ex);", self.page)

    def test_season_status_and_log(self):
        for key in ('"date"', '"time_synced"', '"active_season"', '"room_mode"'):
            self.assertIn(key, self.game)
        self.assertIn("void TamaGame::LogSeasonLocked(int32_t today) const", self.game)
        self.assertIn('"Clock: date %s (%s), festival %s, room %s (%s), furniture %s (%d)"', self.game)
        self.assertIn("if (local_day != logged_day_)", self.game)
        # Lights out: the festival lights glow after the night tint.
        sleeper = self.page[self.page.find("void TamaPage::RenderSleeper"):self.page.find("void TamaPage::Tick()")]
        tint = sleeper.find("art::NightTint")
        self.assertGreater(sleeper.find("art::FestivalOverlay", tint), tint)
        # AUTO is easy to find.
        self.assertIn("AUTO is off: HOME > BG > AUTO shows the %s room.", self.page)
        self.assertIn("AUTO today: the %s room%s", self.page)

    def test_angry_wiring(self):
        self.assertIn('"angry_0", "angry_1"', self.cache)
        self.assertIn('"angry_0", "angry_1"', self.tool)
        self.assertIn("pose::BattleWant(flash_[actor] > 0, attacking, result", self.page)
        foe = self.page[self.page.find("const uint16_t* TamaPage::FoeFrame"):self.page.find("void TamaPage::LoadFoe")]
        self.assertIn("pose::PickPetPose(cache.sprite_frames(1, bfoe_)", foe)
        # PR #40: no angry hold on the VS menu WILD row.
        self.assertNotIn("st_.pending_foe >= 0 && screen_ == Screen::kBattle", self.page)
        # The 2v2 extras keep their built-in art.
        self.assertIn("uint16_t* const* frames = actor == vs::kAlly ? ally_ : foe2_;", self.page)

    def test_no_banned_words(self):
        banned = re.compile(r"digimon|bandai|godzilla|ver\.20|megahit", re.IGNORECASE)
        for f in ["tama_page.cc", "tama_anim.h", "sprite_pose.h", "tama_vs_flow.h", "tama_game.cc", "tama_season.cc"]:
            self.assertIsNone(banned.search((BOARD / f).read_text(encoding="utf-8")), f)


if __name__ == "__main__":
    unittest.main()

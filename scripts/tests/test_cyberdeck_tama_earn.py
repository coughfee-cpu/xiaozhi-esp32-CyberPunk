"""PR #38 host tests: coin payouts and their daily caps, save v6 -> v7
migration, the icon shop mapping, the refuse head shake and the edge patrol."""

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
        "tama_evo_rules.cc", "tama_tables.cc", "tama_vs_flow.cc", "save_format.cc"]

EARN_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <set>
    #include <vector>
    #include "save_format.h"
    #include "tama_anim.h"
    #include "tama_earn.h"
    #include "tama_engine.h"
    #include "tama_shop.h"
    #include "ui_icons.h"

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
    // A hatched, awake, healthy Stage III pet with money and full DP.
    static Engine Pet(uint32_t seed = 0x1234567u, int local = -1) {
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
        s.rng = seed;
        if (local >= 0) s.local = static_cast<uint8_t>(local);
        return Load(s);
    }
    static int Delta(Engine& e, uint32_t before) { return static_cast<int>(e.state().credits) - static_cast<int>(before); }

    static void CapTests() {
        using namespace earn;
        assert(Capped(15, 0, 150) == 15 && Capped(15, 140, 150) == 10 && Capped(15, 150, 150) == 0);
        assert(Capped(15, 999, 0) == 15 && Capped(0, 0, 10) == 0 && Capped(-3, 0, 10) == 0);
        assert(kDailyCap[kTrain] > 0 && kDailyCap[kCare] > 0 && kDailyCap[kStepBonus] > 0);
        assert(TrainPay(0) == 0 && TrainPay(1) == 0 && TrainPay(2) >= 10 && TrainPay(3) <= 15 && TrainPay(3) > TrainPay(2));
        // A won SPAR pays more than a good drill; a loss still pays a little.
        assert(5 + 5 * 1 + SparBonus(true) > TrainPay(3) && SparBonus(false) > 0 && SparBonus(false) < TrainPay(2));
        assert(BossBonus(1) > WavePay(1) && FirstClearPay(7) > FirstClearPay(6) + 400);
        assert(ChampionBonus(3) > 0 && ChampionBonus(4) > 0 && ChampionBonus(5) > ChampionBonus(4) && ChampionBonus(0) == 0);
        for (int s = 0; s < kSources; s++) assert(std::strcmp(SourceId(s), "?") != 0);
    }

    static void TrainTests() {
        Engine e = Pet();
        const PetState s0 = e.state();
        uint32_t c = e.state().credits;
        assert(e.Train(3).ok);
        assert(Delta(e, c) == earn::TrainPay(3) && e.earned_today(earn::kTrain) == 15);
        c = e.state().credits;
        e.Train(1);  // a weak drill pays nothing
        assert(Delta(e, c) == 0);
        c = e.state().credits;
        e.Train(2);
        assert(Delta(e, c) == earn::TrainPay(2));
        // Capped per day, still 0 DP, no injury, no battle record.
        for (int i = 0; i < 40; i++) e.Train(3);
        assert(e.earned_today(earn::kTrain) == earn::kDailyCap[earn::kTrain]);
        c = e.state().credits;
        e.Train(3);
        assert(Delta(e, c) == 0);
        assert(e.state().dp == s0.dp && e.state().sick == 0 && e.state().battles_total == s0.battles_total &&
               e.state().wins_total == s0.wins_total);
        // A new day resets the caps.
        e.SetToday(20261225);
        for (int i = 0; i < 40; i++) e.Train(3);
        assert(e.earned_today(earn::kTrain) == earn::kDailyCap[earn::kTrain]);
        e.SetToday(20261226);
        assert(e.earned_today(earn::kTrain) == 0);
        c = e.state().credits;
        e.Train(3);
        assert(Delta(e, c) == earn::TrainPay(3));
    }

    static void SparTests() {
        Engine e = Pet();
        const int foe = e.WildFoe();
        const int fs = static_cast<int>(StageOf(foe % kLocalSpecies));
        uint32_t c = e.state().credits;
        Result r = e.RecordBattle(foe, true, BattleKind::kSpar);
        assert(Delta(e, c) == 5 + 5 * fs + earn::kSparWinBonus);
        assert(std::strstr(r.msg, "CR") != nullptr);
        Engine l = Pet();
        c = l.state().credits;
        r = l.RecordBattle(foe, false, BattleKind::kSpar);
        assert(Delta(l, c) == 1 + earn::kSparLossPay && std::strstr(r.msg, "+4 CR") != nullptr);
        assert(l.earned_today(earn::kSpar) == 4);
    }

    // Wins every wave of `area` on a pet that never gets injured (seed search).
    // Returns the credits of the final (boss) wave.
    static int ClearArea(uint8_t cleared_before, int area, bool* first_out, int* wave_pay) {
        for (uint32_t seed = 1; seed < 400; seed++) {
            PetState s = Pet(seed * 2654435761u).state();
            s.areas_cleared = cleared_before;
            Engine e = Load(s);
            if (!e.StartAdventure(area).ok) { assert(false); }
            int last = 0;
            bool ok = true;
            *wave_pay = 0;
            while (e.state().adv_area != 0) {
                const uint32_t c = e.state().credits;
                const int foe = e.adventure_foe();
                const int fs = static_cast<int>(StageOf(foe % kLocalSpecies));
                const bool final_wave = e.state().adv_wave + 1 >= e.adventure_waves(area);
                e.RecordBattle(foe, true, BattleKind::kAdventure);
                if (e.state().sick) { ok = false; break; }
                last = Delta(e, c) - (5 + 5 * fs);
                if (!final_wave) *wave_pay = last;
            }
            if (!ok) continue;
            *first_out = (cleared_before >> (area - 1) & 1u) == 0;
            assert((e.state().areas_cleared >> (area - 1)) & 1u);
            return last;
        }
        assert(false);
        return 0;
    }

    static void AdventureTests() {
        bool first = false;
        int wave = 0;
        int boss = ClearArea(0, 1, &first, &wave);
        assert(first && wave == earn::WavePay(1));
        assert(boss == 50 + earn::BossBonus(1) + earn::FirstClearPay(1));
        boss = ClearArea(0x1, 1, &first, &wave);  // already cleared: no first-clear purse
        assert(!first && boss == 50 + earn::BossBonus(1));
        boss = ClearArea(0x3F, 7, &first, &wave);  // Area 7 first clear: the big one
        assert(first && boss == 350 + earn::BossBonus(7) + earn::FirstClearPay(7));
        assert(earn::FirstClearPay(7) >= 900);
    }

    static int WinCup(int cup, int local, int* round_pay) {
        for (uint32_t seed = 1; seed < 400; seed++) {
            Engine e = Pet(seed * 40503u + 7, local);
            Result r = e.StartCup(cup);
            assert(r.ok);
            int last = 0;
            bool ok = true;
            *round_pay = -1;
            while (e.state().cup_active) {
                const uint32_t c = e.state().credits;
                const int foe = e.cup_foe();
                const int fs = static_cast<int>(StageOf(foe % kLocalSpecies));
                const uint8_t round = e.state().cup_round;
                e.RecordBattle(foe, true, BattleKind::kCup);
                if (e.state().sick) { ok = false; break; }
                last = Delta(e, c) - (5 + 5 * fs);
                if (e.state().cup_active && round + 1 == e.state().cup_round) *round_pay = last;
            }
            if (!ok) continue;
            return last;
        }
        assert(false);
        return 0;
    }

    static void CupTests() {
        int round = 0;
        int purse = WinCup(0, -1, &round);  // Rookie
        assert(round == earn::RoundPay(0));
        assert(purse == static_cast<int>(kCupTable[0].credits) + earn::ChampionBonus(0));
        purse = WinCup(4, 5, &round);  // Tag Cup (2v2), a Stage IV pet
        assert(round == earn::RoundPay(4) && purse == 400 + earn::ChampionBonus(4));
    }

    static void CareTests() {
        Engine e = Pet();
        int paid = 0;
        for (int i = 0; i < 6; i++) {
            PetState s = e.state();
            s.poop = 4;
            e = Load(s);
            const uint32_t c = e.state().credits;
            Result r = e.CleanPoop();
            assert(r.ok && r.flush == 4);
            paid += Delta(e, c);
            if (i == 0) assert(Delta(e, c) == earn::FlushPay(4));
        }
        assert(paid == earn::kDailyCap[earn::kCare] && e.earned_today(earn::kCare) == paid);
        // DEEP CLEAN cure pays on a new day (price 20 still charged).
        Engine d = Pet();
        PetState s = d.state();
        s.sick = 1;
        s.poop = 0;
        d = Load(s);
        const uint32_t c = d.state().credits;
        assert(d.CleanRoom().ok && d.state().sick == 0);
        assert(Delta(d, c) == -static_cast<int>(kCleanRoomPrice) + earn::kCurePay);
    }

    static void StepTests() {
        Engine e = Pet();
        const int32_t day = 20261225;
        e.SetToday(day);
        uint32_t c = e.state().credits;
        e.FeedSteps(499, day);
        assert(Delta(e, c) == 9 && e.earned_today(earn::kStepBonus) == 0);  // 1 per 50 kept
        c = e.state().credits;
        e.FeedSteps(500, day);
        assert(Delta(e, c) == 1 + earn::kStepMilestonePay && e.earned_today(earn::kStepBonus) == 10);
        e.FeedSteps(500, day);  // the same total again: nothing new
        assert(e.earned_today(earn::kStepBonus) == 10);
        e.FeedSteps(20000, day);
        assert(e.earned_today(earn::kStepBonus) == earn::kDailyCap[earn::kStepBonus]);
        assert(e.earned_today(earn::kSteps) == 20000 / kStepsPerCredit);
        // Next day: counter and caps restart.
        e.SetToday(day + 1);
        c = e.state().credits;
        e.FeedSteps(1000, day + 1);
        assert(e.earned_today(earn::kStepBonus) == 20 && Delta(e, c) == 20 + 1000 / kStepsPerCredit);
    }

    static void EvolveTests() {
        Engine e;
        e.ChooseEgg(1);
        const uint32_t c = e.state().credits;
        e.SetDaycare(true);
        bool hatch_msg = false;
        Result ev;
        while (e.stage() != Stage::kTeen) {
            e.TickMinute();
            while (e.TakeEvent(ev)) hatch_msg |= std::strstr(ev.msg, "+20 CR") != nullptr;
        }
        assert(hatch_msg);  // "It hatched! Meet ... +20 CR"
        int evo = 0;
        for (int st = 1; st <= 3; st++) evo += earn::EvolvePay(st);
        // Daily keys roll over while ticking (no clock): check the lifetime total instead.
        assert(e.state().earn_total >= static_cast<uint32_t>(evo));
        assert(e.state().credits >= c);
    }

    static void SaveTests() {
        static_assert(kSaveVersion >= 7 && sizeof(PetStateV7) > sizeof(PetStateV6), "save v7");
        Engine p = Pet();
        assert(p.BuyWear(kWearables + 1).ok && p.BuySupp(1).ok && p.BuyFood(kFoods + 2).ok && p.BuySnack(kSnacks + 1).ok);
        PetState s = p.state();
        s.dp = 4;
        s.trophy_bits = 0x12;
        s.areas_cleared = 0x1F;
        s.bg_owned = 0x5;
        s.bg_equipped = 2;
        s.bg_auto = 0;
        s.credits = 4321;
        s.steps_seen = 1234;
        PetStateV6 v6;
        std::memcpy(static_cast<void*>(&v6), &s, sizeof(v6));
        v6.version = 6;
        for (int pass = 0; pass < 2; pass++) {
            Engine m;
            if (pass == 0) {
                assert(m.Load(&v6, sizeof(v6)));
            } else {  // the microSD mirror frame goes through the same Load
                std::vector<uint8_t> framed = save_format::FrameBlob(&v6, sizeof(v6));
                const uint8_t* payload = nullptr;
                size_t len = 0;
                assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len) && len == sizeof(v6));
                assert(m.Load(payload, len));
            }
            const PetState& n = m.state();
            assert(n.version == kSaveVersion && n.egg == s.egg && n.local == s.local && n.credits == 4321);
            assert(n.dp == 4 && n.trophy_bits == 0x12 && n.areas_cleared == 0x1F);
            assert(n.bg_owned == 0x5 && n.bg_equipped == 2 && n.bg_auto == 0);
            assert(n.wear_equipped == kWearables + 1 && m.owns_wear(kWearables + 1));
            assert(m.supp_count(1) == 1 && m.meal_count(kFoods + 2) == 1 && m.snack_count(kSnacks + 1) == 1);
            assert(n.earn_total == 0 && n.earn_day == 0 && m.earned_today_total() == 0);
            assert(n.step_ms_paid == 1234 / 500);  // today's milestones aren't paid twice after the update
        }
        // v7 round trip keeps the counters.
        p.Train(3);
        Engine rt;
        assert(rt.Load(&p.state(), sizeof(PetState)));
        assert(rt.state().earn_total == p.state().earn_total && rt.earned_today(earn::kTrain) == 15);
        // A wrong-version v7-sized blob is refused.
        PetState bad = p.state();
        bad.version = 6;
        Engine b;
        assert(!b.Load(&bad, sizeof(bad)));
    }

    static void IconTests() {
        using namespace shop;
        for (int ci = 0; ci < kCategories; ci++) {
            const Category c = static_cast<Category>(ci);
            assert(ItemCount(c) > 0);
            for (int id = 0; id < ItemCount(c); id++) {
                const ItemIcon ic = ItemIconOf(c, id);
                switch (ic.kind) {
                    case IconKind::kFood: assert(ic.index >= 0 && ic.index < kFoodIcons); break;
                    case IconKind::kWear: assert(c == Category::kAcc && ic.index == id && id < kWearables); break;
                    case IconKind::kAcc: assert(c == Category::kAcc && ic.index == id - kWearables && ic.index < kAccessories); break;
                    case IconKind::kRoom: assert(c == Category::kBg && ic.index == id && id < kRooms); break;
                    case IconKind::kNone: assert(false); break;
                }
            }
            assert(ItemIconOf(c, -1).kind == IconKind::kNone && ItemIconOf(c, ItemCount(c)).kind == IconKind::kNone);
        }
        assert(ItemIconOf(Category::kFood, 3).index == MealIcon(3));
        assert(ItemIconOf(Category::kSnack, kSnacks + 2).index == SnackIcon(kSnacks + 2));
        assert(ItemIconOf(Category::kSupp, 5).index == kSuppTable[5].icon);
        assert(std::strcmp(ActionVerb(Category::kFood, true), "BUY") == 0);
        assert(std::strcmp(ActionVerb(Category::kSupp, false), "USE") == 0);
        assert(std::strcmp(ActionVerb(Category::kAcc, false), "EQUIP") == 0);
        assert(std::strcmp(ActionVerb(Category::kBg, false), "SET") == 0);
        // Shelves: at most 5, every item has art, SEASON item first, owned flags.
        Owned owned;
        for (int32_t d = 0; d < 400; d++) {
            const int32_t date = 20260101 + (d / 31) * 100 + d % 28;  // spread across the year
            const season::Festival fest = season::FestivalOn(date);
            for (int ci = 0; ci < kCategories; ci++) {
                const Category c = static_cast<Category>(ci);
                const Shelf sh = ShelfFor(c, SeedDay(date, 0), fest, owned);
                assert(sh.count >= 0 && sh.count <= kShelfSize && kGridCols == kShelfSize);
                std::set<int> seen;
                for (int i = 0; i < sh.count; i++) {
                    assert(ItemIconOf(c, sh.item[i]).kind != IconKind::kNone);
                    assert(seen.insert(sh.item[i]).second);
                }
                if (sh.featured >= 0) assert(sh.item[0] == sh.featured);
            }
        }
        const Shelf xmas = ShelfFor(Category::kAcc, SeedDay(20261220, 0), season::FestivalOn(20261220), owned);
        assert(xmas.featured == kWearables && xmas.item[0] == kWearables);  // Santa Hat
        owned.acc = 1;
        const Shelf xmas2 = ShelfFor(Category::kAcc, SeedDay(20261220, 0), season::FestivalOn(20261220), owned);
        assert(xmas2.featured == -1 && OwnsAcc(owned, kWearables));  // PR #40: bought, so off the shelf
        for (int i = 0; i < xmas2.count; i++) assert(xmas2.item[i] != kWearables);
        // Tab icons exist and differ from each other.
        const ui_icons::Icon tabs[] = {ui_icons::kShopBg, ui_icons::kShopFood, ui_icons::kShopSnack,
                                       ui_icons::kShopSupp, ui_icons::kShopAcc, ui_icons::kShopCart,
                                       ui_icons::kShopOwned};
        for (ui_icons::Icon t : tabs) {
            int ink = 0;
            for (int y = 0; y < ui_icons::kGrid; y++)
                for (int x = 0; x < ui_icons::kGrid; x++) ink += ui_icons::Ink(t, x, y);
            assert(ink > 20);
        }
    }

    static void RefuseTests() {
        using anim::RefuseShake;
        static_assert(RefuseShake::kTotalMs >= 1200 && RefuseShake::kTotalMs <= 1600, "1.2-1.6 s");
        RefuseShake r;
        assert(!r.active() && !r.face_left());
        r.Start(false);
        bool last = r.face_left();
        assert(last);  // first segment faces away
        int flips = 0;
        int ms = 0;
        while (r.Update(125)) {
            ms += 125;
            if (r.face_left() != last) flips++;
            last = r.face_left();
        }
        assert(flips >= 6 && !r.active() && !r.face_left());  // ends on the original facing (idle)
        r.Start(true);
        assert(!r.face_left());
        r.Update(200);
        assert(r.face_left());
        r.Cancel();
        assert(!r.active() && r.face_left() && !r.Update(125));
    }

    static void PatrolTests() {
        using anim::EdgePatrol;
        const int lo = 6, hi = 400 - 64 - 6;
        auto run = [](EdgePatrol& p, int x, bool eligible, int* attacks_seen) {
            int done = 0;
            for (int i = 0; i < 40; i++) {
                if (p.Update(x, true, eligible, 125)) done++;
                if (p.attacking()) {
                    assert(p.lunge() != 0);
                    assert(x + p.lunge() >= 0 && x + p.lunge() + 64 <= 400);
                }
            }
            *attacks_seen = p.attacks();
            return done;
        };
        EdgePatrol p(lo, hi);
        int attacks = 0;
        // Left wall: faces left, exactly 2 attacks, finishes once.
        assert(run(p, lo, true, &attacks) == 1 && attacks == 2);
        p.Update(lo, true, true, 125);
        assert(!p.running());
        // Still at the wall: no re-trigger until it walks back inside.
        assert(run(p, lo, true, &attacks) == 0);
        p.Update(lo + 10, true, true, 125);
        p.Update(lo, true, true, 125);
        assert(!p.running());  // 10 px isn't inside enough
        p.Update(200, false, true, 125);
        assert(p.phase() == EdgePatrol::Phase::kArmed);
        // Right wall: faces right.
        p.Update(hi, true, true, 125);
        assert(p.running() && !p.face_left());
        assert(run(p, hi, true, &attacks) == 1 && attacks == 2);
        // Walking (not at rest) or ineligible (sick / asleep / fight / flush / refuse) never starts it.
        EdgePatrol q(lo, hi);
        q.Update(lo, false, true, 125);
        assert(!q.running());
        assert(run(q, lo, false, &attacks) == 0 && !q.running());
        // Losing eligibility mid-sequence stops it and it waits for an inward walk.
        EdgePatrol m(lo, hi);
        m.Update(hi, true, true, 125);
        m.Update(hi, true, true, 125);
        assert(m.running());
        m.Update(hi, true, false, 125);
        assert(!m.running());
        assert(run(m, hi, true, &attacks) == 0);
        m.Update(150, true, true, 125);
        m.Update(lo, true, true, 125);
        assert(m.running() && m.face_left());
        m.Cancel();
        assert(!m.running());
    }

    int main() {
        CapTests();
        TrainTests();
        SparTests();
        AdventureTests();
        CupTests();
        CareTests();
        StepTests();
        EvolveTests();
        SaveTests();
        IconTests();
        RefuseTests();
        PatrolTests();
        std::puts("tama earn ok");
        return 0;
    }
    """
)


class TamaEarnTest(unittest.TestCase):
    def test_earn(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "e.cc"
            src.write_text(EARN_TEST)
            exe = Path(tmp) / "e"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama earn ok", out.stdout)


class TamaEarnWiringTest(unittest.TestCase):
    """Source checks for the LVGL / ESP side (not host-compiled)."""

    def setUp(self):
        self.page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        self.page_h = (BOARD / "tama_page.h").read_text(encoding="utf-8")
        self.game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        self.engine = (BOARD / "tama_engine.cc").read_text(encoding="utf-8")

    def test_every_payout_goes_through_earn(self):
        # Credits are only ever added in Engine::Earn (purchases subtract).
        adds = re.findall(r"s_\.credits \+=", self.engine)
        self.assertEqual(len(adds), 1)
        self.assertIn("int Engine::Earn(earn::Source source, int amount)", self.engine)
        self.assertIn("const int32_t local_day = Today();", self.game)
        self.assertIn("engine_.SetToday(local_day)", self.game)
        self.assertIn('cJSON_AddObjectToObject(root, "earnings")', self.game)

    def test_icon_shop(self):
        self.assertIn("lv_obj_set_size(tab, 44, 34)", self.page)  # icon-bar tiles, rule 24 columns
        self.assertIn("AddCatTabs(kCatIcon, shop::kCategories, shop_cat_, kActShopCat)", self.page)
        # PR #40: one SHOP view (for sale only): no cart / OWNED bag icons.
        self.assertNotIn("ui_icons::kShopCart", self.page)
        self.assertNotIn("ui_icons::kShopOwned", self.page)
        self.assertIn("ShopGoAction(action, arg)", self.page)
        # A slot tap only selects; nothing rebuilds inside the tapped tile.
        m = re.search(r"if \(action == kActShopSel\) \{(.*?)\n    \}", self.page, re.S)
        self.assertIsNotNone(m)
        self.assertIn("panel_dirty_ = true", m.group(1))
        self.assertNotIn("RebuildPanel", m.group(1))
        self.assertNotIn("TamaGame", m.group(1))
        # Thumbnails come from memory (TamaCache / procedural), never the card.
        thumb = self.page[self.page.index("lv_image_dsc_t* TamaPage::ThumbDsc"):]
        thumb = thumb[: thumb.index("\n}\n")]
        self.assertNotIn("fopen", thumb)

    def test_animations_wired(self):
        self.assertIn("refuse_.Start(face_left_)", self.page)
        self.assertIn("patrol_.Update(", self.page)
        self.assertIn("TamaCache::kAttack", self.page)
        self.assertIn("TamaCache::kRefuse", self.page)
        self.assertIn("MirrorFor(refuse_.active() ? refuse_.face_left() : patrol_.face_left(), pet_art_left_)", self.page)
        self.assertNotIn("refuse_ticks_", self.page + self.page_h)
        # Cancelled by a fight, sleep, a WC flush or a long gap (tab hidden / locked).
        self.assertIn("gap > 1000 || fight_shown() || st_.sleep != 0 || flush_.active()", self.page)

    def test_coin_cue_waits_for_fights(self):
        cue = self.page[self.page.index("void TamaPage::UpdateCoinCue()"):]
        cue = cue[: cue.index("\n}\n")]
        self.assertIn("if (fight_shown())", cue)
        self.assertIn("(640 - kHabW) - 44", cue)  # left of the light button

    def test_no_franchise_names(self):
        banned = ("digimon", "bandai", "godzilla", "ver.20", "megahit")
        for name in ("tama_earn.h", "tama_anim.h", "tama_shop.h", "tama_shop.cc", "ui_icons.h", "tama_page.cc"):
            text = (BOARD / name).read_text(encoding="utf-8").lower()
            for word in banned:
                self.assertNotIn(word, text, f"{word} in {name}")

    def test_pure_headers(self):
        for name in ("tama_earn.h", "tama_anim.h"):
            for line in (BOARD / name).read_text(encoding="utf-8").splitlines():
                if line.startswith("#include"):
                    self.assertNotIn("esp_", line, name)
                    self.assertNotIn("lvgl", line, name)
                    self.assertNotIn("freertos", line, name)


if __name__ == "__main__":
    unittest.main()

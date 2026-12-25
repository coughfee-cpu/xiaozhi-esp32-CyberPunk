"""PR #40 host tests: FEED as an icon grid of the stocked consumables (FOOD /
SNACK / SUPP), HOME with the owned rooms / accessories and the ANYA CARE tab,
a SHOP for items on sale only, the 1 / 1+1 / 4 HP shot-meter damage table, the
one-time angry encounter beat (classic v-pet flow) and save v7 kept intact."""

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

PR40_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <set>
    #include "sprite_pose.h"
    #include "tama_battle.h"
    #include "tama_engine.h"
    #include "tama_season.h"
    #include "tama_shop.h"
    #include "tama_vs_flow.h"

    using namespace tama;
    using shop::Category;

    static void Settle(Engine& e) {
        Result ev;
        while (e.TakeEvent(ev)) {}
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
        s.hunger = 1;
        Engine out;
        assert(out.Load(&s, sizeof(s)));
        return out;
    }

    static int Count(const shop::Stock& st, Category c, int id) {
        return c == Category::kFood ? st.meal[id] : c == Category::kSnack ? st.snack[id] : st.supp[id];
    }

    static void FeedTests() {
        // The FEED tabs are exactly the SHOP's consumable categories.
        assert(shop::kFeedTabs == 3 && shop::kFeedTab[0] == Category::kFood &&
               shop::kFeedTab[1] == Category::kSnack && shop::kFeedTab[2] == Category::kSupp);
        assert(shop::IsConsumable(Category::kFood) && shop::IsConsumable(Category::kSnack) &&
               shop::IsConsumable(Category::kSupp));
        assert(!shop::IsConsumable(Category::kBg) && !shop::IsConsumable(Category::kAcc));
        // Every free and purchasable consumable resolves to a food icon.
        for (Category c : shop::kFeedTab) {
            for (int id = 0; id < shop::ItemCount(c); id++) {
                const shop::ItemIcon ic = shop::ItemIconOf(c, id);
                assert(ic.kind == shop::IconKind::kFood && ic.index >= 0 && ic.index < kFoodIcons);
            }
        }
        // The free basic: Cyber-Ration (meal 0) only.
        int free_items = 0;
        for (Category c : shop::kFeedTab) {
            for (int id = 0; id < shop::ItemCount(c); id++) free_items += shop::FreeItem(c, id) ? 1 : 0;
        }
        assert(free_items == 1 && shop::FreeItem(Category::kFood, 0) && !shop::FreeItem(Category::kBg, 0));
        // An empty bag: FOOD shows the free ration only, SNACK / SUPP are empty.
        int ids[64];
        shop::Stock none;
        assert(shop::FeedItems(Category::kFood, none, ids, 64) == 1 && ids[0] == 0);
        assert(shop::FeedItems(Category::kSnack, none, ids, 64) == 0);
        assert(shop::FeedItems(Category::kSupp, none, ids, 64) == 0);
        assert(shop::FeedItems(Category::kBg, none, ids, 64) == 0 && shop::FeedItems(Category::kAcc, none, ids, 64) == 0);
        // Stocked items (count > 0) only, free first then id order; 0-count paid items never.
        shop::Stock st;
        st.meal[5] = 2;
        st.meal[kFoods + 3] = 1;
        st.meal[7] = 0;
        st.snack[kSnacks + 1] = 4;
        st.snack[2] = 1;
        st.supp[4] = 3;
        for (Category c : shop::kFeedTab) {
            const int n = shop::FeedItems(c, st, ids, 64);
            std::set<int> seen;
            for (int i = 0; i < n; i++) {
                assert(seen.insert(ids[i]).second);
                assert(shop::FreeItem(c, ids[i]) || Count(st, c, ids[i]) > 0);
                if (i > 0 && !shop::FreeItem(c, ids[i - 1])) assert(ids[i] > ids[i - 1]);
            }
            for (int id = 0; id < shop::ItemCount(c); id++) {
                const bool listed = seen.count(id) != 0;
                assert(listed == (shop::FreeItem(c, id) || Count(st, c, id) > 0));
            }
        }
        assert(shop::FeedItems(Category::kFood, st, ids, 64) == 3 && ids[0] == 0 && ids[1] == 5 && ids[2] == kFoods + 3);
        assert(shop::FeedItems(Category::kSnack, st, ids, 64) == 2 && ids[0] == 2 && ids[1] == kSnacks + 1);
        assert(shop::FeedItems(Category::kSupp, st, ids, 64) == 1 && ids[0] == 4);
        assert(shop::FeedItems(Category::kFood, st, ids, 2) == 2);  // capped by `max`

        // Engine: buying stocks FEED, eating spends it, a spent item leaves FEED.
        Engine e = Pet();
        assert(shop::FeedItems(Category::kSupp, e.stock(), ids, 64) == 0);
        int meal = -1;
        for (int i = 0; i < 5 && meal < 0; i++) {
            const shop::Shelf sh = e.ShelfOf(Category::kFood, 20260601);
            if (sh.count > 0) meal = sh.item[0];
        }
        assert(meal > 0);
        const uint32_t cr = e.state().credits;
        assert(e.BuyFood(meal).ok && e.meal_count(meal) == 1 && e.state().credits < cr);
        assert(e.stock().meal[meal] == 1);
        int n = shop::FeedItems(Category::kFood, e.stock(), ids, 64);
        assert(n == 2 && ids[0] == 0 && ids[1] == meal);
        const uint8_t w = e.state().weight;
        const Result fed = e.Feed(meal);
        assert(fed.ok && e.meal_count(meal) == 0 && e.state().weight == w + 1);  // meal +1 g kept
        n = shop::FeedItems(Category::kFood, e.stock(), ids, 64);
        assert(n == 1 && ids[0] == 0);  // eaten up: only the free ration remains
        // A full pet refuses (the page's head shake), stock untouched.
        PetState full = e.state();
        full.hunger = kMaxStat;
        Engine f;
        assert(f.Load(&full, sizeof(full)));
        assert(f.BuyFood(meal).ok && !f.Feed(meal).ok && f.meal_count(meal) == 1);
        // Snack +2 g and supplements kept.
        Engine g = Pet();
        const shop::Shelf snacks = g.ShelfOf(Category::kSnack, 20260601);
        assert(snacks.count > 0 && g.BuySnack(snacks.item[0]).ok);
        const uint8_t w2 = g.state().weight;
        assert(g.Snack(snacks.item[0]).ok && g.state().weight == w2 + 2 && g.snack_count(snacks.item[0]) == 0);
        assert(g.BuySupp(0).ok && g.stock().supp[0] == 1 && g.UseSupp(0).ok && g.stock().supp[0] == 0);  // Vitamin
    }

    static void HomeTests() {
        assert(shop::kHomeTabs == 3 && shop::HomeCategory(shop::HomeTab::kBg) == Category::kBg &&
               shop::HomeCategory(shop::HomeTab::kAcc) == Category::kAcc &&
               shop::HomeCategory(shop::HomeTab::kCare) == Category::kCount);
        int ids[64];
        shop::Owned o;  // a new pet: room 0 only
        int n = shop::HomeItems(shop::HomeTab::kBg, o, ids, 64);
        assert(n == 2 && ids[0] == shop::kHomeAuto && ids[1] == 0);
        n = shop::HomeItems(shop::HomeTab::kAcc, o, ids, 64);
        assert(n == 1 && ids[0] == shop::kHomeNone);
        assert(shop::HomeItems(shop::HomeTab::kCare, o, ids, 64) == 0);  // ANYA CARE: no grid
        o.bg |= (1u << 3) | (1u << (kBackgrounds + 0));  // a room + the festival room
        o.wear |= 1u << 4;
        o.acc |= 1u << 0;                                  // Santa Hat
        n = shop::HomeItems(shop::HomeTab::kBg, o, ids, 64);
        assert(n == 4 && ids[0] == shop::kHomeAuto && ids[1] == 0 && ids[2] == 3 && ids[3] == kBackgrounds);
        n = shop::HomeItems(shop::HomeTab::kAcc, o, ids, 64);
        assert(n == 3 && ids[0] == shop::kHomeNone && ids[1] == 4 && ids[2] == kWearables);
        // Unowned gear never appears in HOME; every tile has art (or is AUTO / NONE).
        for (shop::HomeTab t : {shop::HomeTab::kBg, shop::HomeTab::kAcc}) {
            const Category c = shop::HomeCategory(t);
            n = shop::HomeItems(t, o, ids, 64);
            for (int i = 1; i < n; i++) {
                assert(c == Category::kBg ? shop::OwnsRoom(o, ids[i]) : shop::OwnsAcc(o, ids[i]));
                assert(shop::ItemIconOf(c, ids[i]).kind != shop::IconKind::kNone);
            }
        }
        // Everything owned: AUTO + 16 rooms, NONE + every ACC item.
        shop::Owned all;
        all.bg = 0xFFFF;
        all.wear = (1u << kWearables) - 1;
        all.acc = static_cast<uint16_t>((1u << kAccessories) - 1);
        assert(shop::HomeItems(shop::HomeTab::kBg, all, ids, 64) == kRooms + 1);
        assert(shop::HomeItems(shop::HomeTab::kAcc, all, ids, 64) == kAccItems + 1);
    }

    static void ShopTests() {
        // Owned BG / ACC never reach the shelf; at most 5 a day; consumables keep 5.
        shop::Owned o;
        o.bg |= 0x00F6;   // rooms 1, 2, 4..7
        o.wear = 0x15555;
        o.acc = 0x0003;   // Santa Hat + the next accessory
        for (int32_t d = 0; d < 400; d++) {
            const int32_t date = 20260101 + (d / 31) * 100 + d % 28;
            const season::Festival fest = season::FestivalOn(date);
            for (int ci = 0; ci < shop::kCategories; ci++) {
                const Category c = static_cast<Category>(ci);
                const shop::Shelf sh = shop::ShelfFor(c, shop::SeedDay(date, 0), fest, o);
                assert(sh.count <= shop::kShelfSize);
                if (shop::IsConsumable(c)) assert(sh.count == shop::kShelfSize);
                for (int i = 0; i < sh.count; i++) {
                    if (c == Category::kBg) assert(!shop::OwnsRoom(o, sh.item[i]));
                    if (c == Category::kAcc) assert(!shop::OwnsAcc(o, sh.item[i]));
                }
            }
        }
        // Buying the Santa Hat frees its slot: another unowned item fills the shelf.
        shop::Owned fresh;
        const int32_t xmas = 20261220;
        const shop::Shelf before = shop::ShelfFor(Category::kAcc, shop::SeedDay(xmas, 0), season::FestivalOn(xmas), fresh);
        assert(before.featured == kWearables && before.count == shop::kShelfSize);
        fresh.acc = 1;
        const shop::Shelf after = shop::ShelfFor(Category::kAcc, shop::SeedDay(xmas, 0), season::FestivalOn(xmas), fresh);
        assert(after.featured == -1 && after.count == shop::kShelfSize);
        for (int i = 0; i < after.count; i++) assert(after.item[i] != kWearables);
        // The festival room the same way.
        shop::Owned room_owner;
        room_owner.bg |= 1u << kBackgrounds;
        const shop::Shelf bg = shop::ShelfFor(Category::kBg, shop::SeedDay(xmas, 0), season::FestivalOn(xmas), room_owner);
        assert(bg.featured == -1);
        for (int i = 0; i < bg.count; i++) assert(bg.item[i] != kBackgrounds);
        // Everything owned: an empty (all-owned) shelf, never a stale item.
        shop::Owned all;
        all.bg = 0xFFFF;
        all.wear = (1u << kWearables) - 1;
        all.acc = static_cast<uint16_t>((1u << kAccessories) - 1);
        for (int32_t date : {20260601, xmas, 20261031}) {
            const season::Festival fest = season::FestivalOn(date);
            assert(shop::ShelfFor(Category::kBg, shop::SeedDay(date, 0), fest, all).count == 0);
            assert(shop::ShelfFor(Category::kAcc, shop::SeedDay(date, 0), fest, all).count == 0);
            assert(shop::ShelfFor(Category::kFood, shop::SeedDay(date, 0), fest, all).count == shop::kShelfSize);
        }
        // Engine: a bought room leaves the shelf and shows up in HOME.
        Engine e = Pet();
        const shop::Shelf rooms = e.ShelfOf(Category::kBg, 20260601);
        assert(rooms.count > 0);
        const int r = rooms.item[0];
        assert(e.BuyBackground(r).ok && e.owns_bg(r) && !e.OnShelf(Category::kBg, r, 20260601));
        int ids[64];
        const int n = shop::HomeItems(shop::HomeTab::kBg, e.owned(), ids, 64);
        bool in_home = false;
        for (int i = 0; i < n; i++) in_home |= ids[i] == r;
        assert(in_home);
    }

    static void DamageTests() {
        using battle::Zone;
        // The table (PR #41): one roll per volley, SINGLE 1 HP, DOUBLE 2 HP, CRITICAL 4 HP.
        static_assert(battle::kHitDamage == 1 && battle::kDoubleDamage == 2 && battle::kCritDamage == 4, "1 / 2 / 4 HP");
        assert(battle::HitDamage(Zone::kSingle) == 1 && battle::HitDamage(Zone::kDouble) == 2 &&
               battle::HitDamage(Zone::kCritical) == 4);
        assert(battle::ShotsOf(Zone::kSingle) == 1 && battle::ShotsOf(Zone::kDouble) == 2 &&
               battle::ShotsOf(Zone::kCritical) == 1);
        // Bands (PR #39 cutoffs): 1-49 / 50-84 / 85-100; the 4 s timeout (40) is SINGLE = 1 HP.
        for (int m = 1; m <= 100; m++) {
            const Zone z = battle::ShotOf(m);
            assert(z == (m < 50 ? Zone::kSingle : m < 85 ? Zone::kDouble : Zone::kCritical));
        }
        assert(battle::ShotOf(vs::kTimeoutMeter) == Zone::kSingle && battle::HitDamage(battle::ShotOf(vs::kTimeoutMeter)) == 1);
        // Every volley, any side, any power: damage = hits x per-hit, within the band's range.
        const battle::Fighter weak = battle::MakeFighter(0, 2, 16, Attr::kFree, 0, 15, 4);
        const battle::Fighter strong = battle::MakeFighter(1, 9, 200, Attr::kVaccine, 4, 30, 4);
        bool seen[3][5] = {};
        battle::Rng rng{0xC0FFEEu};
        for (int m = 1; m <= 100; m++) {
            const Zone z = battle::ShotOf(m);
            for (int t = 0; t < 60; t++) {
                const battle::Volley v = battle::Fire((t & 1) ? weak : strong, (t & 1) ? strong : weak, m, rng);
                assert(v.zone == z && v.shots == battle::ShotsOf(z) && v.hits <= v.shots);
                assert(v.damage == (v.hits ? battle::HitDamage(z) : 0));
                assert(v.crit == (z == Zone::kCritical && v.hits > 0));
                seen[static_cast<int>(z)][v.damage] = true;
            }
        }
        assert(seen[0][0] && seen[0][1] && !seen[0][2]);                 // SINGLE: 0 or 1
        assert(seen[1][0] && !seen[1][1] && seen[1][2] && !seen[1][4]);  // DOUBLE: 0 or 2, never 1 (PR #41)
        assert(seen[2][0] && seen[2][4] && !seen[2][1] && !seen[2][2]);  // CRITICAL: 0 or 4
        // 1v1 (SPAR / wild / ADVENTURE / COLOSSEUM 1v1): player and foe (ai_meter) alike.
        for (int fm : {10, 60, 95}) {
            for (uint32_t seed = 1; seed < 60; seed++) {
                battle::Battle b;
                b.Start(strong, weak, seed, fm);
                int round = 0;
                while (!b.over) {
                    const int m = 1 + static_cast<int>((seed * 37 + static_cast<uint32_t>(round) * 11) % 100);
                    const int me = b.me.hp, foe = b.foe.hp;
                    const battle::Exchange ex = b.Round(m);
                    assert(ex.zone == battle::ShotOf(m));
                    assert(ex.my_damage == (ex.my_hits ? battle::HitDamage(ex.zone) : 0));
                    assert(b.foe.hp == std::max(0, foe - ex.my_damage));
                    if (ex.foe_shots > 0) {
                        assert(ex.foe_shots == battle::ShotsOf(ex.foe_zone));
                        assert(ex.foe_damage == (ex.foe_hits ? battle::HitDamage(ex.foe_zone) : 0));
                        assert(b.me.hp == std::max(0, me - ex.foe_damage));
                    }
                    round++;
                }
                assert(b.round <= battle::kMaxRounds);
            }
        }
        // 2v2 (COLOSSEUM tag cups): every volley on the same table, 30 HP pools.
        for (uint32_t seed = 1; seed < 80; seed++) {
            battle::TagBattle tg;
            tg.Start(strong, weak, weak, strong, seed, 30, 90);
            int round = 0;
            while (!tg.over) {
                const int m1 = 1 + static_cast<int>((seed * 13 + static_cast<uint32_t>(round) * 29) % 100);
                const int m2 = 101 - m1;
                const battle::TagExchange tx = tg.Round(m1, m2);
                for (const battle::Volley* v : {&tx.pet, &tx.ally, &tx.foe1, &tx.foe2}) {
                    if (v->shots == 0) continue;
                    assert(v->damage == (v->hits ? battle::HitDamage(v->zone) : 0) && v->shots == battle::ShotsOf(v->zone));
                }
                assert(tx.pet.shots == 0 || tx.pet.zone == battle::ShotOf(m1));
                assert(tx.ally.shots == 0 || tx.ally.zone == battle::ShotOf(m2));
                round++;
            }
        }
        // The renderer's plan carries the same per-hit HP.
        battle::Battle b;
        b.Start(strong, weak, 7, 50);
        for (int m : {20, 70, 90}) {
            if (b.over) break;
            const battle::Exchange ex = b.Round(m);
            const vs::RoundPlan p = vs::PlanRound(ex);
            assert(p.count >= 1 && p.v[0].damage == (p.v[0].hits ? battle::HitDamage(battle::ShotOf(m)) : 0));
        }
        // TRAIN drills: no DP, no record change; wild fights still cost DP.
        Engine e = Pet();
        const PetState s0 = e.state();
        assert(e.Train(3).ok && e.state().dp == s0.dp && e.state().battles_total == s0.battles_total &&
               e.state().wins_total == s0.wins_total);
    }

    static void EncounterTests() {
        using vs::Phase;
        vs::Flow f;
        vs::EncounterBeat beat;
        const uint32_t foe_a = vs::EncounterKey(1, vs::Mode::kSpar, 0, 42);
        // A new SPAR: the intro against a newly met foe plays the angry beat once.
        f.Begin(vs::Mode::kSpar, false, false);
        assert(f.phase == Phase::kIntro && beat.Meet(foe_a) && beat.showing(f.phase));
        auto want = [&](bool hit, bool attacking, int anim) {
            return pose::BattleWant(hit, attacking, f.phase == Phase::kResult, f.phase == Phase::kBanner, f.won,
                                    beat.showing(f.phase), anim);
        };
        assert(want(false, false, 0) == pose::kAngry);
        int angry_ticks = 0;
        for (int t = 0; t < 400; t++) {  // 16 s of page ticks: the intro, the meter, the rounds
            beat.Update(f.phase);
            if (want(false, false, t & 1) == pose::kAngry) angry_ticks++;
            if (f.phase == Phase::kMeter) {
                assert(!beat.showing(f.phase) && want(false, false, t & 1) == ((t & 1) ? pose::kIdle1 : pose::kIdle0));
                if (f.volley_ready) {
                    f.TakeVolley();
                    // Firing: attack while the shot flies, then idle again.
                    assert(want(false, true, 0) == pose::kAttack);
                    assert(want(true, false, 1) == pose::kHurt1);
                    f.RoundPlayed(false);
                    assert(want(false, false, 0) == pose::kIdle0);
                }
            }
            f.Update(40);
        }
        assert(angry_ticks > 0 && angry_ticks <= vs::kIntroMs / 40 + 1);  // ~0.8 s, once
        // The same foe again (a re-fight / CONTINUE): no replay.
        f.Fight(false);
        assert(f.phase == Phase::kIntro && !beat.Meet(foe_a) && !beat.showing(f.phase));
        assert(want(false, false, 0) == pose::kIdle0);
        // A FIGHT / EXIT prompt between waves never shows it.
        f.Begin(vs::Mode::kAdventure, false, true);
        assert(f.phase == Phase::kPrompt && !beat.showing(f.phase));
        // The next wave's new foe: its own one-time beat.
        f.Fight(false);
        const uint32_t wave2 = vs::EncounterKey(1, vs::Mode::kAdventure, 1 * 8 + 1, 17);
        assert(beat.Meet(wave2) && beat.showing(f.phase));
        beat.Update(Phase::kMeter);
        assert(!beat.showing(Phase::kIntro));  // ended with the intro: never back
        // Keys differ per run / mode / step / foe.
        std::set<uint32_t> keys;
        for (uint32_t run = 1; run < 4; run++)
            for (int step = 0; step < 4; step++)
                for (int foe = 0; foe < 4; foe++) keys.insert(vs::EncounterKey(run, vs::Mode::kCup, step, foe));
        assert(keys.size() == 48);
        // Decided: happy on a win, hurt on a loss; the banner is the winners'.
        assert(pose::BattleWant(false, false, true, false, true, false, 0) == pose::kHappy);
        assert(pose::BattleWant(false, false, true, false, false, false, 0) == pose::kHurt0);
        assert(pose::BattleWant(false, false, false, true, true, false, 1) == pose::kHappy);
        // Sick pets keep hurt frames through PickPetPose even when idle is asked.
        const uint32_t have = pose::Bit(pose::kIdle0) | pose::Bit(pose::kIdle1) | pose::Bit(pose::kHurt0) | pose::Bit(pose::kAngry);
        assert(pose::PickPetPose(have, pose::kIdle0, 0, true).frame == pose::kHurt0);
        assert(pose::PickPetPose(have, pose::kAngry, 0, false).frame == pose::kAngry);  // angry.bin still first
        assert(pose::PickPetPose(have, pose::kIdle1, 1, false).frame == pose::kIdle1);
    }

    static void SaveTests() {
        static_assert(kSaveVersion >= 7, "PR #40 kept save v7 (PR #41: v8)");
        Engine e = Pet();
        assert(e.BuySupp(2).ok && e.BuyBackground(e.ShelfOf(Category::kBg, 20260601).item[0]).ok);
        PetState s = e.state();
        s.dp = 4;
        s.trophy_bits = 0x0013;
        s.areas_cleared = 0x1F;
        s.earn_total = 1234;
        Engine a;
        assert(a.Load(&s, sizeof(s)));
        Engine b;
        assert(b.Load(&a.state(), sizeof(PetState)));
        const PetState& r = b.state();
        assert(r.version == kSaveVersion && r.dp == 4 && r.trophy_bits == 0x0013 && r.areas_cleared == 0x1F);
        assert(r.earn_total == 1234 && r.bg_owned == s.bg_owned && r.acc_owned == s.acc_owned && r.supp_inv[2] == 1);
        assert(std::memcmp(r.meal_inv2, s.meal_inv2, sizeof(r.meal_inv2)) == 0);
    }

    int main() {
        FeedTests();
        HomeTests();
        ShopTests();
        DamageTests();
        EncounterTests();
        SaveTests();
        std::puts("tama pr40 ok");
        return 0;
    }
    """
)


class TamaPr40Test(unittest.TestCase):
    def test_pr40(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(PR40_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama pr40 ok", out.stdout)


def _body(text, start, end):
    i = text.find(start)
    assert i >= 0, start
    j = text.find(end, i + len(start))
    return text[i:j if j >= 0 else len(text)]


class TamaPr40WiringTest(unittest.TestCase):
    """Source checks for the LVGL side (not host-compiled)."""

    def setUp(self):
        self.page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        self.page_h = (BOARD / "tama_page.h").read_text(encoding="utf-8")

    def test_feed_is_an_icon_grid(self):
        feed = _body(self.page, "void TamaPage::BuildFeed() {", "void TamaPage::BuildToilet() {")
        self.assertIn("shop::FeedItems(cat, stock, ids", feed)
        self.assertIn("AddCatTabs(kFeedIcons, shop::kFeedTabs, feed_tab_, kActFeedTab)", feed)
        self.assertIn("AddItemGrid(slots, n)", feed)
        self.assertIn("AddShopAction()", feed)
        self.assertIn('"FREE"', feed)
        self.assertIn('"x%d"', feed)
        self.assertNotIn("AddButton(", feed)  # no text rows of names
        self.assertIn("ui_icons::kShopFood, ui_icons::kShopSnack", feed)
        self.assertIn("ui_icons::kShopSupp", feed)
        # The action button EATs / USEs; free basics are unlimited.
        go = _body(self.page, "bool TamaPage::ShopGoAction", "// One button for the selected slot")
        self.assertIn("case GridView::kFeed:", go)
        self.assertIn("kActFeed : cat == shop::Category::kSnack ? kActSnack : kActUseSupp", go)

    def test_home_tabs(self):
        care = _body(self.page, "void TamaPage::BuildCare() {", "// ===")
        self.assertIn("ui_icons::kShopBg, ui_icons::kShopAcc", care)
        self.assertIn("ui_icons::kCare", care)
        self.assertIn("AddCatTabs(kHomeIcons, shop::kHomeTabs, tab, kActHomeTab)", care)
        self.assertIn("BuildHomeGrid()", care)
        # ANYA CARE keeps its behaviour.
        self.assertIn("kActDaycare", care)
        self.assertIn("AddLightsButton()", care)
        home = _body(self.page, "void TamaPage::BuildHomeGrid() {", "// Item art for a grid slot")
        self.assertIn("shop::HomeItems(tab, probe.owned()", home)
        self.assertIn("kSlotSeason", home)  # the AUTO tile's festival dot (PR #39)
        self.assertIn('"AUTO"', home)
        self.assertIn('"NONE"', home)
        go = _body(self.page, "bool TamaPage::ShopGoAction", "// One button for the selected slot")
        self.assertIn("case GridView::kHome:", go)
        self.assertIn("kActRoomAuto", go)
        self.assertIn("kActEquipBg", go)
        self.assertIn("kActEquipWear", go)

    def test_shop_sale_only(self):
        self.assertNotIn("item_shop_", self.page + self.page_h)
        self.assertNotIn("kActItemMode", self.page)
        self.assertNotIn("BuildOwned", self.page + self.page_h)
        self.assertNotIn("kSlotOwned", self.page + self.page_h)
        shelf = _body(self.page, "void TamaPage::BuildShopShelf() {", "// HOME > BG / ACC")
        self.assertNotIn('"OWN"', shelf)
        self.assertIn("All rooms are yours", shelf)
        self.assertIn("All accessories are yours", shelf)
        go = _body(self.page, "bool TamaPage::ShopGoAction", "// One button for the selected slot")
        shop_case = _body(go, "case GridView::kShop:", "case GridView::kFeed:")
        self.assertNotIn("Equip", shop_case)

    def test_tab_clicks_never_rebuild_inside_the_click(self):
        m = re.search(r"if \(action == kActFeedTab \|\| action == kActHomeTab\) \{(.*?)\n    \}", self.page, re.S)
        self.assertIsNotNone(m)
        self.assertIn("panel_dirty_ = true", m.group(1))
        self.assertNotIn("RebuildPanel", m.group(1))
        tabs = _body(self.page, "void TamaPage::AddCatTabs", "void TamaPage::AddShopTabs")
        self.assertIn("ShopTile(row, 1 + i * 44, 44, kTabH", tabs)  # 44 px columns, rule 24
        self.assertIn("lv_obj_set_size(tab, 44, 34)", tabs)

    def test_encounter_beat_wiring(self):
        self.assertIn("tama::vs::EncounterBeat encounter_;", self.page_h)
        self.assertIn("encounter_.Meet(vs::EncounterKey(run_serial_, flow_.mode, step, bfoe_))", self.page)
        self.assertIn("encounter_.Update(flow_.phase);", self.page)
        self.assertIn("won == mine, encounter_.showing(ph), anim)", self.page)
        self.assertNotIn("st_.pending_foe >= 0 && screen_ == Screen::kBattle", self.page)
        self.assertNotIn("TamaCache::kAngry", self.page)  # no habitat angry hold

    def test_meter_text_and_pips(self):
        # PR #41: DOUBLE is one 2 HP roll; one pip per HP (1 / 2 / 4).
        self.assertIn("Meter 1-49 SINGLE 1 HP, 50-84 DOUBLE 2 HP, 85+ CRITICAL 4 HP.", self.page)
        self.assertIn("const int pips = battle::HitDamage(zone);", self.page)

    def test_halal_menu_and_no_banned_words(self):
        data = (BOARD / "tama_data.h").read_text(encoding="utf-8").lower()
        for word in ("pork", "ham ", "bacon", "gelatin", "beer", "wine", "sake", "alcohol\""):
            names = re.findall(r'\{"([^"]+)", \d+, \d+, \d+\}', data)
            for n in names:
                self.assertNotIn(word.strip(), n.lower(), n)
        banned = re.compile(r"digimon|bandai|godzilla|ver\.20|megahit", re.IGNORECASE)
        for f in ["tama_page.cc", "tama_shop.h", "tama_shop.cc", "sprite_pose.h", "tama_vs_flow.h", "tama_battle.h"]:
            self.assertIsNone(banned.search((BOARD / f).read_text(encoding="utf-8")), f)


if __name__ == "__main__":
    unittest.main()

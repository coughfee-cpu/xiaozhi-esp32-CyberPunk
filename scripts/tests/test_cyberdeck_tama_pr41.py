"""PR #41 host tests: EXPLORE as a timed / step-based outing (Stage II+ gate,
sick block, earn::kExplore with its daily cap, the current drop pool, the
SPAR pending_foe hand-off), save v8 (v7 blobs migrate in place, NVS and the
microSD frame alike) and the shot meter's one-roll DOUBLE (1 / 2 / 4 HP)."""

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

PR41_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstddef>
    #include <cstdio>
    #include <cstring>
    #include <set>
    #include <string>
    #include "save_format.h"
    #include "sprite_pose.h"
    #include "tama_battle.h"
    #include "tama_engine.h"
    #include "tama_outing.h"
    #include "tama_vs_flow.h"

    using namespace tama;
    using battle::Zone;

    static void Settle(Engine& e) {
        Result ev;
        while (e.TakeEvent(ev)) {}
    }

    static Engine Reload(const PetState& s) {
        Engine out;
        assert(out.Load(&s, sizeof(s)));
        return out;
    }

    // A pet at `stage`, awake, healthy, fed.
    static Engine PetAt(Stage stage) {
        Engine e;
        e.ChooseEgg(0);
        e.SetDaycare(true);
        while (e.stage() != stage) e.TickMinute();
        e.SetDaycare(false);
        Settle(e);
        PetState s = e.state();
        s.credits = 500;
        s.sleep = 0;
        s.lights_off = 0;
        s.sick = 0;
        s.poop = 0;
        s.hunger = 4;
        s.happy = 4;
        return Reload(s);
    }

    static std::set<int> Owned(const Engine& e) {
        std::set<int> out;
        for (int k = 0; k < kAccessories; k++) {
            if (e.owns_wear(kWearables + k)) out.insert(kWearables + k);
        }
        return out;
    }

    static void GateTests() {
        Result r;
        Engine egg;
        egg.ChooseEgg(0);
        r = egg.Explore(0);
        assert(!r.ok && egg.outing() == outing::State::kNone);  // "still incubating"
        Engine baby1 = PetAt(Stage::kBaby);
        r = baby1.Explore(0);
        assert(!r.ok && std::strstr(r.msg, "Stage II") != nullptr && baby1.outing() == outing::State::kNone);
        Engine baby2 = PetAt(Stage::kBaby2);  // Stage II: like TRAIN / SPAR / ADVENTURE / COLOSSEUM
        const int hun = baby2.state().hunger;
        r = baby2.Explore(1);
        assert(r.ok && baby2.outing() == outing::State::kAway && baby2.state().hunger == hun - 1);
        // Sick / injured: refused, nothing spent (the page shakes the head).
        PetState s = PetAt(Stage::kTeen).state();
        s.sick = 1;
        Engine sick = Reload(s);
        r = sick.Explore(0);
        assert(!r.ok && std::strstr(r.msg, "sick") != nullptr && sick.state().hunger == s.hunger &&
               sick.outing() == outing::State::kNone);
        // Starving and asleep: refused.
        s = PetAt(Stage::kTeen).state();
        s.hunger = 0;
        Engine hungry = Reload(s);
        assert(!hungry.Explore(0).ok && hungry.outing() == outing::State::kNone);
        s = PetAt(Stage::kTeen).state();
        s.sleep = static_cast<uint8_t>(Sleep::kNight);
        Engine sleeper = Reload(s);
        assert(!sleeper.Explore(0).ok && sleeper.outing() == outing::State::kNone);
    }

    static void TripTests() {
        // Departure: 1 hunger heart only (no DP, weight or battle record).
        Engine e = PetAt(Stage::kTeen);
        const PetState before = e.state();
        Result r = e.Explore(2);
        assert(r.ok && std::strstr(r.msg, "Chrome Docks") != nullptr);
        const PetState& s = e.state();
        assert(s.outing == static_cast<uint8_t>(outing::State::kAway) && s.outing_dest == 2);
        assert(s.explore_cd == outing::kOutingMinutes && s.outing_steps == 0);
        assert(s.dp == before.dp && s.weight == before.weight && s.battles_total == before.battles_total &&
               s.stage_battles == before.stage_battles && s.hunger == before.hunger - 1);
        assert(!e.Explore(3).ok || e.outing() == outing::State::kAway);  // a second call only reports progress
        assert(e.state().outing_dest == 2);
        // By time: back after exactly kOutingMinutes.
        for (int k = 0; k < outing::kOutingMinutes - 1; k++) e.TickMinute();
        assert(e.outing() == outing::State::kAway && e.state().explore_cd == 1);
        Settle(e);
        e.TickMinute();
        assert(e.outing() == outing::State::kBack && e.state().explore_cd == 0);
        Result ev;
        assert(e.TakeEvent(ev) && std::strstr(ev.msg, "CLAIM") != nullptr);
        // Waiting to claim: more minutes change nothing.
        for (int k = 0; k < 90; k++) e.TickMinute();
        assert(e.outing() == outing::State::kBack);

        // By steps: back as soon as kOutingSteps were walked, minutes left or not.
        Engine w = PetAt(Stage::kTeen);
        w.FeedSteps(1000, 20261225);  // steps before departure don't count
        assert(w.Explore(0).ok);
        w.TickMinute();
        w.FeedSteps(1000 + outing::kOutingSteps - 1, 20261225);
        assert(w.outing() == outing::State::kAway && w.state().outing_steps == outing::kOutingSteps - 1);
        w.FeedSteps(1000 + outing::kOutingSteps, 20261225);
        assert(w.outing() == outing::State::kBack && w.state().explore_cd == 0);
        assert(outing::Arrived(5, outing::kOutingSteps) && outing::Arrived(0, 0) && !outing::Arrived(1, 299));

        // Reboot mid-trip: the save keeps place, minutes and steps.
        Engine m = PetAt(Stage::kTeen);
        assert(m.Explore(4).ok);
        for (int k = 0; k < 7; k++) m.TickMinute();
        m.FeedSteps(120, 20261225);
        Engine after = Reload(m.state());
        assert(after.outing() == outing::State::kAway && after.state().outing_dest == 4);
        assert(after.state().explore_cd == outing::kOutingMinutes - 7 && after.state().outing_steps == 120);
        after.FeedSteps(120 + 180, 20261225);
        assert(after.outing() == outing::State::kBack);
        Engine back = Reload(after.state());  // a reboot while waiting keeps the CLAIM
        assert(back.outing() == outing::State::kBack);

        // CANCEL: home early, hunger heart back, no find; never while back.
        Engine c = PetAt(Stage::kTeen);
        const PetState c0 = c.state();
        assert(c.Explore(1).ok);
        c.TickMinute();
        r = c.CancelOuting();
        assert(r.ok && c.outing() == outing::State::kNone && c.state().hunger == c0.hunger);
        assert(c.state().credits == c0.credits && c.state().pending_foe == c0.pending_foe);
        assert(!c.CancelOuting().ok && !c.ClaimOuting().ok);
        assert(c.Explore(1).ok);
        for (int k = 0; k < outing::kOutingMinutes; k++) c.TickMinute();
        assert(!c.CancelOuting().ok && c.outing() == outing::State::kBack);
        assert(c.Explore(-1).ok && c.outing() == outing::State::kNone);  // explore again = claim

        // Claiming while asleep: no disturbance, no wake-up.
        Engine z = PetAt(Stage::kTeen);
        assert(z.Explore(0).ok);
        for (int k = 0; k < outing::kOutingMinutes; k++) z.TickMinute();
        PetState zs = z.state();
        zs.sleep = static_cast<uint8_t>(Sleep::kNight);
        zs.lights_off = 1;
        zs.disturb = 0;
        Engine zz = Reload(zs);
        assert(zz.ClaimOuting().ok && zz.state().disturb == 0 && zz.asleep());
    }

    static void ClaimTests() {
        bool saw[4] = {};
        bool meal2 = false, snack2 = false, supp = false, acc = false;
        for (int i = 0; i < 1500; i++) {
            Engine e = PetAt(Stage::kAdult);
            PetState s = e.state();
            s.rng = 0x1234567u + static_cast<uint32_t>(i) * 2654435761u;
            s.steps_seen = (i % 3) * 3000;
            e = Reload(s);
            e.SetToday(20260701);  // no festival: seasonal accessories never drop
            const PetState b = e.state();
            const shop::Stock st0 = e.stock();
            const std::set<int> owned0 = Owned(e);
            assert(e.Explore(i % kDestinations).ok);
            for (int k = 0; k < outing::kOutingMinutes; k++) e.TickMinute();
            Settle(e);
            const Result r = e.ClaimOuting();
            assert(r.ok && e.outing() == outing::State::kNone);
            const PetState& a = e.state();
            if (a.pending_foe >= 0 && b.pending_foe < 0) {
                saw[3] = true;
                assert(r.foe == a.pending_foe && a.encounters == b.encounters + 1);
                // SPAR's slot: the fight keeps every battle rule (1 DP, -4 g, record).
                Result cr;
                assert(e.CanBattle(cr, vs::Entry::kSpar));
                const int dp = a.dp, battles = static_cast<int>(a.battles_total);
                e.RecordBattle(a.pending_foe, true, BattleKind::kWild);
                assert(e.state().dp == dp - 1 && static_cast<int>(e.state().battles_total) == battles + 1);
                assert(e.state().pending_foe == -1);
                continue;
            }
            if (a.credits > b.credits) {
                saw[1] = true;
                const int got = static_cast<int>(a.credits - b.credits);
                assert(got >= earn::kExploreCoinMin && got <= earn::kExploreCoinMax);
                assert(e.earned_today(earn::kExplore) == got);
                char tail[16];
                std::snprintf(tail, sizeof(tail), " +%d CR", got);  // the wallet's own unit
                assert(std::strstr(r.msg, tail) != nullptr);
                continue;
            }
            bool heart = false;
            for (int n = 0; n < kNpcs; n++) heart = heart || a.hearts[n] > b.hearts[n];
            if (heart) {
                saw[0] = true;
                continue;
            }
            // An item: exactly one new thing, from the current catalogues.
            saw[2] = true;
            const shop::Stock st1 = e.stock();
            int changed = 0;
            for (int m = 0; m < kMeals; m++) {
                if (st1.meal[m] != st0.meal[m]) {
                    changed++;
                    assert(m != 0 && st1.meal[m] == st0.meal[m] + 1);  // never the free ration
                    meal2 = meal2 || m >= kFoods;
                }
            }
            for (int n = 0; n < kAllSnacks; n++) {
                if (st1.snack[n] != st0.snack[n]) {
                    changed++;
                    snack2 = snack2 || n >= kSnacks;
                }
            }
            for (int k = 0; k < kSupps; k++) {
                if (st1.supp[k] != st0.supp[k]) {
                    changed++;
                    supp = true;
                }
            }
            const std::set<int> owned1 = Owned(e);
            if (owned1 != owned0) {
                changed++;
                acc = true;
                assert(owned1.size() == owned0.size() + 1);
                for (int item : owned1) {
                    if (!owned0.count(item)) assert(kAccTable[item - kWearables].festival == 0);
                }
            }
            assert(changed == 1);
        }
        assert(saw[0] && saw[1] && saw[2] && saw[3]);
        assert(meal2 && snack2 && supp && acc);  // PR #37 meals / snacks, supplements, accessories

        // Owned accessories never drop again: with every everyday one owned, none comes.
        for (int i = 0; i < 400; i++) {
            Engine e = PetAt(Stage::kAdult);
            PetState s = e.state();
            s.acc_owned = static_cast<uint16_t>((1u << kAccessories) - 1);
            s.rng = 0xBEEF00u + static_cast<uint32_t>(i) * 977u;
            s.pending_foe = 0;  // no wild draw
            e = Reload(s);
            e.SetToday(20261225);
            assert(e.Explore(0).ok);
            for (int k = 0; k < outing::kOutingMinutes; k++) e.TickMinute();
            e.ClaimOuting();
            assert(e.state().acc_owned == s.acc_owned);
        }
        // Festival day: today's festival accessory may drop, other seasonal ones never.
        bool santa = false;
        for (int i = 0; i < 3000 && !santa; i++) {
            Engine e = PetAt(Stage::kAdult);
            PetState s = e.state();
            s.rng = 0xA5A5u + static_cast<uint32_t>(i) * 7919u;
            s.pending_foe = 0;
            s.acc_owned = static_cast<uint16_t>(0x7u << 6);  // the 3 everyday ones
            e = Reload(s);
            e.SetToday(20261225);  // Christmas
            assert(e.Explore(0).ok);
            for (int k = 0; k < outing::kOutingMinutes; k++) e.TickMinute();
            e.ClaimOuting();
            const uint16_t added = static_cast<uint16_t>(e.state().acc_owned & ~s.acc_owned);
            assert(added == 0 || added == 1u);  // bit 0 = Santa Hat only
            santa = added == 1u;
        }
        assert(santa);
    }

    static void EarnTests() {
        static_assert(earn::kExplore == earn::kV7Sources && earn::kSources == earn::kV7Sources + 1, "appended");
        assert(std::string(earn::SourceId(earn::kExplore)) == "explore");
        assert(earn::kDailyCap[earn::kExplore] == earn::kExploreDailyCapValue && earn::kExploreDailyCapValue > 0);
        assert(earn::kDailyCap[earn::kOther] == 0);  // play tips unchanged
        Engine e = PetAt(Stage::kTeen);
        e.SetToday(20261225);
        const uint32_t cr = e.state().credits;
        assert(e.Earn(earn::kExplore, 50) == 50);
        assert(e.Earn(earn::kExplore, 50) == earn::kExploreDailyCapValue - 50);
        assert(e.Earn(earn::kExplore, 50) == 0);
        assert(e.earned_today(earn::kExplore) == earn::kExploreDailyCapValue);
        assert(e.state().credits == cr + earn::kExploreDailyCapValue && e.state().earn_explore == earn::kExploreDailyCapValue);
        assert(e.earned_today(earn::kOther) == 0);  // its own counter, not kOther's
        // The cap is per day: a new day pays again; the total keeps everything.
        e.SetToday(20261226);
        assert(e.earned_today(earn::kExplore) == 0 && e.Earn(earn::kExplore, 30) == 30);
        assert(e.earned_today_total() >= 30);
        // A capped coin find becomes an item, never nothing.
        for (int i = 0; i < 200; i++) {
            Engine f = PetAt(Stage::kTeen);
            f.SetToday(20261225);
            f.Earn(earn::kExplore, 1000);
            PetState s = f.state();
            s.rng = 0x77u + static_cast<uint32_t>(i) * 104729u;
            s.pending_foe = 0;
            f = Reload(s);
            f.SetToday(20261225);
            const uint32_t c0 = f.state().credits;
            assert(f.Explore(0).ok);
            for (int k = 0; k < outing::kOutingMinutes; k++) f.TickMinute();
            const Result r = f.ClaimOuting();
            assert(r.ok && f.state().credits == c0 && std::strstr(r.msg, "coins") == nullptr);
        }
        assert(earn::ExploreCoins(0) == earn::kExploreCoinMin && earn::ExploreCoins(35) == earn::kExploreCoinMax);
    }

    static void OutingPureTests() {
        assert(outing::kOutingMinutes == 20 && outing::kOutingSteps == 300);
        char buf[8];
        outing::FormatLeft(buf, sizeof(buf), 17, 0);
        assert(std::string(buf) == "17:00");
        outing::FormatLeft(buf, sizeof(buf), 17, 15);
        assert(std::string(buf) == "16:45");
        outing::FormatLeft(buf, sizeof(buf), 0, 30);
        assert(std::string(buf) == "00:00");
        assert(outing::ProgressPercent(20, 0) == 0 && outing::ProgressPercent(10, 0) == 50);
        assert(outing::ProgressPercent(20, 150) == 50 && outing::ProgressPercent(15, 240) == 80);
        assert(outing::ProgressPercent(0, 0) == 100 && outing::StepPercent(900) == 100);
        assert(outing::WildPercent(0, 0) == 12 && outing::WildPercent(2000, 300) == 25 &&
               outing::WildPercent(100000, 100000) == 35);
        assert(outing::Outcome(5, 99, 12, true) == outing::Find::kWild);
        assert(outing::Outcome(5, 10, 12, false) == outing::Find::kNpc);
        assert(outing::Outcome(50, 34, 12, true) == outing::Find::kNpc);
        assert(outing::Outcome(50, 35, 12, true) == outing::Find::kCoins);
        assert(outing::Outcome(50, 65, 12, true) == outing::Find::kItem);
    }

    // The PR #40 v7 layout, as shipped (earn_today held 9 sources).
    struct ShippedV7 : PetStateV6 {
        int32_t earn_day;
        uint16_t earn_today[9];
        uint32_t earn_total;
        uint8_t step_ms_paid;
        uint8_t reserved10[3];
    };
    static_assert(sizeof(ShippedV7) == sizeof(PetStateV7), "v7 layout frozen byte for byte");
    static_assert(sizeof(PetState) > sizeof(PetStateV7) && kSaveVersion == 8, "save v8");

    static void MigrationTests() {
        Engine e = PetAt(Stage::kAdult);
        PetState s = e.state();
        s.version = 7;
        s.dp = 3;
        s.trophy_bits = 0x0019;
        s.areas_cleared = 0x3F;
        s.bg_owned = 0x0007;
        s.bg_equipped = 2;
        s.bg_auto = 0;
        s.acc_owned = 0x0141;
        s.wear_equipped = static_cast<int8_t>(kWearables + 6);
        s.meal_inv2[3] = 5;
        s.snack_inv2[1] = 2;
        s.supp_inv[4] = 7;
        s.food_inv[2] = 9;
        s.earn_day = 4242;
        s.earn_today[earn::kTrain] = 120;
        s.earn_today[earn::kOther] = 9;
        s.earn_total = 98765;
        s.step_ms_paid = 3;
        s.credits = 4321;
        s.explore_cd = 13;  // the old post-trip cooldown
        s.battles_total = 40;
        s.wins_total = 31;
        // The v7 blob as the PR #40 firmware wrote it: exactly sizeof(PetStateV7) bytes.
        uint8_t blob[sizeof(PetStateV7)];
        std::memcpy(blob, &s, sizeof(blob));
        for (int path = 0; path < 2; path++) {
            Engine m;
            if (path == 0) {
                assert(m.Load(blob, sizeof(blob)));  // NVS
            } else {
                // /sdcard/save/tama.sav: "TMSV" + length + CRC-32 + the blob.
                const std::vector<uint8_t> framed = save_format::FrameBlob(blob, sizeof(blob));
                const uint8_t* payload = nullptr;
                size_t len = 0;
                assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len) && len == sizeof(blob));
                assert(m.Load(payload, static_cast<uint32_t>(len)));
            }
            const PetState& r = m.state();
            assert(r.version == kSaveVersion && r.egg == s.egg && r.local == s.local && r.gen == s.gen);
            assert(r.dp == 3 && r.trophy_bits == 0x0019 && r.areas_cleared == 0x3F);
            assert(r.bg_owned == 0x0007 && r.bg_equipped == 2 && r.bg_auto == 0);
            assert(r.acc_owned == 0x0141 && r.wear_equipped == kWearables + 6);
            assert(r.meal_inv2[3] == 5 && r.snack_inv2[1] == 2 && r.supp_inv[4] == 7 && r.food_inv[2] == 9);
            assert(r.earn_day == 4242 && r.earn_today[earn::kTrain] == 120 && r.earn_today[earn::kOther] == 9);
            assert(r.earn_total == 98765 && r.step_ms_paid == 3 && r.credits == 4321);
            assert(r.battles_total == 40 && r.wins_total == 31);
            assert(r.earn_explore == 0 && r.outing == 0 && r.outing_steps == 0 && r.explore_cd == 0);
            // Round trip as v8.
            Engine again;
            assert(again.Load(&r, sizeof(PetState)) && std::memcmp(&again.state(), &r, sizeof(PetState)) == 0);
        }
        // A v8 blob with a running trip survives the SD frame too.
        Engine t = PetAt(Stage::kTeen);
        assert(t.Explore(3).ok);
        for (int k = 0; k < 5; k++) t.TickMinute();
        const std::vector<uint8_t> framed = save_format::FrameBlob(&t.state(), sizeof(PetState));
        const uint8_t* payload = nullptr;
        size_t len = 0;
        assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len));
        Engine u;
        assert(u.Load(payload, static_cast<uint32_t>(len)) && u.outing() == outing::State::kAway &&
               u.state().explore_cd == outing::kOutingMinutes - 5 && u.state().outing_dest == 3);
        // Garbage outing fields are cleared, never trusted.
        PetState g = t.state();
        g.outing = 9;
        Engine gg;
        assert(gg.Load(&g, sizeof(g)) && gg.outing() == outing::State::kNone);
    }

    static void DamageTests() {
        static_assert(battle::kHitDamage == 1 && battle::kDoubleDamage == 2 && battle::kCritDamage == 4, "1 / 2 / 4");
        assert(battle::HitDamage(Zone::kSingle) == 1 && battle::HitDamage(Zone::kDouble) == 2 &&
               battle::HitDamage(Zone::kCritical) == 4);
        assert(battle::ShotsOf(Zone::kDouble) == 2);  // still two projectiles on screen
        assert(battle::HitDamage(battle::ShotOf(vs::kTimeoutMeter)) == 1);  // 4 s timeout: bar 1
        const battle::Fighter weak = battle::MakeFighter(0, 2, 16, Attr::kFree, 0, 15, 4);
        const battle::Fighter strong = battle::MakeFighter(1, 9, 200, Attr::kVaccine, 4, 30, 4);
        int seen[3][5] = {};
        battle::Rng rng{0x41u};
        for (int m = 1; m <= 100; m++) {
            const Zone z = battle::ShotOf(m);
            for (int t = 0; t < 80; t++) {
                const battle::Volley v = battle::Fire((t & 1) ? weak : strong, (t & 1) ? strong : weak, m, rng);
                assert(v.hits == 0 || v.hits == v.shots);  // one roll: all projectiles land or none
                assert(v.damage == (v.hits ? battle::HitDamage(z) : 0));
                seen[static_cast<int>(z)][v.damage]++;
            }
        }
        assert(seen[0][0] && seen[0][1] && !seen[0][2] && !seen[0][4]);
        assert(seen[1][0] && seen[1][2] && !seen[1][1] && !seen[1][4]);  // bar 2: 2 HP or a miss, never 1
        assert(seen[2][0] && seen[2][4] && !seen[2][1] && !seen[2][2]);
        // 1v1 (SPAR / wild / ADVENTURE / COLOSSEUM 1v1), player and foe: HP math = the rolled damage.
        for (int fm : {20, 70, 95}) {
            for (uint32_t seed = 1; seed < 80; seed++) {
                battle::Battle b;
                b.Start(strong, weak, seed, fm);
                for (int round = 0; !b.over; round++) {
                    const int m = 1 + static_cast<int>((seed * 31 + static_cast<uint32_t>(round) * 17) % 100);
                    const int me = b.me.hp, foe = b.foe.hp;
                    const battle::Exchange ex = b.Round(m);
                    assert(ex.my_damage == (ex.my_hits ? battle::HitDamage(ex.zone) : 0));
                    assert(ex.zone != Zone::kDouble || ex.my_damage == 0 || ex.my_damage == 2);
                    assert(b.foe.hp == std::max(0, foe - ex.my_damage));
                    if (ex.foe_shots > 0) {
                        assert(ex.foe_damage == (ex.foe_hits ? battle::HitDamage(ex.foe_zone) : 0));
                        assert(ex.foe_zone != Zone::kDouble || ex.foe_damage != 1);
                        assert(b.me.hp == std::max(0, me - ex.foe_damage));
                    }
                    // The renderer's plan subtracts exactly the rolled damage.
                    const vs::RoundPlan p = vs::PlanRound(ex);
                    int to_foe = 0, to_me = 0;
                    for (int i = 0; i < p.count; i++) {
                        (p.v[i].to == vs::kFoe1 ? to_foe : to_me) += p.v[i].damage;
                        assert(p.v[i].hits == 0 || p.v[i].hits == p.v[i].shots);
                    }
                    assert(to_foe == ex.my_damage && to_me == ex.foe_damage);
                }
            }
        }
        // 2v2 (COLOSSEUM tag cups): pet, ally and both foes on the same table.
        for (uint32_t seed = 1; seed < 80; seed++) {
            battle::TagBattle tg;
            tg.Start(strong, weak, weak, strong, seed, 60, 70);
            for (int round = 0; !tg.over; round++) {
                const int m1 = 50 + static_cast<int>((seed + static_cast<uint32_t>(round)) % 35);  // bar 2
                const int team = tg.team_hp, foes = tg.foe_hp;
                const battle::TagExchange tx = tg.Round(m1, 60);
                int dealt = 0, taken = 0;
                for (const battle::Volley* v : {&tx.pet, &tx.ally}) {
                    if (v->shots == 0) continue;
                    assert(v->zone == Zone::kDouble && (v->damage == 0 || v->damage == 2));
                    dealt += v->damage;
                }
                for (const battle::Volley* v : {&tx.foe1, &tx.foe2}) {
                    if (v->shots == 0) continue;
                    assert(v->damage == (v->hits ? battle::HitDamage(v->zone) : 0));
                    taken += v->damage;
                }
                assert(tg.foe_hp == std::max(0, foes - dealt));
                assert(tg.team_hp == std::max(0, team - taken) || tg.foe_hp == 0);
            }
        }
    }

    int main() {
        GateTests();
        TripTests();
        ClaimTests();
        EarnTests();
        OutingPureTests();
        MigrationTests();
        DamageTests();
        std::puts("tama pr41 ok");
        return 0;
    }
    """
)


class TamaPr41Test(unittest.TestCase):
    def test_pr41(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(PR41_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama pr41 ok", out.stdout)


def _body(text, start, end):
    i = text.find(start)
    assert i >= 0, start
    j = text.find(end, i + len(start))
    return text[i:j if j >= 0 else len(text)]


class TamaPr41WiringTest(unittest.TestCase):
    """Source checks for the LVGL / MCP side (not host-compiled)."""

    def setUp(self):
        self.page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        self.page_h = (BOARD / "tama_page.h").read_text(encoding="utf-8")
        self.game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        self.board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        self.engine = (BOARD / "tama_engine.cc").read_text(encoding="utf-8")

    def test_explore_panel(self):
        body = _body(self.page, "void TamaPage::BuildExplore() {", "\nvoid TamaPage::UpdateOutingCard()")
        self.assertIn('AddText("AT STAGE II", kRed);', body)
        self.assertIn("AtLeast(stg, Stage::kBaby2)", body)
        self.assertIn("ShopTile(row, 1 + d * 44, 44, kTabH, sel, kDim)", body)  # 44 px columns, never overlapping
        self.assertIn("Pack(kActShopSel, d + 8)", body)  # a tile tap only selects (rule 24 rebuild)
        self.assertIn("kActOutingClaim", body)
        self.assertIn("kActOutingCancel", body)
        self.assertIn("UpdateOutingCard();", body)
        # The GO row stays tappable when blocked, so the refusal + head shake show.
        self.assertIn("AddButton(buf, blocked ? kDim : kCyan, kActExplore, shop_sel_);", body)

    def test_live_card_and_badge(self):
        tick = _body(self.page, "void TamaPage::Tick() {", "\nvoid TamaPage::")
        self.assertIn("UpdateOutingCard();", tick)
        self.assertIn("outing_cd_ms_ = lv_tick_get();", tick)
        render = _body(self.page, "void TamaPage::Render() {", "\nvoid TamaPage::RenderSleeper")
        self.assertEqual(render.count("DrawOutingBadge();"), 2)  # awake and asleep paths
        badge = _body(self.page, "void TamaPage::DrawOutingBadge() {", "\n}\n")
        self.assertIn("fight_shown()", badge)  # never over the shot meter / HP bars
        self.assertIn("constexpr int kX = kHabW - 27, kY = 67;", badge)  # under the light button
        sig = _body(self.page, "uint32_t TamaPage::PanelSignature()", "\n}\n")
        self.assertNotIn("mix(st_.explore_cd)", sig)  # the countdown updates labels, not the panel
        self.assertIn("outing_time_lbl_ = outing_time_fill_ = outing_step_lbl_ = outing_step_fill_ = nullptr;", self.page)

    def test_double_shows_two(self):
        impact = _body(self.page, "void TamaPage::PlayImpact(int volley, int shot) {", "\n}\n")
        self.assertIn("if (shot > 0) {", impact)  # the 2 HP land once, with the first projectile
        self.assertIn("dmg_ = v.damage;", impact)
        self.assertNotIn("per_hit", self.page)
        self.assertIn("Meter 1-49 SINGLE 1 HP, 50-84 DOUBLE 2 HP, 85+ CRITICAL 4 HP.", self.page)

    def test_voice_and_status(self):
        self.assertIn("AddOutingJson(root, e);", self.game)
        self.assertIn('cJSON_AddObjectToObject(root, "outing")', self.game)
        self.assertIn('action == "explore_cancel"', self.game)
        self.assertIn('"explore_cancel"', self.board)
        self.assertIn("explore (an outing, Stage II+", self.board)
        self.assertNotIn("Stage IV+; `item` = Neon Alley", self.board)

    def test_place_icons(self):
        icons = (BOARD / "ui_icons.h").read_text(encoding="utf-8")
        for name in ("kPlaceAlley", "kPlaceAkiba", "kPlaceDocks", "kPlaceSpire", "kPlaceSewer"):
            self.assertIn(f"// {name}", icons)

    def test_engine_routes_explore_coins(self):
        body = _body(self.engine, "Result Engine::ClaimOuting() {", "\nResult Engine::OutingItem")
        self.assertIn("Earn(earn::kExplore,", body)
        self.assertIn("AppendCoins(r, paid);", body)
        self.assertNotIn("earn::kOther", _body(self.engine, "Result Engine::Explore(int destination) {",
                                               "\nuint8_t* Engine::MealSlot"))

    def test_no_banned_words(self):
        banned = re.compile(r"digimon|bandai|godzilla|ver\.20|megahit", re.IGNORECASE)
        for f in ["tama_outing.h", "tama_page.cc", "tama_engine.cc", "tama_earn.h", "ui_icons.h", "tama_battle.h"]:
            self.assertIsNone(banned.search((BOARD / f).read_text(encoding="utf-8")), f)


if __name__ == "__main__":
    unittest.main()

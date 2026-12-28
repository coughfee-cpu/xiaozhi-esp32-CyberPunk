"""Host tests for the Cyberdeck [ TAMA ] pet: the pure simulation engine, the
procedural art, and tools/tama_assets.py's SD-card asset format."""

import os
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

ENGINE_TEST = textwrap.dedent(
    r"""
    #include <algorithm>
    #include <cassert>
    #include <cstring>
    #include <cstdio>
    #include <set>
    #include "tama_art.h"
    #include "tama_engine.h"
    using namespace tama;

    static uint16_t sprite[32 * 32];
    static uint16_t room[art::kHabitatW * art::kHabitatH];

    // Stage I-VI evolution math, training, battles, colosseum, save v4.
    static void Settle(Engine& e) {
        Result ev;
        while (e.TakeEvent(ev)) {}
    }
    // Battles cost DP and may injure (PR #35): top DP up and cure first, as a
    // player would with sleep / snacks and DEEP CLEAN.
    static void Refresh(Engine& e) {
        PetState s = e.state();
        s.dp = kMaxDp;
        s.sick = 0;
        assert(e.Load(&s, sizeof(s)));
    }
    // A whole cup run; an injury ends a run, so retry until the trophy comes.
    static void WinCup(Engine& e, int cup) {
        for (int tries = 0; tries < 50; tries++) {
            Refresh(e);
            Result r = e.StartCup(cup);
            assert(r.ok);
            while (e.state().cup_active != 0) {
                Refresh(e);
                Result w = e.RecordBattle(e.cup_foe(), true, BattleKind::kCup);
                if (!w.ok) e.TickMinute();
            }
            if (e.has_trophy(e.cup_trophy(cup))) return;
        }
        assert(!"could not win the cup");
    }
    static void Win(Engine& e, int foe, BattleKind kind) {
        for (int i = 0; i < 200; i++) {
            Refresh(e);
            Result r = e.RecordBattle(foe, true, kind);
            if (r.ok) return;
            e.TickMinute();  // hungry or resting: day care tops it up
        }
        assert(!"could not record a battle");
    }
    static void EvolutionTests() {
        // Slot layout: 20 slots per line, stages in order.
        static_assert(kEggTypes == 7 && kLocalSpecies == 20 && kSpeciesTotal == 140, "species layout");
        const Stage expect[kLocalSpecies] = {
            Stage::kEgg, Stage::kBaby, Stage::kTeen, Stage::kTeen, Stage::kTeen, Stage::kAdult, Stage::kAdult,
            Stage::kAdult, Stage::kAdult, Stage::kAdult, Stage::kAdult, Stage::kAdult, Stage::kAdult,
            Stage::kBaby2, Stage::kPerfect, Stage::kPerfect, Stage::kPerfect, Stage::kUltimate, Stage::kUltimate,
            Stage::kSuper};
        for (int l = 0; l < kLocalSpecies; l++) assert(StageOf(l) == expect[l]);
        // Win ratio -> evolution chance thresholds.
        assert(WinChancePercent(0, 0) == 0);
        assert(WinChancePercent(8, 10) == 100 && WinChancePercent(79, 100) == 50 && WinChancePercent(6, 10) == 50);
        assert(WinChancePercent(59, 100) == 25 && WinChancePercent(4, 10) == 25 && WinChancePercent(39, 100) == 0);
        assert(CareScore(1, 3, 2) == 3 && CareScore(0, 2, 1) == 0);
        // Every Stage V and VI form is reachable.
        std::set<int> perfect, ultimate;
        for (int score = 0; score < 6; score++)
            for (int tr : {0, kActiveTrainings, kEliteTrainings}) {
                perfect.insert(PerfectFor(score, tr));
                ultimate.insert(UltimateFor(score, tr));
            }
        assert(perfect.size() == 3 && *perfect.begin() == kPerfectFirst);
        assert(ultimate.size() == 2 && *ultimate.begin() == kUltimateFirst);
        // Attribute triangle: Vaccine > Virus > Data > Vaccine; Free is neutral.
        assert(Advantage(Attr::kVaccine, Attr::kVirus) == 1 && Advantage(Attr::kVirus, Attr::kData) == 1);
        assert(Advantage(Attr::kData, Attr::kVaccine) == 1 && Advantage(Attr::kVirus, Attr::kVaccine) == -1);
        assert(Advantage(Attr::kFree, Attr::kData) == 0 && Advantage(Attr::kData, Attr::kData) == 0);
        assert(AttrOf(3, 1) == Attr::kFree && AttrOf(3, kSlotBaby2) == Attr::kFree && AttrOf(3, 2) != Attr::kFree);
        // Projectiles: Stage I-II blow the bubble (0); Stage III+ use 1..43.
        std::set<int> shots;
        for (int egg = 0; egg < kEggTypes; egg++) {
            assert(ShotFor(egg, 0) == 0 && ShotFor(egg, 1) == 0 && ShotFor(egg, kSlotBaby2) == 0);
            for (int l = 2; l < kLocalSpecies; l++) {
                if (l == kSlotBaby2) continue;
                const int sh = ShotFor(egg, l);
                assert(sh >= 1 && sh < kShots && sh == (egg * 5 + l) % 43 + 1);
                shots.insert(sh);
            }
        }
        assert(kShots == 44 && kShotSize == 16 && shots.size() == 43);

        // A full life on egg_3 with day care: egg -> I -> II -> III -> IV, then
        // battles + a perfect record carry it to V, VI and Super Ultimate.
        Engine e;
        e.ChooseEgg(2);
        e.SetDaycare(true);
        while (e.stage() != Stage::kAdult) e.TickMinute();
        assert(e.state().total_cm == 0 && e.state().egg == 2);
        Settle(e);
        // IV waits for 10 battles, however long it has been.
        for (uint32_t m = 0; m < kAdultMinutes + 60; m++) e.TickMinute();
        assert(e.stage() == Stage::kAdult && e.minutes_to_next_stage() == 0 && e.evolution_gate()[0] != 0);
        for (int i = 0; i < kBattlesForPerfect; i++) Win(e, 2 * kLocalSpecies + 6, BattleKind::kSpar);
        assert(e.win_ratio() == 100 && e.evolution_gate()[0] == 0);
        e.TickMinute();
        assert(e.stage() == Stage::kPerfect && e.state().stage_battles == 0);
        for (int i = 0; i < kBattlesForUltimate; i++) Win(e, 1, BattleKind::kSpar);
        while (e.stage() == Stage::kPerfect) e.TickMinute();
        assert(e.stage() == Stage::kUltimate);
        for (int i = 0; i < kBattlesForSuper; i++) Win(e, 1, BattleKind::kSpar);
        for (uint32_t m = 0; m < kUltimateMinutes + 10; m++) e.TickMinute();
        assert(e.stage() == Stage::kUltimate && e.evolution_gate()[0] != 0);  // no Mega Masters trophy yet
        // Mega Masters: 4 rounds, each foe given by the cup.
        Result cup = e.StartCup(kCupMegaMasters);
        assert(cup.ok && cup.foe >= 0 && e.state().cup_active == kCupMegaMasters + 1);
        assert(!e.RecordBattle((cup.foe + 1) % kSpeciesTotal, true, BattleKind::kCup).ok);  // not this cup's foe
        e.QuitCup();
        WinCup(e, kCupMegaMasters);
        assert(e.state().cup_active == 0 && e.state().trophies[kCupMegaMasters] == 1 && e.owns_bg(9) && e.owns_furniture(11));
        assert(e.has_trophy(kTrophyMegaMasters) && (e.state().trophy_bits & (1u << 3)));
        Refresh(e);
        e.TickMinute();
        assert(e.stage() == Stage::kSuper && e.state().local == kSlotSuper && e.minutes_to_next_stage() == -1);

        // A poor record blocks evolution from Stage IV: the roll fails and waits 12 h.
        Engine lo;
        lo.ChooseEgg(4);
        lo.SetDaycare(true);
        while (lo.stage() != Stage::kAdult) lo.TickMinute();
        Settle(lo);
        for (int i = 0; i < kBattlesForPerfect; i++) {
            while (!lo.RecordBattle(1, false, BattleKind::kSpar).ok) lo.TickMinute();
        }
        assert(lo.win_ratio() == 0);
        for (uint32_t m = 0; m < kAdultMinutes + 10; m++) lo.TickMinute();
        assert(lo.stage() == Stage::kAdult && lo.state().evo_wait > 0 && lo.minutes_to_next_stage() > 0);

        // Training (classic v-pet rules, PR #33): Stage II+, healthy, awake; no
        // cooldown. Each session -2 g (floored), a good one +1 effort +1 strength.
        Engine t;
        t.ChooseEgg(0);
        t.SetDaycare(true);
        assert(t.state().weight == MinWeight(Stage::kEgg));
        while (t.stage() != Stage::kBaby) t.TickMinute();
        Settle(t);
        {
            // Stage I (Baby I, kBaby, slot 1) is the only hatched stage that can't
            // train, and the refusal names the stage that unlocks it (PR #34).
            assert(t.state().local == 1 && t.stage() == Stage::kBaby);
            Result r1 = t.Train(3);
            assert(!r1.ok && t.state().trainings == 0);
            assert(strstr(r1.msg, "Stage I (Baby I)") && strstr(r1.msg, "unlocks at Stage II"));
            // The device report: a Stage I pet with EFF 3 (trained before PR #33) at 6 g.
            PetState b1 = t.state();
            b1.effort = 3;
            b1.weight = 6;
            Engine e1;
            assert(e1.Load(&b1, sizeof(b1)) && e1.stage() == Stage::kBaby);
            assert(!e1.Train(3).ok && e1.state().weight == 6 && e1.state().effort == 3);
            Engine egg;
            egg.ChooseEgg(0);
            Result re = egg.Train(3);
            assert(!re.ok && strstr(re.msg, "incubating"));  // NeedsPet refuses an egg first
        }
        while (t.stage() != Stage::kBaby2) t.TickMinute();
        Settle(t);
        assert(t.state().local == kSlotBaby2 && StageOf(kSlotBaby2) == Stage::kBaby2);
        {
            // Stage II at its minimum (10 g) and 1 g above: weight never blocks
            // training, the -2 g just clamps. (5 g is the Egg / Stage I floor.)
            static_assert(MinWeight(Stage::kBaby) == 5 && MinWeight(Stage::kBaby2) == 10, "floors");
            const uint8_t lo = MinWeight(Stage::kBaby2);
            for (uint8_t w : {uint8_t(lo + 1), lo}) {
                PetState b2 = t.state();
                b2.weight = w;
                Engine e2;
                assert(e2.Load(&b2, sizeof(b2)) && e2.state().weight == w);
                Result r2 = e2.Train(3);
                assert(r2.ok && e2.state().weight == lo && e2.state().trainings == b2.trainings + 1);
                assert(e2.Train(0).ok && e2.state().weight == lo);
            }
            // A light Stage I pet (5-6 g) is raised to the Stage II floor on evolving.
            assert(t.state().weight >= lo);
        }
        const uint8_t w0 = t.state().weight;
        assert(w0 >= MinWeight(Stage::kBaby2));
        assert(t.Train(3).ok && t.state().effort == 1 && t.state().strength == 1 && t.state().trainings == 1);
        assert(t.Train(3).ok && t.state().effort == 2 && t.state().strength == 2);  // back to back
        assert(t.state().trainings == 2);
        assert(t.state().weight == std::max<int>(MinWeight(Stage::kBaby2), w0 - 2 * kTrainWeightLoss));
        for (int i = 0; i < 10; i++) assert(t.Train(3).ok);  // never "catching its breath"
        assert(t.state().effort == kMaxEffort && t.state().strength == kMaxStrength);
        assert(t.state().weight == MinWeight(Stage::kBaby2));  // floored at the stage minimum
        assert(t.Train(0).ok && t.state().effort == kMaxEffort && t.state().trainings_total == 13);
        {
            // Hungry pets may train; sick ones may not. Meals / snacks add weight.
            PetState s = t.state();
            s.hunger = 0;
            Engine h;
            assert(h.Load(&s, sizeof(s)) && h.Train(1).ok);
            const uint8_t wf = h.state().weight;
            assert(h.Feed(0).ok && h.state().weight == wf + kMealWeightGain);
            s.sick = 1;
            Engine k;
            assert(k.Load(&s, sizeof(s)) && !k.Train(3).ok && k.state().trainings == s.trainings);
            // Old saves: weight was a zero reserved byte, strength the 0/1 cooldown.
            s.sick = 0;
            s.weight = 0;
            s.strength = 9;
            Engine m;
            assert(m.Load(&s, sizeof(s)) && m.state().weight == MinWeight(Stage::kBaby2));
            assert(m.state().strength == kMaxStrength);
        }
        assert(t.state().pending_foe == -1);  // no encounters before Stage III
        Result chk;
        {
            // PR #36: battles open at Stage II like TRAIN; the Rookie Cup is II+.
            PetState b = t.state();
            b.hunger = kMaxStat;
            b.dp = kMaxDp;
            b.sick = 0;
            Engine e2;
            assert(e2.Load(&b, sizeof(b)) && e2.CanBattle(chk) && e2.StartCup(0).ok);
            assert(!e2.StartCup(1).ok);  // Champion Cup: IV+
        }
        while (t.stage() != Stage::kTeen) t.TickMinute();
        Settle(t);
        {
            // Stage III+ trains too (at its own 10 g floor).
            Engine e3;
            PetState b3 = t.state();
            b3.weight = MinWeight(Stage::kTeen);
            assert(e3.Load(&b3, sizeof(b3)) && e3.Train(2).ok && e3.state().weight == MinWeight(Stage::kTeen));
        }
        t.FeedSteps(10000, 20261224);  // lots of steps: 50 % encounter chance
        int foe = -1;
        for (int i = 0; i < 200 && foe < 0; i++) {
            t.TickMinute();
            Result r = t.Train(2);
            if (r.ok && r.foe >= 0) foe = r.foe;
        }
        assert(foe >= 0 && t.state().pending_foe == foe && t.state().encounters == 1);
        assert(AtLeast(StageOf(foe % kLocalSpecies), Stage::kTeen));
        assert((t.state().guide_seen[foe / 8] >> (foe % 8)) & 1);
        Win(t, foe, BattleKind::kWild);
        assert(t.state().pending_foe == -1 && ((t.state().guide_beaten[foe / 8] >> (foe % 8)) & 1));
        assert(t.state().battles_total == 1 && t.state().wins_total == 1 && t.state().xp > 0);
        // Rookie Cup at Stage III: a loss ends the run, a full run wins the trophy + headphones.
        Result rk = t.StartCup(0);
        assert(rk.ok && t.cup_foe() == rk.foe);
        while (!t.RecordBattle(t.cup_foe(), false, BattleKind::kCup).ok) {
            Refresh(t);
            t.TickMinute();
        }
        assert(t.state().cup_active == 0 && t.state().trophies[0] == 0);
        Refresh(t);
        assert(!t.StartCup(1).ok);  // Champion Cup needs Stage IV
        WinCup(t, 0);
        assert(t.state().trophies[0] == 1 && t.owns_furniture(6));

        // Overfeeding and waking a sleeper are counted (they steer branches).
        Engine o;
        o.ChooseEgg(1);
        while (o.stage() != Stage::kBaby) o.TickMinute();
        Settle(o);
        assert(o.state().hunger == kMaxStat || o.Feed(0).ok);
        while (o.state().hunger < kMaxStat) o.Feed(0);
        assert(!o.Feed(0).ok && o.state().overfeeds == 1);
        o.TickMinute(20 * 60 + 1);  // a baby's bedtime
        assert(o.asleep() && !o.Play().ok && !o.Play().ok);
        assert(o.state().disturb == 1);  // once per 10 min, however often it is poked

        // Save v4 round trip, a v3 blob migrates (sleep kept, battle fields default), bad egg rejected.
        Engine r4;
        assert(r4.Load(&t.state(), sizeof(PetState)) && r4.state().trophies[0] == 1 && r4.state().xp == t.state().xp);
        PetStateV3 v3 = {};
        v3.magic = kSaveMagic;
        v3.version = 3;
        v3.egg = 1;
        v3.local = 7;
        v3.credits = 999;
        v3.lights_off = 1;
        v3.sleep = static_cast<uint8_t>(Sleep::kNight);
        v3.awake_min = 12;
        v3.last_epoch = 1765713600;
        Engine m3;
        assert(m3.Load(&v3, sizeof(v3)));
        assert(m3.state().version == kSaveVersion && m3.state().local == 7 && m3.state().credits == 999);
        assert(m3.state().lights_off && m3.sleep() == Sleep::kNight && m3.state().awake_min == 12);
        assert(m3.state().pending_foe == -1 && m3.state().battles_total == 0 && m3.state().effort == 0);
        assert(m3.state().cup_foes[3] == -1 && m3.state().last_epoch == 1765713600);
        v3.version = 2;
        assert(!m3.Load(&v3, sizeof(v3)));
        PetState bad_egg = t.state();
        bad_egg.egg = kEggTypes;
        assert(!m3.Load(&bad_egg, sizeof(bad_egg)));
        std::puts("tama evolution ok");
    }

    int main() {
        // All 8 adults of each line are reachable through the branch table.
        std::set<int> adults;
        for (int teen = kTeenFirst; teen < kAdultFirst; teen++)
            for (int cm = 0; cm < 6; cm++)
                for (uint32_t steps : {0u, kActiveSteps}) adults.insert(AdultFor(teen, cm, steps));
        assert(adults.size() == kAdults);

        Engine e;
        assert(e.state().choosing_egg && !e.Feed(0).ok);
        assert(e.ChooseEgg(1).ok);
        for (uint32_t i = 0; i < kEggMinutes; i++) e.TickMinute();
        Result ev;
        assert(e.TakeEvent(ev) && e.state().local == 1);  // hatched

        // Perfect baby care -> a nap after 1 h awake -> Stage II on waking ->
        // the first Stage III child after 6 h of good care.
        bool napped = false;
        for (uint32_t m = 0; m < kBabyMinutes + kBabyNapMinutes + 5 && e.state().local == 1; m++) {
            e.TickMinute();
            napped = napped || e.sleep() == Sleep::kNap;
            if (e.state().hunger < 3) e.Feed(0);
            if (e.state().happy < 3) e.Play();
            if (e.state().poop) e.CleanPoop();
        }
        assert(napped && e.state().local == kSlotBaby2 && e.stage() == Stage::kBaby2 && !e.asleep());
        for (uint32_t m = 0; m < kBaby2Minutes + 5 && e.stage() == Stage::kBaby2; m++) {
            e.TickMinute();
            if (e.state().hunger < 3) e.Feed(0);
            if (e.state().happy < 3) e.Play();
            if (e.state().poop) e.CleanPoop();
        }
        assert(e.state().local == kTeenFirst && e.stage() == Stage::kTeen);
        while (e.TakeEvent(ev)) {}

        // Steps -> credits + Solar-Kitsune; neglect -> care mistakes.
        uint32_t cr = e.state().credits;
        e.FeedSteps(kActiveSteps + 500, 20261213);
        // 1 per 50 steps, plus the PR #38 milestone bonus (+10 per 500 steps, max 100 a day).
        assert(e.state().credits == cr + (kActiveSteps + 500) / kStepsPerCredit +
                                        std::min<uint32_t>(100, (kActiveSteps + 500) / 500 * 10));
        assert(e.met(kNpcSolarKitsune));
        // PR #59: neglect until a "bad care" adult is certain, then care again
        // (20 care mistakes now send the pet back to an egg).
        while (e.stage() != Stage::kAdult) {
            e.TickMinute();
            if (e.state().total_cm > kGoodCareMaxCm + 1) {
                if (e.state().hunger < 3) e.Feed(0);
                if (e.state().happy < 3) e.Play();
                if (e.state().poop) e.CleanPoop();
            }
        }
        assert(e.state().total_cm > kGoodCareMaxCm && e.passed_cause() == life::Cause::kNone);

        // Explore until 5 hearts, then mate -> GEN 2 egg choice with an accent.
        int npc = -1;
        for (int i = 0; i < 1000 && npc < 0; i++) {
            e.Feed(0);
            e.CleanPoop();
            if (e.state().sick) e.CleanRoom();
            e.Explore(0);  // an outing (PR #41): back after kOutingMinutes, then claim
            for (int k = 0; k < outing::kOutingMinutes; k++) e.TickMinute();
            e.ClaimOuting();
            if (e.can_mate(0)) npc = 0;
            if (e.can_mate(1)) npc = 1;
        }
        assert(npc >= 0 && e.Mate(npc).ok);
        assert(e.state().choosing_egg && e.state().gen == 2 && e.state().has_accent);

        // RTC catch-up: anchors first, replays minutes, caps at 7 days.
        Engine c;
        c.ChooseEgg(0);
        assert(c.CatchUpTo(1000) == 0 && c.CatchUpTo(1000 + 125) == 2 && c.state().last_epoch == 1120);
        assert(c.CatchUpTo(1120 + 30LL * 86400) == kMaxCatchUpMinutes);

        // Day care keeps a pet mistake-free for days, offline.
        Engine d;
        d.ChooseEgg(0);
        d.SetDaycare(true);
        for (int i = 0; i < 3 * 1440; i++) d.TickMinute();
        assert(d.state().total_cm == 0 && !d.alert() && d.state().daycare_actions > 0);

        // Sleep cycle on the clock: a teen sleeps 21:00-07:30.
        auto teen = []() {
            Engine t;
            t.ChooseEgg(0);
            t.SetDaycare(true);  // a well-kept child (Stage II lasts 6 h)
            while (t.stage() != Stage::kTeen) t.TickMinute();
            t.SetDaycare(false);
            Result drop;
            while (t.TakeEvent(drop)) {}
            return t;
        };
        auto mod = [](int h, int m) { return h * 60 + m; };
        {
            // Lights left on: bedtime alert, still decaying, one care mistake per night.
            Engine t = teen();
            t.Feed(0);
            uint16_t cm = t.state().total_cm;
            t.TickMinute(mod(20, 59));
            assert(!t.asleep());
            t.TickMinute(mod(21, 0));
            assert(t.sleep() == Sleep::kNight && t.bedtime() && t.alert() && !t.resting());
            assert(!t.Feed(0).ok && !t.Play().ok);
            for (int m = 1; m < 120; m++) t.TickMinute(mod(21, 0) + m);
            assert(t.state().total_cm == cm + 1);
            // Lights off: no decay or poop until the morning, then lights on again.
            assert(t.SetLights(true).ok && t.resting() && !t.bedtime());
            PetState night = t.state();
            for (int m = mod(23, 0); m < 1440 + mod(7, 30); m++) t.TickMinute(m % 1440);
            assert(t.state().hunger == night.hunger && t.state().happy == night.happy);
            assert(t.state().poop == night.poop && t.state().total_cm == cm + 1);
            t.TickMinute(mod(7, 30));
            assert(!t.asleep() && !t.state().lights_off);
        }
        {
            // Day care turns the lights off itself: offline nights cost nothing.
            Engine t = teen();
            t.SetDaycare(true);
            const int64_t start = 1765713600;  // 2025-12-14 12:00:00 UTC
            CatchUpReport rep;
            t.CatchUpTo(start);  // anchor
            assert(t.CatchUpTo(start + 3 * 86400, 0, &rep) == 3 * 1440);
            assert(rep.minutes == 3 * 1440 && rep.care_mistakes == 0 && rep.daycare_actions > 0);
            // 3 nights (teen 21:00-07:30, then adult hours), all with the lights off.
            assert(rep.slept_minutes == rep.resting_minutes && rep.slept_minutes >= 3 * 570);  // shortest night: owls 23:30-09:00
            assert(rep.had_pet && rep.stage_before == static_cast<uint8_t>(Stage::kTeen));
            assert(rep.stage_after == static_cast<uint8_t>(Stage::kAdult) && t.state().total_cm == 0);
            // The time zone shifts the bedtime: UTC 12:00 is 21:00 at +9 h.
            Engine z = teen();
            z.CatchUpTo(start - 60);
            z.CatchUpTo(start, 9 * 3600);
            assert(z.sleep() == Sleep::kNight);
        }
        {
            // A late adult keeps owl hours; evolution waits until it wakes.
            SleepWindow w;
            assert(!SleepWindowFor(0, 0, w));
            assert(SleepWindowFor(1, 1, w) && w.start == mod(20, 0) && w.end == mod(7, 0));
            int owls = 0;
            for (int egg = 0; egg < kEggTypes; egg++)
                for (int l = kAdultFirst; l < kSlotBaby2; l++) {
                    assert(SleepWindowFor(egg, l, w));
                    owls += w.start == mod(23, 30) && w.end == mod(9, 0);
                    assert(InWindow(w, mod(23, 45)) && InWindow(w, mod(7, 59)) && !InWindow(w, mod(9, 0)));
                }
            assert(owls == 3);
            Engine t = teen();
            t.SetLights(true);
            while (t.state().stage_min + 1 < kTeenMinutes) {
            t.TickMinute(mod(12, 0));
            // PR #59: a pet left alone for a whole stage now returns to an egg.
            if (t.state().hunger < 3) t.Feed(0);
            if (t.state().happy < 3) t.Play();
            if (t.state().poop) t.CleanPoop();
        }
            for (int m = mod(22, 0); m < 1440; m++) t.TickMinute(m);  // due at night
            assert(t.stage() == Stage::kTeen && t.asleep());
            for (int m = 0; m <= mod(7, 30); m++) t.TickMinute(m);
            assert(t.stage() == Stage::kAdult && !t.asleep());
        }

        // Glitch-Phantom: once per night, only 22:00-04:00.
        assert(d.OnMotionEvent(23, 20261213) && !d.OnMotionEvent(1, 20261213) && !d.OnMotionEvent(12, 20261214));

        // Shop + save blob round trip.
        Engine s;
        s.ChooseEgg(0);
        assert(s.BuyFurniture(7).ok && s.placed_furniture() == 7 && !s.BuyBackground(9).ok);
        Engine l;
        assert(l.Load(&s.state(), sizeof(PetState)) && l.owns_furniture(7) && l.state().wear_owned == 0u);
        PetState bad = s.state();
        bad.version++;
        assert(!l.Load(&bad, sizeof(bad)));

        // A v1 save (4 meals + 3 snacks) migrates with its inventory intact.
        PetStateV1 v1 = {};
        v1.magic = kSaveMagic;
        v1.version = 1;
        v1.local = 3;
        v1.gen = 4;
        v1.credits = 777;
        v1.food_inv[2] = 5;
        v1.snack_inv[1] = 6;
        v1.wear_owned = 0x15;
        v1.wear_equipped = 2;
        v1.hearts[11] = 3;
        v1.last_epoch = 123456789;
        Engine m;
        assert(m.Load(&v1, sizeof(v1)));
        assert(m.state().version == kSaveVersion && m.state().local == 3 && m.state().gen == 4);
        assert(m.state().credits == 777 && m.state().food_inv[2] == 5 && m.state().snack_inv[1] == 6);
        // PR #42: legacy wearables 0, 2 (kind 0) and 4 (kind 1) become everyday
        // furniture 6 and 7; the worn one (2) is placed.
        assert(m.state().food_inv[9] == 0 && m.state().wear_owned == 0 && m.owns_furniture(6) && m.owns_furniture(7));
        assert(m.placed_furniture() == 6 && m.state().wear_equipped == kWearables + 6);
        assert(m.state().hearts[11] == 3 && m.state().last_epoch == 123456789);
        assert(!m.state().lights_off && m.state().sleep == 0);

        // A v2 save (no sleep fields) loads as v4: awake, lights on, no battles.
        PetStateV2 v2 = {};
        v2.magic = kSaveMagic;
        v2.version = 2;
        v2.local = 6;
        v2.gen = 2;
        v2.credits = 321;
        v2.food_inv[9] = 4;
        v2.daycare = 1;
        v2.last_epoch = 987654321;
        v2.daycare_actions = 42;
        Engine m2;
        assert(m2.Load(&v2, sizeof(v2)));
        assert(m2.state().version == kSaveVersion && m2.state().local == 6 && m2.state().credits == 321);
        assert(m2.state().food_inv[9] == 4 && m2.state().daycare && m2.state().daycare_actions == 42);
        assert(m2.state().last_epoch == 987654321 && !m2.state().lights_off && !m2.asleep());
        assert(m2.state().pending_foe == -1 && m2.state().battles_total == 0 && m2.state().cup_active == 0);
        Engine m3;
        assert(m3.Load(&m2.state(), sizeof(PetState)) && m3.state().credits == 321);

        // 10 meals + 10 snacks; every hatched character has a favourite of each.
        static_assert(kFoods == 10 && kSnacks == 10, "menu size");
        for (int i = 0; i < kSpeciesTotal; i++) {
            const Favorite fv = FavoriteOf(i / kLocalSpecies, i % kLocalSpecies);
            bool egg = i % kLocalSpecies == 0;
            assert(egg ? (fv.meal < 0 && fv.snack < 0)
                       : (fv.meal >= 0 && fv.meal < kFoods && fv.snack >= 0 && fv.snack < kSnacks));
        }
        // Favourite food: extra happiness, a celebration and the food icon.
        Engine fe;
        fe.ChooseEgg(0);
        for (uint32_t i = 0; i < kEggMinutes; i++) fe.TickMinute();
        while (fe.TakeEvent(ev)) {}
        int fav = fe.favorite().meal;
        int other = fav == 1 ? 2 : 1;
        fe.BuyFood(fav);
        fe.BuyFood(other);
        uint8_t h0 = fe.state().happy;
        Result plain = fe.Feed(other);
        assert(plain.ok && !plain.celebrate && plain.food_icon == other && fe.state().happy == h0);
        while (fe.state().hunger >= kMaxStat) fe.TickMinute();  // room to eat again
        h0 = fe.state().happy;
        Result yum = fe.Feed(fav);
        assert(yum.ok && yum.celebrate && yum.food_icon == fav && fe.state().happy == h0 + 1);
        int fs = fe.favorite().snack;
        Result sn = fe.Snack(fs);
        assert(sn.ok && sn.celebrate && sn.food_icon == kFoods + fs);

        // Petting: +1 happiness only when the caller grants it.
        uint8_t h1 = fe.state().happy;
        Result pet = fe.Pet(false);
        assert(pet.ok && pet.hop && fe.state().happy == h1);
        Result pet2 = fe.Pet(true);
        assert(pet2.ok && fe.state().happy == (h1 < kMaxStat ? h1 + 1 : kMaxStat));

        // Every sprite, furniture piece and room renders with opaque pixels.
        for (int egg = 0; egg < kEggTypes; egg++)
            for (int local = 0; local < kLocalSpecies; local++)
                for (int f = 0; f < 2; f++) {
                    art::DrawPet(sprite, egg, local, f, f == 1, false, 0);
                    int solid = 0;
                    for (uint16_t p : sprite) solid += p != art::kKey;
                    assert(solid > 60);
                }
        for (int k = 0; k < kFurniture; k++) {
            static uint16_t furn[art::kFurnW * art::kFurnH], glow[art::kFurnW * art::kFurnH];
            art::DrawFurniture(furn, glow, k);
            int solid = 0;
            for (uint16_t p : furn) solid += p != art::kKey;
            assert(solid > 80 && art::FurnitureGlowOk(furn, glow));
        }
        for (int b = 0; b < kBackgrounds; b++) art::DrawBackground(room, art::kHabitatW, art::kHabitatH, b);
        static uint16_t food[art::kFoodSize * art::kFoodSize];
        for (int i = 0; i < kFoodIcons; i++) {
            art::DrawFood(food, i);
            int solid = 0;
            for (uint16_t p : food) solid += p != art::kKey;
            assert(solid > 30);
        }
        EvolutionTests();
        std::puts("tama engine ok");
        return 0;
    }
    """
)


class TamaEngineTest(unittest.TestCase):
    def test_engine_and_art(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "t.cc"
            src.write_text(ENGINE_TEST)
            exe = Path(tmp) / "t"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_engine.cc"), str(BOARD / "tama_season.cc"), str(BOARD / "tama_shop.cc"), str(BOARD / "tama_battle.cc"), str(BOARD / "tama_art.cc"),
                            str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_tables.cc"), str(BOARD / "tama_vs_flow.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama evolution ok", out.stdout)
            self.assertIn("tama engine ok", out.stdout)


# Dumps the firmware's pets (140 x 2 frames, 32 x 32) and food icons (20 x 20)
# so the Python generator can be checked against it pixel by pixel.
DUMP = textwrap.dedent(
    r"""
    #include <cstdio>
    #include "tama_art.h"
    using namespace tama;
    int main(int, char** argv) {
        FILE* f = std::fopen(argv[1], "wb");
        static uint16_t b[32 * 32];
        for (int i = 0; i < kSpeciesTotal; i++)
            for (int fr = 0; fr < 2; fr++) {
                art::DrawPet(b, i / kLocalSpecies, i % kLocalSpecies, fr, false, false, 0);
                std::fwrite(b, 2, 32 * 32, f);
            }
        for (int i = 0; i < kFoodIcons; i++) {
            art::DrawFood(b, i);
            std::fwrite(b, 2, art::kFoodSize * art::kFoodSize, f);
        }
        std::fclose(f);
        return 0;
    }
    """
)


class TamaAssetsScriptTest(unittest.TestCase):
    def test_writes_sd_layout(self):
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([sys.executable, str(ROOT / "tools" / "tama_assets.py"), "--out", tmp], check=True,
                           capture_output=True)
            root = Path(tmp) / "tama"
            expect = {"pet": (140, 64, 32), "bg": (10, 400, 116), "food": (20, 20, 20)}
            for folder, (count, w, h) in expect.items():
                files = sorted((root / folder).glob("*.bin"))
                self.assertEqual(len(files), count, folder)
                for f in files:
                    data = f.read_bytes()
                    self.assertEqual(data[:4], b"TMA1")
                    self.assertEqual(struct.unpack("<HH", data[4:8]), (w, h))
                    self.assertEqual(len(data), 8 + w * h * 2)
            self.assertTrue((root / "pet" / "pet_1_12.bin").exists())
            self.assertTrue((root / "pet" / "pet_6_19.bin").exists())
            self.assertFalse((root / "wear").exists())  # PR #42: no head wearables any more
            self.assertTrue((root / "bg" / "bg_10.bin").exists())
            self.assertTrue((root / "food" / "meal_10.bin").exists())
            self.assertTrue((root / "food" / "snack_10.bin").exists())

    def test_matches_firmware_art(self):
        """The SD pets and food icons are pixel-identical to the built-in renderer."""
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "d.cc").write_text(DUMP)
            subprocess.run(compiler + ["-std=c++17", "-O1", f"-I{BOARD}", str(tmp / "d.cc"),
                                       str(BOARD / "tama_art.cc"), "-o", str(tmp / "d")], check=True)
            subprocess.run([str(tmp / "d"), str(tmp / "fw.bin")], check=True)
            subprocess.run([sys.executable, str(ROOT / "tools" / "tama_assets.py"), "--out", str(tmp / "sd")],
                           check=True, capture_output=True)
            data = (tmp / "fw.bin").read_bytes()
            fw = struct.unpack("<%dH" % (len(data) // 2), data)

            def load(path):
                raw = path.read_bytes()
                w, h = struct.unpack("<HH", raw[4:8])
                return w, struct.unpack("<%dH" % (w * h), raw[8:])

            off = 0
            for i in range(140):
                w, px = load(tmp / "sd" / "tama" / "pet" / ("pet_%d_%02d.bin" % divmod(i, 20)))
                for fr in range(2):
                    sd = [px[y * w + fr * 32 + x] for y in range(32) for x in range(32)]
                    self.assertEqual(list(fw[off:off + 1024]), sd, "pet %d frame %d" % (i, fr))
                    off += 1024
            for i in range(20):
                name = "meal_%02d.bin" % (i + 1) if i < 10 else "snack_%02d.bin" % (i - 9)
                _, px = load(tmp / "sd" / "tama" / "food" / name)
                self.assertEqual(list(fw[off:off + 400]), list(px), name)
                off += 400


VOICE_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include "tama_voice.h"
    using namespace tama_voice;

    int main() {
        assert(MatchFood("Synth Noodles") == 1);
        assert(MatchFood("cyber-ration") == 0);
        assert(MatchFood("wagyu") == 9);
        assert(MatchFood("katsu don") == 5);
        assert(MatchFood("3") == 2);
        assert(MatchFood("pizza") == -1);
        assert(MatchSnack("Neon-Boba") == 0);
        assert(MatchSnack("yuzu fizz") == 9);
        assert(MatchSnack("mochi") == 4);
        assert(MatchBackground("server garden") == 8);
        assert(MatchBackground("Neon Loft") == 0);
        assert(MatchDestination("akiba") == 1);
        assert(MatchDestination("the undercity sewer") == 4);
        assert(MatchNpc("Byte Neko") == 0);
        assert(MatchNpc("slime king") == 9);
        assert(MatchNpc("solar kitsune") == 11);
        assert(MatchEgg("neon_bio") == 0 && MatchEgg("Chrome Core-Egg") == 1);
        assert(MatchEgg("bio egg") == 0 && MatchEgg("core") == 1 && MatchEgg("pizza") == -1);
        assert(MatchEgg("egg_3") == 2 && MatchEgg("egg 7") == 6 && MatchEgg("7") == 6 && MatchEgg("8") == -1);
        assert(MatchEgg("Omega Holo-Egg") == 6 && MatchEgg("glitch_void") == 4 && MatchEgg("seventh") == 6);
        assert(MatchEgg("Tide Circuit-Egg") == 3 && MatchEgg("solar") == 5 && MatchEgg("plasma_ember") == 2);
        assert(MatchCup("mega masters") == 3 && MatchCup("Rookie Cup") == 0 && MatchCup("2") == 1);
        assert(MatchCup("ultimate") == 2 && MatchCup("pizza") == -1);
        assert(MatchFurniture("retro tv") == 9 && MatchFurniture("Mini Arcade") == 6);
        assert(MatchFurniture("fireplace") == 0 && MatchFurniture("the floor lamp") == 10);
        assert(MatchFurniture("bookshelf") == 11 && MatchFurniture("3") == 2 && MatchFurniture("13") == -1);
        assert(MatchFurniture("sword") == -1);
        std::puts("tama voice ok");
        return 0;
    }
    """
)


class TamaVoiceTest(unittest.TestCase):
    def test_name_matching(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "v.cc"
            src.write_text(VOICE_TEST)
            exe = Path(tmp) / "v"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_voice.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama voice ok", out.stdout)


BATTLE_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include "save_format.h"
    #include "tama_battle.h"
    #include "tama_engine.h"
    #include "tama_evo_rules.h"
    #include "tama_tables.h"
    using namespace tama;
    using namespace tama::battle;

    // Battle model (PR #35): power -> hit odds, meter -> shot pattern, fixed damage.
    static void ModelTests() {
        // Shot buckets: 1-49 SINGLE, 50-84 DOUBLE, 85-100 CRITICAL; the page's gauge is meter - 1.
        assert(ShotOf(1) == Zone::kSingle && ShotOf(49) == Zone::kSingle && ShotOf(50) == Zone::kDouble);
        assert(ShotOf(84) == Zone::kDouble && ShotOf(85) == Zone::kCritical && ShotOf(100) == Zone::kCritical);
        assert(ShotOf(0) == Zone::kSingle && ShotOf(250) == Zone::kCritical);  // clamped
        assert(ZoneOf(48) == Zone::kSingle && ZoneOf(kStrikeFrom) == Zone::kDouble && ZoneOf(kCriticalFrom) == Zone::kCritical);
        assert(ShotsOf(Zone::kDouble) == 2 && ShotsOf(Zone::kSingle) == 1 && ShotsOf(Zone::kCritical) == 1);
        assert(HitDamage(Zone::kSingle) == 1 && HitDamage(Zone::kDouble) == 2 && HitDamage(Zone::kCritical) == 4);

        // Effective power: base + 4 per strength heart (max +16), stripped at weight 99 or 0 hunger.
        assert(EffectivePower(100, 4, 50, 3) == 116 && EffectivePower(100, 2, 50, 1) == 108);
        assert(EffectivePower(100, 9, 50, 3) == 116);   // hearts clamp at 4
        assert(EffectivePower(100, 4, 99, 3) == 100);   // weight 99: base only
        assert(EffectivePower(100, 4, 98, 3) == 116);
        assert(EffectivePower(100, 4, 50, 0) == 100);   // starving: base only
        assert(EffectivePower(300, 0, 50, 3) == 238 && EffectivePower(1, 0, 50, 3) == 4);  // 4..238
        assert(StageBasePower(Stage::kEgg) == 4 && StageBasePower(Stage::kSuper) == 238);
        for (int s = 1; s < kStages; s++) {
            assert(StageBasePower(static_cast<Stage>(s)) > StageBasePower(static_cast<Stage>(s - 1)));
        }

        // Attribute triangle: +32 to the attacker with the advantage; Free is neutral.
        Fighter vac = MakeFighter(0, 5, 100, Attr::kVaccine, 0, 20, 4);
        Fighter vir = MakeFighter(0, 6, 100, Attr::kVirus, 0, 20, 4);
        Fighter dat = MakeFighter(0, 7, 100, Attr::kData, 0, 20, 4);
        Fighter fre = MakeFighter(0, 8, 100, Attr::kFree, 0, 20, 4);
        assert(vac.power == 100 && vac.hp == kMaxHp);
        assert(AttackPower(vac, vir) == 132 && AttackPower(vir, vac) == 100);
        assert(AttackPower(vir, dat) == 132 && AttackPower(dat, vir) == 100);
        assert(AttackPower(dat, vac) == 132 && AttackPower(vac, dat) == 100);
        assert(AttackPower(fre, vac) == 100 && AttackPower(vac, fre) == 100 && AttackPower(fre, fre) == 100);

        // Proportional hit odds att / (att + def), clamped to 15..85.
        assert(HitChance(vac, vac) == 50 && HitChance(fre, vir) == 50);
        assert(HitChance(vac, vir) == 132 * 100 / 232 && HitChance(vir, vac) == 50);
        Fighter giant = MakeFighter(0, 19, 238, Attr::kFree, 4, 50, 4), tiny = MakeFighter(0, 2, 4, Attr::kFree, 0, 15, 4);
        assert(HitChance(giant, tiny) == kMaxHit && HitChance(tiny, giant) == kMinHit);
        Fighter p150 = MakeFighter(0, 5, 150, Attr::kFree, 0, 20, 4), p50 = MakeFighter(0, 5, 50, Attr::kFree, 0, 20, 4);
        assert(HitChance(p150, p50) == 75 && HitChance(p50, p150) == 25);

        // Damage is fixed per hit: power changes how often, never how hard.
        Rng rng{12345};
        int hits = 0, shots = 0;
        for (int i = 0; i < 20000; i++) {
            Volley v = Fire(giant, tiny, 10, rng);  // SINGLE
            assert(v.shots == 1 && v.damage == v.hits * 1 && !v.crit);
            Volley w = Fire(tiny, giant, 70, rng);  // DOUBLE: one roll for both projectiles (PR #41)
            assert(w.shots == 2 && (w.hits == 0 || w.hits == 2) && w.damage == (w.hits ? 2 : 0));
            Volley c = Fire(tiny, giant, 95, rng);  // CRITICAL
            assert(c.shots == 1 && c.damage == c.hits * 4 && c.crit == (c.hits == 1));
            Volley e = Fire(vac, vac, 50, rng);
            hits += e.hits;
            shots += e.shots;
        }
        assert(hits * 100 / shots >= 48 && hits * 100 / shots <= 52);  // 50 % odds

        // Tiebreak after the last round: HP, then power, then a coin flip.
        Rng coin{7};
        assert(Decide(6, 4, 10, 200, coin) && !Decide(2, 3, 200, 10, coin));
        assert(Decide(4, 4, 120, 100, coin) && !Decide(4, 4, 100, 120, coin));
        int heads = 0;
        for (int i = 0; i < 1000; i++) heads += Decide(4, 4, 100, 100, coin) ? 1 : 0;
        assert(heads > 400 && heads < 600);

        // 1v1: 10 HP, at most 6 rounds; the player shoots first, a KO ends it at once.
        int ko = 0, capped = 0, strong_wins = 0, even_wins = 0;
        for (uint32_t seed = 1; seed <= 400; seed++) {
            Battle b;
            b.Start(giant, tiny, seed);
            assert(b.me.hp == kMaxHp && b.foe.hp == kMaxHp);
            while (!b.over) {
                const int foe_before = b.foe.hp, me_before = b.me.hp;
                Exchange ex = b.Round(95);  // CRITICAL every round
                assert(ex.zone == Zone::kCritical && ex.my_damage == ex.my_hits * 4);
                assert(b.foe.hp == std::max(0, foe_before - ex.my_damage));
                if (b.foe.hp == 0) {
                    assert(ex.foe_shots == 0 && ex.over && ex.won);  // a KO'd foe never answers
                    ko++;
                } else {
                    assert(ex.foe_shots >= 1 && b.me.hp == std::max(0, me_before - ex.foe_damage));
                }
                assert(b.round <= kMaxRounds);
            }
            strong_wins += b.won ? 1 : 0;
            Battle c;
            c.Start(vac, vac, seed, 10);  // foe meter 10 (+-20): SINGLE too
            while (!c.over) c.Round(10);  // SINGLE: 1 HP a hit
            assert(c.round <= kMaxRounds);
            if (c.me.hp > 0 && c.foe.hp > 0) {
                capped++;
                assert(c.round == kMaxRounds);
                if (c.me.hp != c.foe.hp) assert(c.won == (c.me.hp > c.foe.hp));
            }
            even_wins += c.won ? 1 : 0;
        }
        assert(ko > 300 && strong_wins > 380 && capped > 50 && even_wins > 150 && even_wins < 280);
        Battle done;
        done.Start(giant, tiny, 3);
        while (!done.over) done.Round(90);
        const uint8_t r0 = done.round;
        assert(done.Round(90).over && done.round == r0);  // no-op once over
        // Same seed, same battle.
        int ra = 0, rb = 0;
        assert(AutoResolve(vac, vir, 99, kNeutralMeter, kNeutralMeter, &ra) ==
               AutoResolve(vac, vir, 99, kNeutralMeter, kNeutralMeter, &rb) && ra == rb && ra >= 1 && ra <= kMaxRounds);
        int adv_wins = 0;
        for (uint32_t s = 1; s <= 500; s++) adv_wins += AutoResolve(vac, vir, s) ? 1 : 0;
        assert(adv_wins > 280);  // +32 helps
        int auto_wins = 0;
        for (uint32_t s = 1; s <= 200; s++) auto_wins += AutoResolve(p150, p50, s, 0) ? 1 : 0;  // AutoGauge stops
        assert(auto_wins > 150);

        // 2v2 tag: one 30 HP pool per team, two meters, at most 6 rounds.
        TagBattle t;
        t.Start(vac, dat, vir, fre, 5, 60, 90);
        assert(t.team_hp == kTagHp && t.foe_hp == kTagHp);
        TagExchange tx = t.Round(95, 10);
        assert(tx.pet.zone == Zone::kCritical && tx.ally.zone == Zone::kSingle);  // meter 1 = pet, meter 2 = ally
        assert(tx.foe_hp == kTagHp - tx.pet.damage - tx.ally.damage);
        assert(tx.team_hp == kTagHp - tx.foe1.damage - tx.foe2.damage);
        int tag_wins = 0;
        for (uint32_t s = 1; s <= 300; s++) {
            TagBattle g;
            g.Start(giant, giant, tiny, tiny, s);
            int rounds = 0;
            while (!g.over) {
                TagExchange e2 = g.Round(95, 95);
                rounds++;
                if (e2.foe_hp == 0) assert(e2.foe1.shots == 0 && e2.foe2.shots == 0);
            }
            assert(rounds <= kTagRounds && g.round == rounds);
            tag_wins += g.won ? 1 : 0;
        }
        assert(tag_wins > 280);
        int tr = 0;
        AutoResolveTag(vac, dat, vir, fre, 11, 50, 50, 50, 50, &tr);
        assert(tr >= 1 && tr <= kTagRounds);
        std::printf("battle model ok\n");
    }

    // The three SD tables and the evo_rules 13th column.
    static void TableTests() {
        const char* stats =
            "# egg,local,attr,base_power\n"
            "egg,local,attr,base_power\n"
            "1, 2, vaccine, 40\n"
            "1,5,VIRUS,120   # inline comment\r\n"
            "\n"
            "2,17,data,200\n"
            "8,2,data,40\n"       // line 7: egg out of range
            "1,2,water,40\n"      // line 8: bad attribute
            "1,2,data,3\n"        // line 9: power below 4
            "1,2,data,239\n"      // line 10: power above 238
            "1,2,data\n"          // line 11: 3 fields
            "1,20,free,50\n"      // line 12: local out of range
            "1,2,free,60";        // overrides line 3 (last row wins), no newline
        BattleStatsTable bs;
        TableReport rs = bs.Parse(stats, std::strlen(stats));
        assert(rs.rows == 4 && bs.size() == 4 && rs.bad_lines == 6 && rs.first_bad_line == 7);
        assert(bs.Find(0, 5)->attr == Attr::kVirus && bs.Find(0, 5)->base_power == 120);
        assert(bs.Find(1, 17)->attr == Attr::kData && bs.Find(0, 2)->attr == Attr::kFree && bs.Find(0, 2)->base_power == 60);
        assert(bs.Find(0, 6) == nullptr && bs.Find(6, 2) == nullptr);
        TableReport empty = bs.Parse("", 0);
        assert(empty.rows == 0 && empty.bad_lines == 0 && bs.size() == 0);

        const char* adv =
            "area,wave,egg,local,is_boss,ai_meter\n"
            "1,1,2,2,0,40\n"
            "1,2,3,3,0,45\n"
            "1,3,4,5,1,70   # boss\n"
            "3,1,1,5,0,50\n"
            "8,1,1,5,0,50\n"       // line 6: area 8
            "1,4,1,5,0,50\n"       // line 7: wave 4
            "1,1,1,5,2,50\n"       // line 8: is_boss 2
            "1,1,1,5,0,0\n"        // line 9: meter 0
            "1,1,1,5,0,101\n"      // line 10: meter 101
            "1,1,1,5,0\n";         // line 11: 5 fields
        AdventureTable at;
        TableReport ra = at.Parse(adv, std::strlen(adv));
        assert(ra.rows == 4 && ra.bad_lines == 6 && ra.first_bad_line == 6);
        assert(at.waves(1) == 3 && at.waves(2) == 0 && at.waves(3) == 1);
        assert(at.Find(1, 3)->is_boss == 1 && at.Find(1, 3)->ai_meter == 70 && at.Find(1, 1)->local == 2);

        const char* col =
            "cup,mode,round,egg1,local1,egg2,local2,ai_meter1,ai_meter2,trophy_id\n"
            "1,1v1,1,1,2,0,0,40,0,1\n"
            "1,1v1,2,2,3,0,0,50,0,1\n"
            "5,2v2,1,3,5,4,6,60,70,9\n"
            "4,1v1,1,7,17,0,0,90,0,4\n"
            "1,3v3,1,1,2,0,0,40,0,1\n"     // line 6: bad mode
            "1,1v1,1,1,2,2,3,40,0,1\n"     // line 7: 1v1 with a second foe
            "5,2v2,2,3,5,0,0,60,0,9\n"     // line 8: 2v2 without one
            "7,1v1,1,1,2,0,0,40,0,1\n"     // line 9: cup 7
            "1,1v1,5,1,2,0,0,40,0,1\n"     // line 10: round 5
            "1,1v1,1,1,2,0,0,40,0,17\n"    // line 11: trophy 17
            "1,1v1,1,1,2,0,0,40,0\n";      // line 12: 9 fields
        ColosseumTable ct;
        TableReport rc = ct.Parse(col, std::strlen(col));
        assert(rc.rows == 4 && rc.bad_lines == 7 && rc.first_bad_line == 6);
        assert(ct.rounds(1) == 2 && ct.rounds(5) == 1 && ct.rounds(4) == 1 && ct.rounds(2) == 0);
        assert(ct.Find(5, 1)->mode == 2 && ct.Find(5, 1)->egg2 == 4 && ct.Find(5, 1)->ai_meter2 == 70);
        assert(ct.Find(4, 1)->trophy_id == kTrophyMegaMasters);

        // Built-in fallbacks: escalating waves (wave 3 = boss), brackets with trophy 4 = Mega Masters.
        for (int a = 1; a <= kAreas; a++) {
            for (int w = 1; w <= kAreaWaves; w++) {
                AdventureFoe f = BuiltinAdventureFoe(a, w);
                assert(f.area == a && f.wave == w && f.egg >= 1 && f.egg <= kEggTypes && f.local < kLocalSpecies);
                assert(f.is_boss == (w == kAreaWaves ? 1 : 0) && f.ai_meter >= 1 && f.ai_meter <= 100);
                assert(AtLeast(StageOf(f.local), Stage::kTeen));
                if (w > 1) assert(f.ai_meter > BuiltinAdventureFoe(a, w - 1).ai_meter);  // harder each wave
                if (a > 1) assert(f.ai_meter > BuiltinAdventureFoe(a - 1, w).ai_meter || f.ai_meter == 100);  // and area
            }
        }
        assert(StageOf(BuiltinAdventureFoe(7, 3).local) == Stage::kSuper);
        for (int c = 1; c <= kCupsAll; c++) {
            assert(BuiltinCupRounds(c) >= 3 && BuiltinCupRounds(c) <= kMaxCupRounds);
            for (int r = 1; r <= BuiltinCupRounds(c); r++) {
                CupRound cr = BuiltinCupRound(c, r);
                assert(cr.cup == c && cr.round == r && cr.trophy_id == c && cr.mode == BuiltinCupMode(c));
                assert(cr.egg1 >= 1 && cr.ai_meter1 >= 1);
                if (cr.mode == 2) assert(cr.egg2 >= 1 && cr.ai_meter2 >= 1);
                else assert(cr.egg2 == 0 && cr.local2 == 0 && cr.ai_meter2 == 0);
            }
        }
        assert(BuiltinCupMode(4) == 1 && BuiltinCupMode(5) == 2 && BuiltinCupMode(6) == 2);
        assert(BuiltinCupRound(4, 1).trophy_id == kTrophyMegaMasters);

        // evo_rules.txt: 12 columns unchanged, an optional 13th min_area.
        const char* rules =
            "1,13,2,-1,-1,-1,-1,-1,-1,-1,-1,-1,2\n"    // needs Area 1-2 cleared
            "1,13,3,-1,-1,-1,-1,-1,-1,-1,-1,-1\n"      // 12 columns: no area need
            "1,13,4,-1,-1,-1,-1,-1,-1,-1,-1,-1,8\n"    // line 3: min_area 8
            "1,13,4,-1,-1,-1,-1,-1,-1,-1,-1,-1,-2\n"   // line 4: min_area -2
            "1,13,4,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1\n";  // 13 columns, -1 = none
        EvoRules er;
        EvoParseReport rr = er.Parse(rules, std::strlen(rules));
        assert(rr.rules == 3 && rr.bad_lines == 2 && rr.first_bad_line == 3);
        assert(er.at(0).min_area == 2 && er.at(1).min_area == -1 && er.at(2).min_area == -1);
        EvoStats st{0, 0, 0, 0, 0};
        assert(st.areas == 0 && er.Find(0, 13, st, 0)->to_local == 3);  // area rule skipped
        st.areas = 1;
        assert(er.Find(0, 13, st, 0)->to_local == 3);
        st.areas = 2;
        assert(er.Find(0, 13, st, 0)->to_local == 2);  // first match now
        std::printf("battle tables ok\n");
    }

    static Engine PetAt(int egg, int local) {
        Engine e;
        assert(e.ChooseEgg(egg).ok);
        PetState s = e.state();
        s.local = static_cast<uint8_t>(local);
        s.weight = 40;
        s.credits = 100000;
        assert(e.Load(&s, sizeof(s)));
        return e;
    }
    static void Restore(Engine& e, bool keep_sick = false) {
        PetState s = e.state();
        s.dp = kMaxDp;
        if (!keep_sick) s.sick = 0;
        s.hunger = s.happy = kMaxStat;
        assert(e.Load(&s, sizeof(s)));
    }

    // Engine: DP, battle costs, training, adventure, trophies, save v5.
    static void EngineTests() {
        Engine e = PetAt(0, 5);  // Stage IV
        assert(e.state().dp == kMaxDp && e.attr() == Attr::kFree && e.effective_power() == StageBasePower(Stage::kAdult));
        // DP: 1 per battle; empty = a clean refusal; a snack adds 1.
        for (int i = 0; i < kMaxDp; i++) {
            PetState s = e.state();
            s.sick = 0;
            s.hunger = kMaxStat;
            assert(e.Load(&s, sizeof(s)));
            assert(e.RecordBattle(e.WildFoe(), true, BattleKind::kSpar).ok && e.state().dp == kMaxDp - 1 - i);
        }
        {
            PetState s = e.state();
            s.sick = 0;
            assert(e.Load(&s, sizeof(s)));
        }
        Result chk;
        const uint32_t battles = e.state().battles_total;
        assert(e.state().dp == 0 && !e.CanBattle(chk) && std::strstr(chk.msg, "DP") != nullptr);
        assert(!e.RecordBattle(e.WildFoe(), true, BattleKind::kSpar).ok && e.state().battles_total == battles);
        assert(!e.StartCup(0).ok && !e.StartAdventure(1).ok);
        for (int i = 0; i < 100 && !e.Snack(0).ok; i++) e.TickMinute();
        assert(e.state().dp == kSnackDp && e.CanBattle(chk));

        // Weight: -4 g a battle, floored at the stage minimum; the injury roll is ~15 %.
        Restore(e);
        PetState w = e.state();
        w.weight = static_cast<uint8_t>(MinWeight(Stage::kAdult) + 6);
        assert(e.Load(&w, sizeof(w)));
        assert(e.RecordBattle(e.WildFoe(), false, BattleKind::kSpar).ok);
        assert(e.state().weight == MinWeight(Stage::kAdult) + 2);
        Restore(e);
        assert(e.RecordBattle(e.WildFoe(), true, BattleKind::kSpar).ok && e.state().weight == MinWeight(Stage::kAdult));
        int injured = 0;
        for (int i = 0; i < 1000; i++) {
            Restore(e);
            assert(e.RecordBattle(e.WildFoe(), i % 2 == 0, BattleKind::kSpar).ok);
            injured += e.state().sick ? 1 : 0;
        }
        assert(injured > 110 && injured < 190);
        // Injured pets can't battle until MEDICINE (PR #59, was DEEP CLEAN).
        Restore(e);
        PetState sk = e.state();
        sk.sick = 1;
        assert(e.Load(&sk, sizeof(sk)) && !e.CanBattle(chk) && std::strstr(chk.msg, "MEDICINE") != nullptr);
        assert(e.CleanRoom().ok && e.state().sick == 0 && e.CanBattle(chk));

        // Strength bonus gone at weight 99 / 0 hunger.
        PetState sb = e.state();
        sb.strength = 4;
        sb.weight = 50;
        assert(e.Load(&sb, sizeof(sb)) && e.effective_power() == StageBasePower(Stage::kAdult) + 16);
        sb.weight = 99;
        assert(e.Load(&sb, sizeof(sb)) && e.effective_power() == StageBasePower(Stage::kAdult));
        sb.weight = 50;
        sb.hunger = 0;
        assert(e.Load(&sb, sizeof(sb)) && e.effective_power() == StageBasePower(Stage::kAdult));
        assert(e.PetFighter().power == StageBasePower(Stage::kAdult));

        // TRAIN: no DP, no injury, no win / loss.
        Engine t = PetAt(1, 2);  // Stage III
        PetState ts = t.state();
        ts.dp = 3;
        assert(t.Load(&ts, sizeof(ts)));
        for (int i = 0; i < 300; i++) {
            PetState s = t.state();
            s.pending_foe = -1;
            assert(t.Load(&s, sizeof(s)));
            assert(t.Train(i % 4).ok);
        }
        assert(t.state().dp == 3 && t.state().sick == 0 && t.state().battles_total == 0 && t.state().wins_total == 0);
        assert(t.state().stage_battles == 0 && t.state().trainings == 300);

        // Adventure: areas in order, 3 waves, Area 7 completes it.
        Engine a = PetAt(2, 17);  // Stage VI
        assert(!a.StartAdventure(2).ok && !a.StartAdventure(0).ok && !a.StartAdventure(8).ok);
        for (int area = 1; area <= kAreas; area++) {
            assert(AreaUnlocked(a.state().areas_cleared, area) && !AreaUnlocked(a.state().areas_cleared, area + 1));
            int tries = 0;
            while (!((a.state().areas_cleared >> (area - 1)) & 1)) {
                assert(++tries < 100);
                Restore(a);
                Result r = a.StartAdventure(area);
                assert(r.ok && r.foe == a.adventure_foe());
                assert(!a.RecordBattle((r.foe + 1) % kSpeciesTotal, true, BattleKind::kAdventure).ok);  // wrong foe
                while (a.state().adv_area != 0) {
                    Restore(a);
                    assert(a.RecordBattle(a.adventure_foe(), true, BattleKind::kAdventure).ok);
                }
            }
            assert(HighestArea(a.state().areas_cleared) == area && a.area_7_cleared() == (area == kAreas));
        }
        assert(a.area_7_cleared() && a.state().areas_cleared == 0x7F);
        // A loss ends the run without clearing.
        Engine l = PetAt(2, 17);
        Restore(l);
        assert(l.StartAdventure(1).ok);
        const uint32_t lb = l.state().battles_total;
        assert(l.RecordBattle(l.adventure_foe(), false, BattleKind::kAdventure).ok);
        assert(l.state().adv_area == 0 && l.state().areas_cleared == 0 && l.state().battles_total == lb + 1);
        assert(l.stage_stats().areas == 0 && a.stage_stats().areas == kAreas);

        // Colosseum: trophy id 4 for Mega Masters, kept across save / load.
        Engine m = PetAt(3, 17);
        for (int tries = 0; !m.has_trophy(kTrophyMegaMasters); tries++) {
            assert(tries < 100);
            Restore(m);
            assert(m.StartCup(kCupMegaMasters).ok && m.cup_mode(kCupMegaMasters) == 1 && m.cup_foe2() == -1);
            while (m.state().cup_active != 0) {
                Restore(m);
                assert(m.RecordBattle(m.cup_foe(), true, BattleKind::kCup).ok);
            }
        }
        assert(m.cup_trophy(kCupMegaMasters) == kTrophyMegaMasters && (m.state().trophy_bits & 0x8));
        Engine m2;
        assert(m2.Load(&m.state(), sizeof(PetState)) && m2.has_trophy(kTrophyMegaMasters));
        // A 2v2 tag match is a single battle.
        Restore(m);
        assert(m.StartCup(kCups).ok && m.cup_mode(kCups) == 2 && m.cup_foe2() >= 0);
        const uint32_t tb = m.state().battles_total;
        const bool won = AutoResolveTag(m.PetFighter(), m.FoeFighter(m.tag_ally()), m.FoeFighter(m.cup_foe()),
                                        m.FoeFighter(m.cup_foe2()), 77, 60, 60, m.cup_meter(1), m.cup_meter(2));
        assert(m.RecordBattle(m.cup_foe(), won, BattleKind::kCup).ok && m.state().battles_total == tb + 1);
        assert(StageOf(m.tag_ally() % kLocalSpecies) == m.stage());

        // Optional tables plug into the engine.
        const char* st = "4,17,vaccine,230\n";
        const char* ad = "1,1,1,5,0,33\n1,2,2,6,1,66\n";
        const char* co = "1,2v2,1,1,5,2,6,40,50,12\n1,2v2,2,1,7,2,8,40,50,12\n";
        static BattleTables tables;
        tables.stats.Parse(st, std::strlen(st));
        tables.adventure.Parse(ad, std::strlen(ad));
        tables.colosseum.Parse(co, std::strlen(co));
        Engine x = PetAt(3, 17);
        x.SetTables(&tables);
        assert(x.attr() == Attr::kVaccine && x.stats_of(3, 17).base_power == 230 && x.effective_power() == 230);
        assert(x.FoeFighter(3 * kLocalSpecies + 17).attr == Attr::kVaccine);
        assert(x.adventure_waves(1) == 2 && x.adventure_waves(2) == kAreaWaves);
        assert(x.StartAdventure(1).ok && x.adventure_foe() == 5 && x.adventure_meter() == 33);
        assert(x.QuitAdventure().ok && x.StartCup(0).ok && x.cup_mode(0) == 2 && x.cup_rounds(0) == 2);
        assert(x.cup_foe() == 5 && x.cup_foe2() == kLocalSpecies + 6 && x.cup_meter(2) == 50 && x.cup_trophy(0) == 12);
        Engine copy = x;  // EngineCopy() keeps the table pointer
        assert(copy.tables() == &tables);

        // Save v5: v4 blobs (NVS and the microSD frame) migrate in place, never back to an egg.
        static_assert(kSaveVersion >= 5 && sizeof(PetStateV5) > sizeof(PetStateV4), "save v5");
        Engine old = PetAt(5, 9);
        PetState os = old.state();
        os.trophies[kCupMegaMasters] = 2;
        os.credits = 4242;
        os.wins_total = 7;
        os.battles_total = 9;
        PetStateV4 v4;
        std::memcpy(static_cast<void*>(&v4), &os, sizeof(v4));
        v4.version = 4;
        Engine nv;
        assert(nv.Load(&v4, sizeof(v4)));
        assert(nv.state().version == kSaveVersion && !nv.state().choosing_egg && nv.state().egg == 5 && nv.state().local == 9);
        assert(nv.state().credits == 4242 && nv.state().wins_total == 7 && nv.state().dp == kMaxDp);
        assert(nv.state().areas_cleared == 0 && nv.has_trophy(kTrophyMegaMasters) && (nv.state().trophy_bits & 0x8));
        std::vector<uint8_t> framed = save_format::FrameBlob(&v4, sizeof(v4));
        const uint8_t* payload = nullptr;
        size_t len = 0;
        assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len) && len == sizeof(PetStateV4));
        Engine sd;
        assert(sd.Load(payload, len) && sd.state().local == 9 && sd.state().credits == 4242 && sd.state().dp == kMaxDp);
        // v5 round trip keeps DP / areas / trophies (NVS blob and SD frame).
        PetState v5 = a.state();
        v5.dp = 3;
        Engine rt;
        assert(rt.Load(&v5, sizeof(v5)) && rt.state().dp == 3 && rt.area_7_cleared());
        std::vector<uint8_t> f5 = save_format::FrameBlob(&m.state(), sizeof(PetState));
        assert(save_format::UnframeBlob(f5.data(), f5.size(), &payload, &len));
        Engine rt2;
        assert(rt2.Load(payload, len) && rt2.has_trophy(kTrophyMegaMasters));
        // Garbage v5 fields are clamped.
        PetState bad = a.state();
        bad.dp = 200;
        bad.areas_cleared = 0xFF;
        bad.adv_area = 9;
        Engine cl;
        assert(cl.Load(&bad, sizeof(bad)) && cl.state().dp == kMaxDp && cl.state().areas_cleared == 0x7F);
        assert(cl.state().adv_area == 0);
        std::printf("battle engine ok\n");
    }

    int main() {
        ModelTests();
        TableTests();
        EngineTests();
        return 0;
    }
    """
)


class TamaBattleTest(unittest.TestCase):
    def test_battle_resolver(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "b.cc"
            src.write_text(BATTLE_TEST)
            exe = Path(tmp) / "b"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_battle.cc"), str(BOARD / "tama_engine.cc"), str(BOARD / "tama_season.cc"), str(BOARD / "tama_shop.cc"), str(BOARD / "tama_art.cc"),
                            str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_tables.cc"), str(BOARD / "tama_vs_flow.cc"),
                            str(BOARD / "save_format.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            for line in ("battle model ok", "battle tables ok", "battle engine ok"):
                self.assertIn(line, out.stdout)


class ConvertSpritesTest(unittest.TestCase):
    """tools/convert_tama_sprites.py on a synthetic magenta-grid sheet (no Pillow needed)."""

    MAG = (255, 0, 255, 255)
    WHITE = (255, 255, 255, 255)
    CLEAR = (0, 0, 0, 0)

    @staticmethod
    def load_tool():
        sys.path.insert(0, str(ROOT / "tools"))
        try:
            import convert_tama_sprites
        finally:
            sys.path.pop(0)
        return convert_tama_sprites

    def sheet(self, tool, cols=13, rows=3, cell=16, x0=40, y0=21, cell_bg=None):
        w, h = x0 + cols * (cell + 1) + 12, y0 + rows * (cell + 1) + 9
        px = [[self.MAG] * w for _ in range(h)]
        # Margin labels (not magenta) that must not be taken for cells.
        for x in range(4, 30):
            for y in range(y0 + 3, y0 + 8):
                if (x // 2) % 2 == 0:
                    px[y][x] = (0, 0, 0, 255)
        for x in range(x0 + 2, x0 + 60):
            px[4][x] = (20, 20, 20, 255)
        for r in range(rows):
            for c in range(cols):
                ox, oy = x0 + c * (cell + 1), y0 + r * (cell + 1)
                for y in range(cell):
                    for x in range(cell):
                        px[oy + y][ox + x] = cell_bg or (self.WHITE if (r + c) % 2 else self.CLEAR)
                if r == 2 and c >= 12:
                    continue  # an empty cell
                # A 6 x 8 body with an enclosed white eye, shifted per pose.
                for y in range(5, 13):
                    for x in range(4 + c % 3, 10 + c % 3):
                        px[oy + y][ox + x] = (40 * r, 200, 30 + c, 255)
                px[oy + 7][ox + 6 + c % 3] = self.WHITE
        return tool.Pixels(w, h, px), (x0, y0, cell, cell, cell + 1, cell + 1, cols, rows)

    def test_detects_grid(self):
        tool = self.load_tool()
        for bg in (None, self.WHITE, self.CLEAR):
            px, expect = self.sheet(tool, cell_bg=bg)
            self.assertEqual(tool.detect_grid(px), expect)
        px, expect = self.sheet(tool, cols=12, rows=5, cell=24, x0=7, y0=30)
        self.assertEqual(tool.detect_grid(px), expect)
        self.assertEqual(tool.default_columns(12)[-1], "attack")
        self.assertEqual(tool.default_columns(14)[-2:], ["sad", "cutin"])

    def test_converts_rows(self):
        tool = self.load_tool()
        px, grid = self.sheet(tool)
        with tempfile.TemporaryDirectory() as tmp:
            row_map = tool.parse_map("0 egg3_01  # Stage I\n2 egg3_13\n")
            written = tool.convert(px, tool.detect_grid(px), row_map, tool.default_columns(13), tmp)
            self.assertEqual(sorted(written), ["egg3_01", "egg3_13"])
            self.assertEqual(len(written["egg3_01"]), 13)
            self.assertNotIn("sad", written["egg3_13"])  # its 13th cell is empty
            data = (Path(tmp) / "tama_sprites" / "egg3_01" / "idle_0.bin").read_bytes()
            self.assertEqual(data[:8], b"TMA1" + struct.pack("<HH", 32, 32))
            img = struct.unpack("<1024H", data[8:])
            solid = [i for i, v in enumerate(img) if v != tool.KEY]
            # Union box 8 x 8 (poses shift by up to 2 px) -> scaled x4, centred, standing on the bottom row.
            self.assertEqual(max(i // 32 for i in solid), 31)
            self.assertEqual(min(i // 32 for i in solid), 0)
            self.assertIn(0xFFFF, img)  # the enclosed eye stays white
            self.assertEqual(img[31], tool.KEY)  # background keyed out (this pose sits left in the union box)
            # Facing left: mirrored.
            tool.convert(px, grid, {1: "egg7_19"}, tool.default_columns(13), tmp, face_left=True)
            self.assertTrue((Path(tmp) / "tama_sprites" / "egg7_19" / "attack.bin").exists())
            # Every folder says its frames face right (sprite_facing.h).
            self.assertEqual((Path(tmp) / "tama_sprites" / "egg7_19" / "facing.txt").read_text().strip(), "right")
            self.assertEqual((Path(tmp) / "tama_sprites" / "egg3_01" / "facing.txt").read_text().strip(), "right")
        for bad in ("0 egg8_01", "x egg1_01", "0 egg1_20", "0 dragon"):
            with self.assertRaises(ValueError):
                tool.parse_map(bad)


class ConvertFxTest(unittest.TestCase):
    """tools/convert_tama_fx.py on a synthetic icon sheet (no Pillow needed)."""

    WHITE = (255, 255, 255, 255)
    GRAY = (224, 224, 224, 255)
    INK = (0, 0, 0, 255)

    @staticmethod
    def load_tool():
        sys.path.insert(0, str(ROOT / "tools"))
        try:
            import convert_tama_fx
        finally:
            sys.path.pop(0)
        return convert_tama_fx

    def icon(self, i):
        """8 x 8 test icon: a ring with open corners (the tile colour still shows
        in the edge rows / columns) plus a per-icon pixel (index i % 36)."""
        g = [[(x in (0, 7) or y in (0, 7)) and not (x in (0, 7) and y in (0, 7)) for x in range(8)]
             for y in range(8)]
        k = i % 36
        g[1 + k // 6][1 + k % 6] = True
        return g

    def sheet(self, tool, cols=11, rows=4, tile=36, gap=9, x0=56, y0=142):
        w, h = x0 + cols * (tile + gap) + 10, y0 + rows * (tile + gap) + 10
        px = [[self.WHITE] * w for _ in range(h)]
        for y in range(30, 80):  # a black title above the tiles
            for x in range(60, 300):
                if (x // 7 + y // 9) % 2 == 0:
                    px[y][x] = self.INK
        for r in range(rows):
            for c in range(cols):
                ox, oy = x0 + c * (tile + gap), y0 + r * (tile + gap)
                g = self.icon(r * cols + c)
                for y in range(tile):
                    for x in range(tile):
                        # 8 source pixels over 36 -> blocks of 4 and 5 px, like a resized sheet.
                        on = g[int((y + 0.5) * 8 / tile)][int((x + 0.5) * 8 / tile)]
                        px[oy + y][ox + x] = self.INK if on else self.GRAY
        return tool.Pixels(w, h, px)

    def test_detects_and_converts(self):
        tool = self.load_tool()
        px = self.sheet(tool)
        tile = tool.tile_color(px)
        self.assertEqual(tile[:3], (224, 224, 224))
        self.assertEqual(tool.detect_tiles(px, tile), (56, 142, 36, 36, 45, 45, 11, 4))
        with tempfile.TemporaryDirectory() as tmp:
            files, grid, n = tool.convert(px, tmp)
            self.assertEqual(n, 8)
            self.assertEqual(len(files), 44)
            self.assertTrue(files[0].endswith(os.path.join("tama_sprites", "fx", "shot_00.bin")))
            self.assertTrue(files[43].endswith("shot_43.bin"))
            for i in (0, 5, 17, 43):
                data = Path(files[i]).read_bytes()
                self.assertEqual(data[:8], b"TMA1" + struct.pack("<HH", 16, 16))
                img = struct.unpack("<256H", data[8:])
                g = self.icon(i)
                # Every source pixel becomes an exact 2 x 2 block: ink black, tile keyed out.
                for y in range(16):
                    for x in range(16):
                        want = 0x0000 if g[y // 2][x // 2] else tool.KEY
                        self.assertEqual(img[y * 16 + x], want, (i, x, y))
            # A single tile as a species' own shot.bin.
            cells = [tool.tile_ink(px, grid, c, r, tile) for r in range(4) for c in range(11)]
            one = os.path.join(tmp, "tama_sprites", "egg3_14", "shot.bin")
            tool.write_shot(one, tool.to_shot(cells[5], n))
            self.assertEqual(Path(one).read_bytes(), Path(files[5]).read_bytes())
        # A sheet at an integer scale (12 x 12 icons, 3 px blocks) centres in 16 x 16.
        px2 = tool.Pixels(60, 30, [[self.WHITE] * 60 for _ in range(30)])
        for c in range(3):
            for y in range(36 // 3):
                for x in range(12):
                    px2.rows[4 + y][4 + c * 18 + x] = self.INK if (x // 3 + y // 3) % 2 else self.GRAY
        t2 = tool.tile_color(px2)
        grid2 = tool.detect_tiles(px2, t2)
        self.assertEqual(grid2[:5] + grid2[6:], (4, 4, 12, 12, 18, 3, 1))  # one row: no vertical pitch
        cells2 = [tool.tile_ink(px2, grid2, c, 0, t2) for c in range(3)]
        self.assertEqual(tool.icon_cells(cells2), 4)
        img = tool.to_shot(cells2[0], 4)  # 4 cells x 4 = 16
        self.assertEqual(img[0], tool.KEY)
        self.assertEqual(img[4], 0x0000)


EVO_RULES_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include "tama_engine.h"
    #include "tama_evo_rules.h"
    using namespace tama;

    // A pet of `egg` (0-based) at slot `local`, one minute before its stage
    // ends, with the given per-stage counters and a perfect battle record.
    static Engine At(int egg, int local, int cm, int train, int overfeed, int disturb, int battles,
                     const EvoRules* rules) {
        Engine e;
        e.ChooseEgg(egg);
        PetState s = e.state();
        s.local = static_cast<uint8_t>(local);
        s.choosing_egg = 0;
        s.hunger = s.happy = kMaxStat;
        s.napped = 1;
        s.stage_cm = static_cast<uint16_t>(cm);
        s.trainings = static_cast<uint16_t>(train);
        s.overfeeds = static_cast<uint8_t>(overfeed);
        s.disturb = static_cast<uint8_t>(disturb);
        s.stage_battles = static_cast<uint16_t>(battles);
        s.battles_total = s.wins_total = 100;  // >= 80 %: the roll always passes
        s.stage_min = StageMinutes(StageOf(local)) - 1;
        assert(e.Load(&s, sizeof(s)));
        e.SetEvoRules(rules);
        return e;
    }
    static int Evolved(Engine e) {
        e.TickMinute();  // no clock: awake, the stage ends now
        return e.state().local;
    }
    static EvoRules Rules(const char* text) {
        EvoRules r;
        r.Parse(text, std::strlen(text));
        return r;
    }

    int main() {
        // ---- parsing: comments, blanks, a header, CRLF, inline comments, bad lines
        const char* text =
            "# my evolution chart\n"
            "egg,from_local,to_local,min_cm,max_cm,min_train,max_train,min_overfeed,max_overfeed,"
            "min_disturb,max_disturb,min_battles\n"
            "\n"
            "   \t\n"
            "3, 13, 4, -1,-1, -1,-1, 3,-1, -1,-1, -1   # overfed child\r\n"
            "3,13,2,-1,-1,-1,-1,-1,-1,-1,-1,-1\n"
            "8,13,2,-1,-1,-1,-1,-1,-1,-1,-1,-1\n"       // line 7: egg out of range
            "3,13,2,-1,-1,-1,-1,-1,-1,-1,-1\n"          // line 8: 11 fields
            "3,5,2,-1,-1,-1,-1,-1,-1,-1,-1,-1\n"        // line 9: not a later stage
            "3,13,2,4,1,-1,-1,-1,-1,-1,-1,-1\n"         // line 10: min > max
            "3,13,x,-1,-1,-1,-1,-1,-1,-1,-1,-1\n"       // line 11: not a number
            "3,13,2,-2,-1,-1,-1,-1,-1,-1,-1,-1\n"       // line 12: below -1
            "3,13,2,-1,-1,-1,-1,-1,-1,-1,-1,-1,7,1\n"   // line 13: 14 fields
            "7,18,19,-1,-1,-1,-1,-1,-1,-1,-1,25";       // no trailing newline
        EvoRules r;
        EvoParseReport rep = r.Parse(text, std::strlen(text));
        assert(rep.rules == 3 && rep.bad_lines == 7 && rep.first_bad_line == 7);
        assert(r.at(0).egg == 3 && r.at(0).from_local == 13 && r.at(0).to_local == 4);
        assert(r.at(0).min_overfeed == 3 && r.at(0).max_overfeed == -1 && r.at(0).min_battles == -1);
        assert(r.at(2).egg == 7 && r.at(2).to_local == 19 && r.at(2).min_battles == 25);
        assert(r.HasRulesFor(2, 13) && !r.HasRulesFor(2, 5) && !r.HasRulesFor(0, 13));
        assert(Rules("").size() == 0 && Rules("# nothing\n\n").size() == 0);
        // Parse() replaces the table.
        assert(r.Parse("1,1,13,-1,-1,-1,-1,-1,-1,-1,-1,-1\n", 34).rules == 1 && r.size() == 1);

        // ---- first match wins; -1 is a wildcard
        EvoRules order = Rules(
            "3,13,4,-1,-1,-1,-1,-1,-1,-1,-1,-1\n"   // matches everything
            "3,13,3,-1,-1,-1,-1,-1,-1,-1,-1,-1\n");
        assert(Evolved(At(2, 13, 9, 9, 9, 9, 0, &order)) == 4);
        EvoStats any = {0, 0, 0, 0, 0};
        assert(order.Find(2, 13, any, 0) == &order.at(0));
        EvoStats big = {999, 999, 99, 99, 999};
        assert(order.Find(2, 13, big, 0) == &order.at(0));
        assert(order.Find(1, 13, any, 0) == nullptr);  // another egg line

        // ---- overfeed / disturbance branching (Stage II -> III), separate from care mistakes
        EvoRules care = Rules(
            "3,13,4,-1,-1,-1,-1,3,-1,-1,-1,-1\n"    // 3+ overfeeds
            "3,13,3,-1,-1,-1,-1,-1,-1,2,-1,-1\n"    // 2+ sleep disturbances
            "3,13,2,-1,1,-1,-1,-1,-1,-1,-1,-1\n");  // otherwise, at most 1 care mistake
        assert(Evolved(At(2, 13, 0, 0, 3, 5, 0, &care)) == 4);  // both: the first rule wins
        assert(Evolved(At(2, 13, 0, 0, 2, 2, 0, &care)) == 3);
        assert(Evolved(At(2, 13, 1, 0, 2, 1, 0, &care)) == 2);
        // 2 care mistakes, nothing else: no rule matches -> built-in TeenFor(score 2) = slot 3
        assert(Evolved(At(2, 13, 2, 0, 0, 0, 0, &care)) == TeenFor(CareScore(2, 0, 0)));
        // The same counters bundled into CareScore would pick differently: 0 cm + 3 overfeeds = score 1.
        assert(TeenFor(CareScore(0, 3, 0)) != 4);

        // ---- Stage IV -> V training splits and the battle requirement
        EvoRules split = Rules(
            "3,5,16,-1,-1,20,-1,-1,-1,-1,-1,-1\n"   // 20+ trainings
            "3,5,15,-1,-1,10,19,-1,-1,-1,-1,-1\n"   // 10-19
            "3,5,14,-1,-1,-1,9,-1,-1,-1,-1,-1\n");  // 0-9
        assert(Evolved(At(2, 5, 0, 25, 0, 0, 10, &split)) == 16);
        assert(Evolved(At(2, 5, 0, 19, 0, 0, 10, &split)) == 15);
        assert(Evolved(At(2, 5, 0, 10, 0, 0, 10, &split)) == 15);
        assert(Evolved(At(2, 5, 0, 3, 0, 0, 10, &split)) == 14);
        // min_battles -1 keeps the default 10: with 9 battles it waits (gate shown).
        Engine wait = At(2, 5, 0, 25, 0, 0, 9, &split);
        assert(wait.matched_rule() == nullptr && wait.evolution_gate()[0] != 0);
        assert(Evolved(wait) == 5);
        // min_battles overrides the default both ways.
        EvoRules quick = Rules("3,5,16,-1,-1,-1,-1,-1,-1,-1,-1,3\n");
        Engine q = At(2, 5, 0, 0, 0, 0, 3, &quick);
        assert(q.matched_rule() != nullptr && q.evolution_gate()[0] == 0);
        assert(Evolved(q) == 16);  // 3 battles were enough
        EvoRules slow = Rules("3,5,16,-1,-1,-1,-1,-1,-1,-1,-1,30\n");
        // 10 battles: the rule (30) doesn't match yet -> built-in branch with the default gate.
        assert(Evolved(At(2, 5, 0, 0, 0, 0, 10, &slow)) == PerfectFor(0, 0));
        assert(Evolved(At(2, 5, 0, 0, 0, 0, 30, &slow)) == 16);
        // Super Ultimate still needs the Mega Masters trophy with a rule.
        EvoRules super = Rules("3,17,19,-1,-1,-1,-1,-1,-1,-1,-1,1\n");
        Engine u = At(2, 17, 0, 0, 0, 0, 1, &super);
        assert(u.matched_rule() != nullptr && u.evolution_gate()[0] != 0);
        assert(Evolved(u) == 17);
        // The win-ratio roll still applies: 0 % never evolves, rule or not.
        Engine lose = At(2, 5, 0, 25, 0, 0, 10, &split);
        PetState ls = lose.state();
        ls.wins_total = 0;
        assert(lose.Load(&ls, sizeof(ls)));
        lose.TickMinute();
        assert(lose.state().local == 5 && lose.state().evo_wait > 0);
        assert(Engine::DefaultBattles(Stage::kAdult) == 10 && Engine::DefaultBattles(Stage::kPerfect) == 15 &&
               Engine::DefaultBattles(Stage::kUltimate) == 20 && Engine::DefaultBattles(Stage::kTeen) == 0);

        // ---- Stage III -> IV and below IV: a rule's min_battles is a filter only
        EvoRules teen = Rules("3,2,9,-1,-1,-1,-1,-1,-1,-1,-1,2\n");
        assert(Evolved(At(2, 2, 0, 0, 0, 0, 2, &teen)) == 9);
        assert(Evolved(At(2, 2, 0, 0, 0, 0, 1, &teen)) != 9);

        // ---- fallback: no file (nullptr), an empty table, rules for other species only
        EvoRules empty;
        EvoRules other = Rules("1,13,4,-1,-1,-1,-1,-1,-1,-1,-1,-1\n");
        const EvoRules* tables[] = {nullptr, &empty, &other};
        for (const EvoRules* t : tables) {
            assert(Evolved(At(2, 13, 0, 0, 0, 0, 0, t)) == TeenFor(0));
            assert(Evolved(At(2, 13, 3, 0, 0, 0, 0, t)) == TeenFor(3));
            assert(Evolved(At(2, 5, 0, 25, 0, 0, 10, t)) == PerfectFor(0, 25));
            assert(At(2, 5, 0, 0, 0, 0, 9, t).evolution_gate()[0] != 0);
        }
        // Rules survive Load() and engine copies.
        Engine keep = At(2, 13, 0, 0, 3, 0, 0, &care);
        PetState ks = keep.state();
        assert(keep.Load(&ks, sizeof(ks)) && keep.evo_rules() == &care);
        Engine copy = keep;
        assert(copy.matched_rule() == &care.at(0));
        std::puts("tama evo rules ok");
        return 0;
    }
    """
)


class TamaEvoRulesTest(unittest.TestCase):
    def test_evo_rules(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "r.cc"
            src.write_text(EVO_RULES_TEST)
            exe = Path(tmp) / "r"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_tables.cc"), str(BOARD / "tama_vs_flow.cc"), str(BOARD / "tama_engine.cc"), str(BOARD / "tama_season.cc"), str(BOARD / "tama_shop.cc"),
                            str(BOARD / "tama_battle.cc"), str(BOARD / "tama_art.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama evo rules ok", out.stdout)

WAKE_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include "tama_engine.h"

    using namespace tama;

    Engine Teen() {
        Engine t;
        t.ChooseEgg(0);
        t.SetDaycare(true);
        while (t.stage() != Stage::kTeen) t.TickMinute();
        t.SetDaycare(false);
        Result drop;
        while (t.TakeEvent(drop)) {}
        return t;
    }

    int main() {
        const int bed = 21 * 60;  // a teen sleeps 21:00-07:30
        {
            Engine t = Teen();
            assert(!t.WakeUp().ok);  // awake already: no disturbance
            assert(t.state().disturb == 0);
            t.TickMinute(bed);
            assert(t.SetLights(true).ok && t.resting());
            const uint8_t d0 = t.state().disturb;
            Result r = t.WakeUp();
            assert(r.ok && r.hop && !t.asleep() && !t.state().lights_off);
            assert(t.state().disturb == d0 + 1);                 // evo_rules.txt `disturb`
            assert(t.stage_stats().disturb == d0 + 1);
            assert(t.state().wake_left == kWokenMinutes);
            // Awake now: feeding works again at night.
            assert(t.Feed(0).ok || t.state().hunger == kMaxStat);
            // Stays up kWokenMinutes, then dozes off again (lights on -> bedtime).
            for (int m = 1; m <= kWokenMinutes; m++) {
                t.TickMinute(bed + m);
                assert(!t.asleep());
            }
            t.TickMinute(bed + kWokenMinutes + 1);
            assert(t.sleep() == Sleep::kNight && t.bedtime());
            // A second WAKE counts again, even inside the 10 min poke cooldown.
            assert(t.WakeUp().ok && t.state().disturb == d0 + 2);
            // Morning ends the woken window.
            for (int m = bed + kWokenMinutes + 2; m < 1440 + 7 * 60 + 31; m++) t.TickMinute(m % 1440);
            assert(!t.asleep() && t.state().wake_left == 0);
        }
        {
            // A baby's nap: WAKE ends it and counts as napped (it can still evolve).
            Engine b;
            b.ChooseEgg(1);
            while (b.stage() == Stage::kEgg) b.TickMinute();
            int guard = 0;
            while (b.sleep() != Sleep::kNap && guard++ < 200) {
                b.TickMinute();
                if (b.state().hunger < 3) b.Feed(0);
                if (b.state().happy < 3) b.Play();
            }
            assert(b.sleep() == Sleep::kNap);
            const uint8_t d0 = b.state().disturb;
            assert(b.WakeUp().ok && !b.asleep() && b.state().napped && b.state().disturb == d0 + 1);
            assert(b.state().wake_left == 0);
        }
        {
            // No pet yet / an egg: nothing to wake.
            Engine e;
            assert(!e.WakeUp().ok);
            e.ChooseEgg(0);
            assert(!e.WakeUp().ok);
        }
        {
            // wake_left survives a save / load and resets with a new pet.
            Engine t = Teen();
            t.TickMinute(bed);
            t.WakeUp();
            PetState saved = t.state();
            Engine l;
            assert(l.Load(&saved, sizeof(saved)) && l.state().wake_left == kWokenMinutes);
            static_assert(sizeof(PetState) % 4 == 0, "layout");
        }
        printf("tama wake ok\n");
        return 0;
    }
    """
)


class TamaWakeTest(unittest.TestCase):
    def test_wake(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "w.cc"
            src.write_text(WAKE_TEST)
            exe = Path(tmp) / "w"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_tables.cc"), str(BOARD / "tama_vs_flow.cc"), str(BOARD / "tama_engine.cc"), str(BOARD / "tama_season.cc"), str(BOARD / "tama_shop.cc"),
                            str(BOARD / "tama_battle.cc"), str(BOARD / "tama_art.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama wake ok", out.stdout)

    def test_voice_and_page_wire_wake(self):
        board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        self.assertIn('"lights_on", "wake"}', board)
        game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        self.assertIn('action == "wake"', game)


if __name__ == "__main__":
    unittest.main()


class TamaBattlePurityTest(unittest.TestCase):
    """PR #35: the battle model and SD tables stay pure and franchise-free."""

    PURE = ("tama_battle.h", "tama_battle.cc", "tama_tables.h", "tama_tables.cc",
            "tama_evo_rules.h", "tama_evo_rules.cc", "tama_engine.h", "tama_engine.cc",
            "tama_vs_flow.h", "tama_vs_flow.cc")

    def test_pure_includes(self):
        for name in self.PURE:
            for line in (BOARD / name).read_text(encoding="utf-8").splitlines():
                if line.startswith("#include"):
                    self.assertRegex(line, r'#include (<\w+>|"tama_\w+\.h")', f"{name} must stay pure: {line}")

    def test_no_franchise_names(self):
        banned = ("digimon", "bandai", "godzilla", "ver.20", "megahit")
        for name in self.PURE + ("tama_game.cc", "tama_page.cc", "tama_cache.cc"):
            text = (BOARD / name).read_text(encoding="utf-8").lower()
            for word in banned:
                self.assertNotIn(word, text, f"{name} mentions {word}")

    def test_tables_wired(self):
        cache = (BOARD / "tama_cache.cc").read_text(encoding="utf-8")
        for name in ("battle_stats.txt", "adventure.txt", "colosseum.txt"):
            self.assertIn(f'"{name}"', cache)
        preload = cache.split("LoadEvoRules();", 1)[1]
        self.assertIn("LoadBattleTables();", preload.split("ready_.store", 1)[0])
        game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        self.assertIn("engine_.SetTables(battle_tables_)", game)
        for key in ('"attr"', '"effective_power"', '"dp"', '"battle_stats"', '"areas_cleared"', '"area_7_cleared"'):
            self.assertIn(key, game)


VS_FLOW_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include "tama_engine.h"
    #include "tama_vs_flow.h"

    using namespace tama;
    using vs::Phase;

    static void Run(vs::Flow& f, int ms) {
        for (int t = 0; t < ms; t += 40) f.Update(40);
    }
    static Engine PetAt(int egg, int local) {
        Engine e;
        assert(e.ChooseEgg(egg).ok);
        PetState s = e.state();
        s.local = static_cast<uint8_t>(local);
        s.weight = 40;
        assert(e.Load(&s, sizeof(s)));
        return e;
    }
    static void Refresh(Engine& e) {
        PetState s = e.state();
        s.dp = kMaxDp;
        s.sick = 0;
        s.hunger = s.happy = kMaxStat;
        assert(e.Load(&s, sizeof(s)));
    }

    static void MeterTests() {
        vs::Meter m;
        m.Reset();
        int lo = 100, hi = 0;
        for (int t = 0; t + 40 < vs::kMeterTimeoutMs; t += 40) {
            assert(!m.Step(40));
            lo = m.value < lo ? m.value : lo;
            hi = m.value > hi ? m.value : hi;
        }
        assert(lo >= 1 && hi == battle::kMeterMax && !m.locked);  // sweeps the whole 1..100 and bounces
        // No tap: it locks itself at the low / mid default, never waits.
        assert(m.Step(40) && m.locked && m.timed_out && m.value == vs::kTimeoutMeter);
        assert(battle::ShotOf(vs::kTimeoutMeter) == battle::Zone::kSingle);
        assert(!m.Step(40) && m.value == vs::kTimeoutMeter && m.left_ms() == 0);
        m.Reset();
        m.Step(40);
        m.Step(40);
        const int v = m.value;
        assert(m.Tap() == v && m.locked && !m.timed_out && !m.Step(40) && m.value == v);
        std::printf("vs meter ok\n");
    }

    static void PlanTests() {
        battle::Exchange ex;
        ex.zone = battle::Zone::kDouble;
        ex.my_shots = 2;
        ex.my_hits = 2;
        ex.my_damage = 2;
        ex.foe_zone = battle::Zone::kCritical;
        ex.foe_shots = 1;
        ex.foe_hits = 1;
        vs::RoundPlan p = vs::PlanRound(ex);
        assert(p.count == 2);
        assert(p.v[0].from == vs::kPet && p.v[0].to == vs::kFoe1 && p.v[0].shots == 2 && p.v[0].hits == 2);
        assert(p.v[0].damage == battle::kDoubleDamage && !p.v[0].crit);
        assert(p.v[1].from == vs::kFoe1 && p.v[1].shots == 1 && p.v[1].crit && p.v[1].damage == battle::kCritDamage);
        // DOUBLE = 2 staggered projectiles: one stagger longer than a SINGLE.
        assert(vs::VolleyTicks(p.v[0], 12, 8) == 12 + vs::kStaggerTicks + 8);
        assert(vs::VolleyTicks(p.v[1], 12, 8) == 12 + 8);
        ex.foe_shots = 0;  // a KO: the foe never fires
        assert(vs::PlanRound(ex).count == 1);
        battle::TagExchange tx;
        tx.pet.shots = 1;
        tx.ally.shots = 2;
        tx.ally.zone = battle::Zone::kDouble;
        tx.foe1.shots = 1;
        tx.foe2.shots = 1;
        tx.foe2.zone = battle::Zone::kCritical;
        p = vs::PlanTag(tx);
        assert(p.count == 4);
        assert(p.v[0].from == vs::kPet && p.v[0].to == vs::kFoe1);
        assert(p.v[1].from == vs::kAlly && p.v[1].to == vs::kFoe2 && p.v[1].shots == 2);
        assert(p.v[2].from == vs::kFoe1 && p.v[2].to == vs::kPet);
        assert(p.v[3].from == vs::kFoe2 && p.v[3].to == vs::kAlly && p.v[3].crit);
        tx.foe2.shots = 0;
        assert(vs::PlanTag(tx).count == 3);
        assert(vs::PlanTrain(battle::Zone::kSingle).v[0].hits == 0);
        assert(vs::PlanTrain(battle::Zone::kDouble).v[0].hits == 1);
        assert(vs::PlanTrain(battle::Zone::kCritical).v[0].crit);
        std::printf("vs plan ok\n");
    }

    static void FlowTests() {
        // 1v1: intro -> meter -> tap -> playback -> next round / result -> idle.
        vs::Flow f;
        f.Begin(vs::Mode::kSpar, false, false);
        assert(f.phase == Phase::kIntro && f.active() && f.fighting());
        assert(f.Tap() && f.phase == Phase::kIntro);  // swallowed: nothing to lock yet
        Run(f, vs::kIntroMs);
        assert(f.phase == Phase::kMeter && !f.volley_ready);
        Run(f, 200);
        assert(f.Tap() && f.volley_ready && f.meters[0] == f.meter.value);
        f.TakeVolley();
        assert(f.phase == Phase::kPlayback && !f.volley_ready);
        f.RoundPlayed(false);
        assert(f.phase == Phase::kMeter && !f.meter.locked);
        // Timeout: no tap -> the round still resolves with the default meter.
        Run(f, vs::kMeterTimeoutMs);
        assert(f.volley_ready && f.meters[0] == vs::kTimeoutMeter && f.meter.timed_out);
        f.TakeVolley();
        f.RoundPlayed(true);
        assert(f.phase == Phase::kResult);
        f.EndBattle(true, false, false);
        Run(f, vs::kResultMs);
        assert(f.phase == Phase::kIdle && !f.active() && f.mode == vs::Mode::kNone);

        // A tap skips the result.
        f.Begin(vs::Mode::kWild, false, false);
        Run(f, vs::kIntroMs);
        f.Tap();
        f.TakeVolley();
        f.RoundPlayed(true);
        f.EndBattle(false, false, false);
        Run(f, 400);
        assert(f.Tap() && f.phase == Phase::kResult);
        f.Update(40);
        assert(f.phase == Phase::kIdle);

        // 2v2: meter 1 (pet) then meter 2 (ally) each round.
        f.Begin(vs::Mode::kCup, true, false);
        Run(f, vs::kIntroMs);
        assert(f.phase == Phase::kMeter && f.meter_index == 0);
        Run(f, 120);
        const int m1 = f.meter.value;
        assert(f.Tap() && !f.volley_ready && f.meter_index == 1 && f.meters[0] == m1 && !f.meter.locked);
        Run(f, vs::kMeterTimeoutMs);  // meter 2 times out
        assert(f.volley_ready && f.meters[0] == m1 && f.meters[1] == vs::kTimeoutMeter);
        f.TakeVolley();
        f.RoundPlayed(false);
        assert(f.phase == Phase::kMeter && f.meter_index == 0);
        f.Tap();
        assert(!f.volley_ready && f.meter_index == 1);
        f.Tap();
        assert(f.volley_ready);
        // The round won the cup: result -> trophy banner -> idle.
        f.TakeVolley();
        f.RoundPlayed(true);
        f.EndBattle(true, false, true);
        Run(f, vs::kResultMs);
        assert(f.phase == Phase::kBanner);
        Run(f, vs::kBannerMs);
        assert(f.phase == Phase::kIdle);

        // Adventure: a won wave goes to the FIGHT / EXIT prompt, which waits.
        f.Begin(vs::Mode::kAdventure, false, false);
        Run(f, vs::kIntroMs);
        f.Tap();
        f.TakeVolley();
        f.RoundPlayed(true);
        f.EndBattle(true, true, false);
        Run(f, vs::kResultMs);
        assert(f.phase == Phase::kPrompt && f.mode == vs::Mode::kAdventure && !f.fighting());
        Run(f, 60000);
        assert(f.phase == Phase::kPrompt);  // never times out
        assert(!f.Tap());                   // the page decides (FIGHT)
        f.Fight(false);
        assert(f.phase == Phase::kIntro && !f.won && !f.next_ready);
        f.Stop();
        assert(!f.active());
        // Resuming a run starts on its prompt.
        f.Begin(vs::Mode::kCup, true, true);
        assert(f.phase == Phase::kPrompt && f.tag);

        // TRAIN: straight to the meter, 3 tries, then the result.
        f.Begin(vs::Mode::kTrain, false, false);
        assert(f.phase == Phase::kMeter);
        for (int i = 0; i < vs::kTrainRounds; i++) {
            assert(f.phase == Phase::kMeter);
            f.Tap();
            f.TakeVolley();
            f.RoundPlayed(false);
        }
        assert(f.phase == Phase::kResult && f.train_round == vs::kTrainRounds);
        std::printf("vs flow ok\n");
    }

    static void GateTests() {
        using vs::Entry;
        const char* m = vs::GateMessage(Entry::kAdventure, Stage::kBaby, kMaxStat, false, kMaxDp);
        assert(m && std::strstr(m, "ADVENTURE") && std::strstr(m, "Stage II"));
        m = vs::GateMessage(Entry::kColosseum, Stage::kEgg, kMaxStat, false, kMaxDp);
        assert(m && std::strstr(m, "COLOSSEUM") && std::strstr(m, "Stage II"));
        assert(vs::GateMessage(Entry::kAdventure, Stage::kBaby2, kMaxStat, false, kMaxDp) == nullptr);
        m = vs::GateMessage(Entry::kAdventure, Stage::kBaby2, kMaxStat, false, 0);
        assert(m && std::strstr(m, "DP") && std::strstr(m, "rest"));
        assert(vs::GateMessage(Entry::kTrain, Stage::kBaby2, 0, false, 0) == nullptr);  // TRAIN: no DP, any hunger
        assert(std::strstr(vs::GateMessage(Entry::kSpar, Stage::kAdult, kMaxStat, true, kMaxDp), "MEDICINE"));
        assert(std::strstr(vs::GateMessage(Entry::kSpar, Stage::kAdult, 0, false, kMaxDp), "hungry"));
        // Area badges: Area 1 open, the rest locked until the one before is cleared.
        assert(vs::AreaBadgeOf(0, 1) == vs::AreaBadge::kOpen && vs::AreaBadgeOf(0, 2) == vs::AreaBadge::kLocked);
        assert(vs::AreaBadgeOf(0x01, 1) == vs::AreaBadge::kCleared && vs::AreaBadgeOf(0x01, 2) == vs::AreaBadge::kOpen);
        assert(vs::AreaBadgeOf(0x3F, 7) == vs::AreaBadge::kOpen && vs::AreaBadgeOf(0x7F, 7) == vs::AreaBadge::kCleared);
        assert(vs::AreaBadgeOf(0x7F, 8) == vs::AreaBadge::kLocked);
        assert(!std::strcmp(vs::AreaBadgeName(vs::AreaBadge::kLocked), "LOCK"));
        std::printf("vs gates ok\n");
    }

    // The engine behind the screens: Stage I / DP refusals, wave advance,
    // area unlocks, the 2v2 cup and its trophy.
    static void EngineTests() {
        Result chk;
        Engine baby = PetAt(0, 1);  // Stage I
        assert(baby.stage() == Stage::kBaby);
        assert(!baby.CanBattle(chk) && std::strstr(chk.msg, "Stage II"));
        Result r = baby.StartAdventure(1);
        assert(!r.ok && std::strstr(r.msg, "ADVENTURE unlocks at Stage II"));
        r = baby.StartCup(0);
        assert(!r.ok && std::strstr(r.msg, "COLOSSEUM unlocks at Stage II"));

        Engine e = PetAt(0, 13);  // Stage II
        assert(e.stage() == Stage::kBaby2);
        PetState s = e.state();
        s.dp = 0;
        assert(e.Load(&s, sizeof(s)));
        r = e.StartAdventure(1);
        assert(!r.ok && std::strstr(r.msg, "DP"));
        Refresh(e);
        r = e.StartAdventure(2);
        assert(!r.ok && std::strstr(r.msg, "Clear Area 1"));
        assert(e.StartCup(0).ok && e.QuitCup().ok);  // Rookie Cup: Stage II+

        // Wave advance: each won wave names the next foe; the boss clears the area.
        bool cleared = false;
        for (int tries = 0; tries < 50 && !cleared; tries++) {
            Refresh(e);
            r = e.StartAdventure(1);
            assert(r.ok && r.foe == e.adventure_foe() && e.state().adv_wave == 0);
            while (e.state().adv_area != 0) {
                const int wave = e.state().adv_wave;
                Refresh(e);
                Result w = e.RecordBattle(e.adventure_foe(), true, BattleKind::kAdventure);
                assert(w.ok);
                if (e.state().adv_area != 0) {
                    assert(e.state().adv_wave == wave + 1 && w.foe == e.adventure_foe());
                } else if (e.state().sick == 0) {
                    assert(w.celebrate);  // the boss wave: banner
                }
            }
            cleared = (e.state().areas_cleared & 1) != 0;
        }
        assert(cleared && vs::AreaBadgeOf(e.state().areas_cleared, 2) == vs::AreaBadge::kOpen);
        assert(e.AdventureFoeOf(1, e.adventure_waves(1)).is_boss);
        // A lost wave ends the run (the prompt never comes).
        Refresh(e);
        assert(e.StartAdventure(2).ok);
        r = e.RecordBattle(e.adventure_foe(), false, BattleKind::kAdventure);
        assert(r.ok && e.state().adv_area == 0 && (e.state().areas_cleared & 2) == 0);

        // 2v2 tag cup (IV+): two foes per round, one battle per match, a trophy at the end.
        Engine a = PetAt(0, 5);
        const int tag = kCups;  // first tag cup
        assert(a.cup_mode(tag) == 2);
        bool won = false;
        for (int tries = 0; tries < 50 && !won; tries++) {
            Refresh(a);
            r = a.StartCup(tag);
            assert(r.ok && a.cup_foe() >= 0 && a.cup_foe2() >= 0 && a.tag_ally() >= 0);
            while (a.state().cup_active != 0) {
                const uint32_t before = a.state().battles_total;
                Refresh(a);
                assert(a.cup_meter(1) >= 1 && a.cup_meter(2) >= 1);
                Result w = a.RecordBattle(a.cup_foe(), true, BattleKind::kCup);
                assert(w.ok && a.state().battles_total == before + 1);
            }
            won = a.has_trophy(a.cup_trophy(tag));
        }
        assert(won);
        // Mega Masters awards trophy id 4 (Super Ultimate gate).
        assert(a.cup_trophy(kCupMegaMasters) == kTrophyMegaMasters);

        // PR #35 behaviours kept: a wild foe met while training (the SPAR slot
        // fights it as BattleKind::kWild) costs DP, 4 g and the injury roll;
        // TRAIN itself costs no DP, never injures and never counts as a battle.
        Engine w = PetAt(0, 5);
        int injured = 0;
        for (int i = 0; i < 600; i++) {
            Refresh(w);
            PetState ws = w.state();
            ws.weight = static_cast<uint8_t>(MinWeight(Stage::kAdult) + 10);
            ws.pending_foe = static_cast<int16_t>(w.WildFoe());
            assert(w.Load(&ws, sizeof(ws)));
            const int foe = w.state().pending_foe;
            const uint32_t battles = w.state().battles_total;
            Result wr = w.RecordBattle(foe, i % 2 == 0, BattleKind::kWild);
            assert(wr.ok && w.state().dp == kMaxDp - 1 && w.state().weight == MinWeight(Stage::kAdult) + 6);
            assert(w.state().battles_total == battles + 1 && w.state().pending_foe == -1);
            injured += w.state().sick ? 1 : 0;
        }
        assert(injured > 60 && injured < 120);  // ~15 %
        for (int i = 0; i < 200; i++) {
            Refresh(w);
            PetState ts = w.state();
            ts.dp = 3;
            ts.weight = 60;
            assert(w.Load(&ts, sizeof(ts)));
            const uint32_t battles = w.state().battles_total, wins = w.state().wins_total;
            assert(w.Train(i % 4).ok);
            assert(w.state().dp == 3 && w.state().sick == 0 && w.state().weight == 60 - kTrainWeightLoss);
            assert(w.state().battles_total == battles && w.state().wins_total == wins);
        }
        std::printf("vs engine ok\n");
    }

    int main() {
        MeterTests();
        PlanTests();
        FlowTests();
        GateTests();
        EngineTests();
        return 0;
    }
    """
)


class TamaVsFlowTest(unittest.TestCase):
    """PR #36: shot meter, VS run state machine, gates, adventure / colosseum engine."""

    def test_vs_flow(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "v.cc"
            src.write_text(VS_FLOW_TEST)
            exe = Path(tmp) / "v"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "tama_vs_flow.cc"), str(BOARD / "tama_battle.cc"), str(BOARD / "tama_engine.cc"), str(BOARD / "tama_season.cc"), str(BOARD / "tama_shop.cc"),
                            str(BOARD / "tama_art.cc"), str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_tables.cc"),
                            "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            for line in ("vs meter ok", "vs plan ok", "vs flow ok", "vs gates ok", "vs engine ok"):
                self.assertIn(line, out.stdout)

    def test_page_wiring(self):
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        # Four VS entries, no duplicate rows (the wild foe takes the SPAR slot).
        for label in ('"TRAIN\\t', '"SPAR\\t', '"ADVENTURE\\t', '"COLOSSEUM\\t'):
            self.assertIn(label, page)
        self.assertNotIn("kActFight", page)
        self.assertNotIn("STADIUM", page)
        # The meter / playback run from the page timer: no blocking waits.
        for banned in ("vTaskDelay", "usleep", "lv_delay_ms", "while (!"):
            self.assertNotIn(banned, page)
        self.assertIn("flow_.Update(", page)
        self.assertIn("vs::PlanTag(", page)
        self.assertIn("DrawPool(", page)
        header = (BOARD / "tama_page.h").read_text(encoding="utf-8")
        self.assertIn("tama::vs::Flow flow_;", header)
        # SPAR / wild / cup / adventure fights all lock the live meter (no
        # neutral-meter shortcut on the page); TRAIN goes straight to the meter.
        self.assertIn("battle_.Round(flow_.meters[0])", page)
        self.assertIn("tag_.Round(flow_.meters[0], flow_.meters[1])", page)

    def test_messages_stay_off_the_meter(self):
        page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        overlays = page.split("void TamaPage::UpdateOverlays() {", 1)[1].split("\n}\n", 1)[0]
        # While a meter sweeps (meter 1 or 2) the log is cleared; during a fight
        # it sits below the meter's box; the credits / alert labels hide.
        self.assertIn("flow_.phase == vs::Phase::kMeter && !flow_.volley_ready", overlays)
        self.assertIn("lv_obj_add_flag(log_label_, LV_OBJ_FLAG_HIDDEN)", overlays)
        self.assertIn("fight ? kFightLogY : kIdleLogY", overlays)
        self.assertIn("lv_obj_add_flag(credits_label_, LV_OBJ_FLAG_HIDDEN)", overlays)
        self.assertIn("lv_obj_add_flag(alert_label_, LV_OBJ_FLAG_HIDDEN)", overlays)
        self.assertIn("static_assert(kFightLogY > kGaugeY + kGaugeH + 5", page)
        self.assertIn("UpdateOverlays();\n    if (fight_shown()) {\n        RenderBattle();", page)
        # Labels never take the tap meant for the habitat.
        self.assertIn("lv_obj_remove_flag(log_label_, LV_OBJ_FLAG_CLICKABLE)", page)
        self.assertIn("lv_obj_remove_flag(credits_label_, LV_OBJ_FLAG_CLICKABLE)", page)
        self.assertNotIn('ShowLog("METER 2', page)

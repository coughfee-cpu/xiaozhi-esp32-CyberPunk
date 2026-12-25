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
    static void Win(Engine& e, int foe, BattleKind kind) {
        for (int i = 0; i < 200; i++) {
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
        for (int r = 0; r < kCupTable[kCupMegaMasters].rounds; r++) Win(e, e.cup_foe(), BattleKind::kCup);
        assert(e.state().cup_active == 0 && e.state().trophies[kCupMegaMasters] == 1 && e.owns_bg(9) && e.owns_wear(8));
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
        assert(!t.CanBattle(chk) && !t.StartCup(0).ok);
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
        while (!t.RecordBattle(t.cup_foe(), false, BattleKind::kCup).ok) t.TickMinute();
        assert(t.state().cup_active == 0 && t.state().trophies[0] == 0);
        assert(!t.StartCup(1).ok);  // Champion Cup needs Stage IV
        assert(t.StartCup(0).ok);
        for (int r = 0; r < 3; r++) Win(t, t.cup_foe(), BattleKind::kCup);
        assert(t.state().trophies[0] == 1 && t.owns_wear(21));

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
        assert(e.state().credits == cr + (kActiveSteps + 500) / kStepsPerCredit);
        assert(e.met(kNpcSolarKitsune));
        while (e.stage() != Stage::kAdult) e.TickMinute();
        assert(e.state().total_cm > kGoodCareMaxCm && e.alert());

        // Explore until 5 hearts, then mate -> GEN 2 egg choice with an accent.
        int npc = -1;
        for (int i = 0; i < 1000 && npc < 0; i++) {
            e.Feed(0);
            e.Explore(0);
            for (int k = 0; k < kExploreCooldownMinutes; k++) e.TickMinute();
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
            while (t.state().stage_min + 1 < kTeenMinutes) t.TickMinute(mod(12, 0));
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
        assert(s.BuyWear(0).ok && s.state().wear_equipped == 0 && !s.BuyBackground(9).ok);
        Engine l;
        assert(l.Load(&s.state(), sizeof(PetState)) && l.state().wear_owned == 1u);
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
        assert(m.state().food_inv[9] == 0 && m.state().wear_owned == 0x15 && m.state().wear_equipped == 2);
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

        // Every sprite, wearable and room renders with opaque pixels.
        for (int egg = 0; egg < kEggTypes; egg++)
            for (int local = 0; local < kLocalSpecies; local++)
                for (int f = 0; f < 2; f++) {
                    art::DrawPet(sprite, egg, local, f, f == 1, false, 0);
                    int solid = 0;
                    for (uint16_t p : sprite) solid += p != art::kKey;
                    assert(solid > 60);
                    art::DrawWear(sprite, (egg * 13 + local + f) % kWearables, art::PetAnchor(egg, local));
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
                            str(BOARD / "tama_engine.cc"), str(BOARD / "tama_battle.cc"), str(BOARD / "tama_art.cc"),
                            str(BOARD / "tama_evo_rules.cc"), "-o", str(exe)],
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
            expect = {"pet": (140, 64, 32), "wear": (30, 32, 32), "bg": (10, 400, 116), "food": (20, 20, 20)}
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
            self.assertTrue((root / "wear" / "wear_30.bin").exists())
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
        int k, c;
        assert(MatchWear("neon visor", k, c) && k == 0 && c == 0);
        assert(MatchWear("Gold Crown", k, c) && k == 6 && c == 2);
        assert(MatchWear("chrome cyber ears", k, c) && k == 1 && c == 1);
        assert(MatchWear("headphones", k, c) && k == 7 && c == -1);
        assert(MatchWear("the holo badge", k, c) && k == 5 && c == -1);
        assert(MatchWear("7", k, c) && k == 2 && c == 0);
        assert(!MatchWear("sword", k, c));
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
    #include "tama_battle.h"
    using namespace tama;
    using namespace tama::battle;

    int main() {
        // Gauge zones.
        assert(ZoneOf(0) == Zone::kWait && ZoneOf(44) == Zone::kWait && ZoneOf(45) == Zone::kStrike);
        assert(ZoneOf(84) == Zone::kStrike && ZoneOf(85) == Zone::kCritical && ZoneOf(99) == Zone::kCritical);

        // Fighters: later stages are stronger; effort and training add power.
        Fighter rookie = MakeFighter(0, 2, 0, 0);  // Stage III
        Fighter trained = MakeFighter(0, 2, kMaxEffort, 40);
        Fighter ultimate = MakeFighter(0, 17, 2, 16);  // Stage VI
        assert(trained.power > rookie.power && ultimate.power > trained.power && rookie.hp == kMaxHp);

        // Hit chance: CRITICAL > STRIKE > WAIT, clamped, attribute +-10.
        Fighter a = MakeFighter(1, 5, 2, 10), b = a;
        assert(HitChance(a, b, Zone::kCritical) > HitChance(a, b, Zone::kStrike));
        assert(HitChance(a, b, Zone::kStrike) > HitChance(a, b, Zone::kWait));
        assert(HitChance(ultimate, rookie, Zone::kCritical) <= 95 && HitChance(rookie, ultimate, Zone::kWait) >= 5);
        Fighter vac = a, vir = a, dat = a;
        vac.attr = Attr::kVaccine;
        vir.attr = Attr::kVirus;
        dat.attr = Attr::kData;
        assert(HitChance(vac, vir, Zone::kStrike) == HitChance(a, b, Zone::kStrike) + 10);
        assert(HitChance(vir, vac, Zone::kStrike) == HitChance(a, b, Zone::kStrike) - 10);
        assert(Damage(vac, vir) == 3 && Damage(vir, vac) == 1 && Damage(vac, vac) == 2);
        assert(Damage(vir, dat) == 3 && Damage(dat, vac) == 3);

        // Deterministic: the same seed and gauge stops replay exactly.
        Battle x, y;
        x.Start(a, b, 1234);
        y.Start(a, b, 1234);
        const int stops[] = {10, 50, 90, 70, 30, 95, 60, 88};
        for (int g : stops) {
            if (x.over) break;
            Exchange ex = x.Strike(g), ey = y.Strike(g);
            assert(ex.my_hits == ey.my_hits && ex.foe_hits == ey.foe_hits && ex.my_shots == ey.my_shots);
            assert(ex.zone == ZoneOf(g) && ex.my_shots == (g >= kCriticalFrom ? 2 : 1));
        }
        while (!x.over) {
            x.Strike(50);
            y.Strike(50);
        }
        assert(x.won == y.won && x.round == y.round && x.round <= kMaxRounds);
        Exchange after = x.Strike(90);  // no-op once over
        assert(after.over && after.my_shots == 0 && x.round <= kMaxRounds);
        int rounds = 0;
        assert(AutoResolve(a, b, 99, &rounds) == AutoResolve(a, b, 99) && rounds >= 1 && rounds <= kMaxRounds);

        // A Stage VI pet beats a Stage III foe almost always; with average
        // timing an even fight leans to the player, perfect timing nearly always wins.
        int big = 0, even = 0, crit = 0;
        for (uint32_t seed = 1; seed <= 400; seed++) {
            big += AutoResolve(ultimate, MakeFoe(2, 0), seed);
            even += AutoResolve(a, b, seed);
            Battle c;
            c.Start(a, b, seed);
            while (!c.over) c.Strike(99);  // always CRITICAL
            crit += c.won;
        }
        assert(big > 340);
        assert(even > 160 && even < 340);
        assert(crit > even);  // good timing wins more
        std::puts("tama battle ok");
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
                            str(BOARD / "tama_battle.cc"), "-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama battle ok", out.stdout)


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
            "3,13,2,-1,-1,-1,-1,-1,-1,-1,-1,-1,7\n"     // line 13: 13 fields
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
                            str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_engine.cc"),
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
                            str(BOARD / "tama_evo_rules.cc"), str(BOARD / "tama_engine.cc"),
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

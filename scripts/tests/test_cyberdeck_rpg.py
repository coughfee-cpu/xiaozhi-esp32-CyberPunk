"""Phase 4A host tests: the [ RPG ] lane engine (lane bounds, Metro gates,
the 1.2 s telegraph, DASH dodge / counter, loot weights + the 50-elite Relic
pity, SALVAGE ALL, Data-Snacks, the pet-care buff, steps), the rpg.sav blob
(NVS + microSD frame), tama.sav staying v8 at the same size, the SD index
parser, the lane renderer, the local sprite converter on synthetic sheets of
all seven layouts, the firmware wiring, and no franchise names anywhere."""

import contextlib
import importlib.util
import io
import json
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
sys.path.insert(0, str(ROOT / "scripts"))

PURE = ["rpg_engine.cc", "rpg_save.cc", "rpg_art.cc", "rpg_render.cc", "save_format.cc", "tama_engine.cc",
        "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc", "tama_evo_rules.cc", "tama_tables.cc",
        "tama_vs_flow.cc"]

RPG_TEST = textwrap.dedent(
    r"""
    #include <algorithm>
    #include <cassert>
    #include <cctype>
    #include <cstddef>
    #include <cstdio>
    #include <cstring>
    #include <string>
    #include <vector>
    #include "rpg_art.h"
    #include "rpg_engine.h"
    #include "sprite_facing.h"
    #include "tama_data.h"
    #include "rpg_index.h"
    #include "rpg_render.h"
    #include "rpg_save.h"
    #include "save_format.h"
    #include "tama_earn.h"
    #include "tama_engine.h"

    using namespace rpg;

    static void Drain(Engine& e, std::vector<Event>* out = nullptr) {
        Event ev;
        while (e.TakeEvent(ev)) if (out) out->push_back(ev);
    }

    static Engine At(int level, Zone zone, uint8_t bosses = 0, uint32_t seed = 7) {
        Engine e;
        e.Seed(seed);
        SaveData s = NewSave();
        s.level = static_cast<uint8_t>(level);
        s.bosses = bosses;
        s.zone = static_cast<uint8_t>(zone);
        e.Load(s);
        Drain(e);
        return e;
    }

    // Walk right until an enemy starts its telegraph; returns its slot.
    static int ToTelegraph(Engine& e) {
        for (int t = 0; t < 120000; t += 20) {
            if (e.telegraph_slot() >= 0) return e.telegraph_slot();
            if (!e.walking()) e.Walk(1);
            e.Update(20);
            Drain(e);
        }
        return -1;
    }

    static void LaneBounds() {
        Engine e = At(1, Zone::kNeonAlley);
        for (int i = 0; i < 40; i++) { e.Walk(-1); e.Update(1000); }
        assert(e.player_x() >= kLaneMargin);
        for (int i = 0; i < 80; i++) { e.Walk(1); e.Update(1000); }
        assert(e.player_x() <= e.lane_length() - kLaneMargin);
        assert(e.lane_length() == kZoneTable[0].length);
        // The camera never shows past either end of the lane.
        assert(render::CameraX(e) >= 0 && render::CameraX(e) <= e.lane_length() - art::kLaneW);
        assert(art::kLaneW == kLaneViewW && art::kLaneH == 150);
    }

    static void ZoneGates() {
        Engine e = At(1, Zone::kNeonAlley);
        assert(e.ZoneOpen(Zone::kNeonAlley) && e.ZoneOpen(Zone::kAkibaGrid));
        assert(!e.ZoneOpen(Zone::kUndercitySewer) && !e.ZoneOpen(Zone::kChromeDocks) && !e.ZoneOpen(Zone::kSkySpire));
        char why[48];
        e.LockReason(Zone::kUndercitySewer, why, sizeof(why));
        assert(strstr(why, "Lv 8") != nullptr && strstr(why, "Scrapyard Goliath") != nullptr);
        assert(!e.Travel(Zone::kUndercitySewer) && e.zone() == Zone::kNeonAlley);
        Engine lv8 = At(8, Zone::kNeonAlley);
        assert(!lv8.ZoneOpen(Zone::kUndercitySewer));  // level alone is not enough
        Engine boss = At(8, Zone::kNeonAlley, 1u << static_cast<int>(Zone::kAkibaGrid));
        assert(boss.ZoneOpen(Zone::kUndercitySewer));
        assert(boss.Travel(Zone::kUndercitySewer) && boss.zone() == Zone::kUndercitySewer && boss.save_wanted());
        Engine docks = At(15, Zone::kNeonAlley, 1u << 1);
        assert(docks.ZoneOpen(Zone::kChromeDocks) && !docks.ZoneOpen(Zone::kSkySpire));
        Engine spire = At(25, Zone::kNeonAlley, (1u << 1) | (1u << 3));
        assert(spire.ZoneOpen(Zone::kSkySpire));
        // Zones map onto the five TAMA EXPLORE places, one each.
        bool used[8] = {};
        for (int z = 0; z < kZones; z++) {
            assert(kZoneTable[z].destination >= 0 && kZoneTable[z].destination < 8 && !used[kZoneTable[z].destination]);
            used[kZoneTable[z].destination] = true;
        }
    }

    static void Telegraph() {
        // Without a dash the strike lands exactly kTelegraphMs after the warning.
        Engine e = At(3, Zone::kAkibaGrid);
        const int slot = ToTelegraph(e);
        assert(slot >= 0);
        int ms = 0;
        bool hurt = false;
        while (ms < 3000 && !hurt) {
            e.Update(20);
            ms += 20;
            std::vector<Event> evs;
            Drain(e, &evs);
            for (const Event& ev : evs) if (ev.type == EventType::kHurt) hurt = true;
        }
        assert(hurt);
        assert(ms >= kTelegraphMs - 40 && ms <= kTelegraphMs + 20);
        assert(kTelegraphMs == 1200);

        // DASH inside the window: counter-crit (250 % ATK), no damage taken.
        Engine c = At(3, Zone::kAkibaGrid);
        const int s2 = ToTelegraph(c);
        assert(s2 >= 0);
        c.Update(400);
        Drain(c);
        const int hp = c.hp();
        c.Press(Input::kDash);
        c.Update(20);
        std::vector<Event> evs;
        Drain(c, &evs);
        bool counter = false;
        for (const Event& ev : evs) {
            if (ev.type == EventType::kCounter) {
                counter = true;
                assert(ev.a == c.atk() * kCounterPct / 100);
            }
        }
        assert(counter);
        assert(c.thing(s2).state != static_cast<uint8_t>(FoeState::kTelegraph));
        for (int i = 0; i < 100; i++) { c.Update(20); Drain(c, &evs); }
        assert(c.hp() == hp || c.hp() >= hp - 0);  // the countered strike never lands
        for (const Event& ev : evs) assert(!(ev.type == EventType::kHurt && ev.b == s2));
        assert(c.dash_cooldown() == 0 || c.dash_cooldown() <= kDashCooldownMs);
    }

    static void Defeat() {
        // 1 HP among Lv 15+ Chrome Docks foes, no dash: the first strike knocks out. Back in Neon
        // Alley at full HP, nothing lost, never stuck.
        Engine e;
        e.Seed(11);
        SaveData s = NewSave();
        s.zone = static_cast<uint8_t>(Zone::kChromeDocks);
        s.hp = 1;
        s.scrap = 33;
        s.inv[0] = {static_cast<uint8_t>(LootCat::kWeapon), static_cast<uint8_t>(Rarity::kRelic), 2, 1};
        s.weapon = 0;
        e.Load(s);
        Drain(e);
        bool ko = false;
        for (int t = 0; t < 120000 && !ko; t += 40) {
            if (!e.walking() && !e.in_combat()) e.Walk(1);
            e.Update(40);
            std::vector<Event> evs;
            Drain(e, &evs);
            for (const Event& ev : evs) if (ev.type == EventType::kDefeat) ko = true;
        }
        assert(ko);
        assert(e.zone() == Zone::kNeonAlley && e.hp() == e.max_hp() && e.save().defeats == 1);
        assert(e.save().scrap >= 33 && e.save().weapon == 0 && e.save().inv[0].rarity == static_cast<uint8_t>(Rarity::kRelic));
        assert(e.save_wanted());
        // And the hub keeps working afterwards: walk + tap an NPC.
        e.TapLane(200);
        for (int i = 0; i < 100; i++) e.Update(40);
        assert(e.player_x() > 56);
    }

    static void LootWeights() {
        int counts[kRarities] = {};
        int buffed[kRarities] = {};
        for (int r = 0; r < 10000; r++) {
            counts[static_cast<int>(Engine::RarityFromRoll(r, false))]++;
            buffed[static_cast<int>(Engine::RarityFromRoll(r, true))]++;
        }
        assert(counts[0] == 6500 && counts[1] == 2200 && counts[2] == 900 && counts[3] == 320 && counts[4] == 80);
        int sum = 0;
        for (int r = 0; r < kRarities; r++) { sum += buffed[r]; assert(buffed[r] == kRarityWeightBuffed[r]); }
        assert(sum == 10000);
        // Good pet care: every rare tier at least +10 %.
        for (int r = 1; r < kRarities; r++) assert(buffed[r] * 100 >= counts[r] * 110);
    }

    static void Pity() {
        Engine e = At(10, Zone::kAkibaGrid);
        int since = 0, relics = 0;
        for (int i = 0; i < 600; i++) {
            const uint32_t before = e.save().relics;
            e.RollLoot(true, false);
            Drain(e);
            since++;
            if (e.save().relics != before) { relics++; since = 0; }
            assert(since < kRelicPity);  // the 50th elite kill without one always drops a Relic
            if (i % 20 == 0) e.SalvageAll();
        }
        assert(relics >= 600 / kRelicPity);
        assert(kRelicPity == 50);
    }

    static void SalvageSnackCare() {
        Engine e;
        SaveData s = NewSave();
        s.inv[0] = {static_cast<uint8_t>(LootCat::kWeapon), static_cast<uint8_t>(Rarity::kSalvage), 0, 1};
        s.inv[1] = {static_cast<uint8_t>(LootCat::kCyberware), static_cast<uint8_t>(Rarity::kMilSpec), 1, 3};
        s.inv[2] = {static_cast<uint8_t>(LootCat::kWeapon), static_cast<uint8_t>(Rarity::kPrototype), 2, 6};
        s.inv[3] = {static_cast<uint8_t>(LootCat::kWeapon), static_cast<uint8_t>(Rarity::kSalvage), 3, 1};
        s.inv[4] = {static_cast<uint8_t>(LootCat::kDataSnack), static_cast<uint8_t>(Rarity::kSalvage), 0, 1};
        s.weapon = 3;
        e.Load(s);
        assert(e.SalvageAll() == 2);
        assert(e.save().inv[0].cat == kEmpty && e.save().inv[1].cat == kEmpty);
        assert(e.save().inv[2].cat != kEmpty && e.save().inv[3].cat != kEmpty && e.save().inv[4].cat != kEmpty);
        assert(e.save().scrap == kSalvageScrap[0] + kSalvageScrap[1]);
        assert(e.TakePendingCoins() == kSalvageCoins[0] + kSalvageCoins[1]);
        assert(e.save_wanted());
        assert(e.SalvageAll() == 0);
        // Data-Snack: +15 Anya affection through the glue, slot freed.
        assert(e.UseSnack(4) && e.TakePendingAffection() == 15 && e.save().inv[4].cat == kEmpty);
        assert(e.TakePendingAffection() == 0 && e.save().snacks_given == 1);
        assert(kSnackAffection == 15);

        // Care buff: +10 % EXP per kill, +5 % crit (same foe, same seed).
        int exp[2] = {0, 0};
        for (int buff = 0; buff < 2; buff++) {
            Engine f = At(3, Zone::kAkibaGrid, 0, 99);
            f.SetCareBuff(buff == 1);
            if (buff) assert(f.crit_pct() == kJobTable[0].crit_pct + kCareCritBonus);
            for (int t = 0; t < 120000 && exp[buff] == 0; t += 20) {
                if (!f.walking()) f.Walk(1);
                if (f.telegraph_slot() >= 0) f.Press(Input::kDash);
                f.Press(Input::kAttack);
                f.Update(20);
                std::vector<Event> evs;
                Drain(f, &evs);
                for (const Event& ev : evs) if (ev.type == EventType::kKill && exp[buff] == 0) exp[buff] = ev.a;
            }
        }
        assert(exp[0] > 0 && exp[1] == exp[0] + exp[0] * kCareExpBonusPct / 100);
    }

    static void Steps() {
        Engine e;
        assert(e.FeedSteps(250, 20261225) == 20);
        assert(e.FeedSteps(250, 20261225) == 0);   // never paid twice
        assert(e.FeedSteps(360, 20261225) == 10);
        assert(e.FeedSteps(100, 20261225) == 0);   // counter went backwards: nothing
        assert(e.FeedSteps(150, 20261226) == 10);  // new day restarts
        assert(e.save().athletics_xp == 40 && e.save().last_rpg_steps == 150);
    }

    static void SaveBlob() {
        Engine e = At(12, Zone::kAkibaGrid, 1);
        for (int i = 0; i < 30; i++) e.RollLoot(true, false);
        e.SetJob(Job::kTechie);
        SaveData s = e.save();
        // NVS: the raw struct; the SD mirror: "RPSV" frame + CRC.
        SaveData back;
        assert(ParseSave(&s, sizeof(s), back) && memcmp(&s, &back, sizeof(s)) == 0);
        std::vector<uint8_t> framed = FrameSave(s);
        SaveData sd;
        assert(UnframeSave(framed.data(), framed.size(), sd) && memcmp(&s, &sd, sizeof(s)) == 0);
        framed[framed.size() / 2] ^= 0x40;
        assert(!UnframeSave(framed.data(), framed.size(), sd));
        assert(!ParseSave(&s, sizeof(s) - 1, back));
        // A TAMA frame is never taken for an RPG one (different magic).
        std::vector<uint8_t> tama = save_format::FrameBlob(&s, sizeof(s));
        assert(!UnframeSave(tama.data(), tama.size(), sd));
        Engine r;
        r.Load(sd.level ? s : s);
        assert(r.level() == 12 && r.job() == Job::kTechie && r.zone() == Zone::kAkibaGrid);
        assert(sizeof(SaveData) <= 512);
    }

    // tama.sav must stay v8 and byte-identical in size: earn::kRpg uses the
    // old reserved11 field (always 0 in every v8 save).
    struct V8Shape : tama::PetStateV7 {
        uint16_t earn_explore; uint8_t outing; uint8_t outing_dest; uint32_t outing_steps; uint16_t outing_min;
        uint16_t reserved11;
    };
    static void TamaStaysV8() {
        static_assert(sizeof(V8Shape) == sizeof(tama::PetState), "tama.sav v8 size unchanged");
        {
            V8Shape v{};
            tama::PetState p{};
            const auto off_v = reinterpret_cast<const char*>(&v.reserved11) - reinterpret_cast<const char*>(&v);
            const auto off_p = reinterpret_cast<const char*>(&p.earn_rpg) - reinterpret_cast<const char*>(&p);
            assert(off_v == off_p);  // the same two bytes
        }
        assert(tama::kSaveVersion == 8);
        assert(tama::earn::kRpg == tama::earn::kExplore + 1);
        tama::Engine t;
        t.ChooseEgg(0);
        tama::PetState st = t.state();
        assert(st.earn_rpg == 0);
        st.credits = 0;
        tama::Engine l;
        assert(l.Load(&st, sizeof(st)));
        const int paid = l.Earn(tama::earn::kRpg, 1000);
        assert(paid == tama::earn::kDailyCap[tama::earn::kRpg] && l.state().credits == static_cast<uint32_t>(paid));
        assert(l.state().earn_rpg == paid && l.Earn(tama::earn::kRpg, 5) == 0);
        // Round trip through the microSD frame keeps the counter.
        std::vector<uint8_t> framed = save_format::FrameBlob(&l.state(), sizeof(tama::PetState));
        const uint8_t* payload = nullptr;
        size_t len = 0;
        assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len) && len == sizeof(tama::PetState));
        tama::Engine m;
        assert(m.Load(payload, len) && m.state().earn_rpg == paid);
        // Care helper: read-only, false for an egg / neglect.
        tama::Engine egg;
        assert(!egg.good_care());
    }

    static void Index() {
        index::Entry e;
        assert(index::ParseLine("wpn_03=weapons/wpn_03.bin\n", e) && strcmp(e.id, "wpn_03") == 0 &&
               strcmp(e.path, "weapons/wpn_03.bin") == 0 && e.facing == index::Facing::kUnset);
        assert(index::ParseLine("npc_medic=npcs/npc_medic.bin left", e) && e.facing == index::Facing::kLeft);
        assert(index::ParseLine("  bird_00=npcs/bird_00.bin right\r\n", e) && e.facing == index::Facing::kRight);
        assert(!index::ParseLine("# comment", e) && !index::ParseLine("", e));
        assert(!index::ParseLine("x=../etc/passwd.bin", e) && !index::ParseLine("x=/abs.bin", e));
        assert(!index::ParseLine("x=weapons/a.png", e) && !index::ParseLine("bad id=a.bin", e));
        assert(index::Numbered("wpn_07", "wpn_", 24) == 7 && index::Numbered("wpn_24", "wpn_", 24) == -1);
        assert(index::Numbered("proj_1", "proj_", 16) == -1);
        // Phase 4B hero / enemy ids.
        assert(index::HeroAssetJob("hero_00") == index::kHeroAll && index::HeroAssetJob("hero_decker") == 1);
        assert(index::HeroAssetJob("hero_scav") == 4 && index::HeroAssetJob("hero_x") == -1 && index::HeroAssetJob("wpn_00") == -1);
        assert(index::EnemyAssetFoe("enemy_00") == 0 && index::EnemyAssetFoe("enemy_05") == 5);
        assert(index::EnemyAssetFoe("enemy_06") == -1 && index::EnemyAssetFoe("boss_01") == static_cast<int>(Foe::kDeadGridWarden));
        assert(index::EnemyAssetFoe("boss_00") == static_cast<int>(Foe::kScrapGoliath) && index::EnemyAssetFoe("boss_02") == -1);
        for (int n = 0; n < kNpcKinds; n++) {
            if (kNpcTable[n].asset[0] == 0) continue;  // the Safehouse door has no NPC art
            index::Entry a;
            char line[96];
            snprintf(line, sizeof(line), "%s=npcs/%s.bin", kNpcTable[n].asset, kNpcTable[n].asset);
            assert(index::ParseLine(line, a));
        }
    }

    static void Render() {
        std::vector<uint16_t> pool(render::kProceduralPixels), frame(art::kLaneW * art::kLaneH);
        render::LaneAssets a;
        render::FxList fx;
        fx.Clear();
        Engine e = At(5, Zone::kAkibaGrid);
        render::BuildProcedural(pool.data(), e.zone(), e.job(), a);
        assert(a.hero[0].ok() && a.foe[0][2].ok() && a.npc[kNpcKinds - 1][1].ok() && a.proj[3].ok());
        ToTelegraph(e);
        render::ComposeLane(frame.data(), e, a, fx, 3);
        int distinct = 0;
        std::vector<bool> seen(65536, false);
        for (uint16_t c : frame) if (!seen[c]) { seen[c] = true; distinct++; }
        assert(distinct > 20);
        // Every character fits its cell with a 1 px outline and the colour key around it.
        std::vector<uint16_t> cell(art::kCell * art::kCell);
        for (int j = 0; j < kJobs; j++) {
            art::DrawHero(cell.data(), static_cast<Job>(j), 0, true);
            assert(cell[0] == art::kKey);
        }
    }

    static int Opaque(const std::vector<uint16_t>& c) {
        int n = 0;
        for (uint16_t p : c) n += p != art::kKey;
        return n;
    }

    static void HeroArt() {
        const uint16_t ink = art::Rgb(art::kHeroOutline);
        std::vector<uint16_t> guard(1024 + 64, 0x1234), a(1024), b(1024);
        for (int j = 0; j < kJobs; j++) {
            for (int t = 0; t < 3; t++) {
                std::vector<uint16_t> walk[4];
                for (int p = 0; p < art::kHeroPoses; p++) {
                    for (int r = 0; r < kRarities; r++) {
                        // Bounded: the 64 guard pixels after the 32 x 32 cell stay untouched.
                        std::fill(guard.begin(), guard.end(), 0x1234);
                        art::DrawHeroPose(guard.data(), static_cast<Job>(j), t, static_cast<art::HeroPose>(p), r % 2 ? -1 : 2 * r, r);
                        for (int g = 1024; g < 1088; g++) assert(guard[g] == 0x1234);
                    }
                    std::vector<uint16_t> c(1024);
                    art::DrawHeroPose(c.data(), static_cast<Job>(j), t, static_cast<art::HeroPose>(p), -1, 0);
                    assert(Opaque(c) >= 150 && Opaque(c) <= 800);  // a figure, never a block
                    assert(c[0] == art::kKey && c[31] == art::kKey);  // corners stay clear
                    // Outlined: the edge pixels of the silhouette are the 1 px ink.
                    if (p != static_cast<int>(art::HeroPose::kAttack1)) {
                        int edge = 0, inked = 0;
                        for (int y = 0; y < 32; y++)
                            for (int x = 0; x < 32; x++) {
                                if (c[y * 32 + x] == art::kKey) continue;
                                const bool e = x == 0 || y == 0 || x == 31 || y == 31 || c[y * 32 + x - 1] == art::kKey ||
                                               c[y * 32 + x + 1] == art::kKey || c[(y - 1) * 32 + x] == art::kKey ||
                                               c[(y + 1) * 32 + x] == art::kKey;
                                if (!e) continue;
                                edge++;
                                inked += c[y * 32 + x] == ink;
                            }
                        assert(edge > 20 && inked * 100 >= edge * 75);
                    }
                    // >= 3 tones per material: a body of many colours.
                    std::vector<bool> seen(65536, false);
                    int colours = 0;
                    for (uint16_t px : c) if (px != art::kKey && !seen[px]) { seen[px] = true; colours++; }
                    assert(colours >= 8);
                    if (p >= static_cast<int>(art::HeroPose::kWalk0) && p <= static_cast<int>(art::HeroPose::kWalk3))
                        walk[p - static_cast<int>(art::HeroPose::kWalk0)] = c;
                }
                for (int x = 0; x < 4; x++)
                    for (int y = x + 1; y < 4; y++) assert(walk[x] != walk[y]);  // 4 distinct walk frames
            }
            // Tier 1 and Tier 3 look different (trim, cape, emissive core).
            art::DrawHeroPose(a.data(), static_cast<Job>(j), 0, art::HeroPose::kIdle0, -1, 0);
            art::DrawHeroPose(b.data(), static_cast<Job>(j), 2, art::HeroPose::kIdle0, -1, 0);
            int diff = 0;
            for (int i = 0; i < 1024; i++) diff += a[i] != b[i];
            assert(diff >= 30);
            // Five distinct silhouettes.
            for (int k = 0; k < j; k++) {
                std::vector<uint16_t> o(1024);
                art::DrawHeroPose(o.data(), static_cast<Job>(k), 0, art::HeroPose::kIdle0, -1, 0);
                int sil = 0;
                for (int i = 0; i < 1024; i++) sil += (o[i] == art::kKey) != (a[i] == art::kKey);
                assert(sil >= 20);
            }
        }
        // Pose choice: idle when still, walk cycles, dash wins over walking.
        Engine e = At(3, Zone::kNeonAlley);
        assert(render::PickHeroPose(e, 0) == art::HeroPose::kIdle0 && render::PickHeroPose(e, 12) == art::HeroPose::kIdle1);
        e.Walk(1);
        e.Update(20);
        const art::HeroPose w0 = render::PickHeroPose(e, 0), w1 = render::PickHeroPose(e, 3);
        assert(w0 == art::HeroPose::kWalk0 && w1 == art::HeroPose::kWalk1);
        e.Press(Input::kDash);
        e.Update(20);
        assert(e.dash_ms() > 0 && render::PickHeroPose(e, 0) == art::HeroPose::kDash0);
        // Mirroring: built-in hero art faces right, so facing left mirrors it.
        assert(tama::MirrorFor(true, false) && !tama::MirrorFor(false, false) && tama::MirrorFor(false, true));
        // Rendering every pose into the lane stays inside the frame (no crash, guard intact).
        std::vector<uint16_t> pool(render::kProceduralPixels), frame(art::kLaneW * art::kLaneH + 64, 0x1234);
        render::LaneAssets la;
        render::FxList fx;
        fx.Clear();
        render::BuildProcedural(pool.data(), e.zone(), e.job(), la);
        for (int t = 0; t < 3; t++) {
            render::RebuildHero(pool.data(), Job::kDecker, t, 4, t + 2, la);
            for (int p = 0; p < art::kHeroPoses; p++) assert(la.hero[p].ok());
            for (uint32_t tick = 0; tick < 40; tick++) render::ComposeLane(frame.data(), e, la, fx, tick);
        }
        for (int g = 0; g < 64; g++) assert(frame[art::kLaneW * art::kLaneH + g] == 0x1234);
    }

    static void Promotions() {
        Engine e = At(9, Zone::kNeonAlley);
        char why[32];
        assert(!e.CanPromote(why, sizeof(why)) && strstr(why, "Lv 10") != nullptr && !e.Promote());
        SaveData s = NewSave();
        s.level = 10;
        s.scrap = 77;
        s.inv[0] = {static_cast<uint8_t>(LootCat::kWeapon), static_cast<uint8_t>(Rarity::kPrototype), 3, 9};
        s.weapon = 0;
        Engine p;
        p.Load(s);
        Drain(p);
        const int hp0 = p.max_hp(), atk0 = p.atk();
        const Skill base = kJobTable[0].skill[0];
        assert(p.tier() == 0 && p.CanPromote() && p.Promote());
        assert(p.tier() == 1 && strcmp(p.job_title(), kJobTable[0].tiers[1]) == 0);
        assert(p.max_hp() == hp0 + kTierHp[1] && p.atk() == atk0 + kTierAtk[1]);
        assert(p.level() == 10 && p.save().scrap == 77 && p.save().weapon == 0 && p.save().inv[0].power == 9);
        assert(p.SkillOf(0).mult_pct == base.mult_pct * kTierSkillMultPct[1] / 100);
        assert(p.SkillOf(0).cooldown_ms < base.cooldown_ms);
        char name[32];
        p.SkillName(0, name, sizeof(name));
        assert(name[strlen(name) - 1] == '+');
        assert(p.save_wanted());
        std::vector<Event> evs;
        Drain(p, &evs);
        bool promo = false;
        for (const Event& ev : evs) promo |= ev.type == EventType::kPromote;
        assert(promo);
        assert(!p.Promote());  // Tier 3 needs Lv 25
        // Trophy prestige applies from Tier 2 on, capped.
        p.SetPrestige(99);
        assert(p.prestige_atk() == kPrestigeMax);
        Engine q = At(25, Zone::kNeonAlley);
        assert(q.prestige_atk() == 0 || q.tier() >= 1);
        assert(q.Promote() && q.Promote() && q.tier() == 2 && !q.Promote() && !q.CanPromote(why, sizeof(why)));
        // Switching job keeps each job's own tier.
        q.SetJob(Job::kScav);
        assert(q.tier() == 0 && q.tier_of(Job::kMerc) == 2);
    }

    static void LifeSkills() {
        assert(LifeLevel(0) == 1 && LifeLevel(24) == 1 && LifeLevel(25) == 2 && LifeLevel(LifeXpFor(50)) == 50);
        assert(LifeLevel(0xFFFFFFFFu) == kLifeMaxLevel);
        Engine e;
        assert(e.train_slot() == LifeSkill::kCrafting);
        assert(!e.SetTrainSlot(LifeSkill::kAthletics) && e.SetTrainSlot(LifeSkill::kCooking));
        assert(e.FeedSteps(1000, 20261225) == 100);
        assert(e.life_xp(LifeSkill::kAthletics) == 100);
        // +5 XP per 100 steps into the training slot (+25 % while Youth).
        assert(e.life_xp(LifeSkill::kCooking) == 50u + 50u * kAgeLifeXpPct[0] / 100u);
        assert(e.dash_cooldown_max() <= kDashCooldownMs);
        SaveData s = NewSave();
        s.athletics_xp = LifeXpFor(50);
        Engine f;
        f.Load(s);
        assert(f.dash_cooldown_max() == kDashCooldownMs - kDashTrimMaxMs);
        // Herb planters in combat zones feed Bio-Botany.
        Engine g = At(5, Zone::kAkibaGrid);
        int herb = -1;
        for (int i = 0; i < g.things(); i++)
            if (g.thing(i).thing == Thing::kNode && g.thing(i).sub == kNodeHerb) herb = i;
        assert(herb >= 0);
        g.TapLane(g.thing(herb).x);
        for (int t = 0; t < 60000 && g.save().herbs == 0; t += 20) {
            if (g.telegraph_slot() >= 0) g.Press(Input::kDash);
            g.Press(Input::kAttack);
            g.Update(20);
            Drain(g);
            if (!g.walking() && !g.in_combat() && g.save().herbs == 0) g.TapLane(g.thing(herb).x);
        }
        assert(g.save().herbs > 0 && g.life_xp(LifeSkill::kBioBotany) > 0);
    }

    static void Cooking() {
        static const char* kBad[] = {"pork", "ham", "bacon", "gelatin", "lard", "wine", "beer", "rum", "sake"};
        for (int r = 0; r < kRecipes; r++) {
            const Recipe& rc = kRecipeTable[r];
            if (rc.snack) {
                assert(rc.id < tama::kAllSnacks);
            } else {
                assert(rc.id >= 1 && rc.id < tama::kMeals);  // never the free ration
            }
            std::string n = rc.snack ? tama::SnackInfo(rc.id).name : tama::MealInfo(rc.id).name;
            for (char& ch : n) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
            for (const char* b : kBad) {
                const size_t at = n.find(b);
                assert(at == std::string::npos || (at > 0 && isalpha(static_cast<unsigned char>(n[at - 1]))));
            }
        }
        Engine away = At(3, Zone::kAkibaGrid);
        assert(!away.CanCook(0));
        SaveData s = NewSave();
        s.herbs = 50;
        s.scrap = 50;
        Engine e;
        e.Load(s);
        assert(e.CanCook(0) && !e.CanCook(kRecipes - 1));  // the last one needs Cooking levels
        assert(e.Cook(0) && e.save().herbs == 50 - kRecipeTable[0].herbs && e.save_wanted());
        FoodGift gift;
        assert(e.TakeFoodGift(gift) && gift.snack == kRecipeTable[0].snack && gift.id == kRecipeTable[0].id);
        assert(!e.TakeFoodGift(gift));
        // The dish lands in the pet's FEED stock, no coins.
        tama::Engine pet;
        pet.ChooseEgg(0);
        const uint32_t cr = pet.state().credits;
        const int before = gift.snack ? pet.snack_count(gift.id) : pet.meal_count(gift.id);
        assert(pet.GiveFood(gift.snack != 0, gift.id));
        assert((gift.snack ? pet.snack_count(gift.id) : pet.meal_count(gift.id)) == before + 1);
        assert(pet.state().credits == cr && !pet.GiveFood(false, 0));  // the free ration is never stocked
        assert(e.TakePendingCoins() == 0);
    }

    static void WeatherEvents() {
        int count[kWeathers] = {};
        for (int d = 1; d <= 365; d++) {
            const int32_t date = 20260000 + ((d - 1) / 28 + 1) * 100 + (d - 1) % 28 + 1;
            for (int m = 0; m < 1440; m += kWeatherBlockMin) {
                const Weather w = WeatherAt(date, m);
                assert(w == WeatherAt(date, m) && w == WeatherAt(date, m + kWeatherBlockMin - 1));  // deterministic blocks
                count[static_cast<int>(w)]++;
            }
        }
        for (int w = 0; w < kWeathers; w++) assert(count[w] > 100);
        assert(WeatherAt(0, 600) == Weather::kClear);  // no clock: clear
        Engine e = At(3, Zone::kNeonAlley);
        e.SetClock(20261225, 600, 0);
        assert(!e.clock_synced() && e.weather() == WeatherAt(20261225, 600));
        // Event timers only run inside Update (tab shown, screen awake) and never mid-fight.
        const int cd = e.next_event_ms();
        e.SetClock(20261225, 601, 0);
        assert(e.next_event_ms() == cd);
        // Festival crossover first on a festival day, once.
        for (int t = 0; t < kEventFirstMs + 40; t += 20) e.Update(20);
        assert(e.active_event() == WorldEvent::kFestival);
        std::vector<Event> evs;
        Drain(e, &evs);
        bool chime = false;
        for (const Event& ev : evs) chime |= ev.type == EventType::kWorld;
        assert(chime);
        // Merchant sale doubles scrap sales.
        Engine m = At(3, Zone::kNeonAlley);
        SaveData s = m.save();
        s.scrap = 40;
        m.Load(s);
        assert(m.SellScrap() && m.TakePendingCoins() == kScrapSaleCoins);
        m.ForceEvent(WorldEvent::kMerchantSale);
        assert(m.active_event() == WorldEvent::kMerchantSale && m.SellScrap() && m.TakePendingCoins() == 2 * kScrapSaleCoins);
        // Bounty: an elite Overload Rogue worth extra coins; courier: a tappable bird.
        Engine b = At(12, Zone::kAkibaGrid);
        b.ForceEvent(WorldEvent::kBounty);
        b.ForceEvent(WorldEvent::kCourier);
        bool bounty = false, courier = false;
        for (int i = 0; i < b.things(); i++) {
            const Actor& a = b.thing(i);
            if (a.thing == Thing::kEnemy && (a.flags & kFlagBounty) && a.sub == static_cast<uint8_t>(Foe::kOverloadRogue)) bounty = true;
            if (a.thing == Thing::kBird && a.sub == kBirdCourier) courier = true;
        }
        assert(bounty && courier);
        // Acid Smog: +EXP; Data Storm: foes hit harder (checked via the tables).
        assert(kSmogExpPct > 0 && kStormFoeAtkPct > 0 && kRainDropBonusPct > 0);
    }

    static void Aging() {
        Engine e;
        e.SetClock(20261225, 0, 0);  // not synced: no aging at all
        e.SetClock(20261226, 0, 1000);
        assert(e.age_days() == 0 && e.age_stage() == AgeStage::kYouth && !e.clock_synced());
        const uint32_t t0 = kMinValidEpoch + 1000;
        e.SetClock(20260101, 0, t0);
        assert(e.clock_synced() && e.save().age_epoch == t0 && e.age_days() == 0);
        e.SetClock(20260201, 0, t0 + 40u * 86400u);  // bounded catch-up: 7 days at most
        assert(e.age_days() == 7 && e.age_stage() == AgeStage::kPrime);
        e.SetClock(20260101, 0, t0);  // clock went back: no change, new reference
        assert(e.age_days() == 7 && e.save().age_epoch == t0);
        for (int w = 0; w < 20; w++) e.SetClock(20260101, 0, t0 + static_cast<uint32_t>(w + 1) * 7u * 86400u);
        assert(e.age_stage() == AgeStage::kLegend && e.hp() > 0);  // no permadeath, just perks
        assert(e.max_hp() >= Engine().max_hp() + kAgeHp[static_cast<int>(AgeStage::kLegend)]);
        Engine l;
        l.Load(e.save());
        assert(l.age_days() == e.age_days());
    }

    static void Chests() {
        Engine e;
        e.FeedSteps(999, 20261225);
        assert(e.chests_ready() == 0 && e.ClaimChests() == 0);
        e.FeedSteps(3100, 20261225);
        assert(e.chests_ready() == 3 && e.chests_ready_count() == 2);
        const uint16_t scrap = e.save().scrap;
        assert(e.ClaimChests() == 2 && e.save().chest_bits == 3 && e.save().scrap >= scrap + 8);
        assert(e.TakePendingCoins() == 0);  // chests never pay coins (TAMA keeps the step coins)
        assert(e.ClaimChests() == 0 && e.chests_ready() == 0 && e.save_wanted());
        e.FeedSteps(5200, 20261225);
        assert(e.chests_ready() == 4 && e.ClaimChests() == 1 && e.save().chest_bits == 7);
        e.FeedSteps(5300, 20261225);
        assert(e.chests_ready() == 0);  // once a day each
        e.FeedSteps(1200, 20261226);    // new day
        assert(e.chests_ready() == 1 && e.save().chest_bits == 0);
        // A reboot mid-day keeps the claimed bits.
        Engine r;
        SaveData s = e.save();
        s.chest_bits = 1;
        r.Load(s);
        r.FeedSteps(1300, 20261226);
        assert(r.chests_ready() == 0);
        // The 3k / 5k chests roll Mil-Spec+ / Prototype+ gear.
        for (uint32_t seed = 1; seed < 30; seed++) {
            Engine c;
            c.Seed(seed);
            c.FeedSteps(6000, 20261227);
            c.ClaimChests();
            int best = -1;
            for (const Item& it : c.save().inv)
                if (it.cat == static_cast<uint8_t>(LootCat::kWeapon) || it.cat == static_cast<uint8_t>(LootCat::kCyberware))
                    best = std::max(best, static_cast<int>(it.rarity));
            assert(best >= static_cast<int>(Rarity::kPrototype));
        }
    }

    static void Safehouse() {
        Engine e = At(5, Zone::kNeonAlley);
        e.SetOwnedFurniture(0b101);  // TAMA owns pieces 0 and 2
        assert(!e.PlaceSafehouse(0, 1) && e.PlaceSafehouse(0, 0) && e.save().safehouse[0] == 0);
        assert(e.PlaceSafehouse(1, 0) && e.save().safehouse[0] == kNoPiece && e.save().safehouse[1] == 0);  // moves
        assert(e.NextSafehousePiece(2) == 0 && e.PlaceSafehouse(2, 2) && e.safehouse_pieces() == 2);
        assert(e.NextSafehousePiece(2) == kNoPiece);  // cycles back to empty
        assert(e.safehouse_accent() == tama::kFurnTable[0].color);  // the back piece sets the theme
        assert(e.save_wanted());
        // Losing a piece in TAMA hides it (the slot stays, nothing breaks).
        e.SetOwnedFurniture(0b100);
        assert(e.safehouse_pieces() == 1 && e.safehouse_accent() == tama::kFurnTable[2].color);
        // Rest: Neon Alley only, HP full + ATK buff.
        const int atk = e.atk();
        assert(e.Rest() && e.rest_buff_ms() == kRestBuffMs && e.atk() == atk + e.rest_atk() && e.rest_atk() > 0);
        Engine far = At(5, Zone::kAkibaGrid);
        assert(!far.Rest());
        // A blueprint becomes a buildable plan (no TAMA purchase needed), never a duplicate catalogue.
        SaveData s = NewSave();
        s.scrap = 40;
        s.inv[0] = {static_cast<uint8_t>(LootCat::kBlueprint), 1, 0, 1};
        Engine b;
        b.Load(s);
        const int piece = kBlueprintFurn[0];
        assert(piece >= 0 && piece < tama::kFurniture && b.CraftCost(0) == 12 && b.Craft(0));
        assert((b.save().plans >> piece) & 1 && b.save().inv[0].cat == kEmpty);
        assert(b.PlaceSafehouse(1, piece) && b.safehouse_pieces() == 1);
        for (int k = 0; k < kBlueprintKinds; k++) assert(kBlueprintFurn[k] < tama::kFurniture);
        // Crafting: weapons +1 for scrap, capped.
        SaveData w = NewSave();
        w.scrap = 500;
        w.inv[0] = {static_cast<uint8_t>(LootCat::kWeapon), 0, 1, 1};
        Engine c;
        c.Load(w);
        int ups = 0;
        while (c.Craft(0)) ups++;
        assert(ups == kRarityPower[0] + 10 - 1 && c.save().inv[0].power == kRarityPower[0] + 10);
    }

    static void SaveV2() {
        // v1 (Phase 4A, 184 bytes) -> v2 with every field kept, through NVS (raw) and the SD frame.
        SaveData full = NewSave();
        full.level = 23;
        full.exp = 17;
        full.zone = static_cast<uint8_t>(Zone::kChromeDocks);
        full.job = static_cast<uint8_t>(Job::kMedtech);
        full.bosses = 3;
        full.unlocked = 0x1F;
        full.scrap = 321;
        full.pity = 12;
        full.athletics_xp = 4567;
        full.last_rpg_steps = 2345;
        full.steps_day = 20261225;
        full.kills = 999;
        full.inv[5] = {static_cast<uint8_t>(LootCat::kCyberware), 3, 2, 14};
        full.cyber = 5;
        SaveDataV1 v1;
        memcpy(&v1, static_cast<const SaveDataV1*>(&full), sizeof(v1));
        v1.version = 1;
        v1.size = sizeof(SaveDataV1);
        assert(sizeof(SaveDataV1) == 184 && sizeof(SaveData) == 256 && kSaveVersion == 2);
        SaveData nvs;
        assert(ParseSave(&v1, sizeof(v1), nvs));
        std::vector<uint8_t> framed = save_format::FrameBlob(&v1, sizeof(v1), save_format::kRpgBlobMagic);
        SaveData sd;
        assert(UnframeSave(framed.data(), framed.size(), sd));
        for (const SaveData* m : {&nvs, &sd}) {
            assert(memcmp(reinterpret_cast<const uint8_t*>(m) + 8, reinterpret_cast<const uint8_t*>(&full) + 8,
                          sizeof(SaveDataV1) - 8) == 0);  // every v1 field after the header
            assert(m->version == 2 && m->size == sizeof(SaveData) && m->train_slot == static_cast<uint8_t>(LifeSkill::kCrafting));
            for (int i = 0; i < kSafeSlots; i++) assert(m->safehouse[i] == kNoPiece);
            assert(m->herbs == 0 && m->chest_bits == 0 && m->age_s == 0);
            Engine e;
            e.Load(*m);
            assert(e.level() == 23 && e.job() == Job::kMedtech && e.zone() == Zone::kChromeDocks && e.save().cyber == 5);
        }
        // A v1 header with a v2 size (or the reverse) is refused.
        v1.version = 2;
        assert(!ParseSave(&v1, sizeof(v1), nvs));
        // v2 round trip keeps the new fields; bad values are clamped.
        SaveData v2 = NewSave();
        v2.herbs = 60000;
        v2.safehouse[0] = 3;
        v2.safehouse[1] = 3;
        v2.train_slot = 0;
        v2.chest_bits = 0xFF;
        SaveData back;
        assert(ParseSave(&v2, sizeof(v2), back));
        assert(back.herbs == kMaxHerbs && back.safehouse[0] == 3 && back.safehouse[1] == kNoPiece);
        assert(back.train_slot == static_cast<uint8_t>(LifeSkill::kCrafting) && back.chest_bits == 7);
    }

    int main() {
        HeroArt();
        Promotions();
        LifeSkills();
        Cooking();
        WeatherEvents();
        Aging();
        Chests();
        Safehouse();
        SaveV2();
        LaneBounds();
        ZoneGates();
        Telegraph();
        Defeat();
        LootWeights();
        Pity();
        SalvageSnackCare();
        Steps();
        SaveBlob();
        TamaStaysV8();
        Index();
        Render();
        puts("rpg ok");
        return 0;
    }
    """
)


def _compile_and_run(test, source, marker):
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    if not compiler or shutil.which(compiler[0]) is None:
        raise unittest.SkipTest("requires a host C++17 compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        src.write_text(source)
        exe = Path(tmp) / "t"
        subprocess.run(
            compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
            + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
            check=True,
        )
        out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
        test.assertIn(marker, out.stdout)


class RpgEngineTest(unittest.TestCase):
    def test_engine(self):
        _compile_and_run(self, RPG_TEST, "rpg ok")


# ------------------------------------------------------------- converter

def _sheet(w, h, bg):
    return [list(bg) + [255] for _ in range(w * h)]


def _rect(px, w, x0, y0, rw, rh, color):
    for y in range(y0, y0 + rh):
        for x in range(x0, x0 + rw):
            px[y * w + x] = list(color) + [255]


def _figure(px, w, x0, y0, color):
    """A 12 x 20 humanoid: head, body, legs (one connected piece)."""
    _rect(px, w, x0 + 3, y0, 6, 6, (240, 200, 160))
    _rect(px, w, x0 + 1, y0 + 6, 10, 8, color)
    _rect(px, w, x0 + 2, y0 + 14, 3, 6, (40, 40, 60))
    _rect(px, w, x0 + 7, y0 + 14, 3, 6, (40, 40, 60))


def _credit(px, w, x0, y0):
    """Text-like strokes + a solid logo inside a credit box."""
    for i in range(8):
        _rect(px, w, x0 + i * 4, y0, 1, 5, (250, 250, 250))
    _rect(px, w, x0, y0 + 6, 10, 8, (200, 30, 30))


def _read_bin(path):
    data = Path(path).read_bytes()
    assert data[:4] == b"TMA1"
    w, h = struct.unpack("<HH", data[4:8])
    assert len(data) == 8 + w * h * 2
    return w, h


class RpgConverterTest(unittest.TestCase):
    def setUp(self):
        import convert_rpg_sprites as conv  # noqa: E402
        self.conv = conv

    def _run(self, name, w, h, px, tmp, **kw):
        preset = self.conv.PRESETS[name]
        c = self.conv.Converter(tmp)
        n = self.conv.convert_auto(w, h, px, preset, c, kw.get("ids"))
        c.save_index()
        return c, n

    def _weapons_sheet(self, bg, header=True, credit=None, figure_box=None, borders=False):
        w, h = 240, 160
        px = _sheet(w, h, bg)
        if header:
            for i in range(20):
                _rect(px, w, 10 + i * 6, 3, 1, 6, (250, 250, 250))  # header label strokes
        # 8 weapons: a long sword-like bar + guard, a gun-like L.
        for i in range(8):
            x, y = 12 + (i % 4) * 44, 30 + (i // 4) * 44
            if i % 2:
                _rect(px, w, x, y, 20, 6, (120, 130, 150))
                _rect(px, w, x + 2, y + 6, 5, 8, (60, 50, 50))
            else:
                _rect(px, w, x, y + 8, 30, 3, (200, 220, 240))
                _rect(px, w, x + 4, y + 5, 2, 9, (200, 160, 40))
        # Two projectiles and a 4-frame blue explosion.
        _rect(px, w, 12, 116, 8, 4, (0, 240, 255))
        _rect(px, w, 30, 116, 8, 4, (255, 60, 150))
        for f in range(2):
            _rect(px, w, 60 + f * 36, 108, 28, 28, (30, 80, 255))
        if credit:
            _credit(px, w, int(credit[0] * w) + 2, int(credit[1] * h) + 2)
        if figure_box:
            _rect(px, w, int(figure_box[0] * w) + 4, int(figure_box[1] * h) + 2, 14, 30, (220, 220, 200))
        return w, h, px

    def test_weapons_scifi(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h, px = self._weapons_sheet((80, 40, 120), credit=(0.0, 0.84))
            # Move the projectiles / explosion out of the credit box for this layout.
            c, n = self._run("weapons_scifi", w, h, px, tmp)
            ids = {i for i, *_ in c.written}
            self.assertGreaterEqual(len([i for i in ids if i.startswith("wpn_")]), 8)
            for ident, rel, bw, bh in c.written:
                self.assertEqual(_read_bin(os.path.join(c.root, rel)), (bw, bh))
                if ident.startswith("wpn_"):
                    self.assertEqual((bw, bh), (24, 24))

    def test_weapons_fantasy_and_compact(self):
        for name, bg, kw in (("weapons_fantasy", (40, 140, 60), {}),
                             ("weapons_compact", (40, 140, 60), {"credit": (0.0, 0.9), "figure_box": (0.76, 0.55)})):
            with tempfile.TemporaryDirectory() as tmp:
                w, h, px = self._weapons_sheet(bg, **kw)
                c, _ = self._run(name, w, h, px, tmp)
                wpn = [r for r in c.written if r[0].startswith("wpn_")]
                self.assertEqual(len(wpn), 8, name)  # header text, credit and the tall figure skipped
                self.assertTrue(any(r[0] == "fx_exp_blue" for r in c.written), name)
                fx = [r for r in c.written if r[0] == "fx_exp_blue"][0]
                self.assertEqual((fx[2] % 32, fx[3]), (0, 32))
                self.assertTrue(any(r[0].startswith("proj_") and (r[2], r[3]) == (16, 16) for r in c.written))

    def test_weapons_scrap_transparent(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h = 200, 60
            px = [[0, 0, 0, 0] for _ in range(w * h)]
            for i in range(8):
                _rect(px, w, 4 + i * 24, 10, 16, 14, (150, 100, 60))
            _rect(px, w, 0, 40, w, 20, (255, 255, 255))  # a white strip is background too
            c, _ = self._run("weapons_scrap", w, h, px, tmp)
            self.assertEqual(len([r for r in c.written if r[0].startswith("wpn_")]), 8)
            # Second sheet into the same output: numbers continue, index merges.
            c2, _ = self._run("weapons_scrap", w, h, px, tmp)
            self.assertIn("wpn_15", {r[0] for r in c2.written})
            index = Path(tmp, "rpg_assets", "index.txt").read_text()
            self.assertEqual(len([ln for ln in index.splitlines() if ln.startswith("wpn_")]), 16)

    def test_npcs_town(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h = 200, 160
            px = _sheet(w, h, (0, 200, 220))
            for row, color in enumerate(((240, 240, 240), (40, 140, 60), (255, 120, 30), (130, 120, 255))):
                y = 8 + row * 32
                for f in range(3):
                    _figure(px, w, 10 + f * 20, y, color)
                for i in range(6):  # a text label to the right
                    _rect(px, w, 100 + i * 4, y + 8, 1, 5, (20, 20, 20))
            _credit(px, w, int(0.7 * w) + 2, int(0.88 * h) + 1)
            c, _ = self._run("npcs_town", w, h, px, tmp)
            names = [r[0] for r in c.written]
            self.assertEqual(names, ["npc_medic", "npc_merchant", "npc_worker", "npc_citizen"])
            for ident, rel, bw, bh in c.written:
                self.assertEqual(_read_bin(os.path.join(c.root, rel)), (96, 32))
            # Feet on the bottom row of every frame.
            data = Path(c.root, "npcs", "npc_medic.bin").read_bytes()[8:]
            px16 = struct.unpack("<%dH" % (96 * 32), data)
            for f in range(3):
                self.assertTrue(any(px16[31 * 96 + f * 32 + x] != 0xF81F for x in range(32)))
            self.assertIn("npc_medic=npcs/npc_medic.bin right", Path(c.index_path).read_text())

    def _bordered(self, credit_left):
        w, h = 181, 121  # 3 x 2 cells of 59 px + 1 px white lines
        px = _sheet(w, h, (255, 140, 40))
        for x in range(0, w, 60):
            _rect(px, w, x, 0, 1, h, (255, 255, 255))
        for y in range(0, h, 60):
            _rect(px, w, 0, y, w, 1, (255, 255, 255))
        for r in range(2):
            for col in range(3):
                if r == 1 and (col == 0 if credit_left else col == 2):
                    _credit(px, w, col * 60 + 8, r * 60 + 30)  # the credit cell
                    continue
                _figure(px, w, col * 60 + 20, r * 60 + 20, (60 + 60 * col, 80, 200 - 60 * r))
        return w, h, px

    def test_npcs_civilians_and_union(self):
        for name, left in (("npcs_civilians", True), ("npcs_union", False)):
            with tempfile.TemporaryDirectory() as tmp:
                w, h, px = self._bordered(left)
                preset = dict(self.conv.PRESETS[name])
                # The synthetic credit cell sits where each preset's box is.
                preset["exclude"] = [(0.0, 0.5, 0.34, 1.0)] if left else [(0.66, 0.5, 1.0, 1.0)]
                c = self.conv.Converter(tmp)
                self.conv.convert_auto(w, h, px, preset, c)
                c.save_index()
                self.assertEqual(len(c.written), 2, name)  # two rows of figures, credit skipped
                self.assertEqual([r[0] for r in c.written], list(self.conv.PRESETS[name]["ids"][:2]))
                cells = self.conv.bordered_cells(w, h, px)
                self.assertEqual(len(cells), 6)

    def test_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h = 100, 60
            px = _sheet(w, h, (80, 40, 120))
            _figure(px, w, 10, 10, (200, 40, 40))
            _rect(px, w, 50, 20, 20, 6, (150, 150, 160))
            c = self.conv.Converter(tmp, face="left")
            self.conv.convert_manifest(w, h, px, self.conv.PRESETS["weapons_scifi"], c, {"items": [
                {"id": "npc_guard", "frames": [[10, 10, 12, 20]]},
                {"id": "wpn_05", "box": [50, 20, 20, 6]}]})
            c.save_index()
            text = Path(c.index_path).read_text()
            self.assertIn("npc_guard=npcs/npc_guard.bin left", text)
            self.assertIn("wpn_05=weapons/wpn_05.bin", text)
            self.assertEqual(_read_bin(Path(c.root, "weapons", "wpn_05.bin")), (24, 24))

    def test_presets(self):
        self.assertEqual(set(self.conv.PRESETS), {"weapons_scifi", "weapons_fantasy", "weapons_compact",
                                                  "weapons_scrap", "npcs_town", "npcs_civilians", "npcs_union",
                                                  "heroes", "enemies"})
        known = set(self.conv.NPC_IDS) | set(self.conv.HERO_IDS) | set(self.conv.ENEMY_IDS)
        for p in self.conv.PRESETS.values():
            for ident in p.get("ids", ()):
                self.assertIn(ident, known)

    def test_hero_and_enemy_presets(self):
        # A row of 11 poses -> one 352 x 32 hero strip (feet on the bottom row, full
        # height kept); two rows of 3 -> two 96 x 32 enemy strips; index merged.
        w, h = 11 * 20 + 10, 2 * 40 + 10
        px = _sheet(w, h, (40, 160, 200))
        for i in range(11):
            _figure(px, w, 4 + i * 20, 4, (60 + 15 * i, 80, 200))
        for i in range(3):
            _figure(px, w, 4 + i * 20, 46, (200, 60 + 30 * i, 90))
        with tempfile.TemporaryDirectory() as out:
            conv = self.conv.Converter(out)
            self.conv.convert_auto(w, h, px, self.conv.PRESETS["heroes"], conv, ids=["hero_merc"])
            conv.save_index()
            hw, hh, hpx = _decode(Path(out) / "rpg_assets" / "hero" / "hero_merc.bin")
            self.assertEqual((hw, hh), (11 * 32, 32))
            for f in range(11):
                fw, fh = _fill_box(hw, hpx, f * 32, 0, 32, 32)
                self.assertGreaterEqual(fh, 20)
                self.assertTrue(any(hpx[31 * hw + x] != 0xF81F for x in range(f * 32, f * 32 + 32)))
            conv2 = self.conv.Converter(out)
            self.conv.convert_auto(w, h, px, self.conv.PRESETS["enemies"], conv2)
            conv2.save_index()
            idx = (Path(out) / "rpg_assets" / "index.txt").read_text()
            self.assertIn("hero_merc=hero/hero_merc.bin", idx)
            self.assertIn("enemy_00=enemies/enemy_00.bin", idx)
            self.assertIn("enemy_01=enemies/enemy_01.bin", idx)
            ew, eh, _ = _decode(Path(out) / "rpg_assets" / "enemies" / "enemy_01.bin")
            self.assertEqual((ew, eh), (96, 32))
            # Manifest ids route to the same folders.
            man = {"preset": "heroes", "items": [{"id": "hero_00", "frames": [[4, 4, 10, 20], [24, 4, 10, 20]]},
                                                 {"id": "boss_01", "frames": [[4, 46, 10, 20]]}]}
            conv3 = self.conv.Converter(out)
            self.conv.convert_manifest(w, h, px, self.conv.PRESETS["heroes"], conv3, man)
            self.assertEqual(_decode(Path(out) / "rpg_assets" / "hero" / "hero_00.bin")[:2], (64, 32))
            self.assertEqual(_decode(Path(out) / "rpg_assets" / "enemies" / "boss_01.bin")[:2], (96, 32))


def _decode(path):
    data = Path(path).read_bytes()
    w, h = struct.unpack("<HH", data[4:8])
    return w, h, struct.unpack("<%dH" % (w * h), data[8:])


def _fill_box(w, px16, x0, y0, cw, ch):
    """(w, h) of the non-key pixels inside one cell of a decoded .bin."""
    xs = [x for y in range(y0, y0 + ch) for x in range(x0, x0 + cw) if px16[y * w + x] != 0xF81F]
    ys = [y for y in range(y0, y0 + ch) for x in range(x0, x0 + cw) if px16[y * w + x] != 0xF81F]
    if not xs:
        return 0, 0
    return max(xs) - min(xs) + 1, max(ys) - min(ys) + 1


def _diag_weapon(px, w, x0, y0, color):
    """A 16 x 16 diagonal blade + hilt + guard (one piece). In the tight
    grid its box is only 2 px from the next tile's box."""
    for i in range(13):
        _rect(px, w, x0 + 2 + i, y0 + 13 - i, 2, 2, color)
    _rect(px, w, x0, y0 + 13, 4, 2, (90, 60, 30))
    _rect(px, w, x0 + 2, y0 + 11, 2, 6, (200, 170, 40))


def _tight_weapons(bg):
    w, h = 8 * 18 + 6, 3 * 18 + 6
    px = [list(bg) for _ in range(w * h)]
    for r in range(3):
        for c in range(8):
            _diag_weapon(px, w, 2 + c * 18, 2 + r * 18, (120 + 15 * c, 140, 200 - 30 * r))
    return w, h, px


def _hatted(px, w, x0, y0, color):
    """_figure with a separate hat 1 px above the head: 10 x 23."""
    _rect(px, w, x0 + 2, y0, 8, 2, (30, 30, 30))
    _figure(px, w, x0, y0 + 3, color)


class RpgSlicerTest(unittest.TestCase):
    """The three real-sheet failures: merged dense grids, one-blob NPC sheets,
    and bordered strips crushed into 1-3 px slivers."""

    def setUp(self):
        import convert_rpg_sprites as conv  # noqa: E402
        self.conv = conv

    def test_tight_diagonal_weapon_grid(self):
        for bg in ((0, 0, 0, 0), (255, 255, 255, 255)):
            with tempfile.TemporaryDirectory() as tmp:
                w, h, px = _tight_weapons(bg)
                c = self.conv.Converter(tmp)
                n = self.conv.convert_auto(w, h, px, self.conv.PRESETS["weapons_scrap"], c)
                wpn = [r for r in c.written if r[0].startswith("wpn_")]
                self.assertEqual(n, 24, bg)
                self.assertEqual(len(wpn), 24, bg)  # never 1-2 merged blobs
                for ident, rel, *_ in wpn:
                    bw, bh, px16 = _decode(os.path.join(c.root, rel))
                    fw, fh = _fill_box(bw, px16, 0, 0, bw, bh)
                    self.assertEqual((fw, fh), (16, 16), ident)  # each icon whole, unscaled
                self.assertTrue(all((b[2], b[3]) == (16, 16) for b, _ in c.kept))

    def test_uniform_grid(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h, px = _tight_weapons((0, 0, 0, 0))
            c = self.conv.Converter(tmp)
            self.conv.convert_auto(w, h, px, self.conv.PRESETS["weapons_scrap"], c,
                                   opts={"grid": (18, 18), "offset": (2, 2)})
            self.assertEqual(len([r for r in c.written if r[0].startswith("wpn_")]), 24)
            mask = self.conv.background_mask(w, h, px, self.conv.PRESETS["weapons_scrap"])
            rows = self.conv.grid_boxes(w, h, mask, 18, 18, offset=(2, 2))
            self.assertEqual([len(r) for r in rows], [8, 8, 8])
            rows = self.conv.grid_boxes(w, h, mask, 18, 18, offset=(2, 2), cols=5)
            self.assertEqual([len(r) for r in rows], [5, 5, 5])

    def test_checkerboard_background(self):
        w, h, px = _tight_weapons((0, 0, 0, 0))
        for y in range(h):
            for x in range(w):
                if px[y * w + x][3] == 0:
                    v = 204 if ((x // 4) + (y // 4)) & 1 else 255
                    px[y * w + x] = [v, v, v, 255]
        mask = self.conv.background_mask(w, h, px, self.conv.PRESETS["weapons_scrap"])
        groups = self.conv.find_sprites(w, h, px, mask, self.conv.PRESETS["weapons_scrap"])
        self.assertEqual(sum(len(g) for g in groups), 24)

    def test_dense_npc_sheet(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h = 3 * 14 + 30, 4 * 25 + 4
            px = _sheet(w, h, (0, 200, 220))
            colors = ((240, 240, 240), (40, 140, 60), (255, 120, 30), (130, 120, 255))
            for r, color in enumerate(colors):
                for f in range(3):  # 2 px between figures, 2 px between rows
                    _hatted(px, w, 2 + f * 14, 2 + r * 25, color)
            for i in range(6):
                _rect(px, w, 48 + i * 4, 10, 1, 5, (20, 20, 20))  # a label
            c = self.conv.Converter(tmp)
            preset = dict(self.conv.PRESETS["npcs_town"], exclude=[])
            self.conv.convert_auto(w, h, px, preset, c)
            self.assertEqual([r[0] for r in c.written], list(preset["ids"][:4]))  # never one soup blob
            for ident, rel, *_ in c.written:
                bw, bh, px16 = _decode(os.path.join(c.root, rel))
                for f in range(3):
                    fw, fh = _fill_box(bw, px16, f * 32, 0, 32, 32)
                    self.assertEqual((fw, fh), (10, 23), ident)  # one figure + its hat, unscaled
            self.assertEqual(len(c.kept), 12)

    def _bordered_strips(self):
        # Row 0: two boxes with 3 idle figures each; row 1: one wide box with a
        # 10-frame walk strip. 1 px white dividers.
        w, h = 150, 2 * 30 + 3
        px = _sheet(w, h, (255, 140, 40))
        for y in (0, 31, h - 1):
            _rect(px, w, 0, y, w, 1, (255, 255, 255))
        for x in (0, w - 1):
            _rect(px, w, x, 0, 1, h, (255, 255, 255))
        _rect(px, w, 57, 0, 1, 31, (255, 255, 255))
        for box in range(2):
            for f in range(3):
                _figure(px, w, 2 + box * 57 + f * 17, 6, (60 + 90 * box, 80 + 30 * f, 200))
        for f in range(10):
            _figure(px, w, 3 + f * 14, 37, (200, 60 + 15 * f, 90))
        return w, h, px

    def test_bordered_strips_are_split(self):
        for name in ("npcs_civilians", "npcs_union"):
            with tempfile.TemporaryDirectory() as tmp:
                w, h, px = self._bordered_strips()
                preset = dict(self.conv.PRESETS[name], exclude=[])
                self.assertEqual(len(self.conv.bordered_cells(w, h, px)), 3)
                c = self.conv.Converter(tmp)
                self.conv.convert_auto(w, h, px, preset, c)
                self.assertEqual([r[0] for r in c.written], list(preset["ids"][:3]), name)
                for ident, rel, *_ in c.written:
                    bw, bh, px16 = _decode(os.path.join(c.root, rel))
                    for f in range(3):
                        fw, fh = _fill_box(bw, px16, f * 32, 0, 32, 32)
                        self.assertGreaterEqual(fh, 20, (name, ident, f))  # never a 1-3 px sliver
                        self.assertLessEqual(fw, 12, (name, ident, f))
                self.assertEqual(c.warnings, [])
                walk = [it for it in c.items if it["id"] == preset["ids"][2]][0]
                self.assertEqual([b[0] for b in walk["frames"]], [4, 4 + 2 * 14, 4 + 7 * 14])  # 0, n/4, 3n/4
                # --group row puts both upper boxes into one character.
                c2 = self.conv.Converter(tmp + "/row")
                self.conv.convert_auto(w, h, px, preset, c2, opts={"group": "row"})
                self.assertEqual(len(c2.written), 2)

    def test_guardrails(self):
        with tempfile.TemporaryDirectory() as tmp:
            w, h = 300, 220
            px = [[0, 0, 0, 0] for _ in range(w * h)]
            _rect(px, w, 4, 4, 250, 200, (90, 90, 90))   # a merged sheet
            _rect(px, w, 270, 10, 16, 14, (150, 100, 60))
            c = self.conv.Converter(tmp)
            self.conv.convert_auto(w, h, px, self.conv.PRESETS["weapons_scrap"], c)
            self.assertEqual(len(c.written), 1)
            self.assertIn("large", [r for _, r in c.skipped])
            c2 = self.conv.Converter(tmp + "/big")
            self.conv.convert_auto(w, h, px, self.conv.PRESETS["weapons_scrap"], c2, opts={"allow_large": True})
            self.assertEqual(len(c2.written), 2)
            self.assertTrue(any("huge" in x for x in c2.warnings))
            # A 160 x 2 row strip as an NPC frame: warned, and not written (2 / 5 px tall).
            c3 = self.conv.Converter(tmp + "/npc")
            strip_px = [[255, 0, 0, 255]] * (160 * 2)
            sprite = [strip_px[y * 160:(y + 1) * 160] for y in range(2)]
            self.assertFalse(c3.npc([sprite], "npc_guard", boxes=[(0, 0, 160, 2)]))
            self.assertTrue(any("wider than tall" in x for x in c3.warnings))
            self.assertEqual(c3.written, [])
            self.assertTrue(any(line.startswith("skip npc_guard") for line in c3.log))

    @unittest.skipUnless(importlib.util.find_spec("PIL"), "Pillow not installed")
    def test_cli_manifest_round_trip_and_overlay(self):
        from PIL import Image
        with tempfile.TemporaryDirectory() as tmp:
            w, h, px = self._bordered_strips()
            im = Image.new("RGBA", (w, h))
            im.putdata([tuple(p) for p in px])
            sheet = os.path.join(tmp, "sheet.png")
            im.save(sheet)
            man, over, prev = (os.path.join(tmp, n) for n in ("m.json", "o.png", "p.png"))
            out1, out2 = os.path.join(tmp, "a"), os.path.join(tmp, "b")
            with contextlib.redirect_stdout(io.StringIO()) as log:
                self.conv.main([sheet, "--preset", "npcs_union", "--out", out1, "--dump-manifest", man,
                                "--debug-overlay", over, "--preview", prev])
                self.conv.main([sheet, "--manifest", man, "--out", out2])
            self.assertIn("#1  ", log.getvalue())
            self.assertIn("scale x1  fill 10x20 in 96x32", log.getvalue())
            data = json.loads(Path(man).read_text())
            self.assertEqual(data["preset"], "npcs_union")
            self.assertEqual(len(data["items"]), 3)
            for item in data["items"]:
                rel = Path("rpg_assets", "npcs", item["id"] + ".bin")
                self.assertEqual(Path(out1, rel).read_bytes(), Path(out2, rel).read_bytes())
            self.assertEqual(Path(out1, "rpg_assets", "index.txt").read_text(),
                             Path(out2, "rpg_assets", "index.txt").read_text())
            with Image.open(over) as ov:
                self.assertEqual(ov.size, (2 * w, 2 * h))
                rgb = ov.convert("RGB")
                flat = getattr(rgb, "get_flattened_data", None) or rgb.getdata
                self.assertIn((0, 220, 90), set(flat()))  # kept boxes drawn
            with Image.open(prev) as pv:
                self.assertEqual(pv.width, 6 + 2 * (96 * 4 + 6))  # 4x, two 384 px strips per 1024 px row, no slack


# ------------------------------------------------------------- wiring + IP

def _body(text, start, end):
    i = text.find(start)
    assert i >= 0, start
    j = text.find(end, i + len(start))
    return text[i:j if j >= 0 else len(text)]


class RpgWiringTest(unittest.TestCase):
    def setUp(self):
        self.display = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        self.board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        self.page = (BOARD / "rpg_page.cc").read_text(encoding="utf-8")
        self.game = (BOARD / "rpg_game.cc").read_text(encoding="utf-8")
        self.behavior = (BOARD / "anya_behavior.cc").read_text(encoding="utf-8")
        self.mirror = (BOARD / "save_mirror.cc").read_text(encoding="utf-8")

    def test_placeholder_gone_and_timer(self):
        self.assertNotIn("BuildPlaceholderPage", self.display)
        self.assertIn("rpg_page_.Build(pages_[kTabRpg]);", self.display)
        timer = _body(self.display, "void CyberdeckDisplay::UpdateRpgTimerLocked() {", "\n}\n")
        self.assertIn("!asleep_ && active_tab_ == kTabRpg", timer)
        self.assertIn("lv_timer_pause(rpg_timer_);", timer)
        mp3 = _body(self.display, "void CyberdeckDisplay::UpdateMp3TimerLocked() {", "\n}\n")
        self.assertIn("UpdateRpgTimerLocked();", mp3)
        self.assertIn("lv_timer_delete(rpg_timer_);", self.display)
        sfx = _body(self.display, "rpg_page_.SetSfx(", "\n    });\n")
        for gate in ("StateAllowsSfx", "music_audible", "SdVoice::GetInstance().IsPlaying()", ".dnd"):
            self.assertIn(gate, sfx)

    def test_no_io_in_page(self):
        for banned in ("fopen", "nvs_", "fread", "LoadImage", "SaveBlob"):
            self.assertNotIn(banned, self.page)
        # The drawer is rebuilt from Tick(), never inside the tapped row.
        on_drawer = _body(self.page, "void RpgPage::OnDrawer(lv_event_t* e) {", "\n}\n")
        self.assertNotIn("RebuildDrawer()", on_drawer)
        self.assertIn("dirty_ = true", on_drawer)
        # 4 thumb buttons: 100 x 44, 2 px apart, no overlap.
        self.assertIn("constexpr int kBtnW = 100, kBtnH = 44;", self.page)
        self.assertIn("kPanelX + 4 + kBtnW + 2", self.page)

    def test_game_glue(self):
        service = _body(self.game, "int RpgGame::Service(", "\nvoid RpgGame::FlushNow()")
        self.assertIn("tama::earn::kRpg", service)
        self.assertIn("save_wanted()", service)
        self.assertIn("SaveMirror::GetInstance().RequestRpg();", service)
        self.assertIn('constexpr const char* kNamespace = "rpg";', self.game)
        self.assertIn("RpgGame::GetInstance().Load();", self.behavior)
        self.assertIn("RpgGame::GetInstance().Service(", self.behavior)
        self.assertIn("RpgGame::GetInstance().SetSdFallback", self.mirror)
        self.assertIn('"/save/rpg.sav"', self.mirror)
        self.assertIn("RpgGame::GetInstance().FlushNow();", self.board)
        self.assertIn("RpgCache::GetInstance().StartPreload(sd);", self.board)

    def test_mcp(self):
        self.assertIn('"self.rpg.get_status"', self.board)
        self.assertIn("__attribute__((noinline)) void RegisterRpgTools(McpServer& mcp)", self.board)
        self.assertIn('cJSON_AddItemToObject(root, "rpg", RpgGame::GetInstance().SummaryJson());', self.board)
        self.assertNotIn("not installed (Phase 4)", self.board)
        for field in ("zone", "job", "level", "hp", "weapon", "pity", "care_buff_active", "assets_loaded"):
            self.assertIn('"%s"' % field, self.game)
        self.assertEqual(self.board.count('"self.screen.set_brightness"'), 0)


class RpgPhase4BWiringTest(unittest.TestCase):
    def setUp(self):
        self.display = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        self.board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        self.page = (BOARD / "rpg_page.cc").read_text(encoding="utf-8")
        self.game = (BOARD / "rpg_game.cc").read_text(encoding="utf-8")
        self.cache = (BOARD / "rpg_cache.cc").read_text(encoding="utf-8")
        self.tama_game = (BOARD / "tama_game.cc").read_text(encoding="utf-8")
        self.save = (BOARD / "rpg_save.h").read_text(encoding="utf-8")

    def test_mcp_actions(self):
        for tool, fn in (("self.rpg.claim_chests", "RegisterRpgChestTool"), ("self.rpg.action", "RegisterRpgActionTool")):
            self.assertIn('"%s"' % tool, self.board)
            self.assertIn("__attribute__((noinline)) void %s(McpServer& mcp)" % fn, self.board)
            self.assertIn("%s(mcp);" % fn, self.board)
        action = _body(self.game, "bool RpgGame::Action(", "\n}\n")
        for verb in ("claim_chests", "travel", "rest", "salvage", "promote", "cook"):
            self.assertIn('"%s"' % verb, action)
        for field in ("tier", "age_stage", "weather", "active_event", "chests_ready", "life_skills", "safehouse_slots",
                      "pity", "care_buff_active", "assets_loaded", "credits_today", "hero", "enemy"):
            self.assertIn('"%s"' % field, self.game)
        self.assertEqual(self.board.count('"self.screen.set_brightness"'), 0)

    def test_service_glue(self):
        service = _body(self.game, "int RpgGame::Service(", "\nbool RpgGame::Action(")
        # TAMA's lock is read first and never nested inside the RPG lock.
        self.assertLess(service.index("GetRpgLink()"), service.index("std::lock_guard"))
        for call in ("SetOwnedFurniture(", "SetPrestige(", "SetClock(", "FeedSteps(", "TakeFoodGift(", "GiveFood("):
            self.assertIn(call, service)
        # A dish goes into FEED: never through Earn (no double pay).
        give = service[service.index("GiveFood"):service.index("if (coins > 0)")]
        self.assertNotIn("Earn(", give)
        self.assertIn("RpgLink TamaGame::GetRpgLink() const", self.tama_game)

    def test_drawer_and_badges(self):
        self.assertIn('{"GEAR", "ZONE", "JOB", "SKILL", "HOME"}', self.page)
        for fn in ("void RpgPage::BuildSkill()", "void RpgPage::BuildHome()"):
            self.assertIn(fn, self.page)
        self.assertIn("chest_badge_", self.page)
        self.assertIn("lv_obj_remove_flag(chest_badge_, LV_OBJ_FLAG_CLICKABLE);", self.page)
        self.assertIn("constexpr int kBtnW = 100, kBtnH = 44;", self.page)  # the thumb buttons never shrink
        self.assertIn("render::RebuildHero(pool_, static_cast<Job>(job), tier, wpn, rar, assets_);", self.page)
        self.assertIn("render::RebuildSafehouse(pool_, safe, assets_);", self.page)
        on_drawer = _body(self.page, "void RpgPage::OnDrawer(lv_event_t* e) {", "\n}\n")
        self.assertNotIn("RebuildDrawer()", on_drawer)
        for banned in ("fopen", "nvs_", "fread"):
            self.assertNotIn(banned, self.page)

    def test_sfx_gate_and_accent(self):
        sfx = _body(self.display, "rpg_page_.SetSfx(", "\n    });\n")
        for gate in ("StateAllowsSfx", "music_audible", "SdVoice::GetInstance().IsPlaying()", ".dnd"):
            self.assertIn(gate, sfx)
        for kind in ("kWorld", "kChest", "kPromote"):
            self.assertIn("RpgPage::Sfx::%s" % kind, sfx)
        self.assertIn("eng.safehouse_accent()", self.display)
        self.assertIn("anya_hud_", self.display)

    def test_sd_art(self):
        self.assertIn("HeroAssetJob(", self.cache)
        self.assertIn("EnemyAssetFoe(", self.cache)
        self.assertIn("SetAssetCounts(", self.cache)
        self.assertIn("MALLOC_CAP_SPIRAM", self.cache)
        self.assertIn("ApplyHeroArt(", self.page)

    def test_save_layout(self):
        self.assertIn("struct SaveData : SaveDataV1", self.save)
        self.assertIn("static_assert(sizeof(SaveDataV1) == 184", self.save)
        self.assertIn("kSaveVersion = 2", self.save)


# Terms that must not appear anywhere (built from fragments so this file
# holds none of them itself).
_BANNED = ["Ara" + "saka", "Net" + "runner", "Ripper" + "doc", "Black" + "wall", "Sande" + "vistan",
           "Cyber-" + "Psycho", "Cyber" + "punk 2077", "Post" + "knight", "Night " + "City"]
_HALAL = [r"\bp" + "ork\\b", r"\bh" + "am\\b", r"\bba" + "con\\b", r"\bgel" + "atin\\b", r"\bbe" + "er\\b",
          r"\bwi" + "ne\\b", r"\bsa" + "ke\\b", r"\bal" + "cohol\\b"]


class RpgContentTest(unittest.TestCase):
    def _files(self):
        paths = list(BOARD.glob("*.cc")) + list(BOARD.glob("*.h")) + [BOARD / "README.md", ROOT / "README.md",
                                                                      ROOT / "CLAUDE.md"]
        paths += [ROOT / "scripts" / "convert_rpg_sprites.py", ROOT / "tools" / "tama_assets.py",
                  Path(__file__)]
        return [p for p in paths if p.exists()]

    def test_no_franchise_names(self):
        for p in self._files():
            text = p.read_text(encoding="utf-8", errors="replace")
            low = text.lower()
            for term in _BANNED:
                self.assertTrue(term.lower() not in low, "%s mentions a franchise term (%s...)" % (p.name, term[:3]))

    def test_rpg_food_halal(self):
        for p in [BOARD / "rpg_data.h", BOARD / "rpg_engine.cc", BOARD / "rpg_page.cc", BOARD / "rpg_game.cc",
                  BOARD / "rpg_hero_art.h"]:
            # Item / dialogue strings only (the header comment states the rule).
            text = "\n".join(re.sub(r"//.*", "", ln) for ln in p.read_text(encoding="utf-8").lower().splitlines())
            for pat in _HALAL:
                self.assertIsNone(re.search(pat, text), "%s: %s" % (p.name, pat))

    def test_no_assets_committed(self):
        tracked = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True).stdout.split()
        for f in tracked:
            self.assertFalse(f.startswith("rpg_assets/") or "/rpg_assets/" in f, f)
            if f.endswith(".bin"):
                self.assertNotIn("rpg", f.lower(), f)


if __name__ == "__main__":
    unittest.main()

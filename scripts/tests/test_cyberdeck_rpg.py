"""RPG v2 (PR B) host tests: the platformer engine (Novice equip rule, the
three-tier class advancement, GetHeroRenderDesc, fixed-step physics with
coyote time / double jump / ladders / drop-through, evade i-frames, mob
respawn timers, the loot magnet and sweep), save v3 with the v1 / v2
migration and the rule 55 fresh check, CanSpawnMob / CanSpawnNpc on every
zone, the compositor, the bounded sprite cache core, the SD names, the
firmware wiring, and no franchise names anywhere."""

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
    #include <cassert>
    #include <cstdio>
    #include <cstdlib>
    #include <cstring>
    #include <set>
    #include <string>
    #include <vector>
    #include "rpg_engine.h"
    #include "rpg_index.h"
    #include "rpg_render.h"
    #include "rpg_save.h"
    #include "rpg_sprite_cache.h"
    #include "save_format.h"
    #include "save_guard.h"

    using namespace rpg;

    static SaveData At(int level, PlayerClass c, int tier, const char* map) {
        SaveData s = NewSave();
        s.level = static_cast<uint8_t>(level);
        s.player_class = static_cast<uint8_t>(c);
        s.job_tier = static_cast<uint8_t>(tier);
        memset(s.map_id, 0, sizeof(s.map_id));
        strncpy(s.map_id, map, sizeof(s.map_id) - 1);
        return s;
    }
    static uint16_t Key(v2::ItemClass c, int num) { return static_cast<uint16_t>(v2::ItemKey(v2::ItemId{c, static_cast<uint8_t>(num)})); }
    static bool EndsWith(const char* s, const char* tail) {
        const size_t a = strlen(s), b = strlen(tail);
        return a >= b && strcmp(s + a - b, tail) == 0;
    }
    static void CheckAnim(const Anim& a) {
        assert(a.bob_y >= -2 && a.bob_y <= 0);
        assert(a.hop_y >= -8 && a.hop_y <= 0);
        assert(a.lunge_x >= -10 && a.lunge_x <= 10);
        assert(a.shake_x >= -3 && a.shake_x <= 3);
        assert(a.hit_flash_ms <= kHitFlashMs);
    }

    // ---- 1. Novice equip rules
    static void TestEquipRules() {
        PlayerState novice;
        assert(CanEquipItem(novice, v2::ItemId{v2::ItemClass::kVanguard, 1}));
        assert(CanEquipItem(novice, v2::ItemId{v2::ItemClass::kStriker, 30}));
        assert(CanEquipItem(novice, v2::ItemId{v2::ItemClass::kGhost, 17}));
        assert(CanEquipWhy(novice, v2::ItemId{v2::ItemClass::kVanguard, 31}) == EquipWhy::kNoviceRarity);
        assert(CanEquipWhy(novice, v2::ItemId{v2::ItemClass::kCipher, 100}) == EquipWhy::kNoviceRarity);
        assert(CanEquipItem(novice, v2::ItemId{v2::ItemClass::kConsumable, 99}));  // consumables: always
        assert(CanEquipWhy(novice, v2::ItemId{v2::ItemClass::kVanguard, 0}) == EquipWhy::kInvalid);
        PlayerState van;
        van.cls = PlayerClass::kVanguard;
        van.tier = 1;
        for (int n = 1; n <= 100; n++) {
            assert(CanEquipItem(van, v2::ItemId{v2::ItemClass::kVanguard, static_cast<uint8_t>(n)}));
            assert(CanEquipWhy(van, v2::ItemId{v2::ItemClass::kStriker, static_cast<uint8_t>(n)}) == EquipWhy::kWrongClass);
            assert(CanEquipItem(van, v2::ItemId{v2::ItemClass::kConsumable, static_cast<uint8_t>(n)}));
        }
        // The engine applies it: a Novice's Uncommon stays in the bag.
        Engine e;
        e.Seed(1);
        const int rare = e.AddItem(Key(v2::ItemClass::kVanguard, 40));
        const int common = e.AddItem(Key(v2::ItemClass::kStriker, 3));
        assert(rare >= 0 && common >= 0);
        assert(!e.Equip(rare) && e.save().weapon == kNoItem);
        assert(e.Equip(common) && e.save().weapon == Key(v2::ItemClass::kStriker, 3));
        assert(e.save().inv[common].key == kNoItem);  // left the bag
        // A consumable "equip" is a use.
        const int tonic = e.AddItem(Key(v2::ItemClass::kConsumable, 1), 3);
        assert(e.Equip(tonic) && e.save().inv[tonic].count == 2);
        // Stacks: up to kMaxStack, weapons never stack.
        assert(e.AddItem(Key(v2::ItemClass::kConsumable, 1), 50) == tonic && e.save().inv[tonic].count == 52);
        const int w2 = e.AddItem(Key(v2::ItemClass::kVanguard, 40));
        assert(w2 >= 0 && w2 != rare);
        // Advancing locks weapons to the class: the other-class Common leaves the hand.
        Engine a;
        a.Load(At(10, PlayerClass::kNovice, 0, "hub_city"));
        a.AddItem(Key(v2::ItemClass::kStriker, 2));
        assert(a.Equip(0));
        assert(a.Advance(PlayerClass::kVanguard));
        assert(a.save().weapon == kNoItem && a.bag_used() == 1);
        assert(a.CanEquipSlot(0) == EquipWhy::kWrongClass);
        assert(a.AddItem(Key(v2::ItemClass::kVanguard, 99)) >= 0);
        assert(a.Equip(1) && a.save().weapon == Key(v2::ItemClass::kVanguard, 99));  // Mythic, own class
        puts("equip ok");
    }

    // ---- 2. three-tier advancement
    static void TestAdvancement() {
        std::set<std::string> titles;
        for (int c = 0; c < kPlayerClasses; c++) {
            for (int t = (c == 0 ? 0 : 1); t < (c == 0 ? 1 : kJobTiers); t++) titles.insert(kClassTable[c].titles[t]);
        }
        assert(titles.size() == 13);  // Novice + 4 chains x 3, all unique
        const char* keys[5] = {"novice", "van", "str", "cip", "gho"};
        for (int c = 1; c < kPlayerClasses; c++) {
            Engine e;
            e.Seed(2);
            e.Load(At(1, PlayerClass::kNovice, 0, "hub_city"));
            const PlayerClass pc = static_cast<PlayerClass>(c);
            assert(e.CanAdvance(pc) == AdvanceWhy::kLevel);
            e.Load(At(10, PlayerClass::kNovice, 0, "camp_1"));
            assert(e.CanAdvance(pc) == AdvanceWhy::kNotHub);  // tier 1 only in hub_city
            e.Load(At(10, PlayerClass::kNovice, 0, "map_1_1"));
            assert(e.CanAdvance(pc) == AdvanceWhy::kNotHub);
            e.Load(At(10, PlayerClass::kNovice, 0, "hub_city"));
            assert(e.CanAdvance(PlayerClass::kNovice) == AdvanceWhy::kNeedClass);
            assert(!e.double_jump_unlocked());
            const int main_before = e.stat(kClassTable[c].main);
            assert(e.CanAdvance(pc) == AdvanceWhy::kOk && e.Advance(pc));
            assert(e.tier() == 1 && e.cls() == pc && strcmp(e.title(), kClassTable[c].titles[1]) == 0);
            assert(e.double_jump_unlocked());
            assert(e.stat(kClassTable[c].main) == main_before + kTierMainStat[1]);
            char want[48];
            snprintf(want, sizeof(want), "/hero/h_%s_1.bin", keys[c]);
            assert(EndsWith(GetHeroRenderDesc(e.player_state()).hero_sprite_path, want));
            assert(e.CanAdvance(pc) == AdvanceWhy::kLevel);  // tier 2 needs Lv 30
            // Tier 2: Lv 30, tier 1, hub or a camp; never another class.
            e.Load(At(30, pc, 1, "camp_3"));
            const PlayerClass other = static_cast<PlayerClass>(c % 4 + 1);
            assert(e.CanAdvance(other) == AdvanceWhy::kBadClass);
            assert(e.Advance(PlayerClass::kNovice) && e.tier() == 2);  // "keep my class"
            assert(strcmp(e.title(), kClassTable[c].titles[2]) == 0);
            snprintf(want, sizeof(want), "/hero/h_%s_2.bin", keys[c]);
            assert(EndsWith(GetHeroRenderDesc(e.player_state()).hero_sprite_path, want));
            // Tier 3: Lv 60, tier 2, a safe zone (never a hunting map).
            e.Load(At(60, pc, 2, "map_5_1"));
            assert(e.CanAdvance(pc) == AdvanceWhy::kNotSafe);
            e.Load(At(59, pc, 2, "hub_city"));
            assert(e.CanAdvance(pc) == AdvanceWhy::kLevel);
            e.Load(At(60, pc, 2, "hub_city"));
            assert(e.Advance(pc) && e.tier() == 3 && strcmp(e.title(), kClassTable[c].titles[3]) == 0);
            snprintf(want, sizeof(want), "/hero/h_%s_3.bin", keys[c]);
            assert(EndsWith(GetHeroRenderDesc(e.player_state()).hero_sprite_path, want));
            assert(e.CanAdvance(pc) == AdvanceWhy::kMaxTier && !e.Advance(pc));
            Event ev;
            bool saw = false;
            while (e.TakeEvent(ev)) saw = saw || (ev.type == EventType::kAdvance && ev.a == 3);
            assert(saw && e.save_wanted());
        }
        // Tier levels and titles (spec).
        assert(kTierLevel[1] == 10 && kTierLevel[2] == 30 && kTierLevel[3] == 60);
        assert(strcmp(kClassTable[1].titles[3], "Aegis Lord") == 0 && strcmp(kClassTable[2].titles[2], "Deadeye") == 0);
        assert(strcmp(kClassTable[3].titles[3], "Grand Oracle") == 0 && strcmp(kClassTable[4].titles[1], "Ghost") == 0);
        assert(kClassTable[1].main == Stat::kStr && kClassTable[2].main == Stat::kDex);
        assert(kClassTable[3].main == Stat::kInt && kClassTable[4].main == Stat::kLuk);
        puts("advance ok");
    }

    // ---- 3. hero render descriptor
    static void TestHeroDesc() {
        char path[64];
        assert(index::HeroCandidate(PlayerClass::kNovice, 0, 0, path, sizeof(path)) &&
               strcmp(path, "/sdcard/rpg_assets/hero/h_novice.bin") == 0);
        const char* fb[4] = {"h_van_0", "h_str_0", "h_cip_0", "h_gho_0"};
        for (int n = 1; n <= 4; n++) {
            assert(index::HeroCandidate(PlayerClass::kGhost, 0, n, path, sizeof(path)));  // tier 0 = Novice chain
            assert(strstr(path, fb[n - 1]) != nullptr);
        }
        assert(!index::HeroCandidate(PlayerClass::kNovice, 0, 5, path, sizeof(path)) && path[0] == 0);
        assert(!index::HeroCandidate(PlayerClass::kCipher, 2, 1, path, sizeof(path)));
        Engine e;
        e.Seed(3);
        HeroRenderDesc d = GetHeroRenderDesc(e.player_state());
        assert(strcmp(d.hero_sprite_path, "/sdcard/rpg_assets/hero/h_novice.bin") == 0);
        assert(!d.armed && d.weapon_sprite_path[0] == 0 && d.weapon_key == kNoItem);
        const int slot = e.AddItem(Key(v2::ItemClass::kVanguard, 5));
        assert(e.Equip(slot));
        d = GetHeroRenderDesc(e.player_state());  // immediately after the equip
        assert(d.armed && strcmp(d.weapon_sprite_path, "/sdcard/rpg_assets/items/w_van_005.bin") == 0);
        const Anchor an = kClassTable[0].anchor[0];
        assert(!d.facing_left && d.weapon_anchor_x == an.x && d.weapon_anchor_y == an.y);
        PlayerState left = e.player_state();
        left.facing = Facing::kLeft;
        HeroRenderDesc dl = GetHeroRenderDesc(left);
        assert(dl.facing_left && dl.weapon_anchor_x == -an.x && dl.weapon_anchor_y == an.y);
        // Attacking swings the blade; the offsets mirror with the facing.
        PlayerState atk = e.player_state();
        atk.attack_ms = kAttackAnimMs / 2;
        const HeroRenderDesc da = GetHeroRenderDesc(atk);
        atk.facing = Facing::kLeft;
        const HeroRenderDesc dal = GetHeroRenderDesc(atk);
        assert(da.attacking && da.weapon_swing_deg != d.weapon_swing_deg);
        assert(da.weapon_offset_x == -dal.weapon_offset_x && da.weapon_swing_deg == dal.weapon_swing_deg);
        // Per class / tier anchors differ; the Cipher staff rests behind the body.
        assert(kClassTable[3].layer_behind && !kClassTable[1].layer_behind);
        PlayerState cip;
        cip.cls = PlayerClass::kCipher;
        cip.tier = 2;
        cip.weapon = Key(v2::ItemClass::kCipher, 80);
        const HeroRenderDesc dc = GetHeroRenderDesc(cip);
        assert(dc.weapon_layer_behind && strstr(dc.weapon_sprite_path, "/items/w_cip_080.bin") != nullptr);
        assert(strstr(dc.hero_sprite_path, "/hero/h_cip_2.bin") != nullptr);
        assert(dc.weapon_anchor_x == kClassTable[3].anchor[2].x);
        // Unequip: the descriptor empties at once.
        assert(e.Unequip());
        d = GetHeroRenderDesc(e.player_state());
        assert(!d.armed && d.weapon_sprite_path[0] == 0);
        puts("hero ok");
    }

    // ---- 4. save v3, migration, corruption, rule 55
    static void TestSave() {
        static_assert(sizeof(SaveData) == 320, "v3");
        static_assert(sizeof(legacy::SaveDataV1) == 184 && sizeof(legacy::SaveDataV2) == 256, "frozen");
        SaveData s = At(42, PlayerClass::kStriker, 2, "map_3_2");
        s.exp = 77;
        s.hp = 300;
        s.mp = 40;
        s.ap = 12;
        s.sp = 9;
        s.str = 20;
        s.dex = 88;
        s.intel = 6;
        s.luk = 14;
        s.weapon = Key(v2::ItemClass::kStriker, 97);
        s.scrap = 321;
        s.kills = 4567;
        s.inv[0] = InvSlot{Key(v2::ItemClass::kConsumable, 12), 17, 0};
        s.inv[5] = InvSlot{Key(v2::ItemClass::kGhost, 60), 1, 0};
        const std::vector<uint8_t> framed = FrameSave(s);
        SaveData back;
        assert(UnframeSave(framed.data(), framed.size(), back));
        assert(memcmp(&back, &s, sizeof(s)) == 0);
        assert(ParseSave(&s, sizeof(s), back) && memcmp(&back, &s, sizeof(s)) == 0);
        // Corrupt copies are rejected.
        std::vector<uint8_t> bad = framed;
        bad[bad.size() / 2] ^= 0x40;
        assert(!UnframeSave(bad.data(), bad.size(), back));
        bad = framed;
        bad.resize(bad.size() - 5);
        assert(!UnframeSave(bad.data(), bad.size(), back));
        SaveData wrong = s;
        wrong.magic ^= 1;
        assert(!ParseSave(&wrong, sizeof(wrong), back));
        wrong = s;
        wrong.size = 256;
        assert(!ParseSave(&wrong, sizeof(wrong), back));
        assert(!ParseSave(&s, 200, back));
        // Clamps: unknown map -> hub, a class without a tier -> Novice, bad items dropped.
        SaveData odd = s;
        memcpy(odd.map_id, "nowhere_9", 10);
        odd.job_tier = 0;
        odd.inv[1] = InvSlot{999, 1, 0};
        odd.inv[2] = InvSlot{Key(v2::ItemClass::kVanguard, 5), 7, 0};
        assert(ParseSave(&odd, sizeof(odd), back));
        assert(strcmp(back.map_id, "hub_city") == 0 && back.player_class == 0 && back.job_tier == 0);
        assert(back.inv[1].key == kNoItem && back.inv[2].count == 1);
        // v1 -> v3: level, EXP, HP, coins, kills, steps kept; Novice / tier 0; items mapped.
        legacy::SaveDataV1 v1;
        memset(&v1, 0, sizeof(v1));
        v1.magic = kSaveMagic;
        v1.version = 1;
        v1.size = sizeof(v1);
        v1.level = 18;
        v1.zone = 3;
        v1.job = 2;
        v1.exp = 40;
        v1.hp = 150;
        v1.scrap = 30;
        v1.kills = 900;
        v1.defeats = 4;
        v1.coins_earned = 1234;
        v1.snacks_given = 6;
        v1.last_rpg_steps = 4200;
        v1.steps_day = 20261231;
        v1.athletics_xp = 700;
        for (auto& it : v1.inv) it.cat = legacy::kEmpty;
        v1.inv[0] = legacy::Item{legacy::kCatWeapon, 2, 0, 3};     // a Prototype pistol (equipped)
        v1.inv[1] = legacy::Item{legacy::kCatWeapon, 0, 2, 1};     // a Salvage beam blade
        v1.inv[2] = legacy::Item{legacy::kCatDataSnack, 1, 1, 0};  // a Data-Snack
        v1.inv[3] = legacy::Item{legacy::kCatCyberware, 3, 1, 9};  // cyberware -> scrap
        v1.weapon = 0;
        v1.cyber = 3;
        SaveData m;
        assert(ParseSave(&v1, sizeof(v1), m));
        assert(m.version == 3 && m.size == 320 && m.level == 18 && m.exp == 40 && m.hp == 150);
        assert(m.kills == 900 && m.defeats == 4 && m.coins_earned == 1234 && m.gifts_given == 6);
        assert(m.last_rpg_steps == 4200 && m.steps_day == 20261231 && m.athletics_xp == 700);
        assert(m.player_class == 0 && m.job_tier == 0 && strcmp(m.map_id, "hub_city") == 0);
        assert(m.ap == 17 * kApPerLevel && m.str == kBaseStat);
        assert(m.weapon == kNoItem);  // a Rare can't stay in a Novice's hand: it went to the bag
        int weapons = 0, rare = 0, snacks = 0;
        for (const InvSlot& it : m.inv) {
            if (it.key == kNoItem) continue;
            const v2::ItemId id = v2::ItemFromKey(it.key);
            if (v2::IsWeapon(id.cls)) {
                weapons++;
                if (id.cls == v2::ItemClass::kStriker && v2::RarityOfNum(id.num) == v2::Rarity::kRare) rare++;
            } else {
                snacks += it.count;
            }
        }
        assert(weapons == 2 && rare == 1 && snacks == 1 && m.scrap == 30 + 10);
        // The same blob through the SD frame.
        const std::vector<uint8_t> v1f = save_format::FrameBlob(&v1, sizeof(v1), save_format::kRpgBlobMagic);
        SaveData m2;
        assert(UnframeSave(v1f.data(), v1f.size(), m2) && memcmp(&m, &m2, sizeof(m)) == 0);
        // v2 -> v3 (the v1 base carries everything v3 keeps).
        legacy::SaveDataV2 v2s;
        memset(&v2s, 0, sizeof(v2s));
        memcpy(&v2s, &v1, sizeof(v1));
        v2s.version = 2;
        v2s.size = sizeof(v2s);
        v2s.inv[1] = legacy::Item{legacy::kCatWeapon, 0, 6, 0};  // salvage club, equipped below
        v2s.weapon = 1;
        SaveData m3;
        assert(ParseSave(&v2s, sizeof(v2s), m3));
        assert(m3.level == 18 && m3.kills == 900 && m3.weapon != kNoItem);  // a Common stays equipped
        assert(v2::ItemFromKey(m3.weapon).cls == v2::ItemClass::kVanguard);
        // v1-sized bytes with a v2 header (or the reverse) are rejected.
        v1.version = 2;
        assert(!ParseSave(&v1, sizeof(v1), m3));
        // Rule 55: fresh vs progress.
        assert(save_guard::IsFreshRpg(NewSave()));
        Engine walker;
        walker.FeedSteps(9000, 20270101);
        assert(walker.save().athletics_xp == 900 && save_guard::IsFreshRpg(walker.save()));
        assert(!save_guard::IsFreshRpg(m) && !save_guard::IsFreshRpg(s));
        using save_guard::Have;
        using save_guard::Pick;
        assert(save_guard::PickSave(Have::kProgress, Have::kProgress) == Pick::kNvs);
        assert(save_guard::PickSave(Have::kFresh, Have::kProgress) == Pick::kSd);
        assert(save_guard::PickSave(Have::kFresh, Have::kFresh) == Pick::kNvs);
        assert(save_guard::PickSave(Have::kNone, Have::kFresh) == Pick::kSd);
        assert(save_guard::PickSave(Have::kNone, Have::kNone) == Pick::kNew);
        assert(save_format::kMaxBlob >= sizeof(SaveData));
        puts("save ok");
    }

    // ---- 5. spawn gates
    static void TestSpawns() {
        int safe = 0, hunt = 0;
        for (int z = 0; z < v2::kZones; z++) {
            const v2::MapZoneDef& zd = v2::kZoneDefs[z];
            Engine e;
            e.Seed(static_cast<uint32_t>(z + 11));
            SaveData s = At(120, PlayerClass::kNovice, 0, zd.id);
            e.Load(s);
            assert(e.zone() == z);
            for (int i = 0; i < 150; i++) e.Update(40);  // 6 s
            if (zd.is_safe_zone) {
                safe++;
                assert(!v2::CanSpawnMob(zd) && v2::CanSpawnNpc(zd));
                assert(e.mobs_alive() == 0 && e.npcs_active() > 0 && e.RollKillDrop() == -1);
                assert(e.layout().n_spawn == 0);
            } else {
                hunt++;
                assert(v2::CanSpawnMob(zd) && !v2::CanSpawnNpc(zd));
                assert(e.npcs_active() == 0 && e.mobs_alive() > 0 && e.layout().n_npc == 0);
                for (int i = 0; i < kMaxMobs; i++) {
                    const Mob& m = e.mob(i);
                    if (m.active) assert(m.level >= zd.min_lvl && m.level <= zd.max_lvl);
                }
            }
        }
        assert(safe == 7 && hunt == 23);
        // Travel rules: from a map only back to its camp or the hub; levels gate the rest.
        Engine e;
        e.Seed(4);
        assert(!e.CanTravel(ZoneIndex("map_2_1")));
        assert(e.Travel(ZoneIndex("map_1_1")) && !e.in_safe_zone());
        assert(!e.CanTravel(ZoneIndex("map_1_2")) && e.CanTravel(ZoneIndex("camp_1")) && e.CanTravel(0));
        assert(e.Travel(ZoneIndex("camp_1")) && e.in_safe_zone() && e.mobs_alive() == 0);
        puts("spawn ok");
    }

    // A simple fighter: walk to the nearest ground mob and attack it.
    static void Fight(Engine& e, int steps, std::vector<Event>* out, bool evade) {
        for (int t = 0; t < steps; t++) {
            int bd = 1 << 20;
            for (int i = 0; i < kMaxMobs; i++) {
                const Mob& m = e.mob(i);
                if (!m.active || !m.alive || m.y != kGroundY) continue;
                const int d = m.x / 1000 - e.player_x();
                if (abs(d) < abs(bd)) bd = d;
            }
            uint8_t h = 0;
            if (bd != (1 << 20)) {
                if (bd > 24) h = kHoldRight;
                else if (bd < -24) h = kHoldLeft;
                else {
                    if ((bd > 0) != (e.facing() == Facing::kRight)) h = bd > 0 ? kHoldRight : kHoldLeft;
                    e.PressButton(Press::kAttack);
                }
            }
            if (evade && e.evade_cooldown() == 0 && abs(bd) < 30) e.PressButton(Press::kEvade);
            e.SetHold(h);
            e.Update(20);
            CheckAnim(e.hero_anim());
            for (int i = 0; i < kMaxMobs; i++) CheckAnim(e.mob(i).anim);
            Event ev;
            while (e.TakeEvent(ev)) {
                if (ev.type == EventType::kHurt) assert(e.evade_ms() == 0);  // i-frames eat contact damage
                if (out) out->push_back(ev);
            }
        }
    }

    // ---- 6. physics, evade, respawn, loot, anim bounds
    static void TestPhysics() {
        // Jump in the hub (no mobs): up, then back onto the street.
        Engine e;
        e.Seed(5);
        assert(e.on_ground() && e.player_y() == kGroundY);
        e.PressButton(Press::kJump);
        int apex = kGroundY;
        for (int i = 0; i < 80; i++) {
            e.Update(20);
            apex = std::min(apex, e.player_y());
        }
        assert(apex < kGroundY - 40 && e.on_ground() && e.player_y() == kGroundY);
        // No double jump for a Novice; a tier 1 class gets one (higher apex).
        e.PressButton(Press::kJump);
        for (int i = 0; i < 15; i++) e.Update(20);
        e.PressButton(Press::kJump);
        int novice_apex = kGroundY;
        for (int i = 0; i < 80; i++) {
            e.Update(20);
            novice_apex = std::min(novice_apex, e.player_y());
        }
        Engine d;
        d.Seed(5);
        d.Load(At(10, PlayerClass::kStriker, 1, "hub_city"));
        d.PressButton(Press::kJump);
        for (int i = 0; i < 15; i++) d.Update(20);
        d.PressButton(Press::kJump);
        int double_apex = kGroundY;
        for (int i = 0; i < 80; i++) {
            d.Update(20);
            double_apex = std::min(double_apex, d.player_y());
        }
        assert(double_apex < novice_apex - 20);
        // The stall clamp: one huge frame advances at most kMaxFrameMs.
        const uint32_t t0 = e.tick_ms();
        e.Update(5000);
        assert(e.tick_ms() - t0 <= static_cast<uint32_t>(kMaxFrameMs));
        // Ladder up to the hub balcony, coyote jump off its edge, drop-through.
        Engine h;
        h.Seed(6);
        const MapLayout& L = h.layout();
        assert(L.n_ladder == 1 && L.n_plat == 2 && L.plat[1].one_way);
        for (int i = 0; i < 400 && h.player_x() < L.ladder[0].x - 2; i++) {
            h.SetHold(kHoldRight);
            h.Update(20);
        }
        h.SetHold(kHoldUp);
        bool climbed = false;
        for (int i = 0; i < 200 && h.standing_platform() != 1; i++) {
            h.Update(20);
            climbed = climbed || h.climbing();
        }
        assert(climbed && h.standing_platform() == 1 && h.player_y() == L.plat[1].y);
        // Drop through the one-way ledge: DOWN + JUMP.
        h.SetHold(kHoldDown);
        h.PressButton(Press::kJump);
        h.Update(20);
        h.SetHold(0);
        for (int i = 0; i < 100; i++) h.Update(20);
        assert(h.standing_platform() == 0 && h.player_y() == kGroundY);
        // Back up, walk off the right end, jump inside the coyote window.
        for (int i = 0; i < 400 && abs(h.player_x() - L.ladder[0].x) > 2; i++) {
            h.SetHold(h.player_x() < L.ladder[0].x ? kHoldRight : kHoldLeft);
            h.Update(20);
        }
        h.SetHold(kHoldUp);
        for (int i = 0; i < 200 && h.standing_platform() != 1; i++) h.Update(20);
        assert(h.standing_platform() == 1);
        h.SetHold(kHoldRight);
        for (int i = 0; i < 400 && h.on_ground(); i++) h.Update(20);
        assert(!h.on_ground() && h.vy() >= 0);
        h.PressButton(Press::kJump);  // within kCoyoteMs of leaving the ledge
        h.Update(20);
        assert(h.vy() < 0);
        // Evade: 0.35 s i-frames, 1.8 s cooldown, a second press doesn't restart it.
        Engine v;
        v.Seed(7);
        v.PressButton(Press::kEvade);
        v.Update(20);
        assert(v.evade_ms() == kEvadeIframeMs && v.evade_cooldown() == kEvadeCooldownMs);
        for (int i = 0; i < 5; i++) v.Update(20);
        v.PressButton(Press::kEvade);
        v.Update(20);
        assert(v.evade_ms() == kEvadeIframeMs - 6 * kStepMs);  // not restarted
        for (int i = 0; i < 20; i++) v.Update(20);
        assert(v.evade_ms() == 0 && v.evade_cooldown() > 0);
        // Fights: kills, respawn timers, dodges, loot magnet, anim bounds.
        Engine f;
        f.Seed(8);
        assert(f.Travel(ZoneIndex("map_1_1")));
        std::vector<Event> evs;
        Fight(f, 3000, &evs, true);
        int kills = 0, dodges = 0, loot = 0;
        for (const Event& ev : evs) {
            kills += ev.type == EventType::kKill;
            dodges += ev.type == EventType::kDodge;
            loot += ev.type == EventType::kLoot;
        }
        assert(kills >= 3 && dodges >= 1 && f.save().kills == static_cast<uint32_t>(kills));
        assert(loot == static_cast<int>(f.save().drops) && f.bag_used() >= 1);
        // A dead slot waits 4-8 s, then respawns (same slot, CanSpawnMob gate).
        Engine r;
        r.Seed(9);
        assert(r.Travel(ZoneIndex("map_1_1")));
        int dead = -1;
        for (int t = 0; t < 4000 && dead < 0; t++) {
            Fight(r, 1, nullptr, false);
            for (int i = 0; i < kMaxMobs; i++)
                if (r.mob(i).active && !r.mob(i).alive) dead = i;
        }
        assert(dead >= 0);
        const int wait = r.mob(dead).respawn_ms;
        assert(wait >= kMobRespawnMinMs - 40 && wait <= kMobRespawnMaxMs);
        r.SetHold(0);
        int waited = 0;
        while (!r.mob(dead).alive && waited < kMobRespawnMaxMs + kMobDeathMs + 200) {
            r.Update(20);
            waited += 20;
        }
        assert(r.mob(dead).alive && waited >= kMobRespawnMinMs - 100);
        puts("physics ok");
    }

    static void TestLoot() {
        // Magnet: a drop 50 px away flies in right after its bounce.
        Engine e;
        e.Seed(10);
        assert(e.Travel(ZoneIndex("map_1_1")));
        e.SpawnDrop(Key(v2::ItemClass::kConsumable, 4), e.player_x() + 50, kGroundY);
        int ms = 0;
        while (e.drops_active() > 0 && ms < 3000) {
            e.Update(20);
            ms += 20;
        }
        assert(e.drops_active() == 0 && ms <= kLootBounceMs + 600 && e.save().drops == 1);
        // Out of reach (300 px): it rests until the 2 s sweep, then comes.
        Engine far;
        far.Seed(10);
        assert(far.Travel(ZoneIndex("map_1_1")));
        far.SpawnDrop(Key(v2::ItemClass::kVanguard, 3), far.player_x() + 300, kGroundY);
        ms = 0;
        int rested_ms = 0;
        while (far.drops_active() > 0 && ms < 6000) {
            far.Update(20);
            ms += 20;
            if (far.drop(0).active && far.drop(0).state == kDropRest) rested_ms += 20;
        }
        assert(far.drops_active() == 0 && ms >= kLootSweepMs && ms < kLootSweepMs + 2500 && rested_ms > 500);
        // A full bag: the drop stays on the ground and says so once.
        Engine full;
        full.Seed(11);
        assert(full.Travel(ZoneIndex("map_1_1")));
        for (int i = 0; i < kInvSlots; i++) assert(full.AddItem(Key(v2::ItemClass::kGhost, 1 + i)) >= 0);
        assert(full.AddItem(Key(v2::ItemClass::kGhost, 50)) < 0 && !full.bag_has_room(Key(v2::ItemClass::kGhost, 50)));
        full.SpawnDrop(Key(v2::ItemClass::kGhost, 50), full.player_x() + 10, kGroundY);
        int bagfull = 0;
        for (int i = 0; i < 200; i++) {
            full.Update(20);
            Event ev;
            while (full.TakeEvent(ev)) bagfull += ev.type == EventType::kBagFull;
        }
        assert(full.drops_active() == 1 && bagfull == 1);
        // Salvage frees room for Common / Uncommon weapons only.
        assert(full.SalvageAll() == kInvSlots && full.bag_used() == 0);
        // Drop rolls use the map's region tier (rpg_loot_types.h); safe zones never drop.
        int counts[v2::kRarities] = {};
        Engine roll;
        roll.Seed(12);
        assert(roll.Travel(ZoneIndex("map_1_1")));
        int drops = 0;
        for (int i = 0; i < 20000; i++) {
            const int k = roll.RollKillDrop();
            if (k < 0) continue;
            drops++;
            counts[static_cast<int>(v2::RarityOfNum(v2::ItemFromKey(static_cast<uint16_t>(k)).num))]++;
        }
        assert(drops > 20000 * (kDropPct - 5) / 100 && drops < 20000 * (kDropPct + 5) / 100);
        assert(counts[0] > counts[1] && counts[1] > counts[2]);
        puts("loot ok");
    }

    // ---- render + cache
    static void TestRenderAndCache() {
        std::vector<uint16_t> pool(render::kProceduralPixels + 64, 0x5A5A);
        std::vector<uint16_t> frame(art::kLaneW * art::kLaneH + 64, 0x1234);
        render::LaneAssets a;
        render::FxList fx;
        fx.Clear();
        render::BuildProcedural(pool.data(), 0, a);
        for (int i = 0; i < 64; i++) assert(pool[render::kProceduralPixels + i] == 0x5A5A);
        for (int z = 0; z < v2::kZones; z += 5) {
            Engine e;
            e.Seed(static_cast<uint32_t>(z + 1));
            e.Load(At(120, PlayerClass::kCipher, 3, v2::kZoneDefs[z].id));
            render::RebuildZone(pool.data(), z, a);
            render::RebuildHero(pool.data(), e.cls(), e.tier(), Key(v2::ItemClass::kCipher, 99), a);
            for (int t = 0; t < 60; t++) {
                e.SetHold(t < 30 ? kHoldRight : kHoldLeft);
                if (t % 5 == 0) e.PressButton(Press::kAttack);
                e.Update(40);
                Event ev;
                while (e.TakeEvent(ev)) fx.OnEvent(ev, e);
                fx.Tick(40);
                render::ComposeLane(frame.data(), e, a, fx, static_cast<uint32_t>(t));
                const int cam = render::CameraX(e);
                assert(cam >= 0 && cam <= std::max(0, e.layout().width - art::kLaneW));
            }
            for (int i = 0; i < 64; i++) assert(frame[art::kLaneW * art::kLaneH + i] == 0x1234);
            std::set<uint16_t> colours(frame.begin(), frame.begin() + art::kLaneW * art::kLaneH);
            assert(colours.size() > 12);
        }
        Engine p;
        assert(render::PickHeroPose(p, 0) == art::HeroPose::kIdle0 && render::PickHeroPose(p, 12) == art::HeroPose::kIdle1);
        p.PressButton(Press::kEvade);
        p.Update(20);
        assert(render::PickHeroPose(p, 0) == art::HeroPose::kDash0);
        // Strips: frame n of an h x h strip.
        uint16_t strip[32 * 96];
        render::Img s;
        s.px = strip;
        s.w = 96;
        s.h = 32;
        s.stride = 96;
        const render::Img f2 = render::FrameOf(s, 2);
        assert(f2.w == 32 && f2.stride == 96 && f2.px == strip + 64);
        // Bounded cache core: budget, LRU, the keep window, priority order, failures.
        static int freed = 0;
        cache::SlotTable t([](void*, uint16_t*) { freed++; }, nullptr);
        static uint16_t bufs[64][4];
        assert(t.Request("/sdcard/rpg_assets/mobs/mob_1_1.bin", 0, false) == 0);
        assert(t.Request("/sdcard/rpg_assets/hero/h_novice.bin", 0, true) == 1);
        assert(t.Request("/sdcard/rpg_assets/mobs/mob_1_1.bin", 5, false) == 0);  // found, touched
        assert(t.NextToLoad() == 1);  // priority first
        assert(t.NextToLoad() == 0 && t.NextToLoad() == -1);
        assert(t.Commit(1, bufs[1], 64, 64, 10) && t.used_bytes() == 64 * 64 * 2);
        t.Fail(0);
        assert(t.StateOf("/sdcard/rpg_assets/mobs/mob_1_1.bin") == assets::LoadState::kMissing);
        assert(t.StateOf("/sdcard/rpg_assets/hero/h_novice.bin") == assets::LoadState::kReady);
        // Fill past the budget: the least recently used ready sprite goes, never one touched within kKeepMs.
        uint32_t now = 1000;
        for (int i = 0; i < 24; i++) {
            char path[64];
            snprintf(path, sizeof(path), "/sdcard/rpg_assets/items/w_van_%03d.bin", i + 1);
            const int slot = t.Request(path, now, false);
            assert(slot >= 0 && t.NextToLoad() == slot);
            t.Commit(slot, bufs[2 + i], 128, 128, now);
            assert(t.used_bytes() <= cache::kBudgetBytes);
            now += 600;
        }
        assert(t.evictions() > 0 && freed == t.evictions());
        const int keep = t.Request("/sdcard/rpg_assets/items/w_van_024.bin", now, false);
        assert(t.Get(keep) != nullptr && t.Get(keep)->state == assets::LoadState::kReady);
        // Colour key: transparent -> key, an opaque key-coloured pixel moves one step.
        uint16_t px[3] = {0x1111, 0xF81F, 0x2222};
        const uint8_t mask[1] = {0x40 | 0x20};  // pixel 1 and 2 opaque
        cache::ApplyMask(px, mask, 3, 0xF81F);
        assert(px[0] == 0xF81F && px[1] == 0xF81E && px[2] == 0x2222);
        // SD names.
        char path[64];
        assert(index::MobSpritePath(6, 3, path, sizeof(path)) && strcmp(path, "/sdcard/rpg_assets/mobs/mob_6_3.bin") == 0);
        assert(!index::MobSpritePath(0, 1, path, sizeof(path)) && !index::MobSpritePath(7, 1, path, sizeof(path)));
        assert(index::NpcSpritePath(3, path, sizeof(path)) && strcmp(path, "/sdcard/rpg_assets/npcs/npc_trainer.bin") == 0);
        assert(index::FramesOf(96, 32) == 3 && index::FramesOf(32, 32) == 1 && index::FramesOf(40, 32) == 1);
        puts("render ok");
    }

    int main() {
        TestEquipRules();
        TestAdvancement();
        TestHeroDesc();
        TestSave();
        TestSpawns();
        TestPhysics();
        TestLoot();
        TestRenderAndCache();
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


def _body(text, start, end):
    i = text.find(start)
    assert i >= 0, start
    j = text.find(end, i + len(start))
    return text[i:j if j >= 0 else len(text)]


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


class RpgPureTest(unittest.TestCase):
    def test_core_is_host_code(self):
        for name in ("rpg_types.h", "rpg_data.h", "rpg_engine.h", "rpg_engine.cc", "rpg_save.h", "rpg_save.cc",
                     "rpg_index.h", "rpg_sprite_cache.h", "rpg_render.h", "rpg_render.cc", "rpg_art_looks.h"):
            text = read(name)
            for banned in ("esp_", "lvgl", "lv_", "heap_caps", "ESP_LOG", "nvs_", "fopen"):
                self.assertNotIn(banned, text, "%s uses %s" % (name, banned))

    def test_spawn_gates_are_the_only_spawns(self):
        eng = read("rpg_engine.cc")
        spawn = _body(eng, "void Engine::SpawnMob(int slot) {", "\n}\n")
        self.assertIn("if (!v2::CanSpawnMob(zone_def())", spawn)
        enter = _body(eng, "void Engine::EnterZone(int zone, int spawn_x) {", "\n}\n")
        self.assertIn("if (v2::CanSpawnNpc(z)) {", enter)
        self.assertIn("if (v2::CanSpawnMob(z)) {", enter)
        self.assertEqual(eng.count("npcs_[i].active = true;"), 1)
        self.assertEqual(eng.count("m.active = true;"), 1)
        self.assertIn("v2::LootTierOf(zone_def())", eng)
        self.assertIn("v2::RollDrop(tier, wc, rng)", eng)

    def test_no_big_static_buffers(self):
        # Rule 5 of the request: maps / sheets never live in static RAM.
        for name in ("rpg_cache.cc", "rpg_cache.h", "rpg_page.cc", "rpg_render.cc", "rpg_sprite_cache.h"):
            text = read(name)
            self.assertIsNone(re.search(r"static\s+uint16_t\s+\w+\s*\[\s*\d{4,}", text), name)
        cache = read("rpg_cache.cc")
        self.assertIn("heap_caps_malloc(rpg::v2::kMapBytes, MALLOC_CAP_SPIRAM)", cache)
        self.assertIn("reader.ReadRow(y, map_px_ + y * rpg::v2::kMapW, rpg::v2::kMapW)", cache)
        self.assertIn("rpg::v2::ProbeSpriteFile(path, &hdr)", cache)
        self.assertIn("rpg::v2::LoadSpriteFile(path, &hdr, px, n, mask, m)", cache)
        self.assertIn("constexpr size_t kBudgetBytes = 320 * 1024;", read("rpg_sprite_cache.h"))

    def test_save_layout(self):
        save = read("rpg_save.h")
        self.assertIn("constexpr uint16_t kSaveVersion = 3;", save)
        self.assertIn('static_assert(sizeof(SaveData) == 320', save)
        self.assertIn('static_assert(sizeof(SaveDataV1) == 184', save)
        self.assertIn('static_assert(sizeof(SaveDataV2) == 256', save)
        parse = _body(read("rpg_save.cc"), "bool ParseSave(", "\n}\n")
        for case in ("version == 1 && len == sizeof(legacy::SaveDataV1)",
                     "version == 2 && len == sizeof(legacy::SaveDataV2)",
                     "version == kSaveVersion && len == sizeof(SaveData)"):
            self.assertIn(case, parse)
        # tama.sav stays v8.
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", read("tama_engine.h"))


class RpgWiringTest(unittest.TestCase):
    def setUp(self):
        self.display = read("cyberdeck_display.cc")
        self.board = read("cyberdeck_board.cc")
        self.page = read("rpg_page.cc")
        self.game = read("rpg_game.cc")
        self.behavior = read("anya_behavior.cc")
        self.mirror = read("save_mirror.cc")

    def test_timer_and_sfx_gate(self):
        self.assertIn("rpg_page_.Build(pages_[kTabRpg]);", self.display)
        timer = _body(self.display, "void CyberdeckDisplay::UpdateRpgTimerLocked() {", "\n}\n")
        self.assertIn("lv_timer_pause(rpg_timer_);", timer)
        sfx = _body(self.display, "rpg_page_.SetSfx(", "\n    });\n")
        for gate in ("StateAllowsSfx", "music_audible", "SdVoice::GetInstance().IsPlaying()", ".dnd"):
            self.assertIn(gate, sfx)
        self.assertIn("eng.safehouse_accent()", self.display)  # display untouched: the shim stays

    def test_no_io_in_page(self):
        for banned in ("fopen", "nvs_", "fread", "SaveBlob", "MapReader"):
            self.assertNotIn(banned, self.page)
        on_drawer = _body(self.page, "void RpgPage::OnDrawer(lv_event_t* e) {", "\n}\n")
        self.assertNotIn("RebuildDrawer()", on_drawer)
        self.assertIn("dirty_ = true", on_drawer)
        self.assertIn("constexpr int kBtnW = 100, kBtnH = 44;", self.page)
        self.assertIn("kPanelX + 4 + kBtnW + 2", self.page)
        self.assertIn('{"ATK", "JUMP", "SKILL", "EVADE"}', self.page)
        # SD pixels are read under the cache lock, then the frame is composed.
        tick = _body(self.page, "void RpgPage::Tick() {", "\n}\n")
        self.assertLess(tick.index("RpgCache::GetInstance().Hold()"), tick.index("render::ComposeLane("))

    def test_game_glue(self):
        service = _body(self.game, "int RpgGame::Service(", "\nnamespace {")
        self.assertIn("tama::earn::kRpg", service)
        self.assertIn("save_wanted()", service)
        self.assertIn("SaveMirror::GetInstance().RequestRpg();", service)
        self.assertIn('constexpr const char* kNamespace = "rpg";', self.game)
        self.assertIn("save_guard::PickSave(nvs_have, sd_have)", self.game)
        self.assertIn("RpgGame::GetInstance().Load();", self.behavior)
        self.assertIn("RpgGame::GetInstance().Service(", self.behavior)
        self.assertIn("RpgGame::GetInstance().SetSdFallback", self.mirror)
        self.assertIn("RpgGame::GetInstance().FlushNow();", self.board)
        self.assertIn("RpgCache::GetInstance().StartPreload(sd);", self.board)

    def test_mcp(self):
        for tool in ('"self.rpg.get_status"', '"self.rpg.claim_chests"', '"self.rpg.action"'):
            self.assertEqual(self.board.count(tool), 1)
        self.assertIn("retired in RPG v2", self.game)
        for field in ("zone", "job", "tier", "level", "hp", "weapon", "care_buff_active", "assets_loaded",
                      "can_advance", "inventory"):
            self.assertIn('"%s"' % field, self.game)
        self.assertEqual(self.board.count('"self.screen.set_brightness"'), 0)

    def test_legacy_gone(self):
        self.assertFalse((BOARD / "rpg_v2_contract.cc").exists())
        for name in ("rpg_engine.h", "rpg_data.h", "rpg_game.cc", "rpg_page.cc"):
            text = read(name)
            for old in ("ClaimChests", "Safehouse(", "Weather", "LifeSkill", "Cook("):
                self.assertNotIn(old, text, "%s still uses %s" % (name, old))


class RpgFormatToolTest(unittest.TestCase):
    def test_check_cli(self):
        import rpg_v2_format as fmt
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "hero").mkdir()
            (root / "maps").mkdir()
            (root / "npcs").mkdir()
            good = fmt.encode_sprite(2, 2, [1, 2, 3, 4], [True, False, True, True])
            (root / "hero" / "h_novice.bin").write_bytes(good)
            (root / "hero" / "h_van_9.bin").write_bytes(good)       # a name the firmware never loads
            (root / "npcs" / "npc_trainer.bin").write_bytes(good[:-1])  # truncated
            (root / "maps" / "map_1_1.bin").write_bytes(bytes(fmt.MAP_BYTES))
            ok, problems = fmt.check_tree(str(root))
            self.assertEqual(ok, 2)
            self.assertEqual(len(problems), 2)
        self.assertIn("h_gho_3.bin", fmt.HERO_FILES)
        self.assertEqual(len(fmt.MOB_FILES), 18)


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
        paths += [ROOT / "scripts" / "convert_rpg_sprites.py", ROOT / "scripts" / "rpg_v2_format.py",
                  ROOT / "tools" / "tama_assets.py", ROOT / "docs" / "RPG_V2_ASSET_SPEC.md", Path(__file__)]
        return [p for p in paths if p.exists()]

    def test_no_franchise_names(self):
        for p in self._files():
            text = p.read_text(encoding="utf-8", errors="replace")
            low = text.lower()
            for term in _BANNED:
                self.assertTrue(term.lower() not in low, "%s mentions a franchise term (%s...)" % (p.name, term[:3]))

    def test_rpg_food_halal(self):
        for p in [BOARD / "rpg_data.h", BOARD / "rpg_engine.cc", BOARD / "rpg_page.cc", BOARD / "rpg_game.cc",
                  BOARD / "rpg_hero_art.h", BOARD / "rpg_save.cc"]:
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

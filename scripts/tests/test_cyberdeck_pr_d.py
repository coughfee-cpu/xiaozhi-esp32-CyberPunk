"""RPG v2 PR D host tests: the quest / skill block in rpg.sav v3's reserved
bytes (v1 / v2 / v3 migration, frame round trip, rule 55 fresh check), the four
class ladders (Lv 10 / 30 / 60, the safe-zone gates, the stat thresholds, the
AP reset), the 48 tier weapons (names, scaling, locks, melee / ranged, item
paths), the SP skill tree, the quest flow for every class and tier plus the
catalogue's references, the UI kit manifest and its fallback, the checker's
ui/ rules, and the wiring that keeps the drawer / tracker off the combat path."""

import os
import re
import shlex
import shutil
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

TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <set>
    #include <string>
    #include "rpg_engine.h"
    #include "rpg_progress.h"
    #include "rpg_render.h"
    #include "rpg_save.h"
    #include "rpg_ui_kit.h"
    #include "save_guard.h"

    using namespace rpg;
    namespace pg = rpg::progress;

    static SaveData At(int level, PlayerClass c, int tier, const char* map) {
        SaveData s = NewSave();
        s.level = static_cast<uint8_t>(level);
        s.player_class = static_cast<uint8_t>(c);
        s.job_tier = static_cast<uint8_t>(tier);
        memset(s.map_id, 0, sizeof(s.map_id));
        strncpy(s.map_id, map, sizeof(s.map_id) - 1);
        return s;
    }
    static uint16_t* StatPtr(SaveData& s, Stat st) {
        return st == Stat::kStr ? &s.str : st == Stat::kDex ? &s.dex : st == Stat::kInt ? &s.intel : &s.luk;
    }

    static void TestSaveBlock() {
        static_assert(sizeof(pg::Block) == sizeof(SaveData::reserved), "the block fills reserved exactly");
        static_assert(sizeof(SaveData) == 320 && kSaveVersion == 3, "no save bump in PR D");
        // A fresh save has no progress; a done quest, an active quest or a skill rank is progress.
        SaveData s = NewSave();
        assert(!pg::AnyProgress(s) && save_guard::IsFreshRpg(s));
        pg::MarkDone(s, 12);
        assert(pg::AnyProgress(s) && !save_guard::IsFreshRpg(s));
        // Round trip through the NVS blob and the SD frame (same ParseSave).
        pg::Block b = pg::Get(s);
        b.active_id[0] = 19;  // quest 18 active
        b.active_prog[0] = 7;
        b.tracked = 19;
        b.rank[0] = 2;
        b.skill_equip = 1;
        b.respecs = 1;
        b.repeats[3] = 9;
        pg::Put(s, b);
        SaveData back;
        assert(ParseSave(&s, sizeof(s), back));
        assert(memcmp(back.reserved, s.reserved, sizeof(s.reserved)) == 0);
        const std::vector<uint8_t> frame = FrameSave(s);
        SaveData sd;
        assert(UnframeSave(frame.data(), frame.size(), sd) && memcmp(sd.reserved, s.reserved, sizeof(s.reserved)) == 0);
        // Load clamps garbage: unknown / duplicate active ids, progress over count, bad ranks.
        SaveData bad = NewSave();
        pg::Block g;
        memset(&g, 0xFF, sizeof(g));
        pg::Put(bad, g);
        Engine e;
        e.Load(bad);
        const pg::Block c = e.progress();
        for (int i = 0; i < pg::kMaxActive; i++) {
            assert(c.active_id[i] <= pg::kQuestCount);
            if (c.active_id[i] != 0) assert(c.active_prog[i] <= pg::kQuests[c.active_id[i] - 1].count);
        }
        for (uint8_t r : c.rank) assert(r <= pg::kMaxRank);
        assert(c.tracked <= pg::kQuestCount && c.skill_equip <= pg::kNodes);
        // v1 / v2 blobs migrate with an empty block (nothing done, no skill ranks).
        legacy::SaveDataV1 v1;
        memset(&v1, 0, sizeof(v1));
        v1.magic = kSaveMagic;
        v1.version = 1;
        v1.size = sizeof(v1);
        v1.level = 12;
        for (auto& it : v1.inv) it.cat = legacy::kEmpty;
        SaveData m;
        assert(ParseSave(&v1, sizeof(v1), m) && m.version == 3 && m.level == 12);
        assert(!pg::AnyProgress(m));
        legacy::SaveDataV2 v2s;
        memset(&v2s, 0, sizeof(v2s));
        memcpy(&v2s, &v1, sizeof(v1));
        v2s.version = 2;
        v2s.size = sizeof(v2s);
        assert(ParseSave(&v2s, sizeof(v2s), m) && m.version == 3 && !pg::AnyProgress(m));
        // A PR B character already at tier 2 counts its tier 1 / 2 quests as done.
        Engine pb;
        pb.Load(At(40, PlayerClass::kCipher, 2, "hub_city"));
        assert(pb.QuestState(pg::AdvanceQuestOf(3, 1)) == pg::QState::kDone);
        assert(pb.QuestState(pg::AdvanceQuestOf(3, 2)) == pg::QState::kDone);
        assert(pb.QuestState(pg::AdvanceQuestOf(1, 1)) == pg::QState::kLocked);  // another class's path
        printf("save block ok\n");
    }

    static void TestLadders() {
        // The thresholds fit the AP a player earns (5 per level) with room to spare.
        for (int t = 1; t < kJobTiers; t++) {
            assert(pg::ApForTier(t) * 100 <= pg::ApAtLevel(kTierLevel[t]) * 40);
        }
        const char* zone_for[4] = {"", "hub_city", "camp_3", "camp_4"};
        for (int c = 1; c < kPlayerClasses; c++) {
            const PlayerClass pc = static_cast<PlayerClass>(c);
            for (int t = 1; t < kJobTiers; t++) {
                const int lv = kTierLevel[t];
                const PlayerClass have = t == 1 ? PlayerClass::kNovice : pc;
                const pg::AdvanceReq& req = pg::kAdvanceReq[t];
                auto ready = [&](int level, const char* map, bool quest, bool stats) {
                    SaveData s = At(level, have, t - 1, map);
                    if (quest) pg::MarkDone(s, pg::AdvanceQuestOf(c, t));
                    if (stats) {
                        uint16_t* p = StatPtr(s, pg::PrimaryOf(pc));
                        *p = static_cast<uint16_t>(req.primary - kTierMainStat[t - 1]);
                        if (req.secondary > 0) {
                            uint16_t* q = StatPtr(s, pg::SecondaryOf(pc));
                            *q = static_cast<uint16_t>(std::max<int>(*q, req.secondary));
                        }
                    }
                    Engine e;
                    e.Load(s);
                    return e;
                };
                assert(ready(lv - 1, zone_for[t], true, true).CanAdvance(pc) == AdvanceWhy::kLevel);
                assert(ready(lv, "map_1_1", true, true).CanAdvance(pc) != AdvanceWhy::kOk);
                if (t == 1) assert(ready(lv, "camp_1", true, true).CanAdvance(pc) == AdvanceWhy::kNotHub);
                assert(ready(lv, zone_for[t], false, true).CanAdvance(pc) == AdvanceWhy::kQuest);
                assert(ready(lv, zone_for[t], true, false).CanAdvance(pc) == AdvanceWhy::kStats);
                Engine ok = ready(lv, zone_for[t], true, true);
                const AdvanceChecklist k = ok.Checklist(pc);
                assert(k.why == AdvanceWhy::kOk && k.zone_ok && k.tier_next == t && k.level_need == lv);
                assert(k.primary_val >= k.primary_need && k.quest == pg::AdvanceQuestOf(c, t));
                assert(k.quest_state == pg::QState::kDone);
                assert(ok.Advance(pc) && ok.save().job_tier == t && ok.cls() == pc);
                // A class can't switch after tier 1.
                if (t >= 2) assert(ready(lv, zone_for[t], true, true).CanAdvance(PlayerClass::kGhost == pc ? PlayerClass::kVanguard : PlayerClass::kGhost) == AdvanceWhy::kBadClass);
            }
        }
        // AP reset: the first one is free, then 50 scrap; every spent point comes back.
        SaveData s = At(9, PlayerClass::kNovice, 0, "hub_city");
        s.ap = 40;
        Engine e;
        e.Load(s);
        for (int i = 0; i < 10; i++) assert(e.AddStat(Stat::kDex));
        assert(e.ap_spent() == 10 && e.save().ap == 30 && e.respec_cost() == 0);
        assert(e.ResetAp() && e.save().ap == 40 && e.save().dex == kBaseStat && e.ap_spent() == 0);
        assert(e.respec_cost() == pg::kRespecScrap);
        assert(e.AddStat(Stat::kStr));
        assert(!e.ResetAp() && e.save().ap == 39);  // no scrap
        SaveData rich = e.save();
        rich.scrap = 60;
        e.Load(rich);
        assert(e.ResetAp() && e.save().scrap == 10 && e.save().ap == 40);
        printf("ladders ok\n");
    }

    static void TestWeapons() {
        std::set<std::string> names;
        std::set<int> index;
        int per_tier[pg::kWeaponTiers] = {};
        for (int c = 0; c < v2::kWeaponClasses; c++) {
            const v2::ItemClass ic = static_cast<v2::ItemClass>(c);
            const PlayerClass pc = ClassForWeapon(ic);
            for (int n = 1; n <= v2::kItemsPerClass; n++) {
                const v2::ItemId id{ic, static_cast<uint8_t>(n)};
                const pg::WeaponInfo w = pg::WeaponInfoOf(id);
                assert(w.valid && w.index >= 0 && w.index < pg::kWeaponKinds);
                index.insert(w.index);
                char name[40];
                names.insert(pg::WeaponName(id, name, sizeof(name)));
                char path[v2::kPathMax];
                assert(v2::ItemPath(id, path, sizeof(path)));
                char want[24];
                snprintf(want, sizeof(want), "items/%s_%03d.bin", c == 0 ? "w_van" : c == 1 ? "w_str" : c == 2 ? "w_cip" : "w_gho", n);
                assert(strstr(path, want) != nullptr);
                assert(w.level == pg::kWeaponLevel[w.tier] && w.job_tier == pg::kWeaponJobTier[w.tier]);
                assert(w.main == pg::PrimaryOf(pc) && w.base_atk > 0);
                // Ranged classes: Striker 240 px, Cipher 210 px; melee classes stay melee.
                if (ic == v2::ItemClass::kStriker) assert(w.ranged && w.range == 240);
                if (ic == v2::ItemClass::kCipher) assert(w.ranged && w.range == 210);
                if (ic == v2::ItemClass::kVanguard || ic == v2::ItemClass::kGhost) assert(!w.ranged);
                // Locks: level first, then job tier.
                assert(pg::WeaponLockOf(w.level, w.job_tier, id) == pg::WeaponLock::kOk);
                if (w.level > 1) assert(pg::WeaponLockOf(w.level - 1, 3, id) == pg::WeaponLock::kLevel);  // tier met, level short
                if (w.job_tier > 0) assert(pg::WeaponLockOf(120, w.job_tier - 1, id) == pg::WeaponLock::kJobTier);
                if (n == v2::kRarityBands[w.tier].first) per_tier[w.tier]++;
            }
        }
        assert(index.size() == 48 && names.size() == 48);
        for (int t = 0; t < pg::kWeaponTiers; t++) assert(per_tier[t] == 4);
        // Higher tiers hit harder and scale more.
        for (int t = 1; t < pg::kWeaponTiers; t++) {
            const pg::WeaponInfo lo = pg::WeaponInfoOf(v2::ItemId{v2::ItemClass::kVanguard, static_cast<uint8_t>(v2::kRarityBands[t - 1].first)});
            const pg::WeaponInfo hi = pg::WeaponInfoOf(v2::ItemId{v2::ItemClass::kVanguard, static_cast<uint8_t>(v2::kRarityBands[t].first)});
            assert(hi.base_atk > lo.base_atk && hi.scale_pct > lo.scale_pct && hi.level > lo.level);
        }
        // The engine's equip lock: a tier 1 Vanguard can't wear a Mythic, a Lv 60 tier 3 can.
        PlayerState p;
        p.cls = PlayerClass::kVanguard;
        p.tier = 1;
        p.level = 20;
        const v2::ItemId mythic{v2::ItemClass::kVanguard, 97};
        assert(EquipLockWhy(p, mythic) == EquipWhy::kJobTier);  // the tier is named first
        p.tier = 3;
        assert(EquipLockWhy(p, mythic) == EquipWhy::kLevel);
        p.level = 60;
        assert(EquipLockWhy(p, mythic) == EquipWhy::kOk);
        assert(EquipLockWhy(p, v2::ItemId{v2::ItemClass::kGhost, 1}) == EquipWhy::kWrongClass);
        printf("weapons ok\n");
    }

    static void TestSkills() {
        for (int c = 0; c < kPlayerClasses; c++) {
            const PlayerClass pc = static_cast<PlayerClass>(c);
            for (int n = 0; n < pg::kNodes; n++) {
                const pg::SkillNode* node = pg::NodeOf(pc, n);
                if (node == nullptr) continue;
                if (node->prereq >= 0) {
                    const pg::SkillNode* pre = pg::NodeOf(pc, node->prereq);
                    assert(pre != nullptr && (pre->tier < node->tier || (pre->tier == node->tier && pre->level <= node->level)));
                }
            }
        }
        // Learn order on a Vanguard: tier and prerequisite locks, SP spent, equip, reset refunds.
        SaveData s = At(35, PlayerClass::kVanguard, 2, "hub_city");
        s.sp = 6;
        Engine e;
        e.Load(s);
        int locked_tier = -1, second = -1;
        for (int n = 0; n < pg::kNodes; n++) {
            const pg::SkillNode* node = pg::NodeOf(PlayerClass::kVanguard, n);
            if (node != nullptr && node->tier == 3) locked_tier = n;
            if (node != nullptr && node->prereq >= 0 && second < 0 && node->tier <= 2) second = n;
        }
        assert(locked_tier >= 0 && e.CanLearnSkill(locked_tier) == pg::LearnWhy::kTier);
        assert(second >= 0);
        const int pre = pg::NodeOf(PlayerClass::kVanguard, second)->prereq;
        if (!pg::NodeOf(PlayerClass::kVanguard, pre)->innate) {
            assert(e.CanLearnSkill(second) == pg::LearnWhy::kPrereq);
            assert(e.LearnSkill(pre));
        }
        assert(e.LearnSkill(second) && e.SkillRank(second) >= 1);
        const int spent = 6 - e.save().sp;
        assert(spent >= 1);
        // The innate class skill keeps the PR B numbers at rank 1.
        assert(e.active_skill().mult_pct == ClassOf(PlayerClass::kVanguard).skill.mult_pct ||
               e.active_skill_node() != -1);
        assert(e.ResetSkills() == spent && e.save().sp == 6);
        // No SP, no learning.
        SaveData z = At(35, PlayerClass::kVanguard, 2, "hub_city");
        z.sp = 0;
        Engine ez;
        ez.Load(z);
        for (int n = 0; n < pg::kNodes; n++) {
            const pg::LearnWhy w = ez.CanLearnSkill(n);
            assert(w != pg::LearnWhy::kOk);
        }
        printf("skills ok\n");
    }

    static void TestQuestFlow() {
        // The catalogue: 12 class quests, every giver stands in its zone, no alcohol NPC.
        int kinds[6] = {};
        for (int q = 0; q < pg::kQuestCount; q++) {
            const pg::QuestDef& d = pg::kQuests[q];
            kinds[static_cast<int>(d.kind)]++;
            assert(v2::kZoneDefs[d.zone].is_safe_zone);
            assert((v2::kZoneDefs[d.zone].npc_roles & kNpcRoleTable[d.giver].role) != 0);
            char text[72];
            assert(pg::ObjectiveText(q, text, sizeof(text))[0] != 0);
            assert(pg::RewardExp(q) > 0);
        }
        assert(kinds[0] == 12 && pg::kQuestCount >= 28 && pg::kQuestCount <= 48);
        // ! -> active -> ? -> done for every class and tier (engine accept / turn in, feed in between).
        for (int c = 1; c < kPlayerClasses; c++) {
            for (int t = 1; t < kJobTiers; t++) {
                const int q = pg::AdvanceQuestOf(c, t);
                const pg::QuestDef& d = pg::kQuests[q];
                assert(d.cls == c && d.tier == t && d.kind == pg::QuestKind::kAdvance);
                SaveData s = At(d.min_level, t == 1 ? PlayerClass::kNovice : static_cast<PlayerClass>(c), t - 1,
                                v2::kZoneDefs[d.zone].id);
                if (d.prereq >= 0) pg::MarkDone(s, d.prereq);
                Engine e;
                e.Load(s);
                assert(e.QuestState(q) == pg::QState::kAvailable);
                assert(e.NpcMarker(d.giver) == pg::Marker::kAvailable);
                assert(e.AcceptQuest(q) && e.QuestState(q) == pg::QState::kActive && e.tracked_quest() == q);
                assert(e.NpcMarker(d.giver) != pg::Marker::kNone && e.NpcMarker(d.giver) != pg::Marker::kReady);
                // Feed the goal through the pure path the engine uses.
                pg::Block b = e.progress();
                bool ready = false;
                const int zone = d.goal == pg::Goal::kKillZone ? d.a : 7;
                for (int i = 0; i < d.count; i++) pg::Feed(b, pg::QEvent::kKill, d.a, d.b, zone, 1, &ready);
                assert(ready);
                SaveData mid = e.save();
                pg::Put(mid, b);
                e.Load(mid);
                assert(e.QuestState(q) == pg::QState::kReady && e.NpcMarker(d.giver) == pg::Marker::kReady);
                const uint32_t exp0 = e.save().exp, lv0 = e.save().level;
                assert(e.TurnInQuest(q) && e.QuestState(q) == pg::QState::kDone);
                assert(e.save().exp != exp0 || e.save().level != lv0);
                assert(e.tracked_quest() != q);
            }
        }
        // Another class's advancement quest is never offered; too low a level locks it.
        Engine n;
        n.Load(At(8, PlayerClass::kNovice, 0, "hub_city"));
        for (int c = 1; c < kPlayerClasses; c++) assert(n.QuestState(pg::AdvanceQuestOf(c, 1)) == pg::QState::kAvailable);
        assert(n.QuestState(pg::AdvanceQuestOf(1, 2)) == pg::QState::kLocked);
        // Picking one tier 1 path closes the others.
        assert(n.AcceptQuest(pg::AdvanceQuestOf(2, 1)));
        assert(n.QuestState(pg::AdvanceQuestOf(1, 1)) == pg::QState::kLocked);
        assert(n.AbandonQuest(pg::AdvanceQuestOf(2, 1)));
        assert(n.QuestState(pg::AdvanceQuestOf(1, 1)) == pg::QState::kAvailable);
        // Four active slots; the wrong zone refuses; a repeatable comes back after turn-in.
        Engine h;
        SaveData hs = At(20, PlayerClass::kVanguard, 1, "hub_city");
        pg::MarkDone(hs, 0);
        h.Load(hs);
        int accepted = 0;
        for (int q = 12; q < pg::kQuestCount && accepted < 5; q++) {
            if (pg::kQuests[q].zone == 0 && h.QuestState(q) == pg::QState::kAvailable) accepted += h.AcceptQuest(q) ? 1 : 0;
        }
        assert(h.active_quests() <= pg::kMaxActive);
        const int rep = pg::kQuestCount - 6;
        assert(!h.AcceptQuest(rep));  // the medic stands in camp 1
        Engine r;
        r.Load(At(10, PlayerClass::kVanguard, 1, "camp_1"));
        assert(r.AcceptQuest(rep));
        pg::Block rb = r.progress();
        for (int i = 0; i < pg::kQuests[rep].count; i++) pg::Feed(rb, pg::QEvent::kKill, 1, 0, 7, 1, nullptr);
        SaveData rs = r.save();
        pg::Put(rs, rb);
        r.Load(rs);
        assert(r.TurnInQuest(rep) && r.QuestState(rep) == pg::QState::kAvailable && r.progress().repeats[0] == 1);
        printf("quests ok\n");
    }

    static void TestUiKit() {
        assert(uikit::kCount == 28);
        int bytes = 0;
        std::set<std::string> files;
        for (int i = 0; i < uikit::kCount; i++) {
            const uikit::Entry& en = uikit::kEntries[i];
            assert(strncmp(en.file, "ui/", 3) == 0 && files.insert(en.file).second);
            assert(en.max_w >= 1 && en.max_w <= 384 && en.max_h >= 1 && en.max_h <= 128);
            assert(uikit::IdOfFile(en.file) == i && uikit::FitsCap(i, en.max_w, en.max_h) && !uikit::FitsCap(i, en.max_w + 1, en.max_h));
            bytes += en.max_w * en.max_h * 2 + (en.max_w * en.max_h + 7) / 8;
        }
        assert(bytes <= uikit::kBudgetBytes);
        // The fallback: with no kit the HUD still draws (markers, pill, controls) and is deterministic.
        static uint16_t a[640 * 150], b[640 * 150];
        render::LaneAssets none;
        render::HudState hud;
        hud.quest_title = "Rat Control";
        hud.quest_prog = 3;
        hud.quest_count = 15;
        memset(a, 0, sizeof(a));
        memset(b, 0, sizeof(b));
        render::ComposeHud(a, hud, none);
        render::ComposeHud(b, hud, none);
        assert(memcmp(a, b, sizeof(a)) == 0);
        int painted = 0;
        for (int y = 0; y < 44; y++) for (int x = 232; x < 408; x++) painted += a[y * 640 + x] != 0;
        assert(painted > 200);  // the tracker pill is drawn without the kit
        // A 9-slice of a kit frame fills the target, keeps corners, never writes outside it.
        static uint16_t src[20 * 20];
        for (int i = 0; i < 400; i++) src[i] = static_cast<uint16_t>(0x1000 + i);
        render::Img img;
        img.px = src;
        img.w = img.h = img.stride = 20;
        static uint16_t f[100 * 60];
        memset(f, 0, sizeof(f));
        render::DrawNineSlice(f, 100, 60, img, 5, 10, 10, 80, 40, 3);
        assert(f[10 * 100 + 10] == src[0] && f[49 * 100 + 89] == src[19 * 20 + 19]);
        for (int y = 0; y < 60; y++) for (int x = 0; x < 100; x++) {
            const bool inside = x >= 10 && x < 90 && y >= 10 && y < 50;
            assert(inside || f[y * 100 + x] == 0);
            if (inside) assert(f[y * 100 + x] != 0);
        }
        printf("ui kit ok\n");
    }

    int main() {
        TestSaveBlock();
        TestLadders();
        TestWeapons();
        TestSkills();
        TestQuestFlow();
        TestUiKit();
        printf("pr d ok\n");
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
        out = subprocess.run([str(exe)], check=False, capture_output=True, text=True)
        assert out.returncode == 0, out.stdout[-1500:] + out.stderr[-1500:]
        test.assertIn(marker, out.stdout)


def read(name):
    return (BOARD / name).read_text(encoding="utf-8")


class PrDEngineTest(unittest.TestCase):
    def test_progression(self):
        _compile_and_run(self, TEST, "pr d ok")


class PrDCatalogueTest(unittest.TestCase):
    def test_no_alcohol_npc_and_no_future_hooks(self):
        src = read("rpg_progress.h")
        quests = src[src.index("inline constexpr QuestDef kQuests[]"):src.index("constexpr int kQuestCount")]
        self.assertNotIn("n_033", src)
        for word in ("fish", "farm", "harvest", "forge", "brew", "tavern", "inn", "ale", "beer", "wine", "house"):
            self.assertIsNone(re.search(r'"[^"]*\b%s\b[^"]*"' % word, quests, re.I), word)
        # The reserved PR F tiles are sliced but never wired.
        kit = read("rpg_ui_kit.h")
        for wired_off in ("pf_anvil", "pf_cauldron", "pf_sprout", "pf_dock"):
            line = next(l for l in kit.splitlines() if wired_off in l)
            self.assertIn("false", line)
        page = read("rpg_page.cc") + read("rpg_render.cc")
        for tile in ("kTileAnvil", "kTileCauldron", "kTileSprout", "kTileDock"):
            self.assertNotIn(tile, page)

    def test_quest_counts(self):
        src = read("rpg_progress.h")
        quests = src[src.index("inline constexpr QuestDef kQuests[]"):src.index("constexpr int kQuestCount")]
        counts = {k: len(re.findall(r"QK::%s\b" % k, quests)) for k in
                  ("kAdvance", "kGuide", "kStory", "kSide", "kBounty", "kRepeat")}
        self.assertEqual(counts["kAdvance"], 12)
        self.assertTrue(4 <= counts["kGuide"] <= 6)
        self.assertTrue(8 <= counts["kStory"] <= 10)
        self.assertGreaterEqual(counts["kSide"] + counts["kBounty"] + counts["kRepeat"], 10)
        self.assertTrue(28 <= sum(counts.values()) <= 48)


class PrDWiringTest(unittest.TestCase):
    def test_urgent_saves(self):
        eng = read("rpg_engine.cc")
        for fn in ("bool Engine::AcceptQuest", "bool Engine::TurnInQuest", "bool Engine::LearnSkill",
                   "bool Engine::ResetAp", "bool Engine::AbandonQuest"):
            start = eng.index(fn)
            body = eng[start:eng.index("\n}\n", start)]
            self.assertIn("save_wanted_ = true", body, fn)

    def test_drawer_pauses_and_cancels_input(self):
        page = read("rpg_page.cc")
        start = page.index("void RpgPage::SetDrawer(")
        body = page[start:page.index("\n}\n", start)]
        self.assertIn("input_.Cancel()", body)
        # The lane ignores touches while the drawer is open, and the quest pill opens the log on release.
        self.assertIn("if (self->drawer_open_) return;", page)
        self.assertIn("input_.TakeQuest()", page)

    def test_kit_loaded_once_off_the_frame_loop(self):
        cache = read("rpg_cache.cc")
        self.assertIn("void RpgCache::LoadUiKit()", cache)
        self.assertIn("MALLOC_CAP_SPIRAM", cache[cache.index("void RpgCache::LoadUiKit()"):])
        page = read("rpg_page.cc")
        tick = page[page.index("void RpgPage::Tick("):]
        for bad in ("fopen", "LoadSpriteFile", "heap_caps_malloc"):
            self.assertNotIn(bad, tick[:tick.index("\n}\n")], bad)

    def test_controls_layout_kept(self):
        ctl = read("rpg_controls.h")
        for rect in ("{0, 52, 124, 98}", "{412, 60, 76, 90}", "{488, 60, 76, 90}", "{564, 60, 76, 90}"):
            self.assertIn(rect, ctl.replace(",  ", ", "))
        self.assertIn("kQuestHit{232, 0, 176, 44}", ctl.replace(",  ", ", "))
        self.assertIn("static_assert(detail::LayoutValid()", ctl)


class PrDCheckerTest(unittest.TestCase):
    def test_ui_rules_match_the_firmware(self):
        import rpg_v2_format as f
        kit = read("rpg_ui_kit.h")
        entries = re.findall(r'\{"ui/([a-z_]+\.bin)",\s*(\d+),\s*(\d+)', kit)
        self.assertEqual(len(entries), 28)
        self.assertEqual({n: (int(w), int(h)) for n, w, h in entries}, f.UI_KIT_CAPS)
        # The slicer's table, read from its source (CI has no Pillow to import it).
        slicer = (ROOT / "scripts" / "slice_rpg_sheets.py").read_text(encoding="utf-8")
        rows = re.findall(r'\("ui/([a-z_]+\.bin)",\s*\([\d, ]+\),\s*\((\d+),\s*(\d+)\)', slicer)
        self.assertEqual({n: (int(w), int(h)) for n, w, h in rows}, f.UI_KIT_CAPS)

    def test_checker_accepts_and_rejects(self):
        import rpg_v2_format as f
        with tempfile.TemporaryDirectory() as tmp:
            ui = Path(tmp) / "ui"
            ui.mkdir()
            (ui / "ic_star.bin").write_bytes(f.encode_sprite(16, 16, [0] * 256, [1] * 256))
            (ui / "mk_avail.bin").write_bytes(f.encode_sprite(30, 30, [0] * 900, [1] * 900))
            (ui / "spare.bin").write_bytes(f.encode_sprite(4, 4, [0] * 16, [1] * 16))
            notes = []
            ok, problems = f.check_tree(tmp, notes)
            self.assertEqual(ok, 2)
            self.assertEqual(len(problems), 1)
            self.assertIn("mk_avail", problems[0])
            self.assertTrue(any("spare" in n for n in notes))

    def test_slicer_ui_profile(self):
        try:
            from PIL import Image, ImageDraw
        except ImportError:
            raise unittest.SkipTest("Pillow not installed")
        import slice_rpg_sheets as s
        import rpg_v2_format as f
        # A synthetic 1248 x 832 navy sheet with a gold frame and a round button.
        sheet = Image.new("RGB", (1248, 832), (28, 30, 43))
        d = ImageDraw.Draw(sheet)
        d.rectangle((60, 58, 520, 326), outline=(220, 180, 60), width=10)
        d.rectangle((70, 68, 510, 316), fill=(40, 48, 70))
        d.ellipse((710, 554, 810, 658), fill=(120, 120, 130))
        d.rectangle((752, 580, 768, 632), fill=(230, 230, 240))
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "kit.jpg"
            sheet.save(src, quality=85)
            ex = s.Exporter(Path(tmp), Path(tmp) / "out", False, 26, lambda *_: None)
            self.assertEqual(ex.ui_kit(src), 28)
            win = f.decode_sprite((Path(tmp) / "out" / "ui" / "win_frame.bin").read_bytes())
            self.assertEqual((win[0], win[1]), (160, 96))
            self.assertGreater(sum(win[3]), 160 * 96 // 2)  # the enclosed dark body stays opaque
            sword = f.decode_sprite((Path(tmp) / "out" / "ui" / "btn_sword.bin").read_bytes())
            self.assertLess(sum(sword[3]), 24 * 24)  # the button face is keyed away
            self.assertGreater(sum(sword[3]), 0)
            ok, problems = f.check_tree(str(Path(tmp) / "out"), [])
            self.assertEqual(problems, [])
            self.assertEqual(ok, 28)


if __name__ == "__main__":
    unittest.main()

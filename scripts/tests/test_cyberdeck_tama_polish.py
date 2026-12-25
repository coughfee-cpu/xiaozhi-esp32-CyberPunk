"""PR #37 host tests: sick-pose order (hurt -> sick -> idle + distress ->
built-in), festival dates, the grouped daily SHOP, save v6 migration, the
WC flush animation, supplements and accessories."""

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

POLISH_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <set>
    #include <vector>
    #include "save_format.h"
    #include "sprite_pose.h"
    #include "tama_art.h"
    #include "tama_engine.h"
    #include "tama_flush.h"
    #include "tama_season.h"
    #include "tama_shop.h"

    using namespace tama;
    using season::Festival;

    static void Settle(Engine& e) {
        Result ev;
        while (e.TakeEvent(ev)) {}
    }
    // A hatched, awake Stage III pet with money.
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
        Engine out;
        assert(out.Load(&s, sizeof(s)));
        return out;
    }
    static Engine With(const Engine& e, void (*edit)(PetState&)) {
        PetState s = e.state();
        edit(s);
        Engine out;
        assert(out.Load(&s, sizeof(s)));
        return out;
    }

    static void PoseTests() {
        using namespace pose;
        const uint32_t idle = Bit(kIdle0) | Bit(kIdle1);
        const uint32_t hurt = Bit(kHurt0) | Bit(kHurt1);
        const uint32_t sick = Bit(kSick0) | Bit(kSick1);
        // 1. hurt_0 / hurt_1 first, alternating, even with sick_* and idle present.
        Pick p = PickPetPose(idle | hurt | sick, kHappy, 0, true);
        assert(p.frame == kHurt0 && !p.distress);
        p = PickPetPose(idle | hurt | sick, kHappy, 1, true);
        assert(p.frame == kHurt1 && !p.distress);
        // One hurt frame alone stays on it.
        assert(PickPetPose(idle | Bit(kHurt1), kIdle0, 0, true).frame == kHurt1);
        assert(PickPetPose(idle | Bit(kHurt0), kIdle0, 1, true).frame == kHurt0);
        // 2. then sick_0 / sick_1.
        assert(PickPetPose(idle | sick, kIdle0, 0, true).frame == kSick0);
        assert(PickPetPose(idle | sick, kIdle0, 1, true).frame == kSick1);
        assert(PickPetPose(idle | Bit(kSick1), kIdle0, 0, true).frame == kSick1);
        // 3. then SD idle + distress (tint, wobble, skull).
        p = PickPetPose(idle, kEat0, 1, true);
        assert(p.frame == kIdle1 && p.distress);
        p = PickPetPose(Bit(kIdle0) | Bit(kHappy), kHappy, 1, true);
        assert(p.frame == kIdle0 && p.distress);
        // 4. built-in only without SD frames.
        p = PickPetPose(0, kIdle0, 0, true);
        assert(p.frame == -1 && !p.distress);
        // Sick never shows a happy / eating pose, even if present.
        assert(PickPetPose(idle | Bit(kHappy) | Bit(kEat0), kHappy, 0, true).frame == kIdle0);
        // Healthy: the wanted pose, else idle; hurt / sick frames unused.
        assert(PickPetPose(idle | hurt | Bit(kHappy), kHappy, 0, false).frame == kHappy);
        p = PickPetPose(idle | hurt | sick, kEat0, 1, false);
        assert(p.frame == kIdle1 && !p.distress);
        assert(PickPetPose(0, kHappy, 0, false).frame == -1);
        assert(PickPair(0, kHurt0, kHurt1, 0) == -1);
    }

    static void SeasonTests() {
        assert(season::FestivalOn(20261215) == Festival::kChristmas);
        assert(season::FestivalOn(20261220) == Festival::kChristmas);
        assert(season::FestivalOn(20261231) == Festival::kChristmas);
        assert(season::FestivalOn(20261214) == Festival::kNone);
        assert(season::FestivalOn(20270101) == Festival::kNewYear);
        assert(season::FestivalOn(20270107) == Festival::kNewYear);
        assert(season::FestivalOn(20270108) == Festival::kNone);
        assert(season::FestivalOn(20260217) == Festival::kLunarNewYear);  // table
        assert(season::FestivalOn(20270206) == Festival::kLunarNewYear);
        assert(season::FestivalOn(20300203) == Festival::kLunarNewYear);
        assert(season::FestivalOn(20260320) == Festival::kHariRaya);
        assert(season::FestivalOn(20280227) == Festival::kHariRaya);
        assert(season::FestivalOn(20261020) == Festival::kHalloween);
        assert(season::FestivalOn(20261025) == Festival::kHalloween);
        assert(season::FestivalOn(20261031) == Festival::kHalloween);
        assert(season::FestivalOn(20261101) == Festival::kNone);
        assert(season::FestivalOn(20261108) == Festival::kDeepavali);
        assert(season::FestivalOn(20271028) == Festival::kDeepavali);
        // Hari Raya windows overlap Lunar New Year in 2029 / 2030: nearest main day wins.
        assert(season::FestivalOn(20290213) == Festival::kLunarNewYear);  // both main days
        assert(season::FestivalOn(20290216) == Festival::kHariRaya);
        assert(season::FestivalOn(20300204) == Festival::kHariRaya);
        // Unsynced clock / garbage / ordinary days.
        assert(season::FestivalOn(0) == Festival::kNone);
        assert(season::FestivalOn(20261399) == Festival::kNone);
        assert(season::FestivalOn(20260615) == Festival::kNone);
        assert(season::FestivalOn(20260905) == Festival::kNone);
        assert(std::strcmp(season::FestivalId(Festival::kChristmas), "christmas") == 0);
        assert(std::strcmp(season::FestivalId(Festival::kNone), "none") == 0);
        // Festival rooms + accessories line up with the festivals.
        for (int f = 1; f <= season::kFestivals; f++) {
            assert(FestivalRoom(f) == kBackgrounds + f - 1 && FestivalRoom(f) < kRooms);
            const int acc = FestivalAccessory(f);
            assert(acc >= kWearables && acc < kAccItems && kAccTable[acc - kWearables].festival == f);
        }
        assert(FestivalRoom(0) < 0 && FestivalAccessory(0) < 0);
    }

    static void ShopTests() {
        shop::Owned none;
        for (int c = 0; c < shop::kCategories; c++) {
            for (int32_t d = 20260101; d < 20260131; d++) {
                const shop::Shelf a = shop::ShelfFor(static_cast<shop::Category>(c), shop::SeedDay(d, 0),
                                                     season::FestivalOn(d), none);
                const shop::Shelf b = shop::ShelfFor(static_cast<shop::Category>(c), shop::SeedDay(d, 0),
                                                     season::FestivalOn(d), none);
                assert(a.count >= 1 && a.count <= shop::kShelfSize);  // cap 5
                assert(a.count == b.count && std::memcmp(a.item, b.item, sizeof(a.item)) == 0);  // deterministic
                std::set<int> uniq(a.item, a.item + a.count);
                assert(static_cast<int>(uniq.size()) == a.count);
            }
        }
        // The stock rotates: over a week FOOD shows more than 5 different meals.
        std::set<int> seen;
        for (int32_t d = 20260601; d < 20260608; d++) {
            const shop::Shelf s = shop::ShelfFor(shop::Category::kFood, shop::SeedDay(d, 0), Festival::kNone, none);
            for (int i = 0; i < s.count; i++) {
                assert(s.item[i] >= 1 && s.item[i] < kMeals);  // never the free ration
                seen.insert(s.item[i]);
            }
        }
        assert(seen.size() > 5);
        // Santa Hat + the Christmas room are guaranteed Dec 15-31, featured first.
        for (int32_t d = 20261215; d <= 20261231; d++) {
            const shop::Shelf acc = shop::ShelfFor(shop::Category::kAcc, shop::SeedDay(d, 0), season::FestivalOn(d), none);
            assert(acc.featured == kWearables + static_cast<int>(AccKind::kSantaHat) && acc.item[0] == acc.featured);
            const shop::Shelf bg = shop::ShelfFor(shop::Category::kBg, shop::SeedDay(d, 0), season::FestivalOn(d), none);
            assert(bg.featured == FestivalRoom(1) && bg.item[0] == bg.featured);
        }
        // Outside a festival no seasonal item is ever sold.
        for (int32_t d = 20260601; d < 20260701; d++) {
            const shop::Shelf acc = shop::ShelfFor(shop::Category::kAcc, shop::SeedDay(d, 0), Festival::kNone, none);
            assert(acc.featured == -1);
            for (int i = 0; i < acc.count; i++) {
                assert(!IsAccessory(acc.item[i]) || kAccTable[acc.item[i] - kWearables].festival == 0);
            }
            const shop::Shelf bg = shop::ShelfFor(shop::Category::kBg, shop::SeedDay(d, 0), Festival::kNone, none);
            for (int i = 0; i < bg.count; i++) assert(bg.item[i] >= 1 && bg.item[i] < kBackgrounds);
        }
        // Owned rooms / wearables leave the shelf.
        shop::Owned all;
        all.bg = 0x3FF;
        all.wear = 0xFFFFFFFFu;
        all.acc = 0xFFFF;
        const shop::Shelf full = shop::ShelfFor(shop::Category::kBg, shop::SeedDay(20260601, 0), Festival::kNone, all);
        assert(full.count == 0);
        // No clock: the pet's age seeds it (still daily, deterministic).
        assert(shop::SeedDay(0, 1440 * 3) != shop::SeedDay(0, 1440 * 4));
        assert(shop::SeedDay(0, 1440 * 3) == shop::SeedDay(0, 1440 * 3 + 100));
        char name[40];
        shop::AccItemName(kWearables, name, sizeof(name));
        assert(std::strcmp(name, "Santa Hat") == 0);

        // Engine: buy only what is on the shelf (TamaGame checks OnShelf), keep
        // OWNED items equippable after they rotate out.
        Engine e = Pet();
        const int32_t xmas = 20261220, june = 20260610;
        const int santa = kWearables + static_cast<int>(AccKind::kSantaHat);
        assert(e.OnShelf(shop::Category::kAcc, santa, xmas));
        assert(!e.OnShelf(shop::Category::kAcc, santa, june));
        Result r = e.BuyWear(santa);
        assert(r.ok && e.owns_wear(santa) && e.state().credits == 5000 - kAccTable[0].price);
        assert(e.state().wear_equipped == santa);                     // buying puts it on
        assert(e.EquipWear(santa).ok && e.state().wear_equipped == -1);  // tapping it again takes it off
        assert(e.EquipWear(santa).ok && e.state().wear_equipped == santa);  // owned: equips after rotating out
        assert(!e.OnShelf(shop::Category::kAcc, santa, xmas));  // PR #40: owned gear lives under HOME
        // Rooms: festival room bought in season, equipped any time after.
        const int xroom = FestivalRoom(1);
        assert(e.BuyBackground(xroom).ok && e.owns_bg(xroom) && e.state().bg_auto == 0);
        assert(e.ShownRoom(june) == xroom);
        assert(e.EquipBackground(0).ok && e.ShownRoom(xmas) == 0);   // manual beats AUTO
        assert(e.SetRoomAuto(true).ok && e.ShownRoom(xmas) == xroom && e.ShownRoom(june) == 0);
        assert(e.ShownRoom(0) == 0);                                  // unsynced: normal room
        assert(e.ShownRoom(20261025) == FestivalRoom(5));             // AUTO shows unowned festival rooms too
        assert(!e.EquipBackground(FestivalRoom(6)).ok);               // not owned
        assert(!e.EquipWear(kWearables + 1).ok);                      // not owned
        // Extra meals / snacks: bought into their own inventory, eaten from it.
        assert(e.BuyFood(kFoods + 2).ok && e.meal_count(kFoods + 2) == 1);
        assert(e.BuySnack(kFoods + 1).ok && e.snack_count(kFoods + 1) == 1);
    }

    static void SuppTests() {
        Engine e = Pet();
        for (int i = 0; i < kSupps; i++) assert(e.BuySupp(i).ok && e.supp_count(i) == 1);
        assert(!e.UseSupp(kSupps).ok && !e.UseSupp(-1).ok);
        // Balm needs a sick pet; it cures.
        assert(!e.UseSupp(static_cast<int>(SuppEffect::kBalm)).ok);
        e = With(e, [](PetState& s) { s.sick = 1; s.dp = 2; s.strength = 0; s.effort = 0; s.happy = 1; s.hunger = 1; });
        assert(e.UseSupp(static_cast<int>(SuppEffect::kBalm)).ok && !e.state().sick && e.supp_count(5) == 0);
        assert(e.UseSupp(static_cast<int>(SuppEffect::kStamina)).ok && e.state().dp == 4);
        assert(e.UseSupp(static_cast<int>(SuppEffect::kElectrolyte)).ok && e.state().dp == 5 && e.state().happy == 2);
        assert(e.UseSupp(static_cast<int>(SuppEffect::kStrength)).ok && e.state().strength == 1);
        const int w = e.state().weight;
        assert(e.UseSupp(static_cast<int>(SuppEffect::kProtein)).ok && e.state().effort == 1 && e.state().weight == w + 1);
        assert(e.UseSupp(static_cast<int>(SuppEffect::kVitamin)).ok && e.state().hunger == 2 && e.state().happy == 3);
        assert(!e.UseSupp(0).ok);  // used up
        // Asleep: refused.
        Engine z = With(Pet(), [](PetState& s) { s.supp_inv[1] = 1; s.dp = 1; s.sleep = 1; });
        assert(!z.UseSupp(1).ok && z.supp_count(1) == 1);
        // No pork, gelatin or alcohol anywhere on the menu.
        const char* bad[] = {"pork", "bacon", "ham", "gelatin", "gel", "beer", "wine", "sake", "rum", "lard"};
        auto lower = [](const char* in, char* out) {
            int i = 0;
            for (; in[i] && i < 63; i++) out[i] = static_cast<char>(in[i] >= 'A' && in[i] <= 'Z' ? in[i] + 32 : in[i]);
            out[i] = 0;
        };
        char buf[64];
        for (int f = 0; f < kMeals + kAllSnacks; f++) {
            lower(f < kMeals ? MealInfo(f).name : SnackInfo(f - kMeals).name, buf);
            for (const char* b : bad) {
                if (std::strcmp(b, "ham") == 0) {
                    // whole word only ("ham" must not trip on e.g. "champ")
                    const char* p = std::strstr(buf, "ham");
                    assert(p == nullptr || (p != buf && p[-1] != ' ' && p[-1] != '-'));
                } else {
                    assert(std::strstr(buf, b) == nullptr);
                }
            }
        }
    }

    static void FlushTests() {
        FlushAnim f;
        assert(!f.active() && f.piles() == 0 && f.phase() == FlushAnim::Phase::kIdle && !f.Step());
        f.Start(3);
        assert(f.active() && f.piles() == 3 && f.phase() == FlushAnim::Phase::kRise);
        int last_h = -1, last_front = -1, ends = 0, steps = 0, pile_x = 0;
        bool saw_sweep = false, saw_sparkle = false;
        while (f.active()) {
            const int h = f.WaterHeight(14);
            assert(h >= 0 && h <= 14);
            if (f.phase() == FlushAnim::Phase::kRise) { assert(h > last_h); last_h = h; }
            if (f.phase() == FlushAnim::Phase::kSweep) {
                saw_sweep = true;
                assert(h == 14 && f.FrontX(400) > last_front && f.piles() == 3);
                last_front = f.FrontX(400);
                const int px = f.PileX(300, 400, 24);
                assert(px >= 300 && px >= pile_x);  // piles only move right
                pile_x = px;
            }
            if (f.phase() == FlushAnim::Phase::kSparkle) { saw_sparkle = true; assert(f.piles() == 0); }
            ends += f.Step() ? 1 : 0;
            steps++;
            assert(steps <= FlushAnim::kTotalTicks);
        }
        assert(saw_sweep && saw_sparkle && ends == 1 && steps == FlushAnim::kTotalTicks);
        assert(last_front >= 400 && pile_x >= 400 - 12);  // swept off the right edge
        f.Start(99);
        assert(f.piles() == FlushAnim::kMaxPiles);
        f.Stop();
        assert(!f.active());

        // Engine: WC sets flush = piles and clears the poop at once; DEEP CLEAN cures.
        Engine e = With(Pet(), [](PetState& s) { s.poop = 3; });
        Result r = e.CleanPoop();
        assert(r.ok && r.flush == 3 && e.state().poop == 0);
        assert(!e.CleanPoop().ok);
        e = With(e, [](PetState& s) { s.poop = 2; s.sick = 1; });
        r = e.CleanRoom();
        assert(r.ok && r.flush == 2 && e.state().poop == 0 && !e.state().sick);
        e = With(e, [](PetState& s) { s.sick = 1; });
        r = e.CleanRoom();
        assert(r.ok && r.flush == 0 && !e.state().sick);
    }

    static void SaveTests() {
        static_assert(kSaveVersion >= 6 && sizeof(PetStateV6) > sizeof(PetStateV5), "save v6");
        Engine p = Pet();
        PetState s = p.state();
        s.dp = 3;
        s.trophy_bits = 0x8 | 0x2;
        s.areas_cleared = 0x7F;
        s.credits = 777;
        s.wear_equipped = 4;
        s.wear_owned = 1u << 4;
        s.bg_owned = 0x5;
        s.bg_equipped = 2;
        // v5 blob (NVS and SD frame) -> v6 in place.
        PetStateV5 v5;
        std::memcpy(static_cast<void*>(&v5), &s, sizeof(v5));
        v5.version = 5;
        Engine m;
        assert(m.Load(&v5, sizeof(v5)));
        const PetState& n = m.state();
        assert(n.version == kSaveVersion && n.egg == s.egg && n.local == s.local && n.credits == 777);
        assert(n.dp == 3 && n.trophy_bits == (0x8 | 0x2) && n.areas_cleared == 0x7F && m.area_7_cleared());
        assert(n.wear_equipped == 4 && n.bg_equipped == 2 && n.bg_auto == 0);  // a chosen room stays manual
        assert(n.acc_owned == 0 && m.supp_count(0) == 0 && m.meal_count(kFoods) == 0 && m.snack_count(kFoods) == 0);
        std::vector<uint8_t> framed = save_format::FrameBlob(&v5, sizeof(v5));
        const uint8_t* payload = nullptr;
        size_t len = 0;
        assert(save_format::UnframeBlob(framed.data(), framed.size(), &payload, &len) && len == sizeof(PetStateV5));
        Engine sd;
        assert(sd.Load(payload, len) && sd.state().dp == 3 && sd.state().areas_cleared == 0x7F);
        // The default room migrates to AUTO.
        v5.bg_equipped = 0;
        Engine a;
        assert(a.Load(&v5, sizeof(v5)) && a.state().bg_auto == 1);
        // v6 round trip keeps accessories, AUTO, inventories.
        Engine e = Pet();
        const int santa = kWearables;
        assert(e.BuyWear(santa).ok && e.state().wear_equipped == santa && e.BuySupp(2).ok && e.BuyFood(kFoods + 1).ok);
        assert(e.SetRoomAuto(false).ok);
        Engine rt;
        assert(rt.Load(&e.state(), sizeof(PetState)));
        assert(rt.state().wear_equipped == santa && rt.owns_wear(santa) && rt.supp_count(2) == 1);
        assert(rt.meal_count(kFoods + 1) == 1 && rt.state().bg_auto == 0);
        std::vector<uint8_t> f6 = save_format::FrameBlob(&e.state(), sizeof(PetState));
        assert(save_format::UnframeBlob(f6.data(), f6.size(), &payload, &len) && len == sizeof(PetState));
        Engine rt2;
        assert(rt2.Load(payload, len) && rt2.state().wear_equipped == santa);
        // Garbage v6 fields are clamped: unowned accessory / room fall back.
        PetState bad = e.state();
        bad.acc_owned = 0;
        bad.bg_equipped = 15;
        bad.bg_auto = 9;
        Engine c;
        assert(c.Load(&bad, sizeof(bad)));
        assert(c.state().wear_equipped == -1 && c.state().bg_equipped == 0 && c.state().bg_auto <= 1);
        // New egg: AUTO on.
        Engine fresh;
        fresh.ChooseEgg(1);
        assert(fresh.state().bg_auto == 1);
    }

    static void ArtTests() {
        static uint16_t room[art::kHabitatW * art::kHabitatH];
        static uint16_t base[art::kHabitatW * art::kHabitatH];
        for (int f = 1; f <= season::kFestivals; f++) {
            art::DrawFestival(room, art::kHabitatW, art::kHabitatH, f);
            std::memcpy(base, room, sizeof(room));
            art::FestivalOverlay(room, art::kHabitatW, art::kHabitatH, f, 7);
            // Each festival animates something (snow, fireworks, flames, bats, ...).
            bool changed = false;
            for (int t = 0; t < 30 && !changed; t++) {
                std::memcpy(room, base, sizeof(room));
                art::FestivalOverlay(room, art::kHabitatW, art::kHabitatH, f, static_cast<uint32_t>(t));
                changed = std::memcmp(room, base, sizeof(room)) != 0;
            }
            assert(changed);
        }
        // Accessories draw on the head anchor and fit the 32 x 32 sprite.
        static uint16_t spr[art::kSprite * art::kSprite];
        const art::Anchor a{16, 12, 7};
        for (int k = 0; k < kAccessories; k++) {
            art::DrawAccessory(spr, k, a);
            int px = 0;
            for (uint16_t v : spr) px += v != art::kKey;
            assert(px > 4);
        }
        // HeadAnchorOf finds the top of an SD frame.
        for (uint16_t& v : spr) v = art::kKey;
        for (int y = 10; y < 30; y++)
            for (int x = 12; x < 22; x++) spr[y * art::kSprite + x] = 0x1234;
        const art::Anchor h = art::HeadAnchorOf(spr, a);
        assert(h.hy - h.hr == 10 && h.hx == 17 && h.hr == 5);
        for (uint16_t& v : spr) v = art::kKey;
        const art::Anchor fb = art::HeadAnchorOf(spr, a);
        assert(fb.hx == a.hx && fb.hy == a.hy && fb.hr == a.hr);
        // SickTint keeps transparency and changes colours.
        uint16_t src[3] = {art::kKey, 0xF800, 0x001F}, dst[3];
        art::SickTint(dst, src, 3);
        assert(dst[0] == art::kKey && dst[1] != src[1] && dst[2] != src[2]);
    }

    int main() {
        PoseTests();
        SeasonTests();
        ShopTests();
        SuppTests();
        FlushTests();
        SaveTests();
        ArtTests();
        std::puts("tama polish ok");
        return 0;
    }
    """
)


class TamaPolishTest(unittest.TestCase):
    def test_polish(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "p.cc"
            src.write_text(POLISH_TEST)
            exe = Path(tmp) / "p"
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
                + [str(BOARD / f) for f in PURE] + ["-o", str(exe)],
                check=True,
            )
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("tama polish ok", out.stdout)


class TamaPolishWiringTest(unittest.TestCase):
    """Source checks for the LVGL / ESP side (not host-compiled)."""

    def setUp(self):
        self.page = (BOARD / "tama_page.cc").read_text(encoding="utf-8")
        self.page_h = (BOARD / "tama_page.h").read_text(encoding="utf-8")
        self.cache = (BOARD / "tama_cache.cc").read_text(encoding="utf-8")

    def test_sick_uses_sd_frames(self):
        # The old bypass is gone: sick pets go through sprite_pose.h.
        self.assertNotIn("!st_.sick &&", self.page)
        self.assertNotIn("sick ? nullptr : cache.pet", self.page)
        self.assertIn("pose::PickPetPose(cache.sprite_frames(0, species)", self.page)
        self.assertIn('"hurt_0", "hurt_1"', self.cache)
        self.assertIn('"sick_0", "sick_1"', self.cache)
        # Facing flip kept; the skull sits outside the 64 px sprite box.
        self.assertIn("MirrorFor(face_left_, pet_art_left_)", self.page)
        self.assertIn("x + kPetPx + 2", self.page)

    def test_converter_poses(self):
        tool = (ROOT / "tools" / "convert_tama_sprites.py").read_text(encoding="utf-8")
        self.assertIn('"hurt_0"', tool)
        self.assertIn('"sick_0", "sick_1"', tool)

    def test_fight_only_on_vs_screen(self):
        self.assertIn("bool fight_shown() const { return flow_.active() && screen_ == tama::Screen::kBattle; }",
                      self.page_h)
        self.assertIn("flow_.Stop();  // reached off-screen", self.page)

    def test_flush_is_timer_driven(self):
        self.assertIn("flush_.Start(ev.flush)", self.page)
        self.assertIn("flush_.Step()", self.page)
        self.assertIn("PlaySfx(Sfx::kFlush)", self.page)
        self.assertIn("PlaySfx(Sfx::kSparkle)", self.page)
        disp = (BOARD / "cyberdeck_display.cc").read_text(encoding="utf-8")
        self.assertIn("TamaPage::Sfx::kFlush", disp)
        self.assertIn("StateAllowsSfx", disp)  # same gating as every TAMA sound

    def test_shop_tabs(self):
        self.assertIn("void TamaPage::AddShopTabs()", self.page)
        self.assertIn("lv_obj_set_size(tab, 44, 34)", self.page)  # 44 px targets, rule 24
        self.assertIn("SEASON", self.page)
        # The tab click never rebuilds the panel inside its own callback.
        m = re.search(r"if \(action == kActShopCat\) \{(.*?)\n    \}", self.page, re.S)
        self.assertIsNotNone(m)
        self.assertIn("panel_dirty_ = true", m.group(1))
        self.assertNotIn("RebuildPanel", m.group(1))

    def test_no_franchise_names_in_new_files(self):
        banned = ("digimon", "bandai", "godzilla", "ver.20", "megahit")
        for name in ("tama_season.h", "tama_season.cc", "tama_shop.h", "tama_shop.cc", "tama_flush.h",
                     "sprite_pose.h", "tama_data.h", "tama_art.cc"):
            text = (BOARD / name).read_text(encoding="utf-8").lower()
            for word in banned:
                self.assertNotIn(word, text, f"{word} in {name}")

    def test_new_pure_files_stay_pure(self):
        for name in ("tama_season.h", "tama_season.cc", "tama_shop.h", "tama_shop.cc", "tama_flush.h",
                     "sprite_pose.h"):
            for line in (BOARD / name).read_text(encoding="utf-8").splitlines():
                if line.startswith("#include"):
                    self.assertNotIn("esp_", line, name)
                    self.assertNotIn("lvgl", line, name)
                    self.assertNotIn("freertos", line, name)


if __name__ == "__main__":
    unittest.main()

"""RPG v2 PR A host tests: the RPGS v1 sprite parser (round trip, corrupt
headers, file loading into caller buffers), the 640 x 150 map row streamer,
the safe-zone / hunting-ground world contract, the loot rarity roller and the
item path builder, cross-checked against the Python reference codec
(scripts/rpg_v2_format.py), plus .gitignore / docs / firmware wiring checks."""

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
sys.path.insert(0, str(ROOT / "scripts"))

import rpg_v2_format as fmt  # noqa: E402

V2_TEST = textwrap.dedent(
    r"""
    #include <cassert>
    #include <cstdio>
    #include <cstring>
    #include <string>
    #include <vector>
    #include "rpg_asset_paths.h"
    #include "rpg_loot_types.h"
    #include "rpg_sprite_bin.h"
    #include "rpg_world_defs.h"

    using namespace rpg::v2;

    static std::string Dir;
    static std::string P(const char* name) { return Dir + "/" + name; }

    static uint16_t Px(size_t i) { return static_cast<uint16_t>((i * 2654435761u) >> 7); }
    static bool Op(size_t i) { return i % 3 != 0; }

    static std::vector<uint8_t> Make(int w, int h) {
        std::vector<uint16_t> px(SpritePixelCount(w, h));
        std::vector<uint8_t> mask(SpriteMaskBytes(w, h), 0);
        for (size_t i = 0; i < px.size(); i++) {
            px[i] = Px(i);
            MaskSet(mask.data(), i, Op(i));
        }
        std::vector<uint8_t> out(SpriteFileBytes(w, h) + 4, 0xEE);
        const size_t n = EncodeSprite(w, h, px.data(), mask.data(), out.data(), out.size());
        assert(n == SpriteFileBytes(w, h));
        out.resize(n);
        return out;
    }

    static void RoundTrip() {
        const int sizes[][2] = {{1, 1}, {3, 3}, {17, 5}, {8, 8}, {24, 24}, {32, 32}, {128, 128}, {1, 128}};
        for (const auto& s : sizes) {
            const int w = s[0], h = s[1];
            std::vector<uint8_t> f = Make(w, h);
            assert(memcmp(f.data(), "RPGS", 4) == 0 && f[4] == 1 && f[5] == 0);
            assert(f[6] == (w & 0xFF) && f[7] == (w >> 8) && f[8] == (h & 0xFF) && f[9] == (h >> 8));
            // Pixel 0 little-endian right after the header.
            assert(f[10] == (Px(0) & 0xFF) && f[11] == (Px(0) >> 8));
            std::vector<uint16_t> px(SpritePixelCount(w, h));
            std::vector<uint8_t> mask(SpriteMaskBytes(w, h));
            SpriteHeader hdr;
            assert(DecodeSprite(f.data(), f.size(), &hdr, px.data(), px.size(), mask.data(), mask.size()) ==
                   BinError::kOk);
            assert(hdr.width == w && hdr.height == h && hdr.version == 1 && hdr.flags == 0);
            for (size_t i = 0; i < px.size(); i++) {
                assert(px[i] == Px(i));
                assert(MaskOpaque(mask.data(), i) == Op(i));
            }
            // MSB first: pixel 0 is bit 0x80 of the first mask byte (transparent here).
            assert((mask[0] & 0x80) == 0);
            if (px.size() > 1) assert((mask[0] & 0x40) != 0);
            // Unused bits of the last byte are written as 0.
            const size_t spare = mask.size() * 8 - px.size();
            if (spare) assert((mask.back() & ((1u << spare) - 1)) == 0);
        }
        // The C++ encoder's file for the Python cross-check.
        std::vector<uint8_t> f = Make(17, 5);
        FILE* out = fopen(P("cpp_17x5.bin").c_str(), "wb");
        fwrite(f.data(), 1, f.size(), out);
        fclose(out);
    }

    static BinError Dec(std::vector<uint8_t> f) {
        static uint16_t px[128 * 128];
        static uint8_t mask[128 * 128 / 8];
        SpriteHeader hdr;
        return DecodeSprite(f.data(), f.size(), &hdr, px, 128 * 128, mask, sizeof(mask));
    }

    static void Corrupt() {
        const std::vector<uint8_t> good = Make(5, 4);
        SpriteHeader hdr0;
        assert(Dec(good) == BinError::kOk);
        auto bad = good; bad[0] = 'X'; assert(Dec(bad) == BinError::kBadMagic);
        bad = good; bad[3] = 's'; assert(Dec(bad) == BinError::kBadMagic);
        bad = good; bad[4] = 2; assert(Dec(bad) == BinError::kBadVersion);
        bad = good; bad[4] = 0; assert(Dec(bad) == BinError::kBadVersion);
        bad = good; bad[5] = 1; assert(Dec(bad) == BinError::kBadFlags);
        bad = good; bad[6] = 0; bad[7] = 0; assert(Dec(bad) == BinError::kBadSize);  // 0 x 4
        bad = good; bad[8] = 0; bad[9] = 0; assert(Dec(bad) == BinError::kBadSize);  // 5 x 0
        bad = good; bad[6] = 0; bad[7] = 0; bad[8] = 0; bad[9] = 0; assert(Dec(bad) == BinError::kBadSize);
        bad = good; bad[6] = 0x81; bad[7] = 1; assert(Dec(bad) == BinError::kBadSize);  // w 385 (PR C: <= 384)
        bad = good; bad[8] = 129; assert(Dec(bad) == BinError::kBadSize);  // h 129
        bad = good; bad[8] = 0; bad[9] = 1; assert(Dec(bad) == BinError::kBadSize);  // h 256
        bad = good; bad[7] = 0xFF; assert(Dec(bad) == BinError::kBadSize);
        // Truncations: inside the header, the pixels and the mask.
        assert(ParseSpriteHeader(good.data(), 0, &hdr0) == BinError::kTruncated);
        for (size_t cut : {1u, 3u, 9u}) assert(Dec(std::vector<uint8_t>(good.begin(), good.begin() + cut)) == BinError::kTruncated);
        assert(Dec(std::vector<uint8_t>(good.begin(), good.begin() + 10 + 7)) == BinError::kTruncated);
        assert(Dec(std::vector<uint8_t>(good.begin(), good.end() - 1)) == BinError::kTruncated);
        bad = good; bad.push_back(0); assert(Dec(bad) == BinError::kTrailing);
        // A header claiming more than the data (pixels cut, mask gone).
        bad = good; bad[6] = 20; assert(Dec(bad) == BinError::kTruncated);
        // Null and small buffers.
        SpriteHeader hdr;
        uint16_t px[20];
        uint8_t mask[3];
        assert(DecodeSprite(nullptr, 30, &hdr, px, 20, mask, 3) == BinError::kNullBuffer);
        assert(DecodeSprite(good.data(), good.size(), nullptr, px, 20, mask, 3) == BinError::kNullBuffer);
        assert(DecodeSprite(good.data(), good.size(), &hdr, nullptr, 20, mask, 3) == BinError::kNullBuffer);
        assert(DecodeSprite(good.data(), good.size(), &hdr, px, 20, nullptr, 3) == BinError::kNullBuffer);
        assert(DecodeSprite(good.data(), good.size(), &hdr, px, 19, mask, 3) == BinError::kBufferSmall);
        assert(DecodeSprite(good.data(), good.size(), &hdr, px, 20, mask, 2) == BinError::kBufferSmall);
        assert(DecodeSprite(good.data(), good.size(), &hdr, px, 20, mask, 3) == BinError::kOk);
        assert(ParseSpriteHeader(good.data(), 10, &hdr) == BinError::kOk && hdr.width == 5 && hdr.height == 4);
        assert(ParseSpriteHeader(good.data(), 10, nullptr) == BinError::kNullBuffer);
        // Encoder refuses what the decoder would refuse.
        uint8_t out[64];
        assert(EncodeSprite(0, 4, px, mask, out, sizeof(out)) == 0);
        assert(EncodeSprite(385, 1, px, mask, out, sizeof(out)) == 0);
        assert(EncodeSprite(1, 129, px, mask, out, sizeof(out)) == 0);
        assert(EncodeSprite(5, 4, px, mask, out, 52) == 0);
        assert(EncodeSprite(5, 4, px, mask, out, 53) == 53);
        assert(EncodeSprite(5, 4, nullptr, mask, out, 64) == 0);
        for (int e = 0; e <= static_cast<int>(BinError::kIoError); e++) {
            assert(strcmp(BinErrorName(static_cast<BinError>(e)), "unknown") != 0);
        }
    }

    static void Files() {
        // Written by the Python reference encoder.
        SpriteHeader hdr;
        assert(ProbeSpriteFile(P("py_17x5.bin").c_str(), &hdr) == BinError::kOk);
        assert(hdr.width == 17 && hdr.height == 5);
        std::vector<uint16_t> px(85);
        std::vector<uint8_t> mask(11);
        assert(LoadSpriteFile(P("py_17x5.bin").c_str(), &hdr, px.data(), px.size(), mask.data(), mask.size()) ==
               BinError::kOk);
        for (size_t i = 0; i < 85; i++) assert(px[i] == Px(i) && MaskOpaque(mask.data(), i) == Op(i));
        assert(LoadSpriteFile(P("py_17x5.bin").c_str(), &hdr, px.data(), 84, mask.data(), 11) == BinError::kBufferSmall);
        assert(LoadSpriteFile(P("py_128.bin").c_str(), &hdr, px.data(), px.size(), mask.data(), mask.size()) ==
               BinError::kBufferSmall);
        assert(ProbeSpriteFile(P("py_128.bin").c_str(), &hdr) == BinError::kOk && hdr.width == 128);
        // Corrupt files on disk.
        assert(ProbeSpriteFile(P("bad_magic.bin").c_str(), &hdr) == BinError::kBadMagic);
        assert(ProbeSpriteFile(P("bad_version.bin").c_str(), &hdr) == BinError::kBadVersion);
        assert(ProbeSpriteFile(P("zero.bin").c_str(), &hdr) == BinError::kBadSize);
        assert(ProbeSpriteFile(P("huge.bin").c_str(), &hdr) == BinError::kBadSize);
        assert(ProbeSpriteFile(P("cut_pixels.bin").c_str(), &hdr) == BinError::kTruncated);
        assert(ProbeSpriteFile(P("cut_mask.bin").c_str(), &hdr) == BinError::kTruncated);
        assert(ProbeSpriteFile(P("trailing.bin").c_str(), &hdr) == BinError::kTrailing);
        assert(ProbeSpriteFile(P("empty.bin").c_str(), &hdr) == BinError::kTruncated);
        assert(LoadSpriteFile(P("cut_mask.bin").c_str(), &hdr, px.data(), px.size(), mask.data(), mask.size()) ==
               BinError::kTruncated);
        // Missing files and folders are normal results, never crashes.
        assert(ProbeSpriteFile(P("nope.bin").c_str(), &hdr) == BinError::kMissingFile);
        assert(ProbeSpriteFile("/no/such/rpg_assets/mobs/x.bin", &hdr) == BinError::kMissingFile);
        assert(LoadSpriteFile("/no/such/rpg_assets/items/c_001.bin", &hdr, px.data(), px.size(), mask.data(),
                              mask.size()) == BinError::kMissingFile);
        assert(ProbeSpriteFile(nullptr, &hdr) == BinError::kNullBuffer);
        assert(ReadSpriteHeader(nullptr, &hdr) == BinError::kNullBuffer);
    }

    static uint16_t MapPx(int x, int y) { return static_cast<uint16_t>(x * 7 + y * 131 + (x ^ y)); }

    static void Maps() {
        static uint16_t row[kMapW + 8];
        const std::string map = P("map_1_1.bin");
        for (int y : {0, 1, 74, 148, 149}) {
            for (auto& v : row) v = 0xBEEF;
            assert(ReadMapRow(map.c_str(), y, row, kMapW) == BinError::kOk);
            for (int x = 0; x < kMapW; x++) assert(row[x] == MapPx(x, y));
            for (int g = kMapW; g < kMapW + 8; g++) assert(row[g] == 0xBEEF);  // never writes past width
        }
        for (auto& v : row) v = 0xBEEF;
        assert(ReadMapRow(map.c_str(), 10, row, 1) == BinError::kOk && row[0] == MapPx(0, 10) && row[1] == 0xBEEF);
        assert(ReadMapRow(map.c_str(), -1, row, kMapW) == BinError::kBadSize);
        assert(ReadMapRow(map.c_str(), kMapH, row, kMapW) == BinError::kBadSize);
        assert(ReadMapRow(map.c_str(), 0, row, 0) == BinError::kBadSize);
        assert(ReadMapRow(map.c_str(), 0, row, kMapW + 1) == BinError::kBadSize);
        assert(ReadMapRow(map.c_str(), 0, nullptr, kMapW) == BinError::kNullBuffer);
        assert(ReadMapRow(nullptr, 0, row, kMapW) == BinError::kNullBuffer);
        assert(ReadMapRow(P("map_short.bin").c_str(), 0, row, kMapW) == BinError::kTruncated);
        assert(ReadMapRow(P("map_long.bin").c_str(), 0, row, kMapW) == BinError::kTrailing);
        assert(ReadMapRow(P("map_2_1.bin").c_str(), 0, row, kMapW) == BinError::kMissingFile);
        assert(ReadMapRow("/no/such/rpg_assets/maps/map_1_1.bin", 0, row, kMapW) == BinError::kMissingFile);
        // One open file, rows in any order (the streaming renderer's pattern).
        MapReader r;
        assert(!r.is_open() && r.ReadRow(0, row, kMapW) == BinError::kNullBuffer);
        assert(r.Open(map.c_str()) == BinError::kOk && r.is_open());
        for (int y = kMapH - 1; y >= 0; y -= 7) {
            assert(r.ReadRow(y, row, kMapW) == BinError::kOk);
            assert(row[0] == MapPx(0, y) && row[kMapW - 1] == MapPx(kMapW - 1, y));
        }
        assert(r.ReadRow(kMapH, row, kMapW) == BinError::kBadSize);
        assert(r.Open(P("map_short.bin").c_str()) == BinError::kTruncated && !r.is_open());
        r.Close();
        assert(!r.is_open());
    }

    static void World() {
        int hunts = 0, safes = 0;
        for (const MapZoneDef& z : kZoneDefs) {
            if (z.is_safe_zone) {
                safes++;
                assert(CanSpawnNpc(z) && !CanSpawnMob(z) && LootTierOf(z) == 0 && z.npc_roles != 0);
            } else {
                hunts++;
                assert(CanSpawnMob(z) && !CanSpawnNpc(z) && LootTierOf(z) == z.region_id && z.npc_roles == 0);
            }
            char path[kPathMax];
            assert(BackdropPath(z, path, sizeof(path)));
            assert(std::string(path) == std::string("/sdcard/rpg_assets/maps/") + z.id + ".bin");
            assert(ZoneById(z.id) == &z);
            printf("zone %s %d %d %d %d\n", z.id, z.region_id, z.is_safe_zone ? 1 : 0, z.min_lvl, z.max_lvl);
        }
        assert(hunts == 23 && safes == 7);
        assert(Hub().npc_roles == (kNpcMerchant | kNpcBlacksmith | kNpcAlchemist | kNpcClassTrainer |
                                   kNpcQuestElder | kNpcStorage | kNpcGuard));
        for (int r = 1; r <= kRegions; r++) {
            const MapZoneDef* c = CampOf(r);
            assert(c && c->npc_roles == (kNpcGateKeeper | kNpcFieldMedic | kNpcRegionMerchant));
            for (int n = 1; n <= Region(r)->maps; n++) {
                char id[16];
                snprintf(id, sizeof(id), "map_%d_%d", r, n);
                assert(HuntMap(r, n) == ZoneById(id));
            }
            assert(HuntMap(r, Region(r)->maps + 1) == nullptr && HuntMap(r, 0) == nullptr);
        }
        assert(HuntMap(0, 1) == nullptr && HuntMap(7, 1) == nullptr && HuntMap(6, 4) == nullptr);
        assert(CampOf(0) == nullptr && CampOf(7) == nullptr && Region(0) == nullptr && Region(7) == nullptr);
        assert(ZoneById("map_6_4") == nullptr && ZoneById(nullptr) == nullptr && ZoneById("") == nullptr);
        assert(std::string(HuntMap(6, 3)->name) == "Citadel Apex" && std::string(HuntMap(1, 1)->name) == "Outskirts Lane");
        // Every level 1..120 has somewhere to hunt.
        for (int lvl = 1; lvl <= kMaxLevel; lvl++) {
            bool any = false;
            for (const MapZoneDef& z : kZoneDefs) any |= CanSpawnMob(z) && lvl >= z.min_lvl && lvl <= z.max_lvl;
            assert(any);
        }
        char tiny[10];
        assert(!BackdropPath(Hub(), tiny, sizeof(tiny)) && tiny[0] == 0);
        assert(!AssetPath(tiny, sizeof(tiny), nullptr) && !AssetPath(tiny, sizeof(tiny), "/abs"));
    }

    struct Seq {  // injectable RNG: a fixed sequence
        const uint32_t* v; size_t n; size_t i = 0;
        uint32_t operator()() { return v[i++ % n]; }
    };

    static void Loot() {
        // Audit balance: weapon / consumable tables + the drop-kind split.
        assert(WeaponRarityForRoll(1, 0) == Rarity::kCommon && WeaponRarityForRoll(1, 8399) == Rarity::kCommon);
        assert(WeaponRarityForRoll(1, 8400) == Rarity::kUncommon && WeaponRarityForRoll(1, 9849) == Rarity::kUncommon);
        assert(WeaponRarityForRoll(1, 9850) == Rarity::kRare && WeaponRarityForRoll(1, 9989) == Rarity::kRare);
        assert(WeaponRarityForRoll(1, 9990) == Rarity::kEpic && WeaponRarityForRoll(1, 9999) == Rarity::kEpic);
        assert(WeaponRarityForRoll(6, 9999) == Rarity::kMythic && WeaponRarityForRoll(6, 9975) == Rarity::kMythic);
        assert(WeaponRarityForRoll(6, 9974) == Rarity::kLegendary);
        assert(WeaponRarityForRoll(1, 10000) == Rarity::kCommon);             // roll % 10000
        assert(WeaponRarityForRoll(0, 9999) == WeaponRarityForRoll(1, 9999));  // tiers clamp
        assert(WeaponRarityForRoll(99, 9999) == WeaponRarityForRoll(6, 9999));
        assert(ConsumableRarityForRoll(3, 9999) == Rarity::kEpic && ConsumableRarityForRoll(4, 9999) == Rarity::kMythic);
        for (int t = 1; t <= kTiers; t++) {
            int w[kRarities] = {}, c[kRarities] = {};
            for (uint32_t roll = 0; roll < kWeightTotal; roll++) {
                w[static_cast<int>(WeaponRarityForRoll(t, roll))]++;
                c[static_cast<int>(ConsumableRarityForRoll(t, roll))]++;
            }
            for (int r = 0; r < kRarities; r++) assert(w[r] == kWeaponWeights[t - 1][r] && c[r] == kConsumableWeights[t - 1][r]);
        }
        assert(DropKindForRoll(0) == DropKind::kConsumable && DropKindForRoll(5499) == DropKind::kConsumable);
        assert(DropKindForRoll(5500) == DropKind::kScrap && DropKindForRoll(7499) == DropKind::kScrap);
        assert(DropKindForRoll(7500) == DropKind::kWeapon && DropKindForRoll(9999) == DropKind::kWeapon);
        // Random drops follow the tables; higher tiers roll rarer weapons.
        double prev_rare = -1;
        for (int t = 1; t <= kTiers; t++) {
            LootRng drops(99u + t);
            const int N = 300000;
            int kinds[kDropKinds] = {}, wr[kRarities] = {}, weapons = 0;
            for (int i = 0; i < N; i++) {
                const KillDrop d = RollKillDrop(t, ItemClass::kCipher, drops);
                kinds[static_cast<int>(d.kind)]++;
                if (d.kind == DropKind::kScrap) continue;
                assert(ItemValid(d.id));
                const Rarity r = RarityOfNum(d.id.num);
                if (d.kind == DropKind::kWeapon) {
                    assert(d.id.cls == ItemClass::kCipher);
                    wr[static_cast<int>(r)]++;
                    weapons++;
                } else {
                    assert(d.id.cls == ItemClass::kConsumable && CanonicalItem(d.id).num == d.id.num);
                    if (t < 4) assert(r <= Rarity::kEpic);
                }
                if (t < 4) assert(!(d.kind == DropKind::kWeapon && r == Rarity::kMythic));
                if (t < 3) assert(!(d.kind == DropKind::kWeapon && r == Rarity::kLegendary));
            }
            for (int k = 0; k < kDropKinds; k++) {
                const double got = kinds[k] / double(N), want = kDropSplit[k] / double(kWeightTotal);
                assert(got > want - 0.01 && got < want + 0.01);
            }
            for (int r = 0; r < kRarities; r++) {
                const double got = wr[r] / double(weapons), want = kWeaponWeights[t - 1][r] / double(kWeightTotal);
                assert(got > want - 0.008 && got < want + 0.008);
            }
            const double rare = (wr[2] + wr[3] + wr[4] + wr[5]) / double(weapons);
            assert(rare > prev_rare);
            prev_rare = rare;
        }
        // Deterministic with an injected RNG.
        const uint32_t seq[] = {9999, 9850, 3};  // weapon, Rare (tier 1), num 56 + 3
        Seq s{seq, 3};
        KillDrop d = RollKillDrop(1, ItemClass::kStriker, s);
        assert(d.kind == DropKind::kWeapon && d.id.cls == ItemClass::kStriker && d.id.num == 59);
        const uint32_t seq2[] = {0, 0, 1};       // consumable, Common, HP
        Seq s2{seq2, 3};
        d = RollKillDrop(3, ItemClass::kStriker, s2);
        assert(d.kind == DropKind::kConsumable && d.id.cls == ItemClass::kConsumable && d.id.num == 1);
        const uint32_t seq3[] = {0, 0, 3};       // consumable, Common, MP
        Seq s3{seq3, 3};
        assert(RollKillDrop(3, ItemClass::kStriker, s3).id.num == 3);
        const uint32_t seq4[] = {5500};          // scrap: nothing else rolled
        Seq s4{seq4, 1};
        assert(RollKillDrop(2, ItemClass::kStriker, s4).kind == DropKind::kScrap && s4.i == 1);
        const uint32_t seq5[] = {9999, 0, 0};    // not a weapon class -> Vanguard
        Seq s5{seq5, 3};
        d = RollKillDrop(2, ItemClass::kConsumable, s5);
        assert(d.id.cls == ItemClass::kVanguard && d.id.num == 1);
        // Canonical consumables: 12 keys, one per rarity and HP / MP.
        const int want_hp[kRarities] = {1, 31, 56, 76, 89, 97}, want_mp[kRarities] = {3, 33, 57, 78, 90, 99};
        for (int r = 0; r < kRarities; r++) {
            assert(ConsumableNum(static_cast<Rarity>(r), false) == want_hp[r]);
            assert(ConsumableNum(static_cast<Rarity>(r), true) == want_mp[r]);
        }
        int distinct = 0;
        bool seen[kItemsPerClass + 1] = {};
        for (int n = 1; n <= kItemsPerClass; n++) {
            const ItemId c = CanonicalItem(ItemId{ItemClass::kConsumable, static_cast<uint8_t>(n)});
            assert(RarityOfNum(c.num) == RarityOfNum(n) && (c.num % 3 == 0) == (n % 3 == 0));
            if (!seen[c.num]) distinct++;
            seen[c.num] = true;
        }
        assert(distinct == 12);
        const ItemId wpn{ItemClass::kGhost, 42};
        assert(CanonicalItem(wpn).num == 42 && CanonicalItem(wpn).cls == ItemClass::kGhost);
        // Bands.
        assert(RarityOfNum(1) == Rarity::kCommon && RarityOfNum(30) == Rarity::kCommon);
        assert(RarityOfNum(31) == Rarity::kUncommon && RarityOfNum(96) == Rarity::kLegendary);
        assert(RarityOfNum(97) == Rarity::kMythic && RarityOfNum(100) == Rarity::kMythic);
        // Paths for all 500 items, keys round-trip.
        for (int k = 0; k < kItemCount; k++) {
            const ItemId it = ItemFromKey(k);
            assert(ItemValid(it) && ItemKey(it) == k);
            char path[kPathMax];
            assert(ItemPath(it, path, sizeof(path)));
            printf("item %s\n", path);
        }
        char buf[kPathMax];
        assert(!ItemPath(ItemId{ItemClass::kGhost, 0}, buf, sizeof(buf)) && buf[0] == 0);
        assert(!ItemPath(ItemId{ItemClass::kGhost, 101}, buf, sizeof(buf)) && buf[0] == 0);
        assert(!ItemPath(ItemId{static_cast<ItemClass>(7), 1}, buf, sizeof(buf)));
        assert(ItemKey(ItemId{ItemClass::kGhost, 0}) == -1 && !ItemValid(ItemFromKey(500)) && !ItemValid(ItemFromKey(-1)));
        char rel[19];
        assert(!ItemRelPath(ItemId{ItemClass::kVanguard, 100}, rel, sizeof(rel)) && rel[0] == 0);
        char rel2[20];
        assert(ItemRelPath(ItemId{ItemClass::kVanguard, 100}, rel2, sizeof(rel2)) &&
               std::string(rel2) == "items/w_van_100.bin");
        // The longest full path fits kPathMax.
        assert(ItemPath(ItemId{ItemClass::kVanguard, 100}, buf, sizeof(buf)) && strlen(buf) < kPathMax);
    }

    int main(int argc, char** argv) {
        assert(argc == 2);
        Dir = argv[1];
        RoundTrip();
        Corrupt();
        Files();
        Maps();
        World();
        Loot();
        puts("v2 ok");
        return 0;
    }
    """
)


def _px(i):
    return ((i * 2654435761) & 0xFFFFFFFF) >> 7 & 0xFFFF


def _op(i):
    return i % 3 != 0


def _sprite(w, h):
    n = w * h
    return fmt.encode_sprite(w, h, [_px(i) for i in range(n)], [_op(i) for i in range(n)])


def _write_fixtures(d):
    d = Path(d)
    good = _sprite(17, 5)
    (d / "py_17x5.bin").write_bytes(good)
    (d / "py_128.bin").write_bytes(_sprite(128, 128))
    small = _sprite(5, 4)
    (d / "bad_magic.bin").write_bytes(b"TMA1" + small[4:])
    (d / "bad_version.bin").write_bytes(small[:4] + b"\x02" + small[5:])
    (d / "zero.bin").write_bytes(small[:6] + struct.pack("<HH", 0, 4) + small[10:])
    (d / "huge.bin").write_bytes(small[:6] + struct.pack("<HH", 400, 4) + small[10:])
    (d / "cut_pixels.bin").write_bytes(small[:10 + 11])
    (d / "cut_mask.bin").write_bytes(small[:-1])
    (d / "trailing.bin").write_bytes(small + b"\0")
    (d / "empty.bin").write_bytes(b"")
    pix = [(x * 7 + y * 131 + (x ^ y)) & 0xFFFF for y in range(fmt.MAP_H) for x in range(fmt.MAP_W)]
    m = fmt.encode_map(pix)
    (d / "map_1_1.bin").write_bytes(m)
    (d / "map_short.bin").write_bytes(m[:-2])
    (d / "map_long.bin").write_bytes(m + b"\0\0")


def _run_cpp():
    compiler = shlex.split(os.environ.get("CXX", "c++"))
    if not compiler or shutil.which(compiler[0]) is None:
        raise unittest.SkipTest("requires a host C++17 compiler")
    with tempfile.TemporaryDirectory() as tmp:
        data = Path(tmp) / "sd"
        data.mkdir()
        _write_fixtures(data)
        src = Path(tmp) / "t.cc"
        src.write_text(V2_TEST)
        exe = Path(tmp) / "t"
        subprocess.run(compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                                   str(BOARD / "rpg_sprite_bin.cc"), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe), str(data)], check=True, capture_output=True, text=True).stdout
        if "v2 ok" not in out:
            raise AssertionError("native RPG v2 test did not finish")
        cpp_file = (data / "cpp_17x5.bin").read_bytes()
    return out, cpp_file


class RpgV2NativeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.out, cls.cpp_file = _run_cpp()

    def test_cpp_encoder_matches_python(self):
        self.assertEqual(self.cpp_file, _sprite(17, 5))
        w, h, pix, opq = fmt.decode_sprite(self.cpp_file)
        self.assertEqual((w, h), (17, 5))
        self.assertEqual(pix, [_px(i) for i in range(85)])
        self.assertEqual(opq, [_op(i) for i in range(85)])

    def test_item_paths_match_python(self):
        paths = [ln[5:] for ln in self.out.splitlines() if ln.startswith("item ")]
        want = [fmt.item_path(c, n) for c in ("vanguard", "striker", "cipher", "ghost", "consumable")
                for n in range(1, 101)]
        self.assertEqual(paths, want)
        self.assertEqual(paths[0], "/sdcard/rpg_assets/items/w_van_001.bin")
        self.assertEqual(paths[199], "/sdcard/rpg_assets/items/w_str_100.bin")
        self.assertEqual(paths[-1], "/sdcard/rpg_assets/items/c_100.bin")

    def test_zone_table_matches_python(self):
        zones = [ln.split()[1:] for ln in self.out.splitlines() if ln.startswith("zone ")]
        ids = [z[0] for z in zones]
        self.assertEqual(ids, fmt.SAFE_ZONE_IDS + fmt.HUNT_MAP_IDS)
        self.assertEqual(len(fmt.HUNT_MAP_IDS), 23)
        for zid, _region, safe, _lo, _hi in zones:
            self.assertEqual(safe == "1", zid in fmt.SAFE_ZONE_IDS)


class RpgV2PythonCodecTest(unittest.TestCase):
    def test_round_trip_and_rejects(self):
        data = _sprite(3, 3)
        self.assertEqual(len(data), 10 + 18 + 2)
        self.assertEqual(fmt.decode_sprite(data)[2], [_px(i) for i in range(9)])
        cases = {b"XPGS" + data[4:]: "bad magic", data[:4] + b"\x02" + data[5:]: "unsupported version",
                 data[:5] + b"\x01" + data[6:]: "unsupported flags", data[:-1]: "truncated",
                 data + b"\0": "trailing bytes", data[:6] + b"\x00\x00" + data[8:]: "bad size"}
        for blob, why in cases.items():
            with self.assertRaises(fmt.FormatError) as ctx:
                fmt.decode_sprite(blob)
            self.assertIn(why, str(ctx.exception))
        with self.assertRaises(fmt.FormatError):
            fmt.encode_sprite(385, 1, [0] * 385, [1] * 385)  # PR C: width up to 384 (hero strips)
        with self.assertRaises(fmt.FormatError):
            fmt.encode_sprite(1, 129, [0] * 129, [1] * 129)
        with self.assertRaises(fmt.FormatError):
            fmt.encode_map([0] * 10)
        with self.assertRaises(fmt.FormatError):
            fmt.item_filename("ghost", 101)
        self.assertEqual(fmt.item_filename("ghost", 7), "w_gho_007.bin")
        self.assertEqual(fmt.map_path("camp_3"), "/sdcard/rpg_assets/maps/camp_3.bin")
        self.assertEqual(fmt.rgb565(255, 255, 255), 0xFFFF)


class RpgV2RepoTest(unittest.TestCase):
    def test_gitignore_blocks_assets(self):
        lines = {ln.strip() for ln in (ROOT / ".gitignore").read_text().splitlines()}
        for entry in ("rpg_assets/", "*.bin", "*.rpgs", "loot_manifest.json", "rpg_sheets/", "sprite_dumps/"):
            self.assertIn(entry, lines)
        tracked = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True).stdout.split()
        for f in tracked:
            self.assertFalse(f.endswith(".rpgs") or f.endswith("loot_manifest.json") or "rpg_assets/" in f, f)

    def test_pure_and_wired(self):
        for name in ("rpg_sprite_bin.h", "rpg_sprite_bin.cc", "rpg_world_defs.h", "rpg_loot_types.h",
                     "rpg_asset_paths.h"):
            text = (BOARD / name).read_text()
            for banned in ("esp_", "lvgl", "lv_", "malloc", "heap_caps", "new ", "ESP_LOG"):
                self.assertNotIn(banned, text, "%s uses %s" % (name, banned))
        # PR B: the compile-only contract unit is gone; the engine / cache include the headers.
        self.assertFalse((BOARD / "rpg_v2_contract.cc").exists())
        wired = (BOARD / "rpg_engine.h").read_text() + (BOARD / "rpg_cache.cc").read_text()
        for inc in ("rpg_sprite_bin.h", "rpg_world_defs.h", "rpg_loot_types.h", "rpg_asset_paths.h"):
            self.assertIn('#include "%s"' % inc, wired)

    def test_spec_documented(self):
        spec = (ROOT / "docs" / "RPG_V2_ASSET_SPEC.md").read_text()
        for key in ("RPGS", "192,000", "MSB", "hub_city", "camp_1", "map_6_3", "w_van_001", "c_100",
                    "loot_manifest.json", "PR B", "PR C", "PR D", "CanSpawnMob"):
            self.assertIn(key, spec)
        self.assertTrue("RPG_V2_ASSET_SPEC.md" in (ROOT / "CLAUDE.md").read_text(), "CLAUDE.md must link the spec")


if __name__ == "__main__":
    unittest.main()

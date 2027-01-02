#ifndef CYBERDECK_RPG_SAVE_H
#define CYBERDECK_RPG_SAVE_H

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "rpg_types.h"

// [ RPG ] save, v3 since RPG v2 PR B. Its own store, never part of the
// [ TAMA ] blob (tama.sav stays v8): NVS namespace "rpg", blob "save",
// mirrored to /sdcard/save/rpg.sav as "RPSV" + length + CRC-32 + this blob
// (save_format::FrameBlob with kRpgBlobMagic; SaveMirror keeps the .tmp /
// .bak chain, CLAUDE.md rule 55). Pure C++, host-tested.
//
// Layout rule: a raw POD blob; each version has its own size, so ParseSave
// dispatches on (length, version) and never reinterprets foreign bytes.
//   v1 (Phase 4A, 184 bytes) and v2 (Phase 4B, 256 bytes) are frozen below
//   and migrated into v3: level, EXP, HP, scrap, lifetime counters and the
//   pedometer bookkeeping are kept, old weapons / Data-Snacks become v2 items,
//   cyberware and blueprints turn into scrap, the character restarts as a
//   Novice (job_tier 0) in hub_city with the AP of every level it had.
namespace rpg {

constexpr uint32_t kSaveMagic = 0x31475052;  // "RPG1" little-endian (all versions)
constexpr uint16_t kSaveVersion = 3;
constexpr int kInvSlots = 40;
constexpr uint16_t kNoItem = 0xFFFF;  // empty slot / nothing equipped
constexpr int kMapIdLen = 12;
constexpr uint16_t kBaseStat = 4;   // STR / DEX / INT / LUK of a new character
constexpr int kMaxStack = 99;       // consumables per bag slot

// ------------------------------------------------------------ frozen v1 / v2
namespace legacy {

constexpr int kJobs = 5;
constexpr int kInvSlots = 24;
constexpr uint8_t kEmpty = 0xFF;
enum : uint8_t { kCatWeapon = 0, kCatCyberware, kCatMaterial, kCatBlueprint, kCatDataSnack };
constexpr int kWeaponKinds = 8;
constexpr int kSnackKinds = 3;
constexpr int kRarities = 5;

struct Item {
    uint8_t cat;
    uint8_t rarity;
    uint8_t kind;
    uint8_t power;
};

// Version 1 (Phase 4A), frozen: never edit.
struct SaveDataV1 {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint8_t level;
    uint8_t zone;
    uint8_t job;
    uint8_t unlocked;
    uint8_t bosses;
    uint8_t weapon;       // inventory slot, kEmpty: bare hands
    uint8_t cyber;
    uint8_t pity;
    uint8_t job_tier[kJobs];
    uint8_t blueprints;
    uint8_t reserved0[2];
    uint32_t exp;
    uint16_t hp;
    uint16_t scrap;
    uint32_t kills;
    uint32_t elite_kills;
    uint32_t relics;
    uint32_t last_rpg_steps;
    int32_t steps_day;
    uint32_t athletics_xp;
    uint32_t patrols;
    uint32_t defeats;
    uint32_t coins_earned;
    uint32_t snacks_given;
    Item inv[kInvSlots];
    uint8_t reserved1[16];
};
static_assert(sizeof(SaveDataV1) == 184, "the v1 blob size is frozen");

// Version 2 (Phase 4B), frozen: v1 + life skills, aging, chests, Safehouse.
struct SaveDataV2 : SaveDataV1 {
    uint32_t life_xp[5];
    uint32_t age_s;
    uint32_t age_epoch;
    int32_t chest_day;
    uint16_t herbs;
    uint16_t chips;
    uint16_t plans;
    uint8_t chest_bits;
    uint8_t train_slot;
    int8_t safehouse[3];
    uint8_t chests_total;
    uint8_t reserved2[28];
};
static_assert(sizeof(SaveDataV2) == 256, "the v2 blob size is frozen");

}  // namespace legacy

// ------------------------------------------------------------------ v3
struct InvSlot {
    uint16_t key;    // v2::ItemKey 0..499, kNoItem = free
    uint8_t count;   // weapons 1, consumables 1..kMaxStack
    uint8_t flags;   // reserved (0)
};

struct SaveData {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint8_t level;          // 1..120
    uint8_t player_class;   // PlayerClass (kNovice while job_tier == 0)
    uint8_t job_tier;       // 0..3
    uint8_t facing;         // Facing (cosmetic)
    uint32_t exp;
    uint16_t hp;            // 0 = full
    uint16_t mp;            // 0 = full
    uint16_t ap;            // unspent ability points
    uint16_t sp;            // unspent skill points (kept for later PRs)
    uint16_t str;
    uint16_t dex;
    uint16_t intel;
    uint16_t luk;
    uint16_t weapon;        // equipped item key, kNoItem = unarmed
    uint16_t scrap;         // materials, 0..kMaxScrap
    char map_id[kMapIdLen]; // v2::MapZoneDef id, NUL-terminated ("hub_city" when invalid)
    uint32_t kills;
    uint32_t defeats;
    uint32_t coins_earned;  // lifetime credits sent to the shared wallet
    uint32_t gifts_given;   // consumables given to Anya
    uint32_t last_rpg_steps;  // pedometer reading already paid today
    int32_t steps_day;        // yyyymmdd of last_rpg_steps (0: no clock)
    uint32_t athletics_xp;    // +10 per 100 steps (passive: +1 max HP per 100)
    uint32_t drops;           // lifetime items picked up
    InvSlot inv[kInvSlots];
    uint8_t reserved[80];
};
static_assert(std::is_trivially_copyable_v<SaveData>, "SaveData is saved as a raw blob");
static_assert(sizeof(SaveData) == 320, "v3 blob: 320 bytes, no padding");

// A fresh character: Lv 1 Novice in hub_city, stats 4 / 4 / 4 / 4, empty bag.
SaveData NewSave();
// Validates magic / version / size and clamps every field into range (bad item
// keys free the slot, an invalid map goes to hub_city). v1 / v2 blobs are
// migrated (see above). False: not an RPG save (the caller starts a new one).
bool ParseSave(const void* blob, size_t len, SaveData& out);
// v1 / v2 -> v3 (public for tests; ParseSave calls it after the checks).
SaveData MigrateLegacy(const legacy::SaveDataV1& old);
// The microSD frame ("RPSV", length, CRC-32, blob).
std::vector<uint8_t> FrameSave(const SaveData& s);
bool UnframeSave(const uint8_t* data, size_t size, SaveData& out);

// Audit fix (NVS stall): a flash write pauses both CPU caches, and early
// levelling asked for one every few kills. Urgent saves (defeat, zone,
// advancement, stats, equip, gifts, salvage) go out on the next service tick;
// routine progress (kills, level-ups, pickups, potions, steps) at most once
// per kRoutineSaveMs. PWR power-off / shutdown flush (FlushNow) bypasses it.
// Pure; now_ms is any monotonic millisecond clock.
constexpr uint32_t kRoutineSaveMs = 30000;
constexpr uint32_t kCombatRoutineMs = 120000;  // PR #76
struct SaveThrottle {
    uint32_t last_ms = 0;
    bool wrote = false;
    // PR #76: while `combat` (a fight on screen) routine saves wait until the
    // last write is kCombatRoutineMs old: an NVS commit stalls both cores'
    // flash cache (LVGL render spikes). Urgent saves never wait.
    bool Due(bool urgent, bool routine, uint32_t now_ms, bool combat = false) const {
        if (urgent) return true;
        if (!routine) return false;
        if (!wrote) return !combat || now_ms >= kCombatRoutineMs;
        return now_ms - last_ms >= (combat ? kCombatRoutineMs : kRoutineSaveMs);
    }
    void Wrote(uint32_t now_ms) {
        last_ms = now_ms;
        wrote = true;
    }
};

// PR D.1 drawer save debounce: tapping AP / SP, skill binds, equips, salvage
// or quest toggles in the drawer used to write NVS + the SD mirror on every
// tap (8 writes in ~13 s). While the drawer is open those urgent saves wait
// until kDrawerIdleMs after the last drawer action; closing the drawer, an
// immediate save (knock-out, zone, advancement, turn-in) or FlushNow (power-
// off / shutdown) writes at once.
constexpr uint32_t kDrawerIdleMs = 2500;
struct DrawerSaveGate {
    bool open = false;
    bool flush = false;        // the drawer closed with a held save: write now
    uint32_t last_action_ms = 0;
    void Action(uint32_t now_ms) { last_action_ms = now_ms; }
    void SetOpen(bool o) {
        if (open && !o) flush = true;
        open = o;
    }
    // true: this urgent (non-immediate) save waits.
    bool Hold(bool urgent, bool immediate, uint32_t now_ms) const {
        if (!urgent || immediate || flush || !open) return false;
        return now_ms - last_action_ms < kDrawerIdleMs;
    }
    void Wrote() { flush = false; }
};

}  // namespace rpg

#endif  // CYBERDECK_RPG_SAVE_H

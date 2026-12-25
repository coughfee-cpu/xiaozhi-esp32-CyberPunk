#ifndef CYBERDECK_RPG_SAVE_H
#define CYBERDECK_RPG_SAVE_H

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "rpg_types.h"

// [ RPG ] save (Phase 4A, v2 since Phase 4B). Its own store, never part of the [ TAMA ] blob
// (tama.sav stays v8): NVS namespace "rpg", blob "save", mirrored to
// /sdcard/save/rpg.sav as "RPSV" + length + CRC-32 + this blob
// (save_format::FrameBlob with kRpgBlobMagic). Pure C++, host-tested.
// Layout rule (same as PetState): a raw POD blob; a layout change bumps
// kSaveVersion and ParseSave migrates the older size (copy, then set the new
// fields), never reinterpreting foreign bytes.
namespace rpg {

constexpr uint32_t kSaveMagic = 0x31475052;  // "RPG1" little-endian
constexpr uint16_t kSaveVersion = 2;  // v1: Phase 4A (SaveDataV1, migrated on load)
constexpr int kInvSlots = 24;
constexpr uint8_t kEmpty = 0xFF;  // Item::cat of a free slot, "nothing equipped"

struct Item {
    uint8_t cat;     // LootCat, kEmpty = free slot
    uint8_t rarity;  // Rarity
    uint8_t kind;    // weapon / cyberware / blueprint / snack kind (icon)
    uint8_t power;   // ATK (weapons) or HP / crit (cyberware)
};

// Version 1 (Phase 4A), frozen: never edit. v2 derives from it.
struct SaveDataV1 {
    uint32_t magic;
    uint16_t version;
    uint16_t size;
    uint8_t level;          // 1..kMaxLevel
    uint8_t zone;           // Zone the player stands in
    uint8_t job;            // Job
    uint8_t unlocked;       // zone bits the Metro has announced
    uint8_t bosses;         // zone bits whose boss fell
    uint8_t weapon;         // inventory slot, kEmpty: bare hands
    uint8_t cyber;          // inventory slot, kEmpty: none
    uint8_t pity;           // elite kills since the last Relic (0..kRelicPity-1)
    uint8_t job_tier[kJobs];  // tier reached per job, 1..3 (always 1 in Phase 4A)
    uint8_t blueprints;     // plans found (lifetime)
    uint8_t reserved0[2];
    uint32_t exp;
    uint16_t hp;
    uint16_t scrap;         // materials, 0..kMaxScrap
    uint32_t kills;
    uint32_t elite_kills;
    uint32_t relics;
    uint32_t last_rpg_steps;  // pedometer reading already paid today
    int32_t steps_day;        // yyyymmdd of last_rpg_steps (0: no clock)
    uint32_t athletics_xp;    // +10 per 100 steps
    uint32_t patrols;
    uint32_t defeats;
    uint32_t coins_earned;    // lifetime credits sent to the shared wallet
    uint32_t snacks_given;
    Item inv[kInvSlots];
    uint8_t reserved1[16];
};
static_assert(sizeof(SaveDataV1) == 184, "the v1 blob size is frozen");

// Version 2 (Phase 4B): v1 + life skills, aging, step chests, Safehouse.
// ParseSave copies a v1 blob into the base, then InitV2() sets every v2 field
// (never set v2 defaults before the copy).
constexpr int kLifeXpSlots = 5;  // Cooking .. Scavenging (Athletics stays athletics_xp)
constexpr int kSafeSlots = 3;
constexpr int8_t kNoPiece = -1;
struct SaveData : SaveDataV1 {
    uint32_t life_xp[kLifeXpSlots];
    uint32_t age_s;          // aged seconds (RTC time, bounded catch-up)
    uint32_t age_epoch;      // last RTC epoch credited to age_s (0: clock never valid)
    int32_t chest_day;       // yyyymmdd of chest_bits (0: no clock)
    uint16_t herbs;          // Bio-Botany harvest (Cooking)
    uint16_t chips;          // Tech/Modding parts (drone / specter drops)
    uint16_t plans;          // [ TAMA ] FURN pieces built from blueprints (bit = piece id)
    uint8_t chest_bits;      // 1k / 3k / 5k step chests claimed on chest_day
    uint8_t train_slot;      // LifeSkill trained by steps (+5 XP per 100 steps)
    int8_t safehouse[kSafeSlots];  // FURN piece per spot (left / back / right), kNoPiece
    uint8_t chests_total;    // lifetime chests (saturates at 255)
    uint8_t reserved2[28];
};
static_assert(std::is_trivially_copyable_v<SaveData>, "SaveData is saved as a raw blob");
static_assert(sizeof(SaveData) == 256, "v2 blob: 256 bytes, no padding (fits one small NVS blob)");

// A fresh character: Lv 1 Merc in Neon Alley, empty bag.
SaveData NewSave();
void InitV2(SaveData& s);  // v2 defaults (after copying a v1 blob)
// Validates magic / version / size and clamps every field into range (bad
// slot indices drop the equip, unknown item kinds free the slot). A v1 blob
// (184 bytes, version 1) is migrated: every v1 field kept, v2 fields set by
// InitV2(). False: not an RPG save (the caller starts a new one).
bool ParseSave(const void* blob, size_t len, SaveData& out);
// The microSD frame ("RPSV", length, CRC-32, blob).
std::vector<uint8_t> FrameSave(const SaveData& s);
bool UnframeSave(const uint8_t* data, size_t size, SaveData& out);

}  // namespace rpg

#endif  // CYBERDECK_RPG_SAVE_H

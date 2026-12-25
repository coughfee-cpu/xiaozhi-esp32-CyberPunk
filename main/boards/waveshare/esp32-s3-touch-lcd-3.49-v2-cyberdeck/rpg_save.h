#ifndef CYBERDECK_RPG_SAVE_H
#define CYBERDECK_RPG_SAVE_H

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include "rpg_types.h"

// [ RPG ] save (Phase 4A). Its own store, never part of the [ TAMA ] blob
// (tama.sav stays v8): NVS namespace "rpg", blob "save", mirrored to
// /sdcard/save/rpg.sav as "RPSV" + length + CRC-32 + this blob
// (save_format::FrameBlob with kRpgBlobMagic). Pure C++, host-tested.
// Layout rule (same as PetState): a raw POD blob; a layout change bumps
// kSaveVersion and ParseSave migrates the older size (copy, then set the new
// fields), never reinterpreting foreign bytes.
namespace rpg {

constexpr uint32_t kSaveMagic = 0x31475052;  // "RPG1" little-endian
constexpr uint16_t kSaveVersion = 1;
constexpr int kInvSlots = 24;
constexpr uint8_t kEmpty = 0xFF;  // Item::cat of a free slot, "nothing equipped"

struct Item {
    uint8_t cat;     // LootCat, kEmpty = free slot
    uint8_t rarity;  // Rarity
    uint8_t kind;    // weapon / cyberware / blueprint / snack kind (icon)
    uint8_t power;   // ATK (weapons) or HP / crit (cyberware)
};

struct SaveData {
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
    uint8_t job_tier[kJobs];  // tier reached per job (1 in Phase 4A)
    uint8_t blueprints;     // Phase 4B FURN hook: plans found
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
static_assert(std::is_trivially_copyable_v<SaveData>, "SaveData is saved as a raw blob");
static_assert(sizeof(SaveData) <= 512, "fits one small NVS blob");

// A fresh character: Lv 1 Merc in Neon Alley, empty bag.
SaveData NewSave();
// Validates magic / version / size and clamps every field into range (bad
// slot indices drop the equip, unknown item kinds free the slot). False: not
// an RPG save (the caller starts a new one).
bool ParseSave(const void* blob, size_t len, SaveData& out);
// The microSD frame ("RPSV", length, CRC-32, blob).
std::vector<uint8_t> FrameSave(const SaveData& s);
bool UnframeSave(const uint8_t* data, size_t size, SaveData& out);

}  // namespace rpg

#endif  // CYBERDECK_RPG_SAVE_H

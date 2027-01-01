#include "rpg_save.h"

#include <algorithm>
#include <cstring>

#include "rpg_data.h"
#include "save_format.h"

namespace rpg {

namespace {

void SetMap(SaveData& s, const char* id) {
    memset(s.map_id, 0, sizeof(s.map_id));
    strncpy(s.map_id, id, sizeof(s.map_id) - 1);
}

// Old Phase 4 weapon shapes -> a v2 weapon class (Pistol, Rifle, Beam Blade,
// Plasma Gun, Grenade, Wrench, Scrap Club, Slingshot).
constexpr v2::ItemClass kLegacyWeaponClass[legacy::kWeaponKinds] = {
    v2::ItemClass::kStriker, v2::ItemClass::kStriker, v2::ItemClass::kVanguard, v2::ItemClass::kCipher,
    v2::ItemClass::kCipher,  v2::ItemClass::kVanguard, v2::ItemClass::kVanguard, v2::ItemClass::kGhost,
};
// Old Salvage / Mil-Spec / Prototype / Black-Market / Relic -> Common .. Legendary.
constexpr uint8_t kLegacyScrap[legacy::kRarities] = {1, 3, 6, 10, 16};

int AddToBag(SaveData& s, uint16_t key, int count) {
    const v2::ItemId id = v2::ItemFromKey(key);
    if (!v2::IsWeapon(id.cls)) {  // consumables stack
        for (int i = 0; i < kInvSlots; i++) {
            if (s.inv[i].key == key && s.inv[i].count < kMaxStack) {
                const int add = std::min(count, kMaxStack - s.inv[i].count);
                s.inv[i].count = static_cast<uint8_t>(s.inv[i].count + add);
                count -= add;
                if (count == 0) return i;
            }
        }
    }
    for (int i = 0; i < kInvSlots && count > 0; i++) {
        if (s.inv[i].key != kNoItem) continue;
        const int add = v2::IsWeapon(id.cls) ? 1 : std::min(count, kMaxStack);
        s.inv[i] = InvSlot{key, static_cast<uint8_t>(add), 0};
        count -= add;
        if (count == 0) return i;
    }
    return -1;
}

void Clamp(SaveData& s) {
    s.magic = kSaveMagic;
    s.version = kSaveVersion;
    s.size = sizeof(SaveData);
    s.level = static_cast<uint8_t>(std::clamp<int>(s.level, 1, kMaxLevel));
    if (s.player_class >= kPlayerClasses) s.player_class = 0;
    if (s.job_tier >= kJobTiers) s.job_tier = kJobTiers - 1;
    // A Novice has no tier; a tier needs a class.
    if (s.job_tier == 0 || s.player_class == 0) {
        s.job_tier = 0;
        s.player_class = 0;
    }
    if (s.facing > 1) s.facing = 0;
    if (s.level >= kMaxLevel) {
        s.exp = 0;  // the cap has no next level (ExpToNext == 0)
    } else if (s.exp >= ExpToNext(s.level)) {
        s.exp = ExpToNext(s.level) - 1;
    }
    for (uint16_t* st : {&s.str, &s.dex, &s.intel, &s.luk}) *st = std::clamp<uint16_t>(*st, 1, kMaxStat);
    const int ap_max = (kMaxLevel - 1) * kApPerLevel;
    if (s.ap > ap_max) s.ap = static_cast<uint16_t>(ap_max);
    if (s.sp > kMaxLevel) s.sp = kMaxLevel;
    s.scrap = static_cast<uint16_t>(std::min<int>(s.scrap, kMaxScrap));
    s.map_id[kMapIdLen - 1] = 0;
    if (v2::ZoneById(s.map_id) == nullptr) SetMap(s, v2::Hub().id);
    for (auto& it : s.inv) {
        if (it.key == kNoItem) continue;
        const v2::ItemId id = v2::ItemFromKey(it.key);
        if (!v2::ItemValid(id) || it.count == 0) {
            it = InvSlot{kNoItem, 0, 0};
            continue;
        }
        it.count = static_cast<uint8_t>(v2::IsWeapon(id.cls) ? 1 : std::min<int>(it.count, kMaxStack));
        it.flags = 0;
    }
    const v2::ItemId w = v2::ItemFromKey(s.weapon);
    if (s.weapon != kNoItem && !(v2::ItemValid(w) && v2::IsWeapon(w.cls))) s.weapon = kNoItem;
}

}  // namespace

SaveData NewSave() {
    SaveData s;
    memset(&s, 0, sizeof(s));
    s.magic = kSaveMagic;
    s.version = kSaveVersion;
    s.size = sizeof(SaveData);
    s.level = 1;
    s.player_class = static_cast<uint8_t>(PlayerClass::kNovice);
    s.job_tier = 0;
    s.str = s.dex = s.intel = s.luk = kBaseStat;
    s.weapon = kNoItem;
    SetMap(s, v2::Hub().id);
    for (auto& it : s.inv) it = InvSlot{kNoItem, 0, 0};
    return s;
}

SaveData MigrateLegacy(const legacy::SaveDataV1& old) {
    SaveData s = NewSave();
    s.level = static_cast<uint8_t>(std::clamp<int>(old.level, 1, kMaxLevel));
    s.exp = old.exp;
    s.hp = old.hp;
    s.ap = static_cast<uint16_t>((s.level - 1) * kApPerLevel);  // stats restart: every level's AP to spend
    s.sp = static_cast<uint16_t>((s.level - 1) * kSpPerLevel);
    s.kills = old.kills;
    s.defeats = old.defeats;
    s.coins_earned = old.coins_earned;
    s.gifts_given = old.snacks_given;
    s.last_rpg_steps = old.last_rpg_steps;
    s.steps_day = old.steps_day;
    s.athletics_xp = old.athletics_xp;
    int scrap = old.scrap;
    uint16_t equipped = kNoItem;
    for (int i = 0; i < legacy::kInvSlots; i++) {
        const legacy::Item& it = old.inv[i];
        if (it.cat == legacy::kEmpty || it.rarity >= legacy::kRarities) continue;
        v2::ItemId id;
        if (it.cat == legacy::kCatWeapon && it.kind < legacy::kWeaponKinds) {
            const v2::NumBand b = v2::kRarityBands[it.rarity];  // Salvage..Relic -> Common..Legendary
            id.cls = kLegacyWeaponClass[it.kind];
            id.num = static_cast<uint8_t>(b.first + it.power % (b.last - b.first + 1));
        } else if (it.cat == legacy::kCatDataSnack && it.kind < legacy::kSnackKinds) {
            id.cls = v2::ItemClass::kConsumable;
            id.num = static_cast<uint8_t>(1 + it.kind);  // Common HP items
        } else {
            scrap += kLegacyScrap[it.rarity];  // cyberware / blueprints: no v2 item
            continue;
        }
        const uint16_t key = static_cast<uint16_t>(v2::ItemKey(id));
        if (i == old.weapon && it.cat == legacy::kCatWeapon) {
            equipped = key;  // placed below (a Novice keeps only a Common equipped)
        } else if (AddToBag(s, key, 1) < 0) {
            scrap += kLegacyScrap[it.rarity];
        }
    }
    if (equipped != kNoItem) {
        if (v2::RarityOfNum(v2::ItemFromKey(equipped).num) == v2::Rarity::kCommon) {
            s.weapon = equipped;
        } else if (AddToBag(s, equipped, 1) < 0) {
            scrap += 1;
        }
    }
    s.scrap = static_cast<uint16_t>(std::min(scrap, kMaxScrap));
    Clamp(s);
    return s;
}

bool ParseSave(const void* blob, size_t len, SaveData& out) {
    if (blob == nullptr || len < 8) return false;
    uint32_t magic;
    uint16_t version, size;
    memcpy(&magic, blob, 4);
    memcpy(&version, static_cast<const uint8_t*>(blob) + 4, 2);
    memcpy(&size, static_cast<const uint8_t*>(blob) + 6, 2);
    if (magic != kSaveMagic || size != len) return false;
    if (version == 1 && len == sizeof(legacy::SaveDataV1)) {
        legacy::SaveDataV1 v1;
        memcpy(&v1, blob, sizeof(v1));
        out = MigrateLegacy(v1);
        return true;
    }
    if (version == 2 && len == sizeof(legacy::SaveDataV2)) {
        legacy::SaveDataV2 v2blob;
        memcpy(&v2blob, blob, sizeof(v2blob));
        out = MigrateLegacy(v2blob);  // the v1 base holds everything v3 keeps
        return true;
    }
    if (version == kSaveVersion && len == sizeof(SaveData)) {
        SaveData s;
        memcpy(&s, blob, sizeof(s));
        Clamp(s);
        out = s;
        return true;
    }
    return false;
}

std::vector<uint8_t> FrameSave(const SaveData& s) {
    return save_format::FrameBlob(&s, sizeof(s), save_format::kRpgBlobMagic);
}

bool UnframeSave(const uint8_t* data, size_t size, SaveData& out) {
    const uint8_t* payload = nullptr;
    size_t len = 0;
    return save_format::UnframeBlob(data, size, &payload, &len, save_format::kRpgBlobMagic) &&
           ParseSave(payload, len, out);
}

}  // namespace rpg

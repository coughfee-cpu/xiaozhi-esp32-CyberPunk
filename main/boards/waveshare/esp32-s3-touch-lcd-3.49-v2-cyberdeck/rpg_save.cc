#include "rpg_save.h"

#include <algorithm>
#include <cstring>

#include "rpg_data.h"
#include "save_format.h"

namespace rpg {

namespace {

int KindsOf(uint8_t cat) {
    switch (static_cast<LootCat>(cat)) {
        case LootCat::kWeapon: return kWeaponKinds;
        case LootCat::kCyberware: return kCyberKinds;
        case LootCat::kBlueprint: return kBlueprintKinds;
        case LootCat::kDataSnack: return kSnackKinds;
        default: return 0;  // materials never take a slot
    }
}

}  // namespace

SaveData NewSave() {
    SaveData s;
    memset(&s, 0, sizeof(s));
    s.magic = kSaveMagic;
    s.version = kSaveVersion;
    s.size = sizeof(SaveData);
    s.level = 1;
    s.zone = static_cast<uint8_t>(Zone::kNeonAlley);
    s.job = static_cast<uint8_t>(Job::kMerc);
    s.unlocked = 1u << static_cast<int>(Zone::kNeonAlley) | 1u << static_cast<int>(Zone::kAkibaGrid);
    s.weapon = kEmpty;
    s.cyber = kEmpty;
    for (auto& t : s.job_tier) t = 1;
    for (auto& it : s.inv) {
        it.cat = kEmpty;
    }
    s.hp = 0;  // 0 = full (the engine fills it)
    return s;
}

bool ParseSave(const void* blob, size_t len, SaveData& out) {
    if (blob == nullptr || len != sizeof(SaveData)) {
        return false;  // v1 is the only layout so far
    }
    SaveData s;
    memcpy(&s, blob, sizeof(s));
    if (s.magic != kSaveMagic || s.version != kSaveVersion || s.size != sizeof(SaveData)) {
        return false;
    }
    s.level = static_cast<uint8_t>(std::clamp<int>(s.level, 1, kMaxLevel));
    if (s.zone >= kZones) s.zone = 0;
    if (s.job >= kJobs) s.job = 0;
    s.unlocked = static_cast<uint8_t>((s.unlocked & ((1u << kZones) - 1)) | 1u);
    s.bosses &= static_cast<uint8_t>((1u << kZones) - 1);
    s.pity = static_cast<uint8_t>(std::min<int>(s.pity, kRelicPity - 1));
    for (auto& t : s.job_tier) t = static_cast<uint8_t>(std::clamp<int>(t, 1, kTiers));
    s.scrap = static_cast<uint16_t>(std::min<int>(s.scrap, kMaxScrap));
    if (s.exp >= ExpToNext(s.level)) s.exp = ExpToNext(s.level) - 1;
    for (auto& it : s.inv) {
        if (it.cat == kEmpty) continue;
        if (it.cat >= kLootCats || it.rarity >= kRarities || it.kind >= KindsOf(it.cat)) {
            it.cat = kEmpty;  // unknown item: free the slot
        }
    }
    auto bad_equip = [&](uint8_t slot, LootCat want) {
        return slot != kEmpty && (slot >= kInvSlots || s.inv[slot].cat != static_cast<uint8_t>(want));
    };
    if (bad_equip(s.weapon, LootCat::kWeapon)) s.weapon = kEmpty;
    if (bad_equip(s.cyber, LootCat::kCyberware)) s.cyber = kEmpty;
    out = s;
    return true;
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

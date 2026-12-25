#include "rpg_game.h"

#include <cstdio>
#include <cstring>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_system.h>
#include <nvs.h>

#include "save_mirror.h"
#include "tama_data.h"
#include "tama_earn.h"
#include "tama_game.h"

#define TAG "RpgGame"

namespace {
constexpr const char* kNamespace = "rpg";
constexpr const char* kKeySave = "save";
}  // namespace

void RpgGame::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;
    rpg::SaveData s = rpg::NewSave();
    bool from_nvs = false;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) == ESP_OK) {
        rpg::SaveData blob;
        size_t size = sizeof(blob);
        if (nvs_get_blob(h, kKeySave, &blob, &size) == ESP_OK && rpg::ParseSave(&blob, size, s)) {
            from_nvs = true;
        }
        nvs_close(h);
    }
    bool restored = false;
    if (!from_nvs && sd_fallback_ != nullptr) {
        s = *sd_fallback_;
        restored = true;
    }
    if (sd_fallback_ != nullptr) {
        heap_caps_free(sd_fallback_);
        sd_fallback_ = nullptr;
    }
    engine_.Seed(static_cast<uint32_t>(esp_random()));
    engine_.Load(s);
    ESP_LOGI(TAG, "%s: Lv %d %s in %s", from_nvs ? "Loaded" : restored ? "Restored from microSD" : "New character",
             engine_.level(), rpg::kJobTable[s.job].tiers[0], rpg::kZoneTable[s.zone].name);
    loaded_flag_.store(true);
    if (restored) {
        SaveBlob(engine_.save());  // NVS gets the card's copy back
    }
    SaveMirror::GetInstance().RequestRpg();
    esp_register_shutdown_handler([]() { RpgGame::GetInstance().FlushNow(); });
}

void RpgGame::SetSdFallback(const uint8_t* framed, size_t len) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_ || framed == nullptr) {
        return;
    }
    rpg::SaveData s;
    if (!rpg::UnframeSave(framed, len, s)) {
        ESP_LOGW(TAG, "Ignoring /sdcard/save/rpg.sav (not a valid RPG save)");
        return;
    }
    if (sd_fallback_ == nullptr) {
        sd_fallback_ = static_cast<rpg::SaveData*>(heap_caps_malloc(sizeof(rpg::SaveData), MALLOC_CAP_SPIRAM));
    }
    if (sd_fallback_ != nullptr) {
        *sd_fallback_ = s;
    }
}

bool RpgGame::Run(const std::function<void(rpg::Engine&)>& fn) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        return false;
    }
    fn(engine_);
    return true;
}

rpg::SaveData RpgGame::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return engine_.save();
}

bool RpgGame::SaveBlob(const rpg::SaveData& s) {
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open(%s) failed", kNamespace);
        return false;
    }
    esp_err_t err = nvs_set_blob(h, kKeySave, &s, sizeof(s));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Save failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

int RpgGame::Service(uint32_t daily_steps, int32_t today) {
    if (!loaded()) {
        return 0;
    }
    const bool care = TamaGame::GetInstance().GoodCare();  // TAMA's lock, never nested in ours
    int coins = 0, affection = 0;
    bool save = false;
    rpg::SaveData snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        engine_.SetCareBuff(care);
        engine_.FeedSteps(daily_steps, today);
        coins = engine_.TakePendingCoins() + unpaid_coins_;
        unpaid_coins_ = 0;
        affection = engine_.TakePendingAffection();
        if (engine_.save_wanted()) {
            engine_.ClearSaveWanted();
            snapshot = engine_.save();
            save = true;
        }
    }
    if (coins > 0) {
        // Shared wallet: through the pet engine's capped earn::kRpg source. An
        // empty message keeps the TAMA log quiet; ok = false only means "no
        // immediate save": the credits ride along with TAMA's periodic save
        // (dirty_), so a fight never writes the pet blob once a kill.
        bool ran = false;
        int paid = 0;
        TamaGame::GetInstance().Do([&](tama::Engine& e) {
            ran = true;
            paid = e.Earn(tama::earn::kRpg, coins);
            return tama::Result{};
        });
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ran) {
            unpaid_coins_ += coins;  // TAMA still booting
        } else if (paid > 0) {
            engine_.NoteCoinsPaid(paid);
        }
    }
    if (save && SaveBlob(snapshot)) {
        SaveMirror::GetInstance().RequestRpg();
    }
    return affection;
}

void RpgGame::FlushNow() {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !loaded_) {
        return;
    }
    engine_.ClearSaveWanted();
    const rpg::SaveData s = engine_.save();
    lock.unlock();
    if (SaveBlob(s)) {
        SaveMirror::GetInstance().RequestRpg();  // SaveMirror::FlushNow() writes it next
    }
}

void RpgGame::AddCommon(cJSON* o, const rpg::Engine& e, bool assets) {
    const rpg::SaveData& s = e.save();
    char buf[48];
    cJSON_AddStringToObject(o, "zone", rpg::kZoneTable[s.zone].name);
    cJSON_AddStringToObject(o, "job", rpg::kJobTable[s.job].tiers[0]);
    cJSON_AddNumberToObject(o, "level", s.level);
    cJSON_AddNumberToObject(o, "hp", e.hp());
    cJSON_AddNumberToObject(o, "max_hp", e.max_hp());
    cJSON_AddStringToObject(o, "weapon",
                            s.weapon == rpg::kEmpty ? "bare hands" : rpg::ItemName(s.inv[s.weapon], buf, sizeof(buf)));
    cJSON_AddNumberToObject(o, "pity", s.pity);
    cJSON_AddNumberToObject(o, "pity_left", e.pity_left());
    cJSON_AddBoolToObject(o, "care_buff_active", e.care_buff());
    cJSON_AddBoolToObject(o, "assets_loaded", assets);
}

cJSON* RpgGame::SummaryJson() const {
    cJSON* o = cJSON_CreateObject();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        cJSON_AddStringToObject(o, "state", "loading");
        return o;
    }
    AddCommon(o, engine_, assets_loaded());
    return o;
}

cJSON* RpgGame::StatusJson() const {
    cJSON* o = cJSON_CreateObject();
    const int32_t today = TamaGame::Today();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        cJSON_AddStringToObject(o, "state", "loading");
        return o;
    }
    const rpg::Engine& e = engine_;
    const rpg::SaveData& s = e.save();
    AddCommon(o, e, assets_loaded());
    char buf[48];
    cJSON_AddStringToObject(o, "phase", "4A");
    cJSON_AddNumberToObject(o, "exp", s.exp);
    cJSON_AddNumberToObject(o, "exp_next", rpg::ExpToNext(s.level));
    cJSON_AddNumberToObject(o, "atk", e.atk());
    cJSON_AddNumberToObject(o, "crit_pct", e.crit_pct());
    cJSON_AddStringToObject(o, "cyberware",
                            s.cyber == rpg::kEmpty ? "none" : rpg::ItemName(s.inv[s.cyber], buf, sizeof(buf)));
    cJSON_AddNumberToObject(o, "scrap", s.scrap);
    cJSON_AddNumberToObject(o, "kills", s.kills);
    cJSON_AddNumberToObject(o, "elite_kills", s.elite_kills);
    cJSON_AddNumberToObject(o, "relics", s.relics);
    cJSON_AddNumberToObject(o, "patrols", s.patrols);
    cJSON_AddNumberToObject(o, "knockouts", s.defeats);
    cJSON_AddNumberToObject(o, "athletics_xp", s.athletics_xp);
    cJSON_AddNumberToObject(o, "steps_paid_today", s.last_rpg_steps);
    cJSON_AddNumberToObject(o, "coins_earned", s.coins_earned);
    cJSON_AddNumberToObject(o, "data_snacks_given", s.snacks_given);
    cJSON_AddNumberToObject(o, "blueprints", s.blueprints);
    cJSON_AddBoolToObject(o, "in_combat", e.in_combat());
    char date[16];
    if (today != 0) {
        snprintf(date, sizeof(date), "%04ld-%02ld-%02ld", static_cast<long>(today / 10000),
                 static_cast<long>(today / 100 % 100), static_cast<long>(today % 100));
    } else {
        snprintf(date, sizeof(date), "unknown");
    }
    cJSON_AddStringToObject(o, "date", date);
    cJSON_AddBoolToObject(o, "time_synced", today != 0);
    cJSON* zones = cJSON_AddArrayToObject(o, "zones");
    for (int z = 0; z < rpg::kZones; z++) {
        cJSON* zo = cJSON_CreateObject();
        cJSON_AddStringToObject(zo, "name", rpg::kZoneTable[z].name);
        cJSON_AddBoolToObject(zo, "open", e.ZoneOpen(static_cast<rpg::Zone>(z)));
        e.LockReason(static_cast<rpg::Zone>(z), buf, sizeof(buf));
        if (buf[0] != 0) cJSON_AddStringToObject(zo, "needs", buf);
        cJSON_AddBoolToObject(zo, "boss_beaten", (s.bosses & (1u << z)) != 0);
        cJSON_AddItemToArray(zones, zo);
    }
    cJSON* inv = cJSON_AddArrayToObject(o, "inventory");
    for (int i = 0; i < rpg::kInvSlots; i++) {
        if (s.inv[i].cat == rpg::kEmpty) continue;
        cJSON* it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "slot", i + 1);
        cJSON_AddStringToObject(it, "name", rpg::ItemName(s.inv[i], buf, sizeof(buf)));
        cJSON_AddStringToObject(it, "type", rpg::kLootCatNames[s.inv[i].cat]);
        cJSON_AddStringToObject(it, "rarity", rpg::kRarityNames[s.inv[i].rarity]);
        if (s.weapon == i || s.cyber == i) cJSON_AddBoolToObject(it, "equipped", true);
        cJSON_AddItemToArray(inv, it);
    }
    return o;
}

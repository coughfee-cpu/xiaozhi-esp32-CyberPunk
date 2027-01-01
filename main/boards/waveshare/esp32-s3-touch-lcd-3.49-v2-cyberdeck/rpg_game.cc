#include "rpg_game.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <strings.h>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_system.h>
#include <nvs.h>

#include "save_guard.h"
#include "save_mirror.h"
#include "tama_data.h"
#include "tama_earn.h"
#include "tama_game.h"

#define TAG "RpgGame"

namespace {
constexpr const char* kNamespace = "rpg";
constexpr const char* kKeySave = "save";

// Case-insensitive "needle in hay" (portable: no strcasestr).
bool ContainsNoCase(const char* hay, const char* needle) {
    if (needle == nullptr || needle[0] == 0) return false;
    const size_t n = strlen(needle);
    for (const char* p = hay; *p != 0; p++)
        if (strncasecmp(p, needle, n) == 0) return true;
    return false;
}
}  // namespace

void RpgGame::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;
    rpg::SaveData s = rpg::NewSave();
    bool nvs_ok = false;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) == ESP_OK) {
        rpg::SaveData blob;
        size_t size = sizeof(blob);
        nvs_ok = nvs_get_blob(h, kKeySave, &blob, &size) == ESP_OK && rpg::ParseSave(&blob, size, s);
        nvs_close(h);
    }
    // save_guard.h: NVS wins unless it has no character, or only a brand-new
    // Lv 1 one while the microSD mirror holds progress.
    const save_guard::Have nvs_have = save_guard::HaveRpg(nvs_ok, s);
    const save_guard::Have sd_have =
        sd_fallback_ != nullptr ? save_guard::HaveRpg(true, *sd_fallback_) : save_guard::Have::kNone;
    const save_guard::Pick pick = save_guard::PickSave(nvs_have, sd_have);
    const bool from_nvs = pick == save_guard::Pick::kNvs;
    const bool restored = pick == save_guard::Pick::kSd;
    if (restored) {
        s = *sd_fallback_;
        if (nvs_ok) {
            ESP_LOGW(TAG, "NVS had only a new Lv 1 character: the microSD mirror wins");
        }
    }
    if (sd_fallback_ != nullptr) {
        heap_caps_free(sd_fallback_);
        sd_fallback_ = nullptr;
    }
    engine_.Seed(static_cast<uint32_t>(esp_random()));
    engine_.Load(s);
    ESP_LOGI(TAG, "%s: Lv %d %s in %s", from_nvs ? "Loaded" : restored ? "Restored from microSD" : "New character",
             engine_.level(), engine_.job_title(), rpg::kZoneTable[s.zone].name);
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
    // TAMA's lock first, never nested inside ours.
    const TamaGame::RpgLink link = TamaGame::GetInstance().GetRpgLink();
    credits_today_.store(link.earn_rpg);
    int minute = -1;
    uint32_t epoch = 0;
    if (today != 0) {
        const time_t now = time(nullptr);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        minute = tm_now.tm_hour * 60 + tm_now.tm_min;
        epoch = static_cast<uint32_t>(now);
    }
    int coins = 0, affection = 0;
    bool save = false;
    rpg::SaveData snapshot;
    rpg::FoodGift gifts[8];
    int n_gifts = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        engine_.SetCareBuff(link.good_care);
        engine_.SetOwnedFurniture(link.furniture);
        engine_.SetPrestige(link.trophies);
        engine_.SetClock(today, minute < 0 ? 0 : minute, epoch);
        engine_.FeedSteps(daily_steps, today);
        coins = engine_.TakePendingCoins() + unpaid_coins_;
        unpaid_coins_ = 0;
        affection = engine_.TakePendingAffection();
        if (link.loaded) {
            while (n_gifts < 8 && engine_.TakeFoodGift(gifts[n_gifts])) n_gifts++;
        }
        if (engine_.save_wanted()) {
            engine_.ClearSaveWanted();
            snapshot = engine_.save();
            save = true;
        }
    }
    if (n_gifts > 0) {
        // Cooked dishes go into the pet's FEED stock (a normal TAMA save).
        TamaGame::GetInstance().Do([&](tama::Engine& e) {
            int given = 0;
            for (int i = 0; i < n_gifts; i++) given += e.GiveFood(gifts[i].snack != 0, gifts[i].id) ? 1 : 0;
            tama::Result r;
            r.ok = given > 0;
            return r;
        });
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

bool RpgGame::Action(const char* action, const char* arg, char* msg, int size) {
    if (msg == nullptr || size <= 0) return false;
    msg[0] = 0;
    if (!loaded()) {
        snprintf(msg, static_cast<size_t>(size), "RPG still loading");
        return false;
    }
    const char* a = action != nullptr ? action : "";
    const char* g = arg != nullptr ? arg : "";
    std::lock_guard<std::mutex> lock(mutex_);
    rpg::Engine& e = engine_;
    bool ok = false;
    if (strcasecmp(a, "claim_chests") == 0) {
        ok = e.ClaimChests() > 0;
    } else if (strcasecmp(a, "travel") == 0) {
        int z = -1;
        for (int i = 0; i < rpg::kZones && z < 0; i++)
            if (strcasecmp(g, rpg::kZoneTable[i].name) == 0 || ContainsNoCase(rpg::kZoneTable[i].name, g)) z = i;
        if (z < 0 && g[0] >= '1' && g[0] <= '5' && g[1] == 0) z = g[0] - '1';
        if (z < 0 || g[0] == 0) {
            snprintf(msg, static_cast<size_t>(size), "Unknown zone '%s'", g);
            return false;
        }
        ok = e.Travel(static_cast<rpg::Zone>(z));
    } else if (strcasecmp(a, "rest") == 0) {
        ok = e.Rest();
    } else if (strcasecmp(a, "salvage") == 0) {
        const int n = e.SalvageAll();
        ok = n > 0;
        if (!ok) snprintf(msg, static_cast<size_t>(size), "Nothing to salvage");
    } else if (strcasecmp(a, "promote") == 0) {
        ok = e.Promote();
    } else if (strcasecmp(a, "cook") == 0) {
        int r = -1;
        for (int i = 0; i < rpg::kRecipes && r < 0; i++) {
            const rpg::Recipe& rc = rpg::kRecipeTable[i];
            const char* name = rc.snack ? tama::SnackInfo(rc.id).name : tama::MealInfo(rc.id).name;
            if (g[0] != 0 && ContainsNoCase(name, g)) r = i;
        }
        if (r < 0 && g[0] >= '1' && g[0] <= '9' && g[1] == 0) r = g[0] - '1';
        if (r < 0 || r >= rpg::kRecipes) {
            // No (valid) name: the best recipe that can be cooked now.
            for (int i = rpg::kRecipes - 1; i >= 0 && r < 0; i--)
                if (e.CanCook(i)) r = i;
        }
        if (r < 0) {
            char why[32] = "";
            e.CanCook(0, why, sizeof(why));
            snprintf(msg, static_cast<size_t>(size), "Can't cook: %s", why[0] ? why : "missing ingredients");
            return false;
        }
        ok = e.Cook(r);
    } else {
        snprintf(msg, static_cast<size_t>(size), "Unknown action '%s' (travel, rest, salvage, promote, cook)", a);
        return false;
    }
    if (msg[0] == 0) snprintf(msg, static_cast<size_t>(size), "%s", e.message());
    return ok;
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

void RpgGame::AddCommon(cJSON* o, const rpg::Engine& e) const {
    const rpg::SaveData& s = e.save();
    char buf[48];
    cJSON_AddStringToObject(o, "zone", rpg::kZoneTable[s.zone].name);
    cJSON_AddStringToObject(o, "job", e.job_title());
    cJSON_AddStringToObject(o, "job_line", rpg::kJobTable[s.job].tiers[0]);
    cJSON_AddNumberToObject(o, "tier", e.tier() + 1);
    cJSON_AddNumberToObject(o, "level", s.level);
    cJSON_AddNumberToObject(o, "hp", e.hp());
    cJSON_AddNumberToObject(o, "max_hp", e.max_hp());
    cJSON_AddStringToObject(o, "weapon",
                            s.weapon == rpg::kEmpty ? "bare hands" : rpg::ItemName(s.inv[s.weapon], buf, sizeof(buf)));
    cJSON_AddStringToObject(o, "age_stage", rpg::kAgeNames[static_cast<int>(e.age_stage())]);
    cJSON_AddStringToObject(o, "weather", rpg::kWeatherNames[static_cast<int>(e.weather())]);
    cJSON_AddStringToObject(o, "active_event", rpg::kEventNames[static_cast<int>(e.active_event())]);
    cJSON_AddNumberToObject(o, "chests_ready", e.chests_ready_count());
    cJSON* life = cJSON_AddObjectToObject(o, "life_skills");
    for (int k = 0; k < rpg::kLifeSkills; k++) {
        cJSON_AddNumberToObject(life, rpg::kLifeSkillNames[k], e.life_level(static_cast<rpg::LifeSkill>(k)));
    }
    cJSON* slots = cJSON_AddArrayToObject(o, "safehouse_slots");
    for (int i = 0; i < rpg::kSafeSpots; i++) {
        const int p = s.safehouse[i];
        cJSON_AddItemToArray(slots, cJSON_CreateString(p < 0 ? "empty" : tama::FurnName(p)));
    }
    cJSON_AddNumberToObject(o, "pity", s.pity);
    cJSON_AddNumberToObject(o, "pity_left", e.pity_left());
    cJSON_AddBoolToObject(o, "care_buff_active", e.care_buff());
    cJSON_AddBoolToObject(o, "assets_loaded", assets_loaded());
    cJSON* assets = cJSON_AddObjectToObject(o, "assets");
    cJSON_AddNumberToObject(assets, "hero", hero_assets_.load());
    cJSON_AddNumberToObject(assets, "enemy", enemy_assets_.load());
    snprintf(buf, sizeof(buf), "%d/%d", credits_today_.load(), tama::earn::kDailyCap[tama::earn::kRpg]);
    cJSON_AddStringToObject(o, "credits_today", buf);
}

cJSON* RpgGame::SummaryJson() const {
    cJSON* o = cJSON_CreateObject();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        cJSON_AddStringToObject(o, "state", "loading");
        return o;
    }
    AddCommon(o, engine_);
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
    AddCommon(o, e);
    char buf[48];
    cJSON_AddStringToObject(o, "phase", "4B");
    char why[32] = "";
    const bool can_promote = e.CanPromote(why, sizeof(why));
    cJSON_AddBoolToObject(o, "can_promote", can_promote);
    if (!can_promote) cJSON_AddStringToObject(o, "promote_needs", why);
    cJSON_AddNumberToObject(o, "prestige_atk", e.prestige_atk());
    cJSON_AddNumberToObject(o, "age_days", e.age_days());
    cJSON_AddBoolToObject(o, "clock_synced", e.clock_synced());
    cJSON_AddNumberToObject(o, "chest_bits_claimed", s.chest_bits);
    cJSON_AddNumberToObject(o, "chests_opened", s.chests_total);
    cJSON_AddStringToObject(o, "train_slot", rpg::kLifeSkillNames[s.train_slot]);
    cJSON_AddNumberToObject(o, "herbs", s.herbs);
    cJSON_AddNumberToObject(o, "chips", s.chips);
    cJSON_AddNumberToObject(o, "rest_buff_s", e.rest_buff_ms() / 1000);
    cJSON* skills = cJSON_AddArrayToObject(o, "skills");
    for (int i = 0; i < 2; i++) {
        e.SkillName(i, buf, sizeof(buf));
        cJSON_AddItemToArray(skills, cJSON_CreateString(buf));
    }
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

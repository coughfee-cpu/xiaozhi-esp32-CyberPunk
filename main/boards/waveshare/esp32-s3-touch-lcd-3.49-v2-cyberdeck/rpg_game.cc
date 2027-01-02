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
#include <esp_timer.h>
#include <nvs.h>

#include "save_guard.h"
#include "save_mirror.h"
#include "rpg_cache.h"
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
    ESP_LOGI(TAG, "%s: Lv %d %s in %s (save v%d)", from_nvs ? "Loaded" : restored ? "Restored from microSD" : "New character",
             engine_.level(), engine_.title(), engine_.zone_def().name, rpg::kSaveVersion);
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
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = nvs_set_blob(h, kKeySave, &s, sizeof(s));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    SaveMirror::GetInstance().NoteFlashWrite("rpg", t0, esp_timer_get_time());  // PR #76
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
    int coins = 0, affection = 0;
    bool save = false;
    rpg::SaveData snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        engine_.SetCareBuff(link.good_care);
        engine_.FeedSteps(daily_steps, today);
        coins = engine_.TakePendingCoins() + unpaid_coins_;
        unpaid_coins_ = 0;
        affection = engine_.TakePendingAffection();
        const uint32_t now_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
        // PR #76: routine saves wait while a fight is on screen (NVS stalls
        // both cores' cache: LVGL render spikes); urgent ones never do.
        // PR D.1: drawer taps are debounced (rpg::DrawerSaveGate): the save
        // waits for 2.5 s without a drawer action, or the drawer closing.
        const bool held = drawer_gate_.Hold(engine_.save_urgent(), engine_.save_immediate(), now_ms);
        if (!held && (save_throttle_.Due(engine_.save_urgent(), engine_.save_routine(), now_ms,
                                         SaveMirror::GetInstance().combat()) ||
                      (drawer_gate_.flush && engine_.save_wanted()))) {
            engine_.ClearSaveWanted();
            snapshot = engine_.save();
            save = true;
            save_throttle_.Wrote(now_ms);
        }
        if (!engine_.save_wanted()) drawer_gate_.Wrote();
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

namespace {
// A class by name ("vanguard", "striker", ...) or 1..4; Novice = -1.
int ClassArg(const char* g) {
    for (int c = 1; c < rpg::kPlayerClasses; c++) {
        const rpg::ClassInfo& ci = rpg::kClassTable[c];
        for (const char* t : ci.titles) {
            if (g[0] != 0 && ContainsNoCase(t, g)) return c;
        }
        if (strcasecmp(g, ci.key) == 0) return c;
    }
    if (g[0] >= '1' && g[0] <= '4' && g[1] == 0) return g[0] - '0';
    return -1;
}
}  // namespace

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
    if (strcasecmp(a, "claim_chests") == 0 || strcasecmp(a, "cook") == 0) {
        snprintf(msg, static_cast<size_t>(size), "'%s' was retired in RPG v2 (hunt maps for loot instead)", a);
        return false;
    } else if (strcasecmp(a, "travel") == 0) {
        int z = rpg::ZoneIndex(g);
        for (int i = 0; i < rpg::v2::kZones && z < 0 && g[0] != 0; i++) {
            if (strcasecmp(g, rpg::v2::kZoneDefs[i].name) == 0 || ContainsNoCase(rpg::v2::kZoneDefs[i].name, g)) z = i;
        }
        if (z < 0 && (strcasecmp(g, "hub") == 0 || strcasecmp(g, "city") == 0)) z = rpg::v2::kHubIndex;
        if (z < 0 && strcasecmp(g, "camp") == 0) {
            const rpg::v2::MapZoneDef* camp = rpg::v2::CampOf(e.zone_def().region_id);
            z = camp != nullptr ? static_cast<int>(camp - rpg::v2::kZoneDefs) : rpg::v2::kHubIndex;
        }
        if (z < 0) {
            snprintf(msg, static_cast<size_t>(size), "Unknown zone '%s'", g);
            return false;
        }
        ok = e.Travel(z);
    } else if (strcasecmp(a, "rest") == 0) {
        ok = e.Rest();
    } else if (strcasecmp(a, "salvage") == 0) {
        const int n = e.SalvageAll();
        ok = n > 0;
        if (!ok) snprintf(msg, static_cast<size_t>(size), "Nothing to salvage");
    } else if (strcasecmp(a, "promote") == 0 || strcasecmp(a, "advance") == 0) {
        int c = ClassArg(g);
        if (c < 0) c = static_cast<int>(e.cls());
        if (e.tier() == 0 && c <= 0) {
            snprintf(msg, static_cast<size_t>(size), "Pick a class: vanguard, striker, cipher or ghost");
            return false;
        }
        ok = e.Advance(static_cast<rpg::PlayerClass>(c));
    } else if (strcasecmp(a, "accept_quest") == 0 || strcasecmp(a, "turn_in") == 0) {
        // PR D: quest by title (case-insensitive, partial match).
        int q = -1;
        for (int i = 0; i < rpg::progress::kQuestCount && q < 0 && g[0] != 0; i++) {
            if (strcasecmp(g, rpg::progress::kQuests[i].title) == 0) q = i;
        }
        for (int i = 0; i < rpg::progress::kQuestCount && q < 0 && g[0] != 0; i++) {
            if (ContainsNoCase(rpg::progress::kQuests[i].title, g)) q = i;
        }
        if (q < 0) {
            snprintf(msg, static_cast<size_t>(size), "Unknown quest '%s'", g);
            return false;
        }
        ok = strcasecmp(a, "turn_in") == 0 ? e.TurnInQuest(q) : e.AcceptQuest(q);
    } else if (strcasecmp(a, "reset_ap") == 0) {
        ok = e.ResetAp();
    } else {
        snprintf(msg, static_cast<size_t>(size),
                 "Unknown action '%s' (travel, rest, salvage, advance, accept_quest, turn_in, reset_ap)", a);
        return false;
    }
    if (msg[0] == 0) snprintf(msg, static_cast<size_t>(size), "%s", e.message());
    return ok;
}

void RpgGame::SetDrawerOpen(bool open) {
    std::lock_guard<std::mutex> lock(mutex_);
    drawer_gate_.SetOpen(open);
}

void RpgGame::NoteDrawerAction() {
    std::lock_guard<std::mutex> lock(mutex_);
    drawer_gate_.Action(static_cast<uint32_t>(esp_timer_get_time() / 1000));
}

void RpgGame::FlushNow() {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !loaded_) {
        return;
    }
    engine_.ClearSaveWanted();  // bypasses SaveThrottle: power-off / shutdown
    const rpg::SaveData s = engine_.save();
    lock.unlock();
    if (SaveBlob(s)) {
        SaveMirror::GetInstance().RequestRpg();  // SaveMirror::FlushNow() writes it next
    }
}

void RpgGame::AddCommon(cJSON* o, const rpg::Engine& e) const {
    const rpg::SaveData& s = e.save();
    char buf[48];
    cJSON_AddStringToObject(o, "zone", e.zone_def().name);
    cJSON_AddStringToObject(o, "zone_id", e.zone_def().id);
    cJSON_AddBoolToObject(o, "safe_zone", e.in_safe_zone());
    cJSON_AddStringToObject(o, "job", e.title());
    cJSON_AddStringToObject(o, "class", rpg::ClassOf(e.cls()).titles[e.cls() == rpg::PlayerClass::kNovice ? 0 : 1]);
    cJSON_AddNumberToObject(o, "tier", e.tier());
    cJSON_AddNumberToObject(o, "level", s.level);
    cJSON_AddNumberToObject(o, "hp", e.hp());
    cJSON_AddNumberToObject(o, "max_hp", e.max_hp());
    cJSON_AddNumberToObject(o, "mp", e.mp());
    cJSON_AddNumberToObject(o, "max_mp", e.max_mp());
    cJSON_AddStringToObject(o, "weapon", s.weapon == rpg::kNoItem ? "bare hands" : rpg::ItemName(s.weapon, buf, sizeof(buf)));
    cJSON_AddNumberToObject(o, "ap", s.ap);
    cJSON_AddBoolToObject(o, "care_buff_active", e.care_buff());
    cJSON_AddBoolToObject(o, "assets_loaded", assets_loaded());
    cJSON* assets = cJSON_AddObjectToObject(o, "assets");
    const RpgCache& cache = RpgCache::GetInstance();
    cJSON_AddBoolToObject(assets, "sd", cache.sd());
    cJSON_AddNumberToObject(assets, "sprites_loaded", cache.loaded());
    cJSON_AddNumberToObject(assets, "sprites_bad_or_missing", cache.failed());
    cJSON_AddNumberToObject(assets, "psram_kb", cache.used_kb());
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

// PR D: advancement checklist, quests and skills (noinline: keeps StatusJson's frame small).
__attribute__((noinline)) void RpgGame::AddProgressJson(cJSON* o, const rpg::Engine& e) const {
    const rpg::AdvanceChecklist k = e.Checklist(e.cls());
    cJSON* adv = cJSON_AddObjectToObject(o, "advance_checklist");
    cJSON_AddNumberToObject(adv, "next_tier", k.tier_next);
    if (k.tier_next > 0) {
        cJSON_AddStringToObject(adv, "needs", rpg::AdvanceWhyText(k.why));
        cJSON_AddNumberToObject(adv, "level", k.level);
        cJSON_AddNumberToObject(adv, "level_need", k.level_need);
        cJSON_AddBoolToObject(adv, "in_right_zone", k.zone_ok);
        if (k.cls != rpg::PlayerClass::kNovice) {
            cJSON_AddStringToObject(adv, "primary", rpg::kStatNames[static_cast<int>(k.primary)]);
            cJSON_AddNumberToObject(adv, "primary_value", k.primary_val);
            cJSON_AddNumberToObject(adv, "primary_need", k.primary_need);
            if (k.secondary_need > 0) {
                cJSON_AddStringToObject(adv, "secondary", rpg::kStatNames[static_cast<int>(k.secondary)]);
                cJSON_AddNumberToObject(adv, "secondary_value", k.secondary_val);
                cJSON_AddNumberToObject(adv, "secondary_need", k.secondary_need);
            }
            if (k.quest >= 0) cJSON_AddStringToObject(adv, "quest", rpg::progress::kQuests[k.quest].title);
        } else {
            cJSON_AddStringToObject(adv, "class", "pick vanguard / striker / cipher / ghost (Class Trainer)");
        }
    }
    cJSON_AddNumberToObject(o, "sp", e.save().sp);
    cJSON_AddStringToObject(o, "skill_button", e.active_skill().name);
    cJSON_AddNumberToObject(o, "ap_reset_cost_scrap", e.respec_cost());
    cJSON* qs = cJSON_AddArrayToObject(o, "quests");
    int available = 0, done = 0;
    char obj[72];
    for (int q = 0; q < rpg::progress::kQuestCount; q++) {
        const rpg::progress::QState st = e.QuestState(q);
        if (st == rpg::progress::QState::kAvailable) available++;
        if (st == rpg::progress::QState::kDone) done++;
        if (st != rpg::progress::QState::kActive && st != rpg::progress::QState::kReady) continue;
        const rpg::progress::QuestDef& d = rpg::progress::kQuests[q];
        cJSON* it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "title", d.title);
        cJSON_AddStringToObject(it, "objective", rpg::progress::ObjectiveText(q, obj, sizeof(obj)));
        cJSON_AddNumberToObject(it, "progress", e.QuestProgress(q));
        cJSON_AddNumberToObject(it, "count", d.count);
        cJSON_AddBoolToObject(it, "ready_to_turn_in", st == rpg::progress::QState::kReady);
        cJSON_AddStringToObject(it, "giver", rpg::kNpcRoleTable[d.giver].name);
        cJSON_AddStringToObject(it, "giver_zone", rpg::v2::kZoneDefs[d.zone].name);
        cJSON_AddItemToArray(qs, it);
    }
    cJSON_AddNumberToObject(o, "quests_available", available);
    cJSON_AddNumberToObject(o, "quests_done", done);
}

cJSON* RpgGame::StatusJson() const {
    cJSON* o = cJSON_CreateObject();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        cJSON_AddStringToObject(o, "state", "loading");
        return o;
    }
    const rpg::Engine& e = engine_;
    const rpg::SaveData& s = e.save();
    AddCommon(o, e);
    char buf[48];
    cJSON_AddStringToObject(o, "phase", "v2 (PR D progression)");
    AddProgressJson(o, e);
    cJSON_AddNumberToObject(o, "save_version", rpg::kSaveVersion);
    // Next advancement and what blocks it.
    if (e.tier() < rpg::kJobTiers - 1) {
        rpg::AdvanceWhy why = rpg::AdvanceWhy::kNeedClass;
        for (int c = 1; c < rpg::kPlayerClasses; c++) {
            const rpg::AdvanceWhy w = e.CanAdvance(static_cast<rpg::PlayerClass>(c));
            if (w == rpg::AdvanceWhy::kOk || c == 1 || e.tier() > 0) why = w;
            if (w == rpg::AdvanceWhy::kOk || e.tier() > 0) break;
        }
        if (e.tier() > 0) why = e.CanAdvance(e.cls());
        cJSON_AddBoolToObject(o, "can_advance", why == rpg::AdvanceWhy::kOk);
        cJSON_AddNumberToObject(o, "advance_level", rpg::kTierLevel[e.tier() + 1]);
        if (why != rpg::AdvanceWhy::kOk) cJSON_AddStringToObject(o, "advance_needs", rpg::AdvanceWhyText(why));
    }
    cJSON* stats = cJSON_AddObjectToObject(o, "stats");
    for (int i = 0; i < rpg::kStats; i++) {
        cJSON_AddNumberToObject(stats, rpg::kStatNames[i], e.stat(static_cast<rpg::Stat>(i)));
    }
    cJSON_AddStringToObject(o, "skill", rpg::ClassOf(e.cls()).skill.name);
    cJSON_AddBoolToObject(o, "double_jump", e.double_jump_unlocked());
    cJSON_AddNumberToObject(o, "exp", s.exp);
    cJSON_AddNumberToObject(o, "exp_next", rpg::ExpToNext(s.level));
    cJSON_AddNumberToObject(o, "atk", e.atk());
    cJSON_AddNumberToObject(o, "crit_pct", e.crit_pct());
    cJSON_AddNumberToObject(o, "scrap", s.scrap);
    cJSON_AddNumberToObject(o, "kills", s.kills);
    cJSON_AddNumberToObject(o, "knockouts", s.defeats);
    cJSON_AddNumberToObject(o, "drops_collected", s.drops);
    cJSON_AddNumberToObject(o, "athletics_xp", s.athletics_xp);
    cJSON_AddNumberToObject(o, "steps_paid_today", s.last_rpg_steps);
    cJSON_AddNumberToObject(o, "coins_earned", s.coins_earned);
    cJSON_AddNumberToObject(o, "gifts_given", s.gifts_given);
    cJSON_AddBoolToObject(o, "in_combat", e.in_combat());
    cJSON_AddNumberToObject(o, "mobs_alive", e.mobs_alive());
    cJSON_AddNumberToObject(o, "bag_used", e.bag_used());
    cJSON_AddNumberToObject(o, "bag_slots", rpg::kInvSlots);
    cJSON* inv = cJSON_AddArrayToObject(o, "inventory");
    for (int i = 0; i < rpg::kInvSlots; i++) {
        if (s.inv[i].key == rpg::kNoItem) continue;
        const rpg::v2::ItemId id = rpg::v2::ItemFromKey(s.inv[i].key);
        cJSON* it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "slot", i + 1);
        cJSON_AddStringToObject(it, "name", rpg::ItemName(s.inv[i].key, buf, sizeof(buf)));
        cJSON_AddStringToObject(it, "rarity", rpg::v2::kRarityNames[static_cast<int>(rpg::v2::RarityOfNum(id.num))]);
        if (s.inv[i].count > 1) cJSON_AddNumberToObject(it, "count", s.inv[i].count);
        cJSON_AddBoolToObject(it, "usable", e.CanEquipSlot(i) == rpg::EquipWhy::kOk);
        cJSON_AddItemToArray(inv, it);
    }
    return o;
}

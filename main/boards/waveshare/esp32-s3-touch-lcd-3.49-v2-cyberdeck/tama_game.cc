#include "tama_game.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <nvs.h>

#include "save_guard.h"
#include "save_mirror.h"
#include "tama_battle.h"
#include "tama_voice.h"

namespace {

constexpr const char* TAG = "TamaGame";
constexpr const char* kNamespace = "tama";
constexpr const char* kKeyPet = "pet";
constexpr int64_t kUsPerMin = 60LL * 1000 * 1000;
// Time-only changes are saved every 5 min: anything lost to a power cut is
// replayed from the saved epoch on the next boot anyway. Actions save at once.
constexpr int64_t kPeriodicSaveUs = 5 * kUsPerMin;
constexpr int64_t kLockedSaveUs = 15 * kUsPerMin;  // screen locked

// RTC-backed wall clock, or 0 while it's unknown (year < 2025).
time_t ValidNow() {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    return t.tm_year >= 2025 - 1900 ? now : 0;
}

}  // namespace

int32_t TamaGame::Today() {
    const time_t now = ValidNow();
    if (now == 0) {
        return 0;
    }
    struct tm t;
    localtime_r(&now, &t);
    return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

namespace {

// Catch-ups this long get a "welcome back" summary (log + get_status).
constexpr uint32_t kReportMinutes = 10;

// Local time minus UTC, in seconds. XiaoZhi sets the system clock to local
// time with no TZ (offset 0); a configured TZ works too.
int32_t TzOffset(time_t now) {
    struct tm l, g;
    localtime_r(&now, &l);
    gmtime_r(&now, &g);
    int days = l.tm_yday - g.tm_yday;
    if (l.tm_year != g.tm_year) {
        days = l.tm_year > g.tm_year ? 1 : -1;  // across new year
    }
    return ((days * 24 + l.tm_hour - g.tm_hour) * 60 + l.tm_min - g.tm_min) * 60;
}

const char* StageName(tama::Stage st) {
    switch (st) {
        case tama::Stage::kEgg: return "egg";
        case tama::Stage::kBaby: return "Stage I (baby)";
        case tama::Stage::kBaby2: return "Stage II (in-training)";
        case tama::Stage::kTeen: return "Stage III (child)";
        case tama::Stage::kAdult: return "Stage IV (adult)";
        case tama::Stage::kPerfect: return "Stage V (perfect)";
        case tama::Stage::kUltimate: return "Stage VI (ultimate)";
        case tama::Stage::kSuper: return "Super Ultimate";
    }
    return "egg";
}

uint32_t BattleSeed(const tama::PetState& s, int foe) {
    return s.rng ^ (static_cast<uint32_t>(foe + 1) * 2654435761u) ^ (s.battles_total * 40503u) ^
           static_cast<uint32_t>(esp_timer_get_time());
}

// One automatic battle against `foe` (voice tools), recorded in the engine.
// Voice has no shot meter: the pet uses the neutral meter, the foe its table
// meter. A 2v2 cup round is one tag match (one battle).
tama::Result AutoBattle(tama::Engine& e, int foe, tama::BattleKind kind, int foe_meter) {
    const tama::PetState& s = e.state();
    const uint32_t seed = BattleSeed(s, foe);
    bool won;
    if (kind == tama::BattleKind::kCup && e.cup_foe2() >= 0) {
        won = tama::battle::AutoResolveTag(e.PetFighter(), e.FoeFighter(e.tag_ally()), e.FoeFighter(foe),
                                           e.FoeFighter(e.cup_foe2()), seed, tama::battle::kNeutralMeter,
                                           tama::battle::kNeutralMeter, foe_meter, e.cup_meter(2));
    } else {
        won = tama::battle::AutoResolve(e.PetFighter(), e.FoeFighter(foe), seed, tama::battle::kNeutralMeter,
                                        foe_meter);
    }
    return e.RecordBattle(foe, won, kind);
}

}  // namespace

void TamaGame::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;
    bool from_nvs = false;
    bool restored = false;
    // save_guard.h: NVS wins unless it has no pet, or only a brand-new one
    // while the microSD mirror holds progress (a card-less boot after a full
    // flash saved a new egg to NVS; the card must not be overwritten by it).
    tama::PetState blob;
    size_t size = sizeof(blob);
    bool nvs_ok = false;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) == ESP_OK) {
        nvs_ok = nvs_get_blob(h, kKeyPet, &blob, &size) == ESP_OK && engine_.Load(&blob, size);
        nvs_close(h);
    }
    const save_guard::Have nvs_have = save_guard::HavePet(nvs_ok, engine_.state());
    save_guard::Have sd_have = save_guard::Have::kNone;
    if (nvs_have != save_guard::Have::kProgress && sd_fallback_ != nullptr) {
        // Loads the card copy into engine_ (NVS is reloaded below if it wins).
        sd_have = save_guard::HavePet(engine_.Load(sd_fallback_, sd_fallback_len_), engine_.state());
    }
    const save_guard::Pick pick = save_guard::PickSave(nvs_have, sd_have);
    if (pick == save_guard::Pick::kNvs) {
        if (sd_have != save_guard::Have::kNone) {
            engine_.Load(&blob, size);  // the card copy was loaded to check it
        }
        from_nvs = true;
        ESP_LOGI(TAG, "Loaded GEN %u %s, %lu CR", static_cast<unsigned>(engine_.state().gen),
                 engine_.state().choosing_egg ? "(egg choice)" : engine_.species().name,
                 static_cast<unsigned long>(engine_.state().credits));
    } else if (pick == save_guard::Pick::kSd) {
        ESP_LOGI(TAG, "%s: restored GEN %u %s from the microSD mirror",
                 nvs_ok ? "NVS had only a new egg" : "NVS had no pet", static_cast<unsigned>(engine_.state().gen),
                 engine_.state().choosing_egg ? "(egg choice)" : engine_.species().name);
        save_now_ = true;
        dirty_ = true;
        restored = true;
    } else {
        ESP_LOGI(TAG, "No pet saved yet: egg choice");
    }
    if (sd_fallback_ != nullptr) {
        heap_caps_free(sd_fallback_);
        sd_fallback_ = nullptr;
        sd_fallback_len_ = 0;
    }
    // Offline aging: replay the minutes the deck was off (or, if the clock is
    // still unknown, on the first Tick() after it's set).
    if (time_t now = ValidNow(); now != 0) {
        CatchUpLocked(now);
    }
    last_uptime_tick_us_ = esp_timer_get_time();
    if (restored) {
        SaveLocked();  // back into NVS at once
    }
    loaded_flag_.store(true);
    SaveMirror::GetInstance().RequestTama();  // first / refreshed microSD backup
    // Any esp_restart() (OTA, settings reboot) saves first. Never block there.
    esp_register_shutdown_handler([]() { TamaGame::GetInstance().FlushNow(); });
}

void TamaGame::SetSdFallback(const void* blob, size_t len) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_ || blob == nullptr || len == 0 || len > sizeof(tama::PetState)) {
        return;
    }
    if (sd_fallback_ == nullptr) {
        sd_fallback_ = static_cast<tama::PetState*>(heap_caps_malloc(sizeof(tama::PetState), MALLOC_CAP_SPIRAM));
    }
    if (sd_fallback_ == nullptr) {
        return;
    }
    memcpy(sd_fallback_, blob, len);
    sd_fallback_len_ = len;
}

void TamaGame::CatchUpLocked(time_t now) {
    tama::CatchUpReport rep;
    uint32_t minutes = engine_.CatchUpTo(now, TzOffset(now), &rep);
    if (minutes == 0) {
        return;
    }
    dirty_ = true;
    if (minutes < kReportMinutes) {
        return;  // the normal once-a-minute ticks
    }
    offline_ = rep;
    save_now_ = true;
    ESP_LOGI(TAG, "Caught up %lu offline minutes (%lu asleep, +%u CM, %lu day-care actions)",
             static_cast<unsigned long>(minutes), static_cast<unsigned long>(rep.slept_minutes),
             static_cast<unsigned>(rep.care_mistakes), static_cast<unsigned long>(rep.daycare_actions));
    tama::Result ev;
    while (engine_.TakeEvent(ev)) {
        PublishLocked(ev);  // evolutions / wake-ups during the replay
    }
    if (rep.had_pet) {
        tama::Result r;
        r.ok = true;
        r.hop = !engine_.asleep();
        if (rep.local_after != rep.local_before) {
            snprintf(r.msg, sizeof(r.msg), "Back after %luh%02lum: now %s!",
                     static_cast<unsigned long>(minutes / 60), static_cast<unsigned long>(minutes % 60),
                     engine_.display_name());
        } else {
            snprintf(r.msg, sizeof(r.msg), "Back after %luh%02lum (slept %luh)",
                     static_cast<unsigned long>(minutes / 60), static_cast<unsigned long>(minutes % 60),
                     static_cast<unsigned long>(rep.slept_minutes / 60));
        }
        PublishLocked(r);
    }
}

uint32_t TamaGame::Credits() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return engine_.state().credits;
}

bool TamaGame::GoodCare() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return loaded_ && engine_.good_care();
}

TamaGame::RpgLink TamaGame::GetRpgLink() const {
    std::lock_guard<std::mutex> lock(mutex_);
    RpgLink l;
    if (!loaded_) return l;
    l.loaded = true;
    l.good_care = engine_.good_care();
    l.furniture = engine_.furniture_bits();
    l.trophies = engine_.trophy_count();
    l.earn_rpg = engine_.state().earn_rpg;
    return l;
}

void TamaGame::FlushNow() {
    // Shutdown handlers may run while another task holds the lock: skip
    // rather than deadlock (the periodic save is at most 5 min old).
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !loaded_) {
        return;
    }
    if (time_t now = ValidNow(); now != 0) {
        engine_.CatchUpTo(now, TzOffset(now));  // up to the current minute
    }
    SaveLocked();
}

void TamaGame::LogSeasonLocked(int32_t today) const {
    char date[16];
    tama::season::FormatDate(today, date, sizeof(date));
    const tama::season::Festival fest = tama::season::FestivalOn(today);
    const tama::PetState& s = engine_.state();
    const int piece = engine_.placed_furniture();
    ESP_LOGI(TAG, "Clock: date %s (%s), festival %s, room %s (%s), furniture %s (%d)", date,
             today != 0 ? "synced" : "NOT set", tama::season::FestivalName(fest),
             tama::RoomName(engine_.ShownRoom(today)), s.bg_auto ? "AUTO" : "manual",
             piece >= 0 ? tama::FurnName(piece) : "none", piece);
}

void TamaGame::Tick(uint32_t daily_steps, int32_t today) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        return;
    }
    int64_t now_us = esp_timer_get_time();
    const int32_t local_day = Today();
    engine_.SetToday(local_day);  // the daily coin caps follow the local date
    if (local_day != logged_day_) {
        logged_day_ = local_day;  // at boot (first tick after load) and on every date change
        LogSeasonLocked(local_day);
    }
    tama::PetState before = engine_.state();

    if (time_t now = ValidNow(); now != 0) {
        CatchUpLocked(now);
        last_uptime_tick_us_ = now_us;
    } else {
        while (now_us - last_uptime_tick_us_ >= kUsPerMin) {
            last_uptime_tick_us_ += kUsPerMin;
            engine_.TickUptimeMinute();
        }
    }
    if (today != 0) {
        engine_.FeedSteps(daily_steps, today);
    }
    tama::Result ev;
    while (engine_.TakeEvent(ev)) {
        PublishLocked(ev);
        save_now_ = true;  // evolutions, visitors
    }
    if (memcmp(&before, &engine_.state(), sizeof(before)) != 0) {
        dirty_ = true;
    }
    const int64_t save_every = low_power_ ? kLockedSaveUs : kPeriodicSaveUs;
    // PR #76: the periodic save (RPG kill credits mark the pet dirty) waits
    // while a fight is on screen, at most kCombatHoldCapMs past its due time;
    // save_now_ events (evolutions, actions) and FlushNow never wait.
    const bool held = !save_now_ && save_guard::RoutineSaveHeld(SaveMirror::GetInstance().combat(),
                                                                (now_us - last_save_us_ - save_every) / 1000);
    if (dirty_ && (save_now_ || now_us - last_save_us_ >= save_every) && !held) {
        SaveLocked();
    }
}

void TamaGame::OnMotionEvent() {
    time_t now = ValidNow();
    if (now == 0) {
        return;
    }
    struct tm t;
    localtime_r(&now, &t);
    int hour = t.tm_hour;
    // The "night" is the evening's date: 01:00 still belongs to yesterday.
    time_t evening = now - 4 * 3600;
    struct tm e;
    localtime_r(&evening, &e);
    int32_t night = (e.tm_year + 1900) * 10000 + (e.tm_mon + 1) * 100 + e.tm_mday;
    std::lock_guard<std::mutex> lock(mutex_);
    if (engine_.OnMotionEvent(hour, night)) {
        tama::Result ev;
        if (engine_.TakeEvent(ev)) {
            PublishLocked(ev);
        }
        dirty_ = true;
        save_now_ = true;
    }
}

tama::Result TamaGame::Do(const std::function<tama::Result(tama::Engine&)>& action) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        tama::Result busy;
        snprintf(busy.msg, sizeof(busy.msg), "TAMA is still booting...");
        return busy;  // the save isn't loaded yet: don't let it be overwritten
    }
    tama::PetState before = engine_.state();
    tama::Result r = action(engine_);
    PublishLocked(r);
    if (memcmp(&before, &engine_.state(), sizeof(before)) != 0) {
        dirty_ = true;
        // Saved on the next Tick (within a second). Failed actions that still
        // changed something (an overfeed, a sleep disturbance) ride along with
        // the next periodic save.
        save_now_ = save_now_ || r.ok;
    }
    return r;
}

tama::PetState TamaGame::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return engine_.state();
}

tama::Engine TamaGame::EngineCopy() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return engine_;
}

tama::EvoParseReport TamaGame::LoadEvoRules(const char* text, size_t len) {
    auto* rules = new tama::EvoRules();
    tama::EvoParseReport rep = rules->Parse(text, len);
    if (rep.bad_lines > 0) {
        ESP_LOGW(TAG, "evo_rules.txt: %d bad line(s), first at line %d (skipped)", rep.bad_lines,
                 rep.first_bad_line);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (rep.rules == 0 || evo_rules_ != nullptr) {
        delete rules;  // nothing usable, or already loaded (published tables stay put)
        return rep;
    }
    evo_rules_ = rules;
    engine_.SetEvoRules(evo_rules_);
    ESP_LOGI(TAG, "evo_rules.txt: %d rule(s) loaded", rep.rules);
    return rep;
}

tama::NamesReport TamaGame::LoadNames(const char* text, size_t len) {
    auto* names = new tama::SpeciesNames();
    const tama::NamesReport rep = names->Parse(text, len);
    if (rep.bad_lines > 0) {
        ESP_LOGW(TAG, "names.txt: %d bad line(s), first at line %d (skipped)", rep.bad_lines, rep.first_bad_line);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (rep.names == 0 || names_.load(std::memory_order_acquire) != nullptr) {
        delete names;  // nothing usable, or already loaded (published tables stay put)
        return rep;
    }
    names_.store(names, std::memory_order_release);
    engine_.SetNames(names);
    ESP_LOGI(TAG, "names.txt: %d custom name(s) loaded (display only%s)", rep.names,
             rep.had_bom ? ", UTF-8 BOM skipped" : "");
    return rep;
}

const char* TamaGame::NameOf(int species_index) const {
    const int i = std::clamp(species_index, 0, tama::kSpeciesTotal - 1);
    const tama::SpeciesNames* names = names_.load(std::memory_order_acquire);
    const char* custom = names != nullptr ? names->Get(i) : nullptr;
    return custom != nullptr ? custom : tama::kSpecies[i].name;
}

namespace {
void LogTable(const char* name, const tama::TableReport& rep) {
    if (rep.bad_lines > 0) {
        ESP_LOGW(TAG, "%s: %d bad line(s), first at line %d (skipped)", name, rep.bad_lines, rep.first_bad_line);
    }
    ESP_LOGI(TAG, "%s: %d row(s) loaded", name, rep.rows);
}
}  // namespace

void TamaGame::LoadBattleTables(const char* stats, size_t stats_len, const char* adventure, size_t adventure_len,
                                const char* colosseum, size_t colosseum_len) {
    auto* t = new tama::BattleTables();
    if (stats != nullptr) LogTable("battle_stats.txt", t->stats.Parse(stats, stats_len));
    if (adventure != nullptr) LogTable("adventure.txt", t->adventure.Parse(adventure, adventure_len));
    if (colosseum != nullptr) LogTable("colosseum.txt", t->colosseum.Parse(colosseum, colosseum_len));
    std::lock_guard<std::mutex> lock(mutex_);
    if (battle_tables_ != nullptr || (t->stats.size() == 0 && t->adventure.size() == 0 && t->colosseum.size() == 0)) {
        delete t;  // nothing usable, or already published
        return;
    }
    // A cup / adventure run started on the built-in tables keeps its counters;
    // the next foe simply comes from the file from now on.
    battle_tables_ = t;
    engine_.SetTables(battle_tables_);
}

TamaGame::Event TamaGame::LastEvent() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return event_;
}

void TamaGame::PublishLocked(const tama::Result& r) {
    if (r.msg[0] == 0) {
        return;
    }
    event_.seq = event_seq_.load() + 1;
    event_.hop = r.ok && r.hop;
    event_.ok = r.ok;
    event_.celebrate = r.ok && r.celebrate;
    event_.food_icon = r.ok ? r.food_icon : static_cast<int8_t>(-1);
    event_.flush = r.ok ? r.flush : static_cast<int8_t>(0);
    strncpy(event_.msg, r.msg, sizeof(event_.msg) - 1);
    event_.msg[sizeof(event_.msg) - 1] = 0;
    event_seq_ = event_.seq;
    ESP_LOGI(TAG, "%s", r.msg);
}

void TamaGame::SaveLocked() {
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open(%s) failed", kNamespace);
        return;
    }
    const tama::PetState& st = engine_.state();
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = nvs_set_blob(h, kKeyPet, &st, sizeof(st));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    SaveMirror::GetInstance().NoteFlashWrite("tama", t0, esp_timer_get_time());  // PR #76
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Save failed: %s", esp_err_to_name(err));
        return;
    }
    dirty_ = false;
    save_now_ = false;
    last_save_us_ = esp_timer_get_time();
    SaveMirror::GetInstance().RequestTama();  // /sdcard/save/tama.sav, at most once a minute
}

tama::Result TamaGame::Care(const std::string& action) {
    using tama::Engine;
    using tama::Result;
    if (action == "feed_food") {
        return Do([](Engine& e) {
            // A stocked favourite, else the most filling stocked meal, else
            // the free Cyber-Ration.
            int fav = e.favorite().meal;
            if (fav >= 0 && (fav == 0 || e.meal_count(fav) > 0)) {
                return e.Feed(fav);
            }
            int best = 0;
            for (int f = 1; f < tama::kMeals; f++) {
                if (e.meal_count(f) > 0 &&
                    (best == 0 || tama::MealInfo(f).hunger > tama::MealInfo(best).hunger)) {
                    best = f;
                }
            }
            return e.Feed(best);
        });
    }
    if (action == "feed_snack") {
        return Do([](Engine& e) {
            // A stocked favourite, else the best stocked snack, else buy the
            // cheapest one.
            int fav = e.favorite().snack;
            if (fav >= 0 && e.snack_count(fav) > 0) {
                return e.Snack(fav);
            }
            int best = -1;
            int cheapest = 0;
            for (int s = 0; s < tama::kAllSnacks; s++) {
                if (e.snack_count(s) > 0 && (best < 0 || tama::SnackInfo(s).happy > tama::SnackInfo(best).happy)) {
                    best = s;
                }
                if (tama::SnackInfo(s).price < tama::SnackInfo(cheapest).price) {
                    cheapest = s;
                }
            }
            return e.Snack(best >= 0 ? best : cheapest);
        });
    }
    if (action == "clean_poop") {
        return Do([](Engine& e) { return e.CleanPoop(); });
    }
    if (action == "medicine" || action == "clean_room") {  // PR #59: clean_room = the old name
        return Do([](Engine& e) { return e.Medicine(); });
    }
    if (action == "farewell") {  // PR #59: after "return to egg", then select_egg
        return Do([](Engine& e) { return e.Farewell(); });
    }
    if (action == "play") {
        return Do([](Engine& e) { return e.Play(); });
    }
    if (action == "daycare_on" || action == "daycare_off") {
        bool on = action == "daycare_on";
        return Do([on](Engine& e) { return e.SetDaycare(on); });
    }
    if (action == "explore") {
        return Do([](Engine& e) { return e.Explore(-1); });
    }
    if (action == "explore_cancel") {
        return Do([](Engine& e) { return e.CancelOuting(); });
    }
    if (action == "lights_off" || action == "lights_on") {
        bool off = action == "lights_off";
        return Do([off](Engine& e) { return e.SetLights(off); });
    }
    if (action == "wake") {
        return Do([](Engine& e) { return e.WakeUp(); });
    }
    if (action == "pet") {
        return PetTap();
    }
    Result r;
    snprintf(r.msg, sizeof(r.msg), "unknown action");
    return r;
}

namespace {
tama::Result FailMsg(const char* msg) {
    tama::Result r;
    snprintf(r.msg, sizeof(r.msg), "%s", msg);
    return r;
}
}  // namespace

tama::Result TamaGame::Care(const std::string& action, const std::string& item) {
    using tama::Engine;
    using tama::Result;
    if (item.empty() && action != "mate") {
        return Care(action);
    }
    if (action == "feed_food" || action == "feed_snack" || action == "feed") {
        // A named dish: meals first, then snacks ("feed it Neon-Boba").
        int meal = action == "feed_snack" ? -1 : tama_voice::MatchFood(item);
        int snack = action == "feed_food" ? -1 : tama_voice::MatchSnack(item);
        if (meal < 0 && snack < 0 && action != "feed") {
            meal = tama_voice::MatchFood(item);
            snack = tama_voice::MatchSnack(item);
        }
        if (meal >= 0) {
            return Do([meal](Engine& e) { return e.Feed(meal); });
        }
        if (snack >= 0) {
            return Do([snack](Engine& e) { return e.Snack(snack); });
        }
        return FailMsg("Unknown food: see shop_equip list");
    }
    if (action == "explore") {
        // An outing (PR #41): starts one (named place, else random), reports a
        // running one, claims a finished one; item "cancel" brings it home.
        std::string low = item;
        for (char& c : low) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (low == "cancel" || low == "return" || low == "home") {
            return Do([](Engine& e) { return e.CancelOuting(); });
        }
        if (low == "claim") {
            return Do([](Engine& e) { return e.ClaimOuting(); });
        }
        int dest = tama_voice::MatchDestination(item);
        if (dest < 0 && !item.empty() && low != "status") {
            return FailMsg("Places: Neon Alley, Akiba, Chrome Docks, Sky-Spire, Sewer");
        }
        return Do([dest](Engine& e) { return e.Explore(dest); });
    }
    if (action == "explore_cancel") {
        return Do([](Engine& e) { return e.CancelOuting(); });
    }
    if (action == "mate") {
        int npc = item.empty() ? -1 : tama_voice::MatchNpc(item);
        if (!item.empty() && npc < 0) {
            return FailMsg("Unknown partner");
        }
        return Do([npc](Engine& e) {
            int partner = npc;
            for (int i = 0; partner < 0 && i < tama::kNpcs; i++) {
                if (e.can_mate(i)) {
                    partner = i;
                }
            }
            if (partner < 0) {
                return e.Mate(0);  // reports why not
            }
            return e.Mate(partner);
        });
    }
    return Care(action);
}

tama::Result TamaGame::SelectEgg(const std::string& egg, bool restart) {
    int type = tama_voice::MatchEgg(egg);
    if (type < 0) {
        return FailMsg("Egg: egg_1..egg_7 or neon / chrome / plasma / tide / glitch");
    }
    return Do([type, restart](tama::Engine& e) {
        if (!e.state().choosing_egg) {
            if (!restart) {
                tama::Result r;
                snprintf(r.msg, sizeof(r.msg), "You already have %s (restart=true to start over)",
                         e.display_name());
                return r;
            }
            e.Reset();
        }
        return e.ChooseEgg(type);
    });
}

tama::Result TamaGame::ShopEquip(const std::string& action, const std::string& category,
                                 const std::string& item, int index) {
    using tama::Engine;
    const std::string cat = tama_voice::Key(category);
    const bool buy = action == "buy";
    const bool equip = action == "equip" || action == "use";
    const bool unequip = action == "unequip" || action == "take_off" || action == "remove";
    if (!buy && !equip && !unequip) {
        return FailMsg("action: buy, equip, unequip or list");
    }
    if (unequip) {
        return Do([](Engine& e) { return e.PlaceFurniture(-1); });
    }
    std::string name = item;
    if (name.empty() && index > 0) {
        name = std::to_string(index);
    }
    if (name.empty()) {
        return FailMsg("Say which item (name or number)");
    }
    const bool any = cat.empty();
    const int32_t today = Today();
    using tama::shop::Category;
    // Buying goes through today's shelf (max 5 per category, rotates daily);
    // owned rooms / furniture can always be placed.
    auto shelf_fail = [](Category c) {
        tama::Result r;
        snprintf(r.msg, sizeof(r.msg), "Not on today's %s shelf (it rotates daily)", tama::shop::CategoryName(c));
        return r;
    };
    // Rooms (AUTO = the festival room in season)
    if (any || cat == "room" || cat == "rooms" || cat == "background" || cat == "bg") {
        const std::string key = tama_voice::Key(name);
        if (key == "auto" || key == "seasonal" || key == "festival") {
            return Do([](Engine& e) { return e.SetRoomAuto(true); });
        }
        int bg = tama_voice::MatchBackground(name);
        if (bg >= 0 && (!any || key.size() >= 3)) {
            return Do([bg, buy, today, shelf_fail](Engine& e) {
                if (!e.owns_bg(bg)) {
                    if (!e.OnShelf(Category::kBg, bg, today)) {
                        return shelf_fail(Category::kBg);
                    }
                    return e.BuyBackground(bg);  // buys + moves in
                }
                (void)buy;
                return e.EquipBackground(bg);
            });
        }
    }
    // House furniture (PR #42; one placed at a time). "wear" / "acc" are
    // kept as old aliases: the head accessories became furniture.
    if (any || cat == "furn" || cat == "furniture" || cat == "decor" || cat == "wear" || cat == "wearable" ||
        cat == "wearables" || cat == "accessory" || cat == "acc" || cat == "accessories") {
        const int piece = any && tama_voice::Key(name).size() < 3 ? -1 : tama_voice::MatchFurniture(name);  // a bare number needs category furn
        if (piece >= 0) {
            return Do([piece, today, shelf_fail](Engine& e) {
                if (!e.owns_furniture(piece)) {
                    if (!e.OnShelf(Category::kFurn, piece, today)) {
                        return shelf_fail(Category::kFurn);
                    }
                    return e.BuyFurniture(piece);  // buys + places it
                }
                if (e.placed_furniture() == piece) {
                    tama::Result r;
                    r.ok = true;
                    snprintf(r.msg, sizeof(r.msg), "%s is already in the room", tama::FurnName(piece));
                    return r;
                }
                return e.PlaceFurniture(piece);
            });
        }
    }
    // Food: buying stocks the bag; "equip" means eat it now.
    if (any || cat == "food" || cat == "meal" || cat == "meals") {
        int f = tama_voice::MatchFood(name);
        if (f >= 0) {
            if (!buy) {
                return Do([f](Engine& e) { return e.Feed(f); });
            }
            return Do([f, today, shelf_fail](Engine& e) {
                return e.OnShelf(Category::kFood, f, today) ? e.BuyFood(f) : shelf_fail(Category::kFood);
            });
        }
    }
    if (any || cat == "snack" || cat == "snacks") {
        int sn = tama_voice::MatchSnack(name);
        if (sn >= 0) {
            if (!buy) {
                return Do([sn](Engine& e) { return e.Snack(sn); });
            }
            return Do([sn, today, shelf_fail](Engine& e) {
                return e.OnShelf(Category::kSnack, sn, today) ? e.BuySnack(sn) : shelf_fail(Category::kSnack);
            });
        }
    }
    // Supplements: buy into the bag; equip / use gives one now.
    if (any || cat == "supp" || cat == "supps" || cat == "supplement" || cat == "supplements") {
        int sp = tama_voice::MatchSupp(name);
        if (sp >= 0) {
            if (!buy) {
                return Do([sp](Engine& e) { return e.UseSupp(sp); });
            }
            return Do([sp, today, shelf_fail](Engine& e) {
                return e.OnShelf(Category::kSupp, sp, today) ? e.BuySupp(sp) : shelf_fail(Category::kSupp);
            });
        }
    }
    return FailMsg("Not in the shop: try shop_equip list");
}

cJSON* TamaGame::ShopJson(const std::string& category) const {
    using tama::shop::Category;
    tama::Engine e = EngineCopy();
    const tama::PetState& s = e.state();
    const int32_t today = Today();
    const std::string cat = tama_voice::Key(category);
    const bool any = cat.empty();
    cJSON* root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "credits", s.credits);
    cJSON_AddStringToObject(root, "festival", tama::season::FestivalName(tama::season::FestivalOn(today)));
    cJSON_AddStringToObject(root, "note", "buy only from today's shelf (max 5 per category, rotates daily); owned "
                                          "rooms / furniture can always be placed");
    // One shelf: today's items with prices, the seasonal one flagged.
    auto shelf = [&](const char* key, Category c) {
        const tama::shop::Shelf sh = e.ShelfOf(c, today);
        cJSON* arr = cJSON_AddArrayToObject(root, key);
        char name[40];
        for (int i = 0; i < sh.count; i++) {
            const int id = sh.item[i];
            cJSON* o = cJSON_CreateObject();
            int price = 0;
            switch (c) {
                case Category::kBg: snprintf(name, sizeof(name), "%s", tama::RoomName(id)); price = tama::RoomPrice(id); break;
                case Category::kFood: snprintf(name, sizeof(name), "%s", tama::MealInfo(id).name); price = tama::MealInfo(id).price; break;
                case Category::kSnack: snprintf(name, sizeof(name), "%s", tama::SnackInfo(id).name); price = tama::SnackInfo(id).price; break;
                case Category::kSupp: snprintf(name, sizeof(name), "%s", tama::kSuppTable[id].name); price = tama::kSuppTable[id].price; break;
                default: snprintf(name, sizeof(name), "%s", tama::FurnName(id)); price = tama::FurnPrice(id); break;
            }
            cJSON_AddStringToObject(o, "name", name);
            cJSON_AddNumberToObject(o, "price", price);
            if (c == Category::kSupp) cJSON_AddStringToObject(o, "effect", tama::kSuppTable[id].hint);
            if (id == sh.featured) cJSON_AddBoolToObject(o, "seasonal", true);
            if ((c == Category::kBg && e.owns_bg(id)) || (c == Category::kFurn && e.owns_furniture(id))) {
                cJSON_AddBoolToObject(o, "owned", true);
            }
            cJSON_AddItemToArray(arr, o);
        }
    };
    if (any || cat.rfind("room", 0) == 0 || cat == "background" || cat == "bg") shelf("rooms_today", Category::kBg);
    if (any || cat.rfind("food", 0) == 0 || cat.rfind("meal", 0) == 0) shelf("meals_today", Category::kFood);
    if (any || cat.rfind("snack", 0) == 0) shelf("snacks_today", Category::kSnack);
    if (any || cat.rfind("supp", 0) == 0) shelf("supplements_today", Category::kSupp);
    if (any || cat.rfind("furn", 0) == 0 || cat.rfind("wear", 0) == 0 || cat.rfind("acc", 0) == 0) {
        shelf("furniture_today", Category::kFurn);
    }
    // Owned: what can be equipped / is in the bag.
    std::string rooms = s.bg_auto ? "AUTO (on)" : "AUTO";
    for (int i = 0; i < tama::kRooms; i++) {
        if (e.owns_bg(i)) rooms += std::string(", ") + tama::RoomName(i) + (!s.bg_auto && s.bg_equipped == i ? " (on)" : "");
    }
    std::string furn;
    for (int k = 0; k < tama::kFurniture; k++) {
        if (!e.owns_furniture(k)) continue;
        furn += std::string(furn.empty() ? "" : ", ") + tama::FurnName(k) + (e.placed_furniture() == k ? " (placed)" : "");
    }
    cJSON_AddStringToObject(root, "owned_rooms", rooms.c_str());
    cJSON_AddStringToObject(root, "owned_furniture", furn.c_str());
    return root;
}

tama::Result TamaGame::PetTap() {
    int64_t now = esp_timer_get_time();
    bool grant;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        grant = last_pet_grant_us_ == 0 || now - last_pet_grant_us_ >= kPetCooldownUs;
    }
    bool granted = false;
    tama::Result r = Do([grant, &granted](tama::Engine& e) {
        uint8_t happy = e.state().happy;
        tama::Result res = e.Pet(grant);
        granted = e.state().happy > happy;
        return res;
    });
    if (granted) {
        std::lock_guard<std::mutex> lock(mutex_);
        last_pet_grant_us_ = now;
    }
    return r;
}

// Training, battle record, colosseum and Field Guide (its own frame: StatusJson
// is already large under -Werror=frame-larger-than).
// Coin breakdown (PR #38): today per source, the caps, the lifetime total.
static __attribute__((noinline)) void AddEarnJson(cJSON* root, const tama::Engine& e) {
    cJSON* earn = cJSON_AddObjectToObject(root, "earnings");
    cJSON_AddNumberToObject(earn, "today_total", e.earned_today_total());
    cJSON_AddNumberToObject(earn, "lifetime_total", e.state().earn_total);
    cJSON* today = cJSON_AddObjectToObject(earn, "today");
    cJSON* caps = cJSON_AddObjectToObject(earn, "daily_caps");
    for (int i = 0; i < tama::earn::kSources; i++) {
        cJSON_AddNumberToObject(today, tama::earn::SourceId(i), e.earned_today(i));
        if (tama::earn::kDailyCap[i] > 0) {
            cJSON_AddNumberToObject(caps, tama::earn::SourceId(i), tama::earn::kDailyCap[i]);
        }
    }
    cJSON_AddStringToObject(earn, "how",
                            "TRAIN 2+ hits, SPAR (win bonus / loss consolation), ADVENTURE waves + boss + first "
                            "clear, COLOSSEUM rounds + champion purse, WC flush / MEDICINE cure, every 500 "
                            "steps, evolving, EXPLORE coin finds");
}

// EXPLORE outing (PR #41): state, place, time / steps left, progress.
static __attribute__((noinline)) void AddOutingJson(cJSON* root, const tama::Engine& e) {
    const tama::PetState& s = e.state();
    cJSON* o = cJSON_AddObjectToObject(root, "outing");
    static const char* const kStates[] = {"home", "away", "back_claim"};
    cJSON_AddStringToObject(o, "state", kStates[std::min<int>(s.outing, 2)]);
    if (s.outing != 0) {
        cJSON_AddStringToObject(o, "place", tama::kDestinationNames[s.outing_dest]);
        cJSON_AddNumberToObject(o, "minutes_left", s.explore_cd);
        cJSON_AddNumberToObject(o, "steps", s.outing_steps);
        cJSON_AddNumberToObject(o, "progress_percent", tama::outing::ProgressPercent(s.explore_cd, s.outing_steps));
    }
    cJSON_AddNumberToObject(o, "trip_minutes", tama::outing::kOutingMinutes);
    cJSON_AddNumberToObject(o, "steps_target", tama::outing::kOutingSteps);
    cJSON_AddNumberToObject(o, "explore_coins_today", e.earned_today(tama::earn::kExplore));
    cJSON_AddNumberToObject(o, "explore_coins_cap", tama::earn::kDailyCap[tama::earn::kExplore]);
}

__attribute__((noinline)) void TamaGame::AddBattleJson(cJSON* root, const tama::Engine& e) {
    const tama::PetState& s = e.state();
    const tama::Stage st = s.choosing_egg ? tama::Stage::kEgg : e.stage();
    cJSON_AddStringToObject(root, "stage_number", tama::StageRoman(st));
    cJSON_AddNumberToObject(root, "cm", s.total_cm);
    cJSON_AddNumberToObject(root, "trainings", s.trainings_total);
    cJSON_AddNumberToObject(root, "trainings_this_stage", s.trainings);
    cJSON_AddNumberToObject(root, "effort", s.effort);
    cJSON_AddNumberToObject(root, "strength", s.strength);
    cJSON_AddNumberToObject(root, "weight_g", s.weight);
    if (!s.choosing_egg) {
        cJSON_AddStringToObject(root, "attribute", tama::AttrName(e.attr()));
        cJSON_AddStringToObject(root, "attr", tama::AttrName(e.attr()));
        cJSON_AddNumberToObject(root, "base_power", e.stats_of(s.egg, s.local).base_power);
        cJSON_AddNumberToObject(root, "effective_power", e.effective_power());
    }
    cJSON_AddNumberToObject(root, "dp", s.dp);
    cJSON_AddNumberToObject(root, "max_dp", tama::kMaxDp);
    cJSON_AddNumberToObject(root, "battle_stats", e.tables() != nullptr ? e.tables()->stats.size() : 0);
    cJSON_AddNumberToObject(root, "areas_cleared", tama::HighestArea(s.areas_cleared));
    cJSON_AddNumberToObject(root, "areas_cleared_bits", s.areas_cleared);
    cJSON_AddBoolToObject(root, "area_7_cleared", e.area_7_cleared());
    if (s.adv_area > 0) {
        cJSON* adv = cJSON_AddObjectToObject(root, "adventure");
        cJSON_AddNumberToObject(adv, "area", s.adv_area);
        cJSON_AddNumberToObject(adv, "waves_cleared", s.adv_wave);
    }
    cJSON_AddNumberToObject(root, "battles", s.battles_total);
    cJSON_AddNumberToObject(root, "wins", s.wins_total);
    cJSON_AddNumberToObject(root, "win_ratio", e.win_ratio());
    cJSON_AddNumberToObject(root, "battles_this_stage", s.stage_battles);
    cJSON_AddNumberToObject(root, "xp", s.xp);
    cJSON_AddNumberToObject(root, "encounters", s.encounters);
    if (s.pending_foe >= 0) {
        cJSON_AddStringToObject(root, "wild_foe_waiting", e.NameOf(s.pending_foe));
    }
    cJSON* tro = cJSON_AddObjectToObject(root, "trophies");
    for (int i = 0; i < tama::kCups; i++) {
        cJSON_AddNumberToObject(tro, tama::kCupTable[i].name, s.trophies[i]);
    }
    cJSON* ids = cJSON_AddArrayToObject(root, "trophy_ids");
    for (int id = 1; id <= tama::kMaxTrophyId; id++) {
        if (e.has_trophy(id)) cJSON_AddItemToArray(ids, cJSON_CreateNumber(id));
    }
    if (s.cup_active > 0) {
        cJSON* cup = cJSON_AddObjectToObject(root, "colosseum");
        cJSON_AddStringToObject(cup, "cup", tama::CupName(s.cup_active));
        cJSON_AddStringToObject(cup, "mode", e.cup_mode(s.cup_active - 1) == 2 ? "2v2" : "1v1");
        cJSON_AddNumberToObject(cup, "rounds_won", s.cup_round);
    }
    int seen = 0, beaten = 0;
    for (int i = 0; i < tama::kSpeciesTotal; i++) {
        seen += (s.guide_seen[i / 8] >> (i % 8)) & 1;
        beaten += (s.guide_beaten[i / 8] >> (i % 8)) & 1;
    }
    cJSON* guide = cJSON_AddObjectToObject(root, "field_guide");
    cJSON_AddNumberToObject(guide, "seen", seen);
    cJSON_AddNumberToObject(guide, "beaten", beaten);
    cJSON_AddNumberToObject(guide, "total", tama::kSpeciesLive);  // PR #65: retired slots excluded
}

tama::Result TamaGame::Train(bool fight) {
    return Do([fight](tama::Engine& e) {
        // A voice session counts as a good one (2 of 3 hits).
        tama::Result r = e.Train(2);
        if (!r.ok || r.foe < 0 || !fight) {
            return r;
        }
        return AutoBattle(e, r.foe, tama::BattleKind::kWild, tama::battle::kNeutralMeter);  // "Beat <foe>!" / "Lost to <foe>"
    });
}

tama::Result TamaGame::BattleWild() {
    return Do([](tama::Engine& e) {
        tama::Result r;
        if (!e.CanBattle(r)) {
            return r;
        }
        const int foe = e.state().pending_foe >= 0 ? e.state().pending_foe : e.WildFoe();
        return AutoBattle(e, foe, tama::BattleKind::kWild, tama::battle::kNeutralMeter);
    });
}

tama::Result TamaGame::Colosseum(const std::string& cup_name) {
    const int cup = tama_voice::MatchCup(cup_name);
    if (cup < 0) {
        return FailMsg("Cups: rookie champion ultimate mega_masters tag tag_masters");
    }
    return Do([cup](tama::Engine& e) {
        tama::Result r = e.StartCup(cup);
        while (r.ok && e.state().cup_active != 0 && e.cup_foe() >= 0) {
            r = AutoBattle(e, e.cup_foe(), tama::BattleKind::kCup, e.cup_meter(1));
        }
        return r;
    });
}

tama::Result TamaGame::Adventure(int area) {
    return Do([area](tama::Engine& e) {
        tama::Result r = e.StartAdventure(area);
        while (r.ok && e.state().adv_area != 0 && e.adventure_foe() >= 0) {
            r = AutoBattle(e, e.adventure_foe(), tama::BattleKind::kAdventure, e.adventure_meter());
        }
        return r;
    });
}

cJSON* TamaGame::StatusJson() const {
    tama::Engine e = EngineCopy();
    const tama::PetState& s = e.state();
    cJSON* root = cJSON_CreateObject();
    if (s.choosing_egg) {
        cJSON_AddStringToObject(root, "species", "none");
        cJSON_AddStringToObject(root, "stage", e.passed_cause() != tama::life::Cause::kNone
                                                   ? "passed away: care action farewell, then pick an egg"
                                                   : "waiting for an egg choice (egg_1..egg_7)");
    } else {
        cJSON_AddStringToObject(root, "species", e.display_name());
        cJSON_AddStringToObject(root, "stage", StageName(e.stage()));
        cJSON_AddStringToObject(root, "egg_type", tama::kEggNames[s.egg]);
        char id[16];
        snprintf(id, sizeof(id), "egg%u_%02u", static_cast<unsigned>(s.egg + 1), static_cast<unsigned>(s.local));
        cJSON_AddStringToObject(root, "species_id", id);
    }
    cJSON_AddNumberToObject(root, "generation", s.gen);
    cJSON_AddNumberToObject(root, "hunger", s.hunger);
    cJSON_AddNumberToObject(root, "happiness", s.happy);
    cJSON_AddNumberToObject(root, "poop", s.poop);
    cJSON_AddBoolToObject(root, "sick", s.sick != 0);
    cJSON_AddNumberToObject(root, "credits", s.credits);
    AddEarnJson(root, e);
    AddOutingJson(root, e);
    cJSON_AddNumberToObject(root, "age_hours", s.age_min / 60);
    cJSON_AddNumberToObject(root, "care_mistakes", s.total_cm);
    // PR #59 "return to egg" (tama_life.h): the score and the sickness clock.
    cJSON* life = cJSON_AddObjectToObject(root, "life");
    cJSON_AddNumberToObject(life, "neglect_score", e.neglect_score());
    cJSON_AddNumberToObject(life, "pass_score", tama::life::kPassScore);
    cJSON_AddNumberToObject(life, "counted_care_mistakes", e.counted_cm());
    cJSON_AddNumberToObject(life, "sick_episodes", s.sick_episodes);
    cJSON_AddNumberToObject(life, "injuries", s.injuries);
    cJSON_AddNumberToObject(life, "sick_untreated_min", s.sick_awake_min);
    cJSON_AddNumberToObject(life, "sick_limit_min", tama::life::kSickPassMinutes);
    cJSON_AddStringToObject(life, "passed", tama::life::CauseText(e.passed_cause()));
    bool alert = e.alert();
    cJSON_AddBoolToObject(root, "alert", alert);
    if (alert) {
        std::string why;
        if (e.bedtime()) why += "bedtime_lights_on ";
        if (!e.resting()) {
            if (s.hunger <= tama::kAlertLow) why += "hungry ";
            if (s.happy <= tama::kAlertLow) why += "unhappy ";
            if (s.poop >= tama::kAlertPoop) why += "needs cleaning ";
        }
        if (s.sick) why += "sick ";
        if (!why.empty()) why.pop_back();
        cJSON_AddStringToObject(root, "alert_reasons", why.c_str());
    }
    cJSON_AddBoolToObject(root, "daycare", s.daycare != 0);
    // Sleep cycle.
    const char* sleep = e.sleep() == tama::Sleep::kNight ? "sleeping"
                        : e.sleep() == tama::Sleep::kNap ? "napping"
                                                         : "awake";
    cJSON_AddStringToObject(root, "sleep", sleep);
    cJSON_AddBoolToObject(root, "lights_on", s.lights_off == 0);
    if (tama::SleepWindow w; !s.choosing_egg && tama::SleepWindowFor(s.egg, s.local, w)) {
        char bed[24];
        snprintf(bed, sizeof(bed), "%02u:%02u-%02u:%02u", static_cast<unsigned>(w.start / 60),
                 static_cast<unsigned>(w.start % 60), static_cast<unsigned>(w.end / 60),
                 static_cast<unsigned>(w.end % 60));
        cJSON_AddStringToObject(root, "bedtime", bed);
    }
    if (e.bedtime()) {
        cJSON_AddStringToObject(root, "bedtime_note",
                                "asleep with the lights on: turn them off (lights_off) or it costs a care mistake");
    }
    if (offline_.minutes > 0) {
        cJSON* off = cJSON_AddObjectToObject(root, "offline_catch_up");
        cJSON_AddNumberToObject(off, "minutes", offline_.minutes);
        cJSON_AddNumberToObject(off, "slept_minutes", offline_.slept_minutes);
        cJSON_AddNumberToObject(off, "decay_paused_minutes", offline_.resting_minutes);
        cJSON_AddNumberToObject(off, "care_mistakes_added", offline_.care_mistakes);
        cJSON_AddNumberToObject(off, "daycare_actions", offline_.daycare_actions);
        if (offline_.had_pet && offline_.local_after != offline_.local_before) {
            cJSON_AddStringToObject(off, "evolved_from", e.NameOf(offline_.egg * tama::kLocalSpecies + offline_.local_before));
            cJSON_AddStringToObject(off, "evolved_to", e.NameOf(offline_.egg * tama::kLocalSpecies + offline_.local_after));
        }
    }
    {
        // PR #42: the placed furniture (the PR #37 `accessory` key is kept
        // for old prompts and now names the same piece), room mode, festival.
        const int32_t today = Today();
        const tama::season::Festival fest = tama::season::FestivalOn(today);
        const int piece = e.placed_furniture();
        const char* furn = piece >= 0 ? tama::FurnName(piece) : "none";
        cJSON_AddStringToObject(root, "furniture", furn);
        cJSON_AddNumberToObject(root, "furniture_id", piece);
        cJSON_AddStringToObject(root, "accessory", furn);
        cJSON_AddStringToObject(root, "room", tama::RoomName(e.ShownRoom(today)));
        cJSON_AddStringToObject(root, "room_mode", s.bg_auto ? "auto" : "manual");
        cJSON_AddStringToObject(root, "seasonal_theme", tama::season::FestivalId(fest));
        // PR #39: what the festival check saw (local date, 0 = clock unknown).
        char date[16];
        tama::season::FormatDate(today, date, sizeof(date));
        cJSON_AddStringToObject(root, "date", date);
        cJSON_AddBoolToObject(root, "time_synced", today != 0);
        cJSON_AddStringToObject(root, "active_season", tama::season::FestivalId(fest));
    }
    if (!s.choosing_egg && e.favorite().meal >= 0) {
        cJSON_AddStringToObject(root, "favorite_meal", tama::kFoodTable[e.favorite().meal].name);
        cJSON_AddStringToObject(root, "favorite_snack", tama::kSnackTable[e.favorite().snack].name);
    }
    // Evolution: time in the stage and what the next branch depends on.
    if (!s.choosing_egg) {
        cJSON* evo = cJSON_AddObjectToObject(root, "evolution");
        cJSON_AddNumberToObject(evo, "stage_minutes", s.stage_min);
        cJSON_AddNumberToObject(evo, "stage_care_mistakes", s.stage_cm);
        cJSON_AddNumberToObject(evo, "stage_steps", s.stage_steps);
        const int32_t next = e.minutes_to_next_stage();
        if (next >= 0) {
            cJSON_AddNumberToObject(evo, "next_stage_in_minutes", next);
            if (const char* gate = e.evolution_gate(); gate[0] != 0) {
                cJSON_AddStringToObject(evo, "waiting_for", gate);
            }
            cJSON_AddStringToObject(evo, "note",
                                    "care mistakes, overfeeds and sleep disturbances pick the branch; Stage III-IV "
                                    "also count training / steps; from Stage IV up, battles and the win ratio "
                                    "decide (>= 80% always evolves, 60-79% half the time, 40-59% a quarter, "
                                    "< 40% never)");
        } else {
            cJSON_AddStringToObject(evo, "note", "final form; mate at 5/5 hearts for a new generation");
        }
        cJSON_AddNumberToObject(evo, "overfeeds", s.overfeeds);
        cJSON_AddNumberToObject(evo, "sleep_disturbances", s.disturb);
        if (const tama::EvoRules* rules = e.evo_rules(); rules != nullptr) {
            cJSON_AddNumberToObject(evo, "custom_rules", rules->size());
            if (const tama::EvoRule* r = e.matched_rule(); r != nullptr) {
                cJSON_AddStringToObject(evo, "custom_rule_next", e.NameOf(s.egg * tama::kLocalSpecies + tama::LiveLocal(s.egg, r->to_local)));
            }
        }
    }
    AddBattleJson(root, e);
    // Inventory (owned items only, to keep the reply short).
    cJSON* inv = cJSON_AddObjectToObject(root, "inventory");
    std::string meals, snacks, furn, rooms;
    std::string supps;
    for (int i = 0; i < tama::kMeals; i++) {
        if (e.meal_count(i) > 0) meals += std::string(tama::MealInfo(i).name) + " x" + std::to_string(e.meal_count(i)) + ", ";
    }
    for (int i = 0; i < tama::kAllSnacks; i++) {
        if (e.snack_count(i) > 0) snacks += std::string(tama::SnackInfo(i).name) + " x" + std::to_string(e.snack_count(i)) + ", ";
    }
    for (int i = 0; i < tama::kSupps; i++) {
        if (s.supp_inv[i] > 0) supps += std::string(tama::kSuppTable[i].name) + " x" + std::to_string(s.supp_inv[i]) + ", ";
    }
    for (int k = 0; k < tama::kFurniture; k++) {
        if (e.owns_furniture(k)) furn += std::string(tama::FurnName(k)) + ", ";
    }
    for (int i = 0; i < tama::kRooms; i++) {
        if (e.owns_bg(i)) rooms += std::string(tama::RoomName(i)) + ", ";
    }
    for (std::string* str : {&meals, &snacks, &supps, &furn, &rooms}) {
        if (str->size() >= 2) str->resize(str->size() - 2);
    }
    cJSON_AddStringToObject(inv, "meals", meals.empty() ? "Cyber-Ration (free)" : meals.c_str());
    cJSON_AddStringToObject(inv, "snacks", snacks.c_str());
    cJSON_AddStringToObject(inv, "supplements", supps.c_str());
    cJSON_AddStringToObject(inv, "furniture", furn.c_str());
    cJSON_AddStringToObject(inv, "wearables", "");  // PR #42: head wearables became furniture
    cJSON_AddStringToObject(inv, "rooms", rooms.c_str());
    // Relationships: everyone met so far (hidden characters once unlocked).
    cJSON* rel = cJSON_AddArrayToObject(root, "relationships");
    for (int i = 0; i < tama::kNpcs; i++) {
        if (!e.met(i) && s.hearts[i] == 0) {
            continue;
        }
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", tama::kNpcTable[i].name);
        cJSON_AddNumberToObject(o, "hearts", s.hearts[i]);
        if (e.can_mate(i)) cJSON_AddBoolToObject(o, "can_mate", true);
        cJSON_AddItemToArray(rel, o);
    }
    return root;
}

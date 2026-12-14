#include "tama_game.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include <cJSON.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <nvs.h>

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
        case tama::Stage::kBaby: return "baby";
        case tama::Stage::kTeen: return "teen";
        case tama::Stage::kAdult: return "adult";
    }
    return "egg";
}

}  // namespace

void TamaGame::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loaded_) {
        return;
    }
    loaded_ = true;
    nvs_handle_t h;
    if (nvs_open(kNamespace, NVS_READONLY, &h) == ESP_OK) {
        tama::PetState blob;
        size_t size = sizeof(blob);
        if (nvs_get_blob(h, kKeyPet, &blob, &size) == ESP_OK && engine_.Load(&blob, size)) {
            ESP_LOGI(TAG, "Loaded GEN %u %s, %lu CR", static_cast<unsigned>(engine_.state().gen),
                     engine_.state().choosing_egg ? "(egg choice)" : engine_.species().name,
                     static_cast<unsigned long>(engine_.state().credits));
        } else {
            ESP_LOGI(TAG, "No pet saved yet: egg choice");
        }
        nvs_close(h);
    }
    // Offline aging: replay the minutes the deck was off (or, if the clock is
    // still unknown, on the first Tick() after it's set).
    if (time_t now = ValidNow(); now != 0) {
        CatchUpLocked(now);
    }
    last_uptime_tick_us_ = esp_timer_get_time();
    // Any esp_restart() (OTA, settings reboot) saves first. Never block there.
    esp_register_shutdown_handler([]() { TamaGame::GetInstance().FlushNow(); });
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
                     engine_.species().name);
        } else {
            snprintf(r.msg, sizeof(r.msg), "Back after %luh%02lum (slept %luh)",
                     static_cast<unsigned long>(minutes / 60), static_cast<unsigned long>(minutes % 60),
                     static_cast<unsigned long>(rep.slept_minutes / 60));
        }
        PublishLocked(r);
    }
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

void TamaGame::Tick(uint32_t daily_steps, int32_t today) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!loaded_) {
        return;
    }
    int64_t now_us = esp_timer_get_time();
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
    if (dirty_ && (save_now_ || now_us - last_save_us_ >= save_every)) {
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
    if (r.ok && memcmp(&before, &engine_.state(), sizeof(before)) != 0) {
        dirty_ = true;
        save_now_ = true;  // saved on the next Tick (within a second)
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
    esp_err_t err = nvs_set_blob(h, kKeyPet, &st, sizeof(st));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Save failed: %s", esp_err_to_name(err));
        return;
    }
    dirty_ = false;
    save_now_ = false;
    last_save_us_ = esp_timer_get_time();
}

tama::Result TamaGame::Care(const std::string& action) {
    using tama::Engine;
    using tama::Result;
    if (action == "feed_food") {
        return Do([](Engine& e) {
            // A stocked favourite, else the most filling stocked meal, else
            // the free Cyber-Ration.
            int fav = e.favorite().meal;
            if (fav >= 0 && (fav == 0 || e.state().food_inv[fav] > 0)) {
                return e.Feed(fav);
            }
            int best = 0;
            for (int f = 1; f < tama::kFoods; f++) {
                if (e.state().food_inv[f] > 0 &&
                    (best == 0 || tama::kFoodTable[f].hunger > tama::kFoodTable[best].hunger)) {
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
            if (fav >= 0 && e.state().snack_inv[fav] > 0) {
                return e.Snack(fav);
            }
            int best = -1;
            int cheapest = 0;
            for (int s = 0; s < tama::kSnacks; s++) {
                if (e.state().snack_inv[s] > 0 &&
                    (best < 0 || tama::kSnackTable[s].happy > tama::kSnackTable[best].happy)) {
                    best = s;
                }
                if (tama::kSnackTable[s].price < tama::kSnackTable[cheapest].price) {
                    cheapest = s;
                }
            }
            return e.Snack(best >= 0 ? best : cheapest);
        });
    }
    if (action == "clean_poop") {
        return Do([](Engine& e) { return e.CleanPoop(); });
    }
    if (action == "clean_room") {
        return Do([](Engine& e) { return e.CleanRoom(); });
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
    if (action == "lights_off" || action == "lights_on") {
        bool off = action == "lights_off";
        return Do([off](Engine& e) { return e.SetLights(off); });
    }
    Result r;
    snprintf(r.msg, sizeof(r.msg), "unknown action");
    return r;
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

cJSON* TamaGame::StatusJson() const {
    tama::Engine e = EngineCopy();
    const tama::PetState& s = e.state();
    cJSON* root = cJSON_CreateObject();
    if (s.choosing_egg) {
        cJSON_AddStringToObject(root, "species", "none");
        cJSON_AddStringToObject(root, "stage", "waiting for an egg choice (Neon Bio-Egg or Chrome Core-Egg)");
    } else {
        cJSON_AddStringToObject(root, "species", e.species().name);
        cJSON_AddStringToObject(root, "stage", StageName(e.stage()));
        cJSON_AddStringToObject(root, "egg_type", s.egg == 0 ? "Neon Bio-Egg" : "Chrome Core-Egg");
    }
    cJSON_AddNumberToObject(root, "generation", s.gen);
    cJSON_AddNumberToObject(root, "hunger", s.hunger);
    cJSON_AddNumberToObject(root, "happiness", s.happy);
    cJSON_AddNumberToObject(root, "poop", s.poop);
    cJSON_AddBoolToObject(root, "sick", s.sick != 0);
    cJSON_AddNumberToObject(root, "credits", s.credits);
    cJSON_AddNumberToObject(root, "age_hours", s.age_min / 60);
    cJSON_AddNumberToObject(root, "care_mistakes", s.total_cm);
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
            cJSON_AddStringToObject(off, "evolved_from", tama::Species(offline_.egg, offline_.local_before).name);
            cJSON_AddStringToObject(off, "evolved_to", tama::Species(offline_.egg, offline_.local_after).name);
        }
    }
    if (s.wear_equipped >= 0) {
        std::string w = std::string(tama::kWearColorNames[s.wear_equipped % 3]) + " " +
                        tama::kWearKindNames[s.wear_equipped / 3];
        cJSON_AddStringToObject(root, "wearing", w.c_str());
    }
    cJSON_AddStringToObject(root, "room", tama::kBackgroundNames[s.bg_equipped]);
    if (!s.choosing_egg && e.favorite().meal >= 0) {
        cJSON_AddStringToObject(root, "favorite_meal", tama::kFoodTable[e.favorite().meal].name);
        cJSON_AddStringToObject(root, "favorite_snack", tama::kSnackTable[e.favorite().snack].name);
    }
    return root;
}

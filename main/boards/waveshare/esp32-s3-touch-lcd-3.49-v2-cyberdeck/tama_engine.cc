#include "tama_engine.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace tama {

namespace {

// Decay periods in minutes (babies need more attention).
uint16_t HungerPeriod(Stage st) { return st == Stage::kBaby ? 30 : 60; }
uint16_t HappyPeriod(Stage st) { return st == Stage::kBaby ? 45 : 75; }
uint16_t PoopPeriod(Stage st) { return st == Stage::kBaby ? 60 : 180; }

constexpr uint16_t kNeglectFirstCm = 15;  // a stat at 0 for 15 min = 1 care mistake
constexpr uint16_t kNeglectRepeat = 60;   // then one more per hour
constexpr uint16_t kSickAfterMin = 30;    // poop >= 3 for 30 min

uint8_t Add(uint8_t v, int d, int max) { return static_cast<uint8_t>(std::clamp<int>(v + d, 0, max)); }

}  // namespace

Engine::Engine() { Reset(); }

void Engine::Reset() {
    uint32_t rng = s_.rng != 0 ? s_.rng : 0x9E3779B9u;
    s_ = {};
    s_.magic = kSaveMagic;
    s_.version = kSaveVersion;
    s_.choosing_egg = 1;
    s_.gen = 1;
    s_.hunger = kMaxStat;
    s_.happy = kMaxStat;
    s_.credits = kStartCredits;
    s_.wear_equipped = -1;
    s_.bg_owned = 1;
    s_.rng = rng;
}

namespace {

// v1 -> v2: identical fields, longer inventory arrays. Copy the parts before
// and after the arrays by offset, then the old counts into the new slots.
bool MigrateV1(const void* blob, PetStateV2& out) {
    PetStateV1 v1;
    memcpy(&v1, blob, sizeof(v1));
    if (v1.magic != kSaveMagic || v1.version != 1) {
        return false;
    }
    out = {};
    memcpy(&out, &v1, offsetof(PetStateV1, food_inv));
    memcpy(out.food_inv, v1.food_inv, sizeof(v1.food_inv));
    memcpy(out.snack_inv, v1.snack_inv, sizeof(v1.snack_inv));
    // wear_owned .. rng hold only <= 4-byte fields, so they keep their relative
    // layout; the 8-byte epoch's padding differs between the versions.
    memcpy(reinterpret_cast<uint8_t*>(&out) + offsetof(PetStateV2, wear_owned),
           reinterpret_cast<const uint8_t*>(&v1) + offsetof(PetStateV1, wear_owned),
           offsetof(PetStateV1, rng) + sizeof(v1.rng) - offsetof(PetStateV1, wear_owned));
    static_assert(offsetof(PetStateV2, rng) - offsetof(PetStateV2, wear_owned) ==
                      offsetof(PetStateV1, rng) - offsetof(PetStateV1, wear_owned),
                  "v1 tail layout");
    out.last_epoch = v1.last_epoch;
    out.daycare_actions = v1.daycare_actions;
    out.version = 2;
    return true;
}

}  // namespace

bool Engine::Load(const void* blob, uint32_t size) {
    if (blob == nullptr) {
        return false;
    }
    PetState in = {};
    PetStateV2& base = in;  // v3 = v2 fields + sleep fields (zero: awake, lights on)
    if (size == sizeof(PetState)) {
        memcpy(&in, blob, sizeof(in));
    } else if (size == sizeof(PetStateV2)) {
        memcpy(&base, blob, sizeof(base));
        if (base.version != 2) {
            return false;
        }
        base.version = kSaveVersion;
    } else if (size == sizeof(PetStateV1)) {
        if (!MigrateV1(blob, base)) {
            return false;
        }
        base.version = kSaveVersion;
    } else {
        return false;
    }
    if (in.magic != kSaveMagic || in.version != kSaveVersion || in.egg >= kEggTypes ||
        in.local >= kLocalSpecies) {
        return false;
    }
    in.hunger = std::min<uint8_t>(in.hunger, kMaxStat);
    in.happy = std::min<uint8_t>(in.happy, kMaxStat);
    in.poop = std::min<uint8_t>(in.poop, kMaxPoop);
    in.bg_owned |= 1;
    if (in.wear_equipped >= kWearables) {
        in.wear_equipped = -1;
    }
    if (in.bg_equipped >= kBackgrounds) {
        in.bg_equipped = 0;
    }
    if (in.rng == 0) {
        in.rng = 0x9E3779B9u;
    }
    if (in.sleep > static_cast<uint8_t>(Sleep::kNap)) {
        in.sleep = 0;
    }
    in.lights_off = in.lights_off ? 1 : 0;
    s_ = in;
    return true;
}

uint32_t Engine::Rand(uint32_t n) {
    uint32_t x = s_.rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_.rng = x;
    return n == 0 ? 0 : x % n;
}

bool Engine::alert() const {
    if (s_.choosing_egg || stage() == Stage::kEgg) {
        return false;
    }
    if (bedtime() || s_.sick) {
        return true;
    }
    if (resting()) {
        return false;  // asleep: hunger / happiness / poop wait for the morning
    }
    return s_.hunger <= kAlertLow || s_.happy <= kAlertLow || s_.poop >= kAlertPoop;
}

bool Engine::can_mate(int npc) const {
    return npc >= 0 && npc < kNpcs && !s_.choosing_egg && stage() == Stage::kAdult &&
           s_.hearts[npc] >= kMaxHearts;
}

Result Engine::Fail(const char* fmt, ...) {
    Result r;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r.msg, sizeof(r.msg), fmt, ap);
    va_end(ap);
    return r;
}

Result Engine::Ok(bool hop, const char* fmt, ...) {
    Result r;
    r.ok = true;
    r.hop = hop;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r.msg, sizeof(r.msg), fmt, ap);
    va_end(ap);
    return r;
}

bool Engine::NeedsPet(Result& r) const {
    if (s_.choosing_egg) {
        r = {};
        snprintf(r.msg, sizeof(r.msg), "Choose an egg first");
        return false;
    }
    if (stage() == Stage::kEgg) {
        r = {};
        snprintf(r.msg, sizeof(r.msg), "The egg is still incubating...");
        return false;
    }
    return true;
}

bool Engine::Awake(Result& r) {
    if (!NeedsPet(r)) {
        return false;
    }
    if (asleep()) {
        r = Fail("Zzz... %s is %s", species().name, sleep() == Sleep::kNap ? "napping" : "asleep");
        return false;
    }
    return true;
}

// ============================================================== sleep

namespace {

constexpr uint16_t Hm(int h, int m) { return static_cast<uint16_t>(h * 60 + m); }

// Night-owl adults keep late hours (23:30-09:00).
bool Nocturnal(const char* name) {
    static const char* const kOwls[] = {"Neko-Runner", "Viper-Byte", "Chrono-Owl"};
    for (const char* n : kOwls) {
        if (strcmp(n, name) == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool SleepWindowFor(int egg, int local, SleepWindow& out) {
    switch (StageOf(local)) {
        case Stage::kEgg: return false;
        case Stage::kBaby: out = {Hm(20, 0), Hm(7, 0)}; return true;
        case Stage::kTeen: out = {Hm(21, 0), Hm(7, 30)}; return true;
        case Stage::kAdult:
            out = Nocturnal(Species(egg, local).name) ? SleepWindow{Hm(23, 30), Hm(9, 0)}
                                                      : SleepWindow{Hm(22, 0), Hm(8, 0)};
            return true;
    }
    return false;
}

bool InWindow(const SleepWindow& w, int minute_of_day) {
    if (minute_of_day < 0) {
        return false;
    }
    return w.start <= w.end ? (minute_of_day >= w.start && minute_of_day < w.end)
                            : (minute_of_day >= w.start || minute_of_day < w.end);
}

// Sleep-state transitions for this minute (stage >= baby).
void Engine::UpdateSleep(int minute_of_day) {
    SleepWindow w;
    bool night = SleepWindowFor(s_.egg, s_.local, w) && InWindow(w, minute_of_day);
    const Sleep was = sleep();
    if (night) {
        if (was != Sleep::kNight) {
            s_.sleep = static_cast<uint8_t>(Sleep::kNight);
            s_.nap_left = 0;
            s_.awake_min = 0;
            s_.lights_late_min = 0;
            s_.lights_cm_night = 0;
            if (s_.daycare && !s_.lights_off) {
                s_.lights_off = 1;  // Anya tucks it in
                s_.daycare_actions++;
                event_ = Ok(false, "Bedtime: Anya turned off the lights");
            } else {
                event_ = Ok(false, s_.lights_off ? "%s fell asleep. Zzz..." : "%s is sleepy: lights off!",
                            species().name);
            }
            has_event_ = true;
        }
        return;
    }
    if (was == Sleep::kNight) {
        s_.sleep = static_cast<uint8_t>(Sleep::kAwake);
        s_.lights_off = 0;  // morning: lights on
        s_.awake_min = 0;
        event_ = Ok(true, "Good morning, %s!", species().name);
        has_event_ = true;
        return;
    }
    if (was == Sleep::kNap) {
        if (s_.nap_left > 0) {
            s_.nap_left--;
        }
        if (s_.nap_left == 0) {
            s_.sleep = static_cast<uint8_t>(Sleep::kAwake);
            s_.napped = 1;
            s_.awake_min = 0;
            event_ = Ok(true, "%s woke up from a nap", species().name);
            has_event_ = true;
        }
        return;
    }
    if (s_.awake_min < UINT16_MAX) {
        s_.awake_min++;
    }
    if (stage() == Stage::kBaby && !s_.napped && s_.awake_min >= kBabyNapAfterMinutes) {
        s_.sleep = static_cast<uint8_t>(Sleep::kNap);
        s_.nap_left = kBabyNapMinutes;
        event_ = Ok(false, "%s is taking a nap. Zzz...", species().name);
        has_event_ = true;
    }
}

// ============================================================== time

void Engine::TickMinute(int minute_of_day) {
    if (s_.choosing_egg) {
        return;
    }
    s_.age_min++;
    s_.stage_min++;
    if (s_.explore_cd > 0) {
        s_.explore_cd--;
    }
    if (s_.play_cd > 0) {
        s_.play_cd--;
    }
    Stage st = stage();
    uint32_t stage_len = st == Stage::kEgg ? kEggMinutes : st == Stage::kBaby ? kBabyMinutes
                         : st == Stage::kTeen                                 ? kTeenMinutes
                                                                              : UINT32_MAX;
    if (st == Stage::kEgg) {
        s_.sleep = 0;
        if (s_.stage_min >= stage_len) {
            Evolve();
        }
        return;
    }

    UpdateSleep(minute_of_day);
    if (bedtime()) {
        // Lights left on past bedtime: restless sleep, one care mistake a night.
        if (s_.lights_late_min < UINT16_MAX) {
            s_.lights_late_min++;
        }
        if (s_.lights_late_min >= kLightsOnGraceMinutes && !s_.lights_cm_night) {
            s_.lights_cm_night = 1;
            s_.stage_cm++;
            s_.total_cm++;
            event_ = Ok(false, "%s couldn't sleep with the lights on", species().name);
            has_event_ = true;
        }
    }
    if (resting()) {
        // Asleep in the dark (or napping): the care timers wait for morning.
        if (s_.daycare) {
            Daycare();
        }
        if (s_.stage_min >= stage_len) {
            s_.stage_min = stage_len;  // evolves on waking
        }
        return;
    }

    if (++s_.hunger_timer >= HungerPeriod(st)) {
        s_.hunger_timer = 0;
        s_.hunger = Add(s_.hunger, -1, kMaxStat);
    }
    uint16_t happy_period = HappyPeriod(st) / (s_.sick ? 2 : 1);
    if (++s_.happy_timer >= happy_period) {
        s_.happy_timer = 0;
        s_.happy = Add(s_.happy, -1, kMaxStat);
    }
    if (++s_.poop_timer >= PoopPeriod(st)) {
        s_.poop_timer = 0;
        s_.poop = Add(s_.poop, 1, kMaxPoop);
    }
    if (s_.poop >= 3) {
        if (!s_.sick && ++s_.dirty_min >= kSickAfterMin) {
            s_.sick = 1;
            s_.dirty_min = 0;
            s_.stage_cm++;
            s_.total_cm++;
            event_ = Ok(false, "%s got sick from the mess!", species().name);
            has_event_ = true;
        }
    } else {
        s_.dirty_min = 0;
    }

    if (s_.daycare) {
        Daycare();
    }

    if (s_.hunger == 0 || s_.happy == 0) {
        s_.neglect_min++;
        if (s_.neglect_min == kNeglectFirstCm ||
            (s_.neglect_min > kNeglectFirstCm && (s_.neglect_min - kNeglectFirstCm) % kNeglectRepeat == 0)) {
            s_.stage_cm++;
            s_.total_cm++;
        }
    } else {
        s_.neglect_min = 0;
    }

    // Evolve only while awake; a baby evolves after its first nap.
    bool ready = st != Stage::kBaby || s_.napped;
    if (s_.stage_min >= stage_len && !asleep() && ready) {
        Evolve();
    } else if (s_.stage_min >= stage_len) {
        s_.stage_min = stage_len;
    }
}

void Engine::Daycare() {
    // Anya keeps everything topped up for free, so no care mistakes happen.
    bool acted = false;
    if (s_.hunger <= 2) {
        s_.hunger = Add(s_.hunger, 2, kMaxStat);
        acted = true;
    }
    if (s_.happy <= 2) {
        s_.happy = Add(s_.happy, 2, kMaxStat);
        acted = true;
    }
    if (s_.poop >= 1) {
        s_.poop = 0;
        s_.dirty_min = 0;
        acted = true;
    }
    if (s_.sick) {
        s_.sick = 0;
        acted = true;
    }
    if (acted) {
        s_.daycare_actions++;
    }
}

void Engine::Evolve() {
    const char* old_name = species().name;
    Stage st = stage();
    int next = s_.local;
    if (st == Stage::kEgg) {
        next = 1;
    } else if (st == Stage::kBaby) {
        next = TeenFor(s_.stage_cm);
    } else if (st == Stage::kTeen) {
        next = AdultFor(s_.local, s_.stage_cm, s_.stage_steps);
    } else {
        return;
    }
    s_.local = static_cast<uint8_t>(next);
    s_.stage_min = 0;
    s_.stage_cm = 0;
    s_.stage_steps = 0;
    s_.hunger_timer = s_.happy_timer = 0;
    s_.napped = 0;
    s_.awake_min = 0;
    if (st == Stage::kEgg) {
        s_.hunger = 3;
        s_.happy = 3;
        event_ = Ok(true, "It hatched! Meet %s", species().name);
    } else {
        event_ = Ok(true, "%s evolved into %s!", old_name, species().name);
    }
    has_event_ = true;
}

uint32_t Engine::CatchUpTo(int64_t now_epoch_s, int32_t tz_offset_s, CatchUpReport* report) {
    if (report != nullptr) {
        *report = {};
    }
    if (now_epoch_s <= 0) {
        return 0;
    }
    if (s_.last_epoch <= 0 || now_epoch_s < s_.last_epoch) {
        s_.last_epoch = now_epoch_s;
        return 0;
    }
    int64_t minutes = (now_epoch_s - s_.last_epoch) / 60;
    if (minutes <= 0) {
        return 0;
    }
    uint32_t run = static_cast<uint32_t>(std::min<int64_t>(minutes, kMaxCatchUpMinutes));
    // Past the cap only the most recent `run` minutes are replayed.
    int64_t first = s_.last_epoch + (minutes - run) * 60;
    CatchUpReport rep;
    rep.had_pet = !s_.choosing_egg;
    rep.egg = static_cast<int8_t>(s_.egg);
    rep.local_before = static_cast<int8_t>(s_.local);
    rep.stage_before = static_cast<uint8_t>(stage());
    const uint16_t cm0 = s_.total_cm;
    const uint32_t dc0 = s_.daycare_actions;
    for (uint32_t i = 0; i < run; i++) {
        // The minute that ends at this epoch, in local time.
        int64_t local = first + static_cast<int64_t>(i + 1) * 60 + tz_offset_s;
        int mod = static_cast<int>(((local / 60) % 1440 + 1440) % 1440);
        TickMinute(mod);
        if (asleep()) {
            rep.slept_minutes++;
        }
        if (resting()) {
            rep.resting_minutes++;
        }
    }
    rep.minutes = run;
    rep.care_mistakes = static_cast<uint16_t>(s_.total_cm - cm0);
    rep.daycare_actions = s_.daycare_actions - dc0;
    rep.local_after = static_cast<int8_t>(s_.local);
    rep.stage_after = static_cast<uint8_t>(stage());
    if (report != nullptr) {
        *report = rep;
    }
    // Keep the sub-minute remainder; drop whatever was beyond the cap.
    s_.last_epoch = minutes > run ? now_epoch_s - (now_epoch_s - s_.last_epoch) % 60
                                  : s_.last_epoch + minutes * 60;
    return run;
}

void Engine::FeedSteps(uint32_t daily_steps, int32_t day) {
    if (day != s_.steps_day) {
        // New day (or first run): the counter restarted from 0.
        s_.steps_day = day;
        s_.steps_seen = 0;
    }
    if (daily_steps < s_.steps_seen) {
        s_.steps_seen = daily_steps;
        return;
    }
    uint32_t delta = daily_steps - s_.steps_seen;
    s_.steps_seen = daily_steps;
    if (delta == 0) {
        return;
    }
    if (!s_.choosing_egg) {
        s_.stage_steps += delta;
    }
    s_.step_carry += delta;
    s_.credits += s_.step_carry / kStepsPerCredit;
    s_.step_carry %= kStepsPerCredit;

    if (daily_steps >= kActiveSteps && day != 0 && s_.solar_day != day) {
        s_.solar_day = day;
        bool first = !met(kNpcSolarKitsune);
        AddHeart(kNpcSolarKitsune);
        event_ = Ok(true, first ? "Solar-Kitsune appeared! (3k steps)" : "Solar-Kitsune visits: +1 heart");
        has_event_ = true;
    }
}

bool Engine::OnMotionEvent(int hour, int32_t night) {
    if (!(hour >= 22 || hour < 4) || night == 0 || s_.glitch_night == night) {
        return false;
    }
    s_.glitch_night = night;
    bool first = !met(kNpcGlitchPhantom);
    AddHeart(kNpcGlitchPhantom);
    event_ = Ok(true, first ? "A Glitch-Phantom flickers in..." : "Glitch-Phantom: +1 heart");
    has_event_ = true;
    return true;
}

bool Engine::TakeEvent(Result& out) {
    if (!has_event_) {
        return false;
    }
    out = event_;
    has_event_ = false;
    return true;
}

void Engine::AddHeart(int npc) {
    s_.npc_met |= static_cast<uint16_t>(1u << npc);
    s_.hearts[npc] = Add(s_.hearts[npc], 1, kMaxHearts);
}

// ============================================================== actions

Result Engine::ChooseEgg(int egg) {
    if (!s_.choosing_egg) {
        return Fail("You already have a pet");
    }
    if (egg < 0 || egg >= kEggTypes) {
        return Fail("Unknown egg");
    }
    s_.choosing_egg = 0;
    s_.egg = static_cast<uint8_t>(egg);
    s_.local = 0;
    s_.age_min = s_.stage_min = 0;
    s_.stage_cm = s_.total_cm = 0;
    s_.stage_steps = 0;
    s_.hunger = s_.happy = kMaxStat;
    s_.poop = 0;
    s_.sick = 0;
    s_.neglect_min = s_.dirty_min = 0;
    s_.hunger_timer = s_.happy_timer = s_.poop_timer = 0;
    s_.explore_cd = s_.play_cd = 0;
    s_.lights_off = s_.sleep = s_.napped = s_.lights_cm_night = 0;
    s_.awake_min = s_.nap_left = s_.lights_late_min = 0;
    return Ok(true, "%s is incubating (GEN %u)", species().name, static_cast<unsigned>(s_.gen));
}

Result Engine::Feed(int food) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (food < 0 || food >= kFoods) {
        return Fail("Unknown food");
    }
    const FoodInfo& f = kFoodTable[food];
    if (s_.hunger >= kMaxStat) {
        return Fail("%s is full", species().name);
    }
    if (s_.food_inv[food] > 0) {
        s_.food_inv[food]--;
    } else if (f.price > s_.credits) {
        return Fail("%s costs %u CR", f.name, static_cast<unsigned>(f.price));
    } else {
        s_.credits -= f.price;
    }
    s_.hunger = Add(s_.hunger, f.hunger, kMaxStat);
    bool fav = favorite().meal == food;
    s_.happy = Add(s_.happy, f.happy + (fav ? 1 : 0), kMaxStat);
    s_.hunger_timer = 0;
    Result ok = fav ? Ok(true, "<3 Favorite %s! HAP +1", f.name)
                    : Ok(true, "Ate %s! HUN %u/5", f.name, static_cast<unsigned>(s_.hunger));
    ok.celebrate = fav;
    ok.food_icon = static_cast<int8_t>(food);
    return ok;
}

Result Engine::Snack(int snack) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (snack < 0 || snack >= kSnacks) {
        return Fail("Unknown snack");
    }
    const FoodInfo& f = kSnackTable[snack];
    if (s_.happy >= kMaxStat) {
        return Fail("%s is already happy", species().name);
    }
    if (s_.snack_inv[snack] > 0) {
        s_.snack_inv[snack]--;
    } else if (f.price > s_.credits) {
        return Fail("%s costs %u CR", f.name, static_cast<unsigned>(f.price));
    } else {
        s_.credits -= f.price;
    }
    bool fav = favorite().snack == snack;
    s_.happy = Add(s_.happy, f.happy + (fav ? 1 : 0), kMaxStat);
    s_.happy_timer = 0;
    Result ok = fav ? Ok(true, "<3 Favorite %s! HAP %u/5", f.name, static_cast<unsigned>(s_.happy))
                    : Ok(true, "Yum, %s! HAP %u/5", f.name, static_cast<unsigned>(s_.happy));
    ok.celebrate = fav;
    ok.food_icon = static_cast<int8_t>(kFoods + snack);
    return ok;
}

Result Engine::CleanPoop() {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    if (s_.poop == 0) {
        return Fail("Nothing to clean");
    }
    s_.poop = 0;
    s_.dirty_min = 0;
    return Ok(true, "Flushed! Squeaky clean");
}

Result Engine::CleanRoom() {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    if (s_.poop == 0 && !s_.sick) {
        return Fail("The room is already spotless");
    }
    if (s_.credits < kCleanRoomPrice) {
        return Fail("Deep clean costs %u CR", static_cast<unsigned>(kCleanRoomPrice));
    }
    s_.credits -= kCleanRoomPrice;
    bool was_sick = s_.sick;
    s_.poop = 0;
    s_.dirty_min = 0;
    s_.sick = 0;
    s_.happy = Add(s_.happy, 1, kMaxStat);
    return Ok(true, was_sick ? "Deep clean + nano-meds: cured!" : "Room sanitized! HAP +1");
}

Result Engine::Play() {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (s_.play_cd > 0) {
        return Fail("%s needs a breather", species().name);
    }
    if (s_.hunger == 0) {
        return Fail("Too hungry to play");
    }
    s_.play_cd = kPlayCooldownMinutes;
    s_.happy = Add(s_.happy, 1, kMaxStat);
    s_.happy_timer = 0;
    uint32_t tip = 1 + Rand(5);  // small variable reward
    s_.credits += tip;
    return Ok(true, "Played tag! HAP +1, +%u CR", static_cast<unsigned>(tip));
}

Result Engine::Explore(int destination) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (stage() != Stage::kAdult) {
        return Fail("Exploring unlocks at the Adult stage");
    }
    if (s_.explore_cd > 0) {
        return Fail("Resting: %u min until the next trip", static_cast<unsigned>(s_.explore_cd));
    }
    if (s_.hunger == 0) {
        return Fail("Too hungry to explore");
    }
    if (destination < 0 || destination >= kDestinations) {
        destination = static_cast<int>(Rand(kDestinations));
    }
    s_.explore_cd = kExploreCooldownMinutes;
    s_.hunger = Add(s_.hunger, -1, kMaxStat);
    const char* place = kDestinationNames[destination];
    uint32_t roll = Rand(100);
    if (roll < 50) {
        int npc = destination * 2 + static_cast<int>(Rand(2));
        AddHeart(npc);
        return Ok(true, "%s: met %s (%u/5)", place, kNpcTable[npc].name,
                  static_cast<unsigned>(s_.hearts[npc]));
    }
    if (roll < 80) {
        uint32_t cr = 5 + Rand(36);
        s_.credits += cr;
        return Ok(true, "%s: found %u CR", place, static_cast<unsigned>(cr));
    }
    // An item: usually food, sometimes a wearable you don't own yet.
    if (Rand(6) == 0 && s_.wear_owned != (1u << kWearables) - 1) {
        int w = static_cast<int>(Rand(kWearables));
        while (owns_wear(w)) {
            w = (w + 1) % kWearables;
        }
        s_.wear_owned |= 1u << w;
        return Ok(true, "%s: found %s %s!", place, kWearColorNames[w % 3], kWearKindNames[w / 3]);
    }
    if (Rand(2) == 0) {
        int f = 1 + static_cast<int>(Rand(kFoods - 1));
        s_.food_inv[f] = Add(s_.food_inv[f], 1, 99);
        return Ok(true, "%s: found %s", place, kFoodTable[f].name);
    }
    int sn = static_cast<int>(Rand(kSnacks));
    s_.snack_inv[sn] = Add(s_.snack_inv[sn], 1, 99);
    return Ok(true, "%s: found %s", place, kSnackTable[sn].name);
}

Result Engine::BuyFood(int food) {
    if (food < 1 || food >= kFoods) {
        return Fail("Cyber-Ration is free, no need to stock it");
    }
    const FoodInfo& f = kFoodTable[food];
    if (s_.credits < f.price) {
        return Fail("Need %u CR", static_cast<unsigned>(f.price));
    }
    if (s_.food_inv[food] >= 99) {
        return Fail("Bag full");
    }
    s_.credits -= f.price;
    s_.food_inv[food]++;
    return Ok(false, "Bought %s (x%u)", f.name, static_cast<unsigned>(s_.food_inv[food]));
}

Result Engine::BuySnack(int snack) {
    if (snack < 0 || snack >= kSnacks) {
        return Fail("Unknown snack");
    }
    const FoodInfo& f = kSnackTable[snack];
    if (s_.credits < f.price) {
        return Fail("Need %u CR", static_cast<unsigned>(f.price));
    }
    if (s_.snack_inv[snack] >= 99) {
        return Fail("Bag full");
    }
    s_.credits -= f.price;
    s_.snack_inv[snack]++;
    return Ok(false, "Bought %s (x%u)", f.name, static_cast<unsigned>(s_.snack_inv[snack]));
}

Result Engine::BuyWear(int index) {
    if (index < 0 || index >= kWearables) {
        return Fail("Unknown wearable");
    }
    if (owns_wear(index)) {
        return EquipWear(index);
    }
    uint16_t price = WearPrice(index);
    if (s_.credits < price) {
        return Fail("Need %u CR", static_cast<unsigned>(price));
    }
    s_.credits -= price;
    s_.wear_owned |= 1u << index;
    s_.wear_equipped = static_cast<int8_t>(index);
    return Ok(true, "Bought + equipped %s %s", kWearColorNames[index % 3], kWearKindNames[index / 3]);
}

Result Engine::BuyBackground(int index) {
    if (index < 0 || index >= kBackgrounds) {
        return Fail("Unknown room");
    }
    if (owns_bg(index)) {
        return EquipBackground(index);
    }
    uint16_t price = BackgroundPrice(index);
    if (s_.credits < price) {
        return Fail("Need %u CR", static_cast<unsigned>(price));
    }
    s_.credits -= price;
    s_.bg_owned |= static_cast<uint16_t>(1u << index);
    s_.bg_equipped = static_cast<uint8_t>(index);
    return Ok(false, "Moved into %s", kBackgroundNames[index]);
}

Result Engine::EquipWear(int index) {
    if (index < 0) {
        s_.wear_equipped = -1;
        return Ok(false, "Took it off");
    }
    if (index >= kWearables || !owns_wear(index)) {
        return Fail("Not in your bag");
    }
    if (s_.wear_equipped == index) {
        s_.wear_equipped = -1;
        return Ok(false, "Took off %s", kWearKindNames[index / 3]);
    }
    s_.wear_equipped = static_cast<int8_t>(index);
    return Ok(true, "Wearing %s %s", kWearColorNames[index % 3], kWearKindNames[index / 3]);
}

Result Engine::EquipBackground(int index) {
    if (index < 0 || index >= kBackgrounds || !owns_bg(index)) {
        return Fail("Room not owned");
    }
    s_.bg_equipped = static_cast<uint8_t>(index);
    return Ok(false, "Room: %s", kBackgroundNames[index]);
}

Result Engine::Mate(int npc) {
    if (asleep()) {
        return Fail("Zzz... %s is asleep", species().name);
    }
    if (!can_mate(npc)) {
        return Fail("Needs an adult and 5/5 hearts");
    }
    const char* partner = kNpcTable[npc].name;
    s_.accent = kNpcTable[npc].accent;
    s_.has_accent = 1;
    s_.hearts[npc] = 0;
    s_.gen = static_cast<uint8_t>(std::min(255, s_.gen + 1));
    s_.choosing_egg = 1;
    s_.wear_equipped = -1;
    return Ok(true, "%s + %s: GEN %u egg! Pick it", species().name, partner,
              static_cast<unsigned>(s_.gen));
}

Result Engine::Pet(bool grant) {
    if (s_.choosing_egg) {
        return Fail("Choose an egg first");
    }
    if (stage() == Stage::kEgg) {
        return Ok(true, "The egg wiggles happily <3");
    }
    if (asleep()) {
        return Ok(false, "Shh... %s is sleeping", species().name);  // no hop, no stat change
    }
    if (!grant || s_.happy >= kMaxStat) {
        return Ok(true, "<3 %s nuzzles you", species().name);  // no stat change
    }
    s_.happy = Add(s_.happy, 1, kMaxStat);
    s_.happy_timer = 0;
    return Ok(true, "<3 Pet pet! HAP %u/5", static_cast<unsigned>(s_.happy));
}

Result Engine::SetDaycare(bool on) {
    s_.daycare = on ? 1 : 0;
    if (on && !s_.choosing_egg && stage() != Stage::kEgg) {
        Daycare();
    }
    if (on && bedtime()) {
        s_.lights_off = 1;  // she tucks it in right away
        s_.lights_late_min = 0;
    }
    return Ok(on, on ? "ANYA DAY CARE: ON" : "ANYA DAY CARE: OFF");
}

Result Engine::SetLights(bool off) {
    if (s_.choosing_egg) {
        return Fail("Choose an egg first");
    }
    if ((s_.lights_off != 0) == off) {
        return Fail(off ? "The lights are already off" : "The lights are already on");
    }
    s_.lights_off = off ? 1 : 0;
    if (off) {
        s_.lights_late_min = 0;
        if (sleep() == Sleep::kNight) {
            return Ok(false, "Lights off. Sweet dreams, %s", species().name);
        }
        return Ok(false, "Lights off");
    }
    if (sleep() == Sleep::kNight) {
        return Ok(false, "Lights on... %s squints. Zzz", species().name);
    }
    return Ok(false, "Lights on");
}

}  // namespace tama

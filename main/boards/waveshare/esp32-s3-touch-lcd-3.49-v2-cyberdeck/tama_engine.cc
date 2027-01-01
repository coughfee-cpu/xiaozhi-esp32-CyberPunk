#include "tama_engine.h"

#include "tama_shop.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "tama_battle.h"

namespace tama {

namespace {

// Decay periods in minutes (babies need more attention).
uint16_t HungerPeriod(Stage st) { return IsBabyStage(st) ? 30 : 60; }
uint16_t HappyPeriod(Stage st) { return IsBabyStage(st) ? 45 : 75; }
uint16_t PoopPeriod(Stage st) { return IsBabyStage(st) ? 60 : 180; }

constexpr uint16_t kNeglectFirstCm = 15;  // a stat at 0 for 15 min = 1 care mistake
constexpr uint16_t kNeglectRepeat = 60;   // then one more per hour
constexpr uint16_t kSickAfterMin = 30;    // poop >= 3 for 30 min

uint8_t Add(uint8_t v, int d, int max) { return static_cast<uint8_t>(std::clamp<int>(v + d, 0, max)); }

}  // namespace

Engine::Engine() { Reset(); }

namespace {
// " +N CR" after a result message, when there is room.
void AppendCoins(Result& r, int paid) {
    if (paid <= 0) return;
    const size_t n = strlen(r.msg);
    if (n + 8 < sizeof(r.msg)) {
        snprintf(r.msg + n, sizeof(r.msg) - n, " +%d CR", paid);
    }
}
}  // namespace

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
    InitV4(s_);
    InitV5(s_);
    InitV6(s_);
    InitV7(s_);
    InitV8(s_);
    s_.bg_auto = 1;  // a new save follows the festivals
    s_.weight = MinWeight(Stage::kEgg);
    s_.life_flags = life::kLifeArmed;  // PR #59: a fresh save counts from 0
}

void Engine::InitV4(PetState& s) {
    s.trainings = s.trainings_total = 0;
    s.effort = s.overfeeds = s.disturb = s.disturb_cd = s.strength = 0;
    s.cup_active = s.cup_round = 0;
    memset(s.trophies, 0, sizeof(s.trophies));
    s.pending_foe = -1;
    for (int16_t& f : s.cup_foes) f = -1;
    s.stage_battles = s.stage_wins = s.evo_wait = s.encounters = 0;
    s.battles_total = s.wins_total = s.xp = 0;
    memset(s.guide_seen, 0, sizeof(s.guide_seen));
    memset(s.guide_beaten, 0, sizeof(s.guide_beaten));
    s.wake_left = 0;
    s.weight = 0;  // Load / Reset raise it to MinWeight
    s.reserved6 = 0;
}

void Engine::InitV5(PetState& s) {
    s.dp = kMaxDp;
    s.areas_cleared = 0;
    s.adv_area = s.adv_wave = 0;
    // Cups already won (v4 counts per cup) become trophy ids 1..4.
    s.trophy_bits = 0;
    for (int i = 0; i < kCups; i++) {
        if (s.trophies[i] > 0) s.trophy_bits = static_cast<uint16_t>(s.trophy_bits | (1u << i));
    }
    s.sick_awake_min = 0;  // PR #59 (the old reserved7)
}

void Engine::InitV6(PetState& s) {
    // A save still in the default room follows the festivals; a room the
    // player picked stays (manual overrides AUTO).
    s.bg_auto = s.bg_equipped == 0 ? 1 : 0;
    s.sick_episodes = 0;  // PR #59 (the old reserved8)
    s.acc_owned = 0;
    memset(s.meal_inv2, 0, sizeof(s.meal_inv2));
    memset(s.snack_inv2, 0, sizeof(s.snack_inv2));
    memset(s.supp_inv, 0, sizeof(s.supp_inv));
    memset(s.reserved9, 0, sizeof(s.reserved9));
}

void Engine::InitV7(PetState& s) {
    s.earn_day = 0;
    memset(s.earn_today, 0, sizeof(s.earn_today));
    s.earn_total = 0;
    // Steps already walked today were paid at 1 per 50 before v7: don't pay
    // their milestones again after an update.
    s.step_ms_paid = static_cast<uint8_t>(earn::StepMilestones(s.steps_seen));
    s.injuries = s.passed = s.life_flags = 0;  // PR #59 (the old reserved10[3])
}

// PR #42: head wearables / accessories became house furniture with no save
// change. The accessory slots keep their bits and ids (piece k = acc_owned bit
// k, placed = kWearables + k); each owned legacy wearable (ids 0..29, a
// wear_owned bit) becomes the everyday piece of its kind, a worn one is
// placed, then wear_owned is cleared, so loading again changes nothing.
void Engine::MigrateFurniture(PetState& s) {
    for (int w = 0; w < kWearables; w++) {
        if ((s.wear_owned >> w) & 1u) {
            s.acc_owned = static_cast<uint16_t>(s.acc_owned | (1u << LegacyWearFurniture(w)));
        }
    }
    if (s.wear_equipped >= 0 && s.wear_equipped < kWearables) {
        const int piece = LegacyWearFurniture(s.wear_equipped);
        s.acc_owned = static_cast<uint16_t>(s.acc_owned | (1u << piece));  // it was worn, so owned
        s.wear_equipped = FurnToStored(piece);
    }
    s.wear_owned = 0;
    s.acc_owned &= static_cast<uint16_t>((1u << kFurniture) - 1);
    const int placed = FurnFromStored(s.wear_equipped);
    if (placed < 0 || !((s.acc_owned >> placed) & 1u)) {
        s.wear_equipped = -1;
    }
}

void Engine::InitV8(PetState& s) {
    s.earn_explore = 0;
    s.outing = static_cast<uint8_t>(outing::State::kNone);
    s.outing_dest = 0;
    s.outing_steps = 0;
    s.outing_min = 0;
    s.earn_rpg = 0;
    // explore_cd was the old post-trip cooldown: no trip is running yet.
    s.explore_cd = 0;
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
    // Older blobs: copy their bytes, then default every newer field (InitV4
    // after the copy: v4 fields may sit in the v3 base's tail padding).
    PetState in = {};
    PetStateV2& v2 = in;
    if (size == sizeof(PetState)) {
        memcpy(&in, blob, sizeof(in));
        if (in.version != kSaveVersion) {
            return false;
        }
    } else if (size == sizeof(PetStateV7)) {
        // v7 (PR #38-#40): keep every field (coins, earnings, inventories), add the outing.
        memcpy(static_cast<void*>(&in), blob, sizeof(PetStateV7));
        if (in.version != 7) {
            return false;
        }
        InitV8(in);
    } else if (size == sizeof(PetStateV6)) {
        // v6 (PR #37): keep every field (rooms, accessories, inventories), add the coin counters.
        memcpy(static_cast<void*>(&in), blob, sizeof(PetStateV6));
        if (in.version != 6) {
            return false;
        }
        InitV7(in);
        InitV8(in);
    } else if (size == sizeof(PetStateV5)) {
        // v5 (PR #35 / #36): keep every field (DP, trophies, areas), add the shop fields.
        memcpy(static_cast<void*>(&in), blob, sizeof(PetStateV5));
        if (in.version != 5) {
            return false;
        }
        InitV6(in);
        InitV7(in);
        InitV8(in);
    } else if (size == sizeof(PetStateV4)) {
        // v4 (PR #28-#34): keep every field, add DP / areas / trophy ids.
        memcpy(static_cast<void*>(&in), blob, sizeof(PetStateV4));
        if (in.version != 4) {
            return false;
        }
        InitV5(in);
        InitV6(in);
        InitV7(in);
        InitV8(in);
    } else if (size == sizeof(PetStateV3)) {
        memcpy(static_cast<void*>(&in), blob, sizeof(PetStateV3));
        if (in.version != 3) {
            return false;
        }
        InitV4(in);
        InitV5(in);
        InitV6(in);
        InitV7(in);
        InitV8(in);
    } else if (size == sizeof(PetStateV2)) {
        memcpy(&v2, blob, sizeof(v2));
        if (v2.version != 2) {
            return false;
        }
        PetStateV3& v3 = in;
        v3.lights_off = v3.sleep = v3.napped = v3.lights_cm_night = 0;
        v3.awake_min = v3.nap_left = v3.lights_late_min = v3.cm_base = 0;
        InitV4(in);
        InitV5(in);
        InitV6(in);
        InitV7(in);
        InitV8(in);
    } else if (size == sizeof(PetStateV1)) {
        if (!MigrateV1(blob, v2)) {
            return false;
        }
        PetStateV3& v3 = in;
        v3.lights_off = v3.sleep = v3.napped = v3.lights_cm_night = 0;
        v3.awake_min = v3.nap_left = v3.lights_late_min = v3.cm_base = 0;
        InitV4(in);
        InitV5(in);
        InitV6(in);
        InitV7(in);
        InitV8(in);
    } else {
        return false;
    }
    in.version = kSaveVersion;
    if (in.magic != kSaveMagic || in.egg >= kEggTypes || in.local >= kLocalSpecies) {
        return false;
    }
    in.hunger = std::min<uint8_t>(in.hunger, kMaxStat);
    in.happy = std::min<uint8_t>(in.happy, kMaxStat);
    in.poop = std::min<uint8_t>(in.poop, kMaxPoop);
    in.bg_owned |= 1;
    MigrateFurniture(in);
    if (in.bg_equipped >= kRooms || !((in.bg_owned >> in.bg_equipped) & 1u)) {
        in.bg_equipped = 0;
    }
    in.bg_auto = in.bg_auto ? 1 : 0;
    if (in.rng == 0) {
        in.rng = 0x9E3779B9u;
    }
    if (in.sleep > static_cast<uint8_t>(Sleep::kNap)) {
        in.sleep = 0;
    }
    in.lights_off = in.lights_off ? 1 : 0;
    in.effort = std::min<uint8_t>(in.effort, kMaxEffort);
    // strength reuses the old train_cd byte (0 / 1), weight the old zeroed
    // reserved5: clamp both into range (no save version change).
    in.strength = std::min<uint8_t>(in.strength, kMaxStrength);
    in.weight = std::clamp<uint8_t>(in.weight, MinWeight(StageOf(in.local)), kMaxWeight);
    in.dp = std::min<uint8_t>(in.dp, kMaxDp);
    in.areas_cleared &= static_cast<uint8_t>((1u << kAreas) - 1);
    if (in.adv_area > kAreas || in.adv_wave >= kAreaWaves) {
        in.adv_area = in.adv_wave = 0;
    }
    if (in.cup_active > kCupsAll || in.cup_round >= kMaxCupRounds) {
        in.cup_active = 0;
        in.cup_round = 0;
    }
    if (in.pending_foe >= kSpeciesTotal || in.pending_foe < -1) {
        in.pending_foe = -1;
    }
    MigrateRetired(in);
    // PR #59: a farewell only makes sense while the egg picker is up. A pet
    // from before PR #59 starts counting from its current care mistakes.
    if (in.passed > static_cast<uint8_t>(life::Cause::kSickness) || !in.choosing_egg) {
        in.passed = 0;
    }
    if ((in.life_flags & life::kLifeArmed) == 0) {
        in.cm_base = in.choosing_egg ? 0 : in.total_cm;
        in.life_flags = static_cast<uint8_t>(in.life_flags | life::kLifeArmed);
    }
    in.cm_base = std::min(in.cm_base, in.total_cm);
    if (in.outing > static_cast<uint8_t>(outing::State::kBack) || in.outing_dest >= kDestinations ||
        in.choosing_egg) {
        in.outing = static_cast<uint8_t>(outing::State::kNone);
        in.outing_dest = 0;
        in.outing_steps = 0;
        in.outing_min = 0;
    }
    if (in.outing == static_cast<uint8_t>(outing::State::kAway)) {
        in.explore_cd = std::min<uint16_t>(in.explore_cd, outing::kOutingMinutes);
    } else {
        in.explore_cd = 0;
    }
    s_ = in;
    return true;
}

// PR #65: a save from before the roster change may hold a retired slot (the
// pet itself, a waiting wild foe, Field Guide bits). Move each to the nearest
// live slot of the same stage; nothing else changes (same v8 layout, same size).
void Engine::MigrateRetired(PetState& in) {
    if (SlotRetired(in.egg, in.local)) {
        in.local = static_cast<uint8_t>(LiveLocal(in.egg, in.local));
    }
    if (in.pending_foe >= 0) {
        in.pending_foe = static_cast<int16_t>(LiveSpecies(in.pending_foe));
    }
    for (int egg = 0; egg < kEggTypes; egg++) {
        for (int local = 0; local < kLocalSpecies; local++) {
            if (!SlotRetired(egg, local)) {
                continue;
            }
            const int from = egg * kLocalSpecies + local, to = LiveSpecies(from);
            for (uint8_t* bits : {in.guide_seen, in.guide_beaten}) {
                if ((bits[from / 8] >> (from % 8)) & 1u) {
                    bits[to / 8] = static_cast<uint8_t>(bits[to / 8] | (1u << (to % 8)));
                    bits[from / 8] = static_cast<uint8_t>(bits[from / 8] & ~(1u << (from % 8)));
                }
            }
        }
    }
}

uint32_t Engine::Rand(uint32_t n) {
    uint32_t x = s_.rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_.rng = x;
    return n == 0 ? 0 : x % n;
}

bool Engine::good_care() const {
    return !s_.choosing_egg && stage() != Stage::kEgg && s_.hunger >= 3 && s_.happy >= 3 && !s_.sick &&
           s_.poop < 2 && s_.stage_cm <= kGoodCareMaxCm;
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
    return npc >= 0 && npc < kNpcs && !s_.choosing_egg && AtLeast(stage(), Stage::kAdult) &&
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
        // Poking a sleeper: a sleep disturbance (counts at most every 10 min).
        if (s_.disturb_cd == 0) {
            s_.disturb = Add(s_.disturb, 1, 255);
            s_.disturb_cd = kDisturbCooldownMinutes;
        }
        r = Fail("Zzz... %s is %s", display_name(), sleep() == Sleep::kNap ? "napping" : "asleep");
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
    const Stage st = StageOf(local);
    if (st == Stage::kEgg) {
        return false;
    }
    if (IsBabyStage(st)) {
        out = {Hm(20, 0), Hm(7, 0)};
    } else if (st == Stage::kTeen) {
        out = {Hm(21, 0), Hm(7, 30)};
    } else {
        out = Nocturnal(Species(egg, local).name) ? SleepWindow{Hm(23, 30), Hm(9, 0)}
                                                  : SleepWindow{Hm(22, 0), Hm(8, 0)};
    }
    return true;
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
    if (s_.wake_left > 0) {
        if (night && was == Sleep::kAwake) {
            s_.wake_left--;  // woken by WAKE: stays up a while, then dozes off
            if (s_.awake_min < UINT16_MAX) {
                s_.awake_min++;
            }
            return;
        }
        s_.wake_left = 0;  // morning came first
    }
    if (night) {
        if (was != Sleep::kNight) {
            s_.sleep = static_cast<uint8_t>(Sleep::kNight);
            s_.dp = kMaxDp;  // a night's sleep refills the battle stamina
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
                            display_name());
            }
            has_event_ = true;
        }
        return;
    }
    if (was == Sleep::kNight) {
        s_.sleep = static_cast<uint8_t>(Sleep::kAwake);
        s_.lights_off = 0;  // morning: lights on
        s_.awake_min = 0;
        event_ = Ok(true, "Good morning, %s!", display_name());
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
            event_ = Ok(true, "%s woke up from a nap", display_name());
            has_event_ = true;
        }
        return;
    }
    if (s_.awake_min < UINT16_MAX) {
        s_.awake_min++;
    }
    if (stage() == Stage::kBaby && !s_.napped && s_.awake_min >= kBabyNapAfterMinutes) {
        s_.sleep = static_cast<uint8_t>(Sleep::kNap);
        s_.dp = kMaxDp;  // so does a nap
        s_.nap_left = kBabyNapMinutes;
        event_ = Ok(false, "%s is taking a nap. Zzz...", display_name());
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
    // EXPLORE outing: the trip clock runs every minute, awake or asleep,
    // locked or replayed offline (PR #41).
    if (s_.outing == static_cast<uint8_t>(outing::State::kAway)) {
        if (s_.explore_cd > 0) s_.explore_cd--;
        if (s_.outing_min < UINT16_MAX) s_.outing_min++;
        if (outing::Arrived(s_.explore_cd, s_.outing_steps)) OutingArrive();
    }
    if (s_.play_cd > 0) {
        s_.play_cd--;
    }
    if (s_.disturb_cd > 0) {
        s_.disturb_cd--;
    }
    if (s_.evo_wait > 0) {
        s_.evo_wait--;
    }
    if (!s_.sick) {
        s_.sick_awake_min = 0;  // cured (MEDICINE, Balm, day care): the 12 h clock starts over
    }
    Stage st = stage();
    uint32_t stage_len = StageMinutes(st);
    if (stage_len == 0) {
        stage_len = UINT32_MAX;  // final stage
    }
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
            event_ = Ok(false, "%s couldn't sleep with the lights on", display_name());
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
            s_.sick_episodes = Add(s_.sick_episodes, 1, 255);  // PR #59: repeated sickness counts
            s_.dirty_min = 0;
            s_.stage_cm++;
            s_.total_cm++;
            event_ = Ok(false, "%s got sick from the mess!", display_name());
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

    // PR #59: awake minutes only (resting returned above); never away exploring.
    if (s_.sick && s_.sick_awake_min < UINT16_MAX) {
        s_.sick_awake_min++;
    }
    if (s_.outing != static_cast<uint8_t>(outing::State::kAway)) {
        const life::Cause cause = life::PassCause(counted_cm(), s_.sick_episodes, s_.injuries,
                                                  static_cast<int>(s_.battles_total - s_.wins_total),
                                                  s_.sick_awake_min);
        if (cause != life::Cause::kNone) {
            PassAway(cause);
            return;
        }
    }

    // Evolve only while awake; a Stage I baby evolves after its first nap.
    bool ready = (st != Stage::kBaby || s_.napped) && s_.evo_wait == 0;
    if (s_.stage_min >= stage_len && !asleep() && ready) {
        TryEvolve();
    }
    if (s_.stage_min >= stage_len) {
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

EvoStats Engine::stage_stats() const {
    return EvoStats{s_.stage_cm, s_.trainings, s_.overfeeds, s_.disturb, s_.stage_battles,
                    HighestArea(s_.areas_cleared)};
}

int Engine::DefaultBattles(Stage st) {
    switch (st) {
        case Stage::kAdult: return kBattlesForPerfect;
        case Stage::kPerfect: return kBattlesForUltimate;
        case Stage::kUltimate: return kBattlesForSuper;
        default: return 0;
    }
}

const char* Engine::NameOf(int species_index) const {
    const int i = species_index < 0 ? 0 : (species_index >= kSpeciesTotal ? kSpeciesTotal - 1 : species_index);
    const char* custom = names_ != nullptr ? names_->Get(i) : nullptr;
    return custom != nullptr ? custom : kSpecies[i].name;
}

const EvoRule* Engine::matched_rule() const {
    if (rules_ == nullptr || s_.choosing_egg || stage() == Stage::kSuper) {
        return nullptr;
    }
    return rules_->Find(s_.egg, s_.local, stage_stats(), DefaultBattles(stage()));
}

// The species this pet becomes at the end of its stage (same local at the end).
// An SD rule that matches wins; otherwise the built-in branches by care score.
int Engine::NextLocal() const {
    return LiveLocal(s_.egg, RawNextLocal());  // never a retired slot (PR #65)
}

int Engine::RawNextLocal() const {
    if (const EvoRule* r = matched_rule()) {
        return r->to_local;
    }
    const int score = CareScore(s_.stage_cm, s_.overfeeds, s_.disturb);
    switch (stage()) {
        case Stage::kEgg: return 1;
        case Stage::kBaby: return kSlotBaby2;
        case Stage::kBaby2: return TeenFor(score);
        case Stage::kTeen: {
            const bool active = s_.stage_steps >= kActiveSteps || s_.trainings >= kActiveTrainings;
            return AdultFor(s_.local, score, active ? kActiveSteps : 0);
        }
        case Stage::kAdult: return PerfectFor(score, s_.trainings);
        case Stage::kPerfect: return UltimateFor(score, s_.trainings);
        case Stage::kUltimate: return kSlotSuper;
        default: return s_.local;
    }
}

const char* Engine::evolution_gate() const {
    if (s_.choosing_egg) {
        return "";
    }
    if (matched_rule() != nullptr) {
        // A rule's own min_battles (or the default) is already met; Super
        // Ultimate still needs the trophy.
        return stage() == Stage::kUltimate && !has_trophy(kTrophyMegaMasters) ? "needs a Mega Masters trophy" : "";
    }
    switch (stage()) {
        case Stage::kAdult:
            return s_.stage_battles < kBattlesForPerfect ? "needs 10 battles in Stage IV" : "";
        case Stage::kPerfect:
            return s_.stage_battles < kBattlesForUltimate ? "needs 15 battles in Stage V" : "";
        case Stage::kUltimate:
            if (s_.stage_battles < kBattlesForSuper) return "needs 20 battles in Stage VI";
            return !has_trophy(kTrophyMegaMasters) ? "needs a Mega Masters trophy" : "";
        default: return "";
    }
}

int32_t Engine::minutes_to_next_stage() const {
    if (s_.choosing_egg) {
        return -1;
    }
    const uint32_t len = StageMinutes(stage());
    if (len == 0) {
        return -1;
    }
    const uint32_t left = s_.stage_min >= len ? 0 : len - s_.stage_min;
    return static_cast<int32_t>(std::max<uint32_t>(left, s_.evo_wait));
}

void Engine::TryEvolve() {
    const Stage st = stage();
    if (!AtLeast(st, Stage::kAdult)) {
        Evolve();
        return;
    }
    if (st == Stage::kSuper || evolution_gate()[0] != 0) {
        return;  // keeps waiting (battles / trophy still missing)
    }
    // Battle record decides: >= 80 % always, 60-79 % 1 in 2, 40-59 % 1 in 4.
    const int chance = WinChancePercent(s_.wins_total, s_.battles_total);
    if (static_cast<int>(Rand(100)) < chance) {
        Evolve();
        return;
    }
    s_.evo_wait = kEvoRetryMinutes;
    event_ = Ok(false, "%s wasn't ready to evolve (wins %d%%)", display_name(), win_ratio());
    has_event_ = true;
}

void Engine::Evolve() {
    const char* old_name = display_name();
    Stage st = stage();
    if (st == Stage::kSuper) {
        return;
    }
    s_.local = static_cast<uint8_t>(NextLocal());
    s_.stage_min = 0;
    s_.stage_cm = 0;
    s_.stage_steps = 0;
    s_.hunger_timer = s_.happy_timer = 0;
    s_.napped = 0;
    s_.awake_min = 0;
    s_.trainings = 0;
    s_.overfeeds = s_.disturb = 0;
    s_.stage_battles = s_.stage_wins = 0;
    s_.evo_wait = 0;
    s_.weight = std::max(s_.weight, MinWeight(stage()));  // a bigger body
    if (st == Stage::kEgg) {
        s_.hunger = 3;
        s_.happy = 3;
        event_ = Ok(true, "It hatched! Meet %s", display_name());
    } else {
        event_ = Ok(true, "%s evolved into %s!", old_name, display_name());
    }
    event_.celebrate = AtLeast(stage(), Stage::kPerfect);
    // One-off celebration bonus for the new stage (Stage I 20 .. Super 140).
    AppendCoins(event_, Earn(earn::kEvolve, earn::EvolvePay(static_cast<int>(stage()))));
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

// ============================================================== coins

int32_t Engine::earn_day_key() const { return shop::SeedDay(today_, s_.age_min); }

uint16_t* Engine::EarnSlot(int source) {
    if (source < 0 || source >= earn::kSources) return nullptr;
    if (source < earn::kV7Sources) return &s_.earn_today[source];
    if (source == earn::kRpg) return &s_.earn_rpg;  // Phase 4A, the old reserved11
    return &s_.earn_explore;  // earn::kExplore (v8)
}

int Engine::earned_today(int source) const {
    if (source < 0 || source >= earn::kSources || s_.earn_day != earn_day_key()) {
        return 0;
    }
    return *const_cast<Engine*>(this)->EarnSlot(source);
}

int Engine::earned_today_total() const {
    int sum = 0;
    for (int i = 0; i < earn::kSources; i++) sum += earned_today(i);
    return sum;
}

int Engine::Earn(earn::Source source, int amount) {
    if (source >= earn::kSources || amount <= 0) {
        return 0;
    }
    const int32_t key = earn_day_key();
    if (s_.earn_day != key) {  // a new day: today's counters (and caps) restart
        s_.earn_day = key;
        memset(s_.earn_today, 0, sizeof(s_.earn_today));
        s_.earn_explore = 0;
        s_.earn_rpg = 0;
    }
    uint16_t* slot = EarnSlot(source);
    const int pay = earn::Capped(amount, *slot, earn::kDailyCap[source]);
    if (pay <= 0) {
        return 0;
    }
    s_.credits += static_cast<uint32_t>(pay);
    *slot = static_cast<uint16_t>(std::min<int>(UINT16_MAX, *slot + pay));
    s_.earn_total += static_cast<uint32_t>(pay);
    return pay;
}

void Engine::FeedSteps(uint32_t daily_steps, int32_t day) {
    if (day != s_.steps_day) {
        // New day (or first run): the counter restarted from 0.
        s_.steps_day = day;
        s_.steps_seen = 0;
        s_.step_ms_paid = 0;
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
    if (s_.outing == static_cast<uint8_t>(outing::State::kAway)) {  // the trip ends early after enough steps
        s_.outing_steps += delta;
        if (outing::Arrived(s_.explore_cd, s_.outing_steps)) OutingArrive();
    }
    s_.step_carry += delta;
    Earn(earn::kSteps, static_cast<int>(s_.step_carry / kStepsPerCredit));
    s_.step_carry %= kStepsPerCredit;
    // Milestone bonus: +10 per 500 steps today, capped per day. A milestone
    // past the cap is still marked paid, so it is never retried.
    const int ms = earn::StepMilestones(daily_steps);
    while (s_.step_ms_paid < ms) {
        s_.step_ms_paid++;
        Earn(earn::kStepBonus, earn::kStepMilestonePay);
    }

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
    s_.outing = 0;  // a new egg starts at home
    s_.outing_dest = 0;
    s_.outing_steps = 0;
    s_.outing_min = 0;
    s_.lights_off = s_.sleep = s_.napped = s_.lights_cm_night = 0;
    s_.awake_min = s_.nap_left = s_.lights_late_min = 0;
    s_.wake_left = 0;
    // A new pet starts a fresh battle record; trophies and the Field Guide stay.
    s_.trainings = s_.trainings_total = 0;
    s_.effort = s_.overfeeds = s_.disturb = s_.disturb_cd = s_.strength = 0;
    s_.weight = MinWeight(Stage::kEgg);
    s_.cup_active = s_.cup_round = 0;
    s_.pending_foe = -1;
    s_.stage_battles = s_.stage_wins = s_.evo_wait = 0;
    s_.battles_total = s_.wins_total = 0;
    s_.dp = kMaxDp;  // trophies and cleared areas stay, like the Field Guide
    s_.adv_area = s_.adv_wave = 0;
    s_.sick_awake_min = 0;  // PR #59: a new life starts with clean counters
    s_.sick_episodes = s_.injuries = s_.passed = 0;
    s_.cm_base = 0;
    return Ok(true, "%s is incubating (GEN %u)", display_name(), static_cast<unsigned>(s_.gen));
}

Result Engine::Feed(int food) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (food < 0 || food >= kMeals) {
        return Fail("Unknown food");
    }
    const FoodInfo& f = MealInfo(food);
    if (s_.hunger >= kMaxStat) {
        s_.overfeeds = Add(s_.overfeeds, 1, 255);  // an overfeed shapes the next evolution
        return Fail("%s is full (overfed x%u)", display_name(), static_cast<unsigned>(s_.overfeeds));
    }
    if (uint8_t* slot = MealSlot(food); slot != nullptr && *slot > 0) {
        (*slot)--;
    } else if (f.price > s_.credits) {
        return Fail("%s costs %u CR", f.name, static_cast<unsigned>(f.price));
    } else {
        s_.credits -= f.price;
    }
    s_.hunger = Add(s_.hunger, f.hunger, kMaxStat);
    s_.weight = Add(s_.weight, kMealWeightGain, kMaxWeight);
    bool fav = favorite().meal == food;
    s_.happy = Add(s_.happy, f.happy + (fav ? 1 : 0), kMaxStat);
    s_.hunger_timer = 0;
    Result ok = fav ? Ok(true, "<3 Favorite %s! HAP +1", f.name)
                    : Ok(true, "Ate %s! HUN %u/5", f.name, static_cast<unsigned>(s_.hunger));
    ok.celebrate = fav;
    ok.food_icon = static_cast<int8_t>(MealIcon(food));
    return ok;
}

Result Engine::Snack(int snack) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (snack < 0 || snack >= kAllSnacks) {
        return Fail("Unknown snack");
    }
    const FoodInfo& f = SnackInfo(snack);
    if (s_.happy >= kMaxStat) {
        return Fail("%s is already happy", display_name());
    }
    if (uint8_t* slot = SnackSlot(snack); slot != nullptr && *slot > 0) {
        (*slot)--;
    } else if (f.price > s_.credits) {
        return Fail("%s costs %u CR", f.name, static_cast<unsigned>(f.price));
    } else {
        s_.credits -= f.price;
    }
    bool fav = favorite().snack == snack;
    s_.happy = Add(s_.happy, f.happy + (fav ? 1 : 0), kMaxStat);
    s_.happy_timer = 0;
    s_.weight = Add(s_.weight, kSnackWeightGain, kMaxWeight);
    s_.dp = Add(s_.dp, kSnackDp, kMaxDp);  // a snack restores a little battle stamina
    Result ok = fav ? Ok(true, "<3 Favorite %s! HAP %u/5", f.name, static_cast<unsigned>(s_.happy))
                    : Ok(true, "Yum, %s! HAP %u/5", f.name, static_cast<unsigned>(s_.happy));
    ok.celebrate = fav;
    ok.food_icon = static_cast<int8_t>(SnackIcon(snack));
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
    const int piles = s_.poop;
    s_.poop = 0;
    s_.dirty_min = 0;
    Result ok = Ok(true, "Flushed! Squeaky clean");
    ok.flush = static_cast<int8_t>(piles);
    AppendCoins(ok, Earn(earn::kCare, earn::FlushPay(piles)));  // capped per day
    return ok;
}

// PR #59: MEDICINE (was DEEP CLEAN, which also flushed and gave HAP +1).
// Cures only; CLEAN POOP stays the free flush.
Result Engine::Medicine() {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    if (!s_.sick) {
        return Fail("Not sick!");  // no charge
    }
    if (s_.credits < kMedicinePrice) {
        return Fail("MEDICINE costs %u CR", static_cast<unsigned>(kMedicinePrice));
    }
    s_.credits -= kMedicinePrice;
    s_.sick = 0;
    s_.sick_awake_min = 0;
    Result ok = Ok(true, "MEDICINE: %s is cured!", display_name());
    AppendCoins(ok, Earn(earn::kCare, earn::kCurePay));  // capped per day, like the WC
    return ok;
}

// PR #59: the pet passed away (life.h). The egg picker opens (choosing_egg),
// but the farewell shows first; egg / local / age / care mistakes stay in the
// save for it until ChooseEgg starts the new life. Account progress (credits,
// trophies, Field Guide, inventory, rooms, furniture, NPC hearts) stays.
void Engine::PassAway(life::Cause cause) {
    s_.passed = static_cast<uint8_t>(cause);
    s_.choosing_egg = 1;
    s_.sleep = 0;
    s_.lights_off = 0;
    s_.sick = 0;
    s_.poop = 0;
    s_.pending_foe = -1;
    s_.cup_active = s_.cup_round = 0;
    s_.adv_area = s_.adv_wave = 0;
    s_.outing = static_cast<uint8_t>(outing::State::kNone);
    s_.outing_dest = 0;
    s_.outing_steps = 0;
    s_.outing_min = 0;
    s_.explore_cd = 0;
    event_ = Ok(false, "%s passed away (%s)", display_name(), life::CauseText(cause));
    has_event_ = true;
}

Result Engine::Farewell() {
    if (s_.passed == 0) {
        return Fail("Nothing to say goodbye to");
    }
    s_.passed = 0;
    return Ok(true, "Goodbye, %s. Pick a new egg", display_name());
}

Result Engine::Play() {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (s_.play_cd > 0) {
        return Fail("%s needs a breather", display_name());
    }
    if (s_.hunger == 0) {
        return Fail("Too hungry to play");
    }
    s_.play_cd = kPlayCooldownMinutes;
    s_.happy = Add(s_.happy, 1, kMaxStat);
    s_.happy_timer = 0;
    uint32_t tip = 1 + Rand(5);  // small variable reward
    Earn(earn::kOther, static_cast<int>(tip));
    return Ok(true, "Played tag! HAP +1, +%u CR", static_cast<unsigned>(tip));
}

// ============================================================== EXPLORE outings (PR #41)

Result Engine::Explore(int destination) {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    // One call does the obvious thing: claim a finished trip, report a running one.
    if (s_.outing == static_cast<uint8_t>(outing::State::kBack)) {
        return ClaimOuting();
    }
    if (s_.outing == static_cast<uint8_t>(outing::State::kAway)) {
        return Ok(false, "%s: %u min or %lu steps to go", kDestinationNames[s_.outing_dest],
                  static_cast<unsigned>(s_.explore_cd),
                  static_cast<unsigned long>(outing::kOutingSteps -
                                             std::min<uint32_t>(s_.outing_steps, outing::kOutingSteps)));
    }
    if (!AtLeast(stage(), Stage::kBaby2)) {
        return Fail("EXPLORE unlocks at Stage II");
    }
    if (!Awake(r)) {
        return r;
    }
    if (s_.sick) {
        return Fail("Too sick to go out: MEDICINE or a Herbal Balm first");
    }
    if (s_.hunger == 0) {
        return Fail("Too hungry to explore: feed it first");
    }
    if (destination < 0 || destination >= kDestinations) {
        destination = static_cast<int>(Rand(kDestinations));
    }
    s_.hunger = Add(s_.hunger, -1, kMaxStat);
    s_.outing = static_cast<uint8_t>(outing::State::kAway);
    s_.outing_dest = static_cast<uint8_t>(destination);
    s_.outing_steps = 0;
    s_.outing_min = 0;
    s_.explore_cd = outing::kOutingMinutes;
    return Ok(true, "Off to %s: back in %u min or %lu steps", kDestinationNames[destination],
              static_cast<unsigned>(outing::kOutingMinutes), static_cast<unsigned long>(outing::kOutingSteps));
}

void Engine::OutingArrive() {
    s_.outing = static_cast<uint8_t>(outing::State::kBack);
    s_.explore_cd = 0;
    event_ = Ok(false, "Back from %s! CLAIM in EXPLORE", kDestinationNames[s_.outing_dest]);
    has_event_ = true;
}

Result Engine::CancelOuting() {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    if (s_.outing != static_cast<uint8_t>(outing::State::kAway)) {
        return Fail(s_.outing == static_cast<uint8_t>(outing::State::kBack) ? "Already back: CLAIM it"
                                                                            : "No trip to cancel");
    }
    // Home early: the hunger heart comes back, nothing is found. Works while
    // asleep without counting a disturbance (it isn't an action on the pet).
    const char* place = kDestinationNames[s_.outing_dest];
    s_.outing = static_cast<uint8_t>(outing::State::kNone);
    s_.outing_steps = 0;
    s_.outing_min = 0;
    s_.explore_cd = 0;
    s_.hunger = Add(s_.hunger, 1, kMaxStat);
    return Ok(false, "Came home early from %s (HUN +1)", place);
}

Result Engine::ClaimOuting() {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    if (s_.outing != static_cast<uint8_t>(outing::State::kBack)) {
        return Fail(s_.outing == static_cast<uint8_t>(outing::State::kAway) ? "Still out: wait or CANCEL"
                                                                            : "No trip to claim");
    }
    // Claiming never needs the pet awake and never counts a disturbance: the
    // find was waiting at the door (PR #41).
    const int dest = s_.outing_dest;
    const uint32_t trip_steps = s_.outing_steps;
    const char* place = kDestinationNames[dest];
    s_.outing = static_cast<uint8_t>(outing::State::kNone);
    s_.outing_steps = 0;
    s_.outing_min = 0;
    s_.explore_cd = 0;
    const uint32_t roll_wild = Rand(100);
    const uint32_t roll = Rand(100);
    const bool wild_ok = s_.pending_foe < 0 && AtLeast(stage(), Stage::kBaby2);
    outing::Find find =
        outing::Outcome(roll_wild, roll, outing::WildPercent(s_.steps_seen, trip_steps), wild_ok);
    if (find == outing::Find::kWild) {
        // SPAR's pending slot: the fight runs with every battle rule (DP, -4 g,
        // injury, shot meter, the one-time encounter beat).
        s_.pending_foe = static_cast<int16_t>(WildFoe());
        if (s_.encounters < UINT16_MAX) s_.encounters++;
        MarkGuide(s_.pending_foe, false);
        r = Ok(true, "%s: wild %s followed it home! FIGHT in VS", place, NameOf(s_.pending_foe));
        r.foe = s_.pending_foe;
        return r;
    }
    if (find == outing::Find::kNpc) {
        const int npc = dest * 2 + static_cast<int>(Rand(2));
        AddHeart(npc);
        return Ok(true, "%s: met %s (%u/5)", place, kNpcTable[npc].name, static_cast<unsigned>(s_.hearts[npc]));
    }
    if (find == outing::Find::kCoins) {
        const int paid = Earn(earn::kExplore, earn::ExploreCoins(Rand(1000)));
        if (paid > 0) {
            r = Ok(true, "%s: found coins", place);
            AppendCoins(r, paid);
            return r;
        }
        // Today's EXPLORE coins are used up: an item instead, never nothing.
    }
    return OutingItem(place);
}

// An item from the current catalogues (PR #41): a furniture piece not owned
// yet (PR #42: everyday ones, plus today's festival one), else a supplement,
// a meal (not the free ration) or a snack. Never an owned permanent item; the
// menu has no pork, gelatin or alcohol (host-grepped).
Result Engine::OutingItem(const char* place) {
    int furn[kFurniture];
    int n_furn = 0;
    const int fest = static_cast<int>(season::FestivalOn(today_));
    for (int k = 0; k < kFurniture; k++) {
        if (owns_furniture(k)) continue;
        if (kFurnTable[k].festival != 0 && kFurnTable[k].festival != fest) continue;
        furn[n_furn++] = k;
    }
    if (n_furn > 0 && Rand(6) == 0) {
        const int piece = furn[Rand(static_cast<uint32_t>(n_furn))];
        s_.acc_owned = static_cast<uint16_t>(s_.acc_owned | (1u << piece));
        return Ok(true, "%s: found a %s! (HOME > FURN)", place, FurnName(piece));
    }
    const uint32_t r = Rand(100);
    if (r < 20) {
        const int k = static_cast<int>(Rand(kSupps));
        s_.supp_inv[k] = Add(s_.supp_inv[k], 1, 99);
        return Ok(true, "%s: found %s (FEED > SUPP)", place, kSuppTable[k].name);
    }
    if (r < 60) {
        const int meal = 1 + static_cast<int>(Rand(kMeals - 1));  // never the free Cyber-Ration
        uint8_t* slot = MealSlot(meal);
        *slot = Add(*slot, 1, 99);
        return Ok(true, "%s: found %s (FEED > FOOD)", place, MealInfo(meal).name);
    }
    const int snack = static_cast<int>(Rand(kAllSnacks));
    uint8_t* slot = SnackSlot(snack);
    *slot = Add(*slot, 1, 99);
    return Ok(true, "%s: found %s (FEED > SNACK)", place, SnackInfo(snack).name);
}

bool Engine::GiveFood(bool snack, int id) {
    uint8_t* slot = snack ? SnackSlot(id) : MealSlot(id);
    if (slot == nullptr) return false;
    *slot = Add(*slot, 1, 99);
    return true;
}

int Engine::trophy_count() const {
    int n = 0;
    for (int id = 1; id <= kMaxTrophyId; id++)
        if (has_trophy(id)) n++;
    return n;
}

uint8_t* Engine::MealSlot(int meal) {
    if (meal >= 1 && meal < kFoods) return &s_.food_inv[meal];
    if (meal >= kFoods && meal < kMeals) return &s_.meal_inv2[meal - kFoods];
    return nullptr;  // Cyber-Ration is free
}

uint8_t* Engine::SnackSlot(int snack) {
    if (snack >= 0 && snack < kSnacks) return &s_.snack_inv[snack];
    if (snack >= kSnacks && snack < kAllSnacks) return &s_.snack_inv2[snack - kSnacks];
    return nullptr;
}

int Engine::meal_count(int meal) const {
    const uint8_t* slot = const_cast<Engine*>(this)->MealSlot(meal);
    return slot != nullptr ? *slot : 0;
}

int Engine::snack_count(int snack) const {
    const uint8_t* slot = const_cast<Engine*>(this)->SnackSlot(snack);
    return slot != nullptr ? *slot : 0;
}

Result Engine::BuyFood(int food) {
    if (food < 1 || food >= kMeals) {
        return Fail(food == 0 ? "Cyber-Ration is free, no need to stock it" : "Unknown food");
    }
    const FoodInfo& f = MealInfo(food);
    uint8_t* slot = MealSlot(food);
    if (s_.credits < f.price) {
        return Fail("Need %u CR", static_cast<unsigned>(f.price));
    }
    if (*slot >= 99) {
        return Fail("Bag full");
    }
    s_.credits -= f.price;
    (*slot)++;
    return Ok(false, "Bought %s (x%u)", f.name, static_cast<unsigned>(*slot));
}

Result Engine::BuySnack(int snack) {
    if (snack < 0 || snack >= kAllSnacks) {
        return Fail("Unknown snack");
    }
    const FoodInfo& f = SnackInfo(snack);
    uint8_t* slot = SnackSlot(snack);
    if (s_.credits < f.price) {
        return Fail("Need %u CR", static_cast<unsigned>(f.price));
    }
    if (*slot >= 99) {
        return Fail("Bag full");
    }
    s_.credits -= f.price;
    (*slot)++;
    return Ok(false, "Bought %s (x%u)", f.name, static_cast<unsigned>(*slot));
}

Result Engine::BuySupp(int supp) {
    if (supp < 0 || supp >= kSupps) {
        return Fail("Unknown supplement");
    }
    const SuppInfo& si = kSuppTable[supp];
    if (s_.credits < si.price) {
        return Fail("Need %u CR", static_cast<unsigned>(si.price));
    }
    if (s_.supp_inv[supp] >= 99) {
        return Fail("Bag full");
    }
    s_.credits -= si.price;
    s_.supp_inv[supp]++;
    return Ok(false, "Bought %s (x%u)", si.name, static_cast<unsigned>(s_.supp_inv[supp]));
}

Result Engine::UseSupp(int supp) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    if (supp < 0 || supp >= kSupps) {
        return Fail("Unknown supplement");
    }
    const SuppInfo& si = kSuppTable[supp];
    if (s_.supp_inv[supp] == 0) {
        return Fail("No %s in the bag", si.name);
    }
    switch (si.effect) {
        case SuppEffect::kVitamin:
            if (s_.hunger >= kMaxStat && s_.happy >= kMaxStat) return Fail("%s is already full and happy", display_name());
            s_.hunger = Add(s_.hunger, 1, kMaxStat);
            s_.happy = Add(s_.happy, 1, kMaxStat);
            break;
        case SuppEffect::kStamina:
            if (s_.dp >= kMaxDp) return Fail("DP already full");
            s_.dp = Add(s_.dp, 2, kMaxDp);
            break;
        case SuppEffect::kElectrolyte:
            if (s_.dp >= kMaxDp && s_.happy >= kMaxStat) return Fail("DP and HAP already full");
            s_.dp = Add(s_.dp, 1, kMaxDp);
            s_.happy = Add(s_.happy, 1, kMaxStat);
            break;
        case SuppEffect::kStrength:
            if (s_.strength >= kMaxStrength) return Fail("Strength already full");
            s_.strength = Add(s_.strength, 1, kMaxStrength);
            break;
        case SuppEffect::kProtein:
            if (s_.effort >= kMaxEffort) return Fail("Effort already full");
            s_.effort = Add(s_.effort, 1, kMaxEffort);
            s_.weight = Add(s_.weight, 1, kMaxWeight);
            break;
        case SuppEffect::kBalm:
            if (!s_.sick) return Fail("%s isn't sick", display_name());
            s_.sick = 0;
            break;
    }
    s_.supp_inv[supp]--;
    return Ok(true, "Used %s: %s", si.name, si.hint);
}

Result Engine::BuyFurniture(int piece) {
    if (!IsFurniturePiece(piece)) {
        return Fail("Unknown furniture");
    }
    if (owns_furniture(piece)) {
        return PlaceFurniture(piece);
    }
    const uint16_t price = FurnPrice(piece);
    if (s_.credits < price) {
        return Fail("Need %u CR", static_cast<unsigned>(price));
    }
    s_.credits -= price;
    s_.acc_owned = static_cast<uint16_t>(s_.acc_owned | (1u << piece));
    s_.wear_equipped = FurnToStored(piece);
    return Ok(true, "Bought + placed %s", FurnName(piece));
}

Result Engine::BuyBackground(int index) {
    if (index < 0 || index >= kRooms) {
        return Fail("Unknown room");
    }
    if (owns_bg(index)) {
        return EquipBackground(index);
    }
    const uint16_t price = RoomPrice(index);
    if (s_.credits < price) {
        return Fail("Need %u CR", static_cast<unsigned>(price));
    }
    s_.credits -= price;
    s_.bg_owned = static_cast<uint16_t>(s_.bg_owned | (1u << index));
    s_.bg_equipped = static_cast<uint8_t>(index);
    s_.bg_auto = 0;
    return Ok(false, "Moved into %s", RoomName(index));
}

Result Engine::PlaceFurniture(int piece) {
    if (piece < 0) {
        s_.wear_equipped = -1;
        return Ok(false, "Room cleared");
    }
    if (!owns_furniture(piece)) {
        return Fail("You don't own that piece");
    }
    if (placed_furniture() == piece) {
        s_.wear_equipped = -1;
        return Ok(false, "Put away %s", FurnName(piece));
    }
    s_.wear_equipped = FurnToStored(piece);
    return Ok(true, "Placed %s", FurnName(piece));
}

Result Engine::EquipBackground(int index) {
    if (!owns_bg(index)) {
        return Fail("Room not owned");
    }
    s_.bg_equipped = static_cast<uint8_t>(index);
    s_.bg_auto = 0;
    return Ok(false, "Room: %s", RoomName(index));
}

Result Engine::SetRoomAuto(bool on) {
    s_.bg_auto = on ? 1 : 0;
    return on ? Ok(false, "Room: AUTO (festivals)") : Ok(false, "Room: %s", RoomName(s_.bg_equipped));
}

int Engine::ShownRoom(int32_t yyyymmdd) const {
    if (s_.bg_auto) {
        if (int r = FestivalRoom(static_cast<int>(season::FestivalOn(yyyymmdd))); r >= 0) {
            return r;
        }
    }
    return s_.bg_equipped < kRooms ? s_.bg_equipped : 0;
}

Result Engine::Mate(int npc) {
    if (asleep()) {
        return Fail("Zzz... %s is asleep", display_name());
    }
    if (!can_mate(npc)) {
        return Fail("Needs an adult and 5/5 hearts");
    }
    if (s_.sick) {
        return Fail("%s is unwell: cure it first (MEDICINE / Balm)", display_name());
    }
    if (outing() == outing::State::kAway) {
        return Fail("%s is out exploring: back home first", display_name());
    }
    if (outing() == outing::State::kBack) {
        return Fail("CLAIM the EXPLORE find first");
    }
    const char* partner = kNpcTable[npc].name;
    s_.accent = kNpcTable[npc].accent;
    s_.has_accent = 1;
    s_.hearts[npc] = 0;
    s_.gen = static_cast<uint8_t>(std::min(255, s_.gen + 1));
    s_.choosing_egg = 1;  // the placed furniture stays (PR #42)
    return Ok(true, "%s + %s: GEN %u egg! Pick it", display_name(), partner,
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
        return Ok(false, "Shh... %s is sleeping", display_name());  // no hop, no stat change
    }
    if (!grant || s_.happy >= kMaxStat) {
        return Ok(true, "<3 %s nuzzles you", display_name());  // no stat change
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
            return Ok(false, "Lights off. Sweet dreams, %s", display_name());
        }
        return Ok(false, "Lights off");
    }
    if (sleep() == Sleep::kNight) {
        return Ok(false, "Lights on... %s squints. Zzz", display_name());
    }
    return Ok(false, "Lights on");
}

Result Engine::WakeUp() {
    Result r;
    if (!NeedsPet(r)) {
        return r;
    }
    if (!asleep()) {
        return Fail("%s is already awake", display_name());
    }
    const bool nap = sleep() == Sleep::kNap;
    s_.disturb = Add(s_.disturb, 1, 255);  // an explicit WAKE always counts
    s_.disturb_cd = kDisturbCooldownMinutes;
    s_.sleep = static_cast<uint8_t>(Sleep::kAwake);
    s_.awake_min = 0;
    s_.lights_late_min = 0;
    if (nap) {
        s_.nap_left = 0;
        s_.napped = 1;  // cut short, but the baby may still evolve
        s_.wake_left = 0;
        return Ok(true, "%s woke up from its nap, grumpy", display_name());
    }
    s_.lights_off = 0;
    s_.wake_left = kWokenMinutes;
    return Ok(true, "%s is awake... for now (%d min)", display_name(), kWokenMinutes);
}

// ============================================================== training & battles

int Engine::RandomOfStage(Stage st) {
    const int egg = static_cast<int>(Rand(kEggTypes));
    const int live = LiveCountOfStage(egg, st);
    return egg * kLocalSpecies + LiveSlotOfStage(egg, st, Rand(static_cast<uint32_t>(live)));
}

int Engine::WildFoe() {
    // Mostly this pet's stage; sometimes one lower (not below III, or II for
    // a Stage II pet) or one higher.
    const int floor = static_cast<int>(AtLeast(stage(), Stage::kTeen) ? Stage::kTeen : Stage::kBaby2);
    int st = std::max(static_cast<int>(stage()), floor);
    const uint32_t r = Rand(100);
    if (r < 25 && st > floor) {
        st--;
    } else if (r >= 85 && st < static_cast<int>(Stage::kUltimate)) {
        st++;
    }
    return RandomOfStage(static_cast<Stage>(st));
}

void Engine::MarkGuide(int foe, bool beaten) {
    if (foe < 0 || foe >= kSpeciesTotal) {
        return;
    }
    foe = LiveSpecies(foe);
    s_.guide_seen[foe / 8] = static_cast<uint8_t>(s_.guide_seen[foe / 8] | (1u << (foe % 8)));
    if (beaten) {
        s_.guide_beaten[foe / 8] = static_cast<uint8_t>(s_.guide_beaten[foe / 8] | (1u << (foe % 8)));
    }
}

bool Engine::CanBattle(Result& r, vs::Entry entry) {
    if (!Awake(r)) {
        return false;
    }
    // Battles open at Stage II, like TRAIN (PR #36); the VS screen shows the
    // same messages (vs::GateMessage).
    if (const char* why = vs::GateMessage(entry, stage(), s_.hunger, s_.sick != 0, s_.dp); why != nullptr) {
        r = Fail("%s", why);
        return false;
    }
    return true;
}

Result Engine::Train(int hits) {
    Result r;
    if (!Awake(r)) {
        return r;
    }
    // Classic v-pet rules: no cooldown, no fatigue, no hunger limit. Only
    // awake (above), Stage II (Baby II, kBaby2) or later, and healthy. Stage I
    // (Baby I, kBaby, slot 1) is the only hatched form that can't train; the
    // message names the stage that unlocks TRAIN (PR #34). Weight never blocks.
    if (!AtLeast(stage(), Stage::kBaby2)) {
        const int32_t left = minutes_to_next_stage();
        if (left > 0) {
            const unsigned m = static_cast<unsigned>(std::min<int32_t>(left, 99 * 60 + 59));
            return Fail("Stage I (Baby I): TRAIN unlocks at Stage II in %uh%02um", m / 60, m % 60);
        }
        return Fail("Stage I (Baby I): TRAIN unlocks at Stage II (after its nap)");
    }
    if (s_.sick) {
        return Fail("%s is sick: heal it first", display_name());
    }
    hits = std::clamp(hits, 0, 3);
    if (s_.trainings < UINT16_MAX) s_.trainings++;
    if (s_.trainings_total < UINT16_MAX) s_.trainings_total++;
    s_.weight = static_cast<uint8_t>(std::max<int>(MinWeight(stage()), s_.weight - kTrainWeightLoss));
    const bool good = hits >= 2;
    if (good) {
        s_.effort = Add(s_.effort, 1, kMaxEffort);
        s_.strength = Add(s_.strength, 1, kMaxStrength);
    }
    // Coins for a good drill (capped per day). Still no DP, no injury and no
    // battle record.
    const int paid = Earn(earn::kTrain, earn::TrainPay(hits));
    // Wild encounter: 15 % + up to 35 % more from today's steps (1 % per 200).
    if (AtLeast(stage(), Stage::kTeen) && s_.pending_foe < 0) {
        const uint32_t chance = 15 + std::min<uint32_t>(35, s_.steps_seen / 200);
        if (Rand(100) < chance) {
            s_.pending_foe = static_cast<int16_t>(WildFoe());
            if (s_.encounters < UINT16_MAX) s_.encounters++;
            MarkGuide(s_.pending_foe, false);
            r = Ok(true, "Wild %s appeared! FIGHT?", NameOf(s_.pending_foe));
            r.foe = s_.pending_foe;
            AppendCoins(r, paid);
            return r;
        }
    }
    if (good) {
        r = Ok(true, "Great training! EFF %u/%d STR %u/%d %ug", static_cast<unsigned>(s_.effort), kMaxEffort,
               static_cast<unsigned>(s_.strength), kMaxStrength, static_cast<unsigned>(s_.weight));
        AppendCoins(r, paid);
        return r;
    }
    return Ok(false, "Training %u/3 hits. %ug. Keep going!", static_cast<unsigned>(hits),
              static_cast<unsigned>(s_.weight));
}

// ============================================================== battle stats

BattleStat Engine::stats_of(int egg, int local) const {
    if (tables_ != nullptr) {
        if (const BattleStat* st = tables_->stats.Find(egg, local)) {
            return *st;
        }
    }
    // No battle_stats.txt row: power by stage, no attribute.
    return BattleStat{static_cast<uint8_t>(egg + 1), static_cast<uint8_t>(local), Attr::kFree,
                      static_cast<uint8_t>(battle::StageBasePower(StageOf(local)))};
}

int Engine::effective_power() const {
    return battle::EffectivePower(stats_of(s_.egg, s_.local).base_power, s_.strength, s_.weight, s_.hunger);
}

battle::Fighter Engine::PetFighter() const {
    const BattleStat st = stats_of(s_.egg, s_.local);
    return battle::MakeFighter(s_.egg, s_.local, st.base_power, st.attr, s_.strength, s_.weight, s_.hunger);
}

battle::Fighter Engine::FoeFighter(int species) const {
    const int egg = species / kLocalSpecies, local = species % kLocalSpecies;
    const BattleStat st = stats_of(egg, local);
    // Foes and CPU allies fight at their base power plus two strength hearts.
    return battle::MakeFighter(egg, local, st.base_power, st.attr, 2, MinWeight(StageOf(local)), kMaxStat);
}

int Engine::tag_ally() const {
    // The same slot (so the same stage) of the next egg line.
    const int egg = (s_.egg + 1) % kEggTypes;
    return egg * kLocalSpecies + LiveLocal(egg, s_.local);
}

// ============================================================== colosseum

CupRound Engine::CupRoundOf(int cup, int round) const {
    if (tables_ != nullptr && tables_->colosseum.rounds(cup) > 0) {
        if (const CupRound* r = tables_->colosseum.Find(cup, round)) {
            CupRound c = *r;  // an SD row may still name a retired slot (PR #65)
            c.local1 = static_cast<uint8_t>(LiveLocal(c.egg1 - 1, c.local1));
            if (c.mode == 2) {
                c.local2 = static_cast<uint8_t>(LiveLocal(c.egg2 - 1, c.local2));
            }
            return c;
        }
    }
    return BuiltinCupRound(cup, round);
}

int Engine::cup_rounds(int cup) const {
    const int file = tables_ != nullptr ? tables_->colosseum.rounds(cup + 1) : 0;
    return file > 0 ? file : BuiltinCupRounds(cup + 1);
}

int Engine::cup_mode(int cup) const {
    const CupRound r = CupRoundOf(cup + 1, 1);
    return r.mode == 2 ? 2 : 1;
}

int Engine::cup_trophy(int cup) const {
    const CupRound r = CupRoundOf(cup + 1, cup_rounds(cup));
    return r.trophy_id >= 1 && r.trophy_id <= kMaxTrophyId ? r.trophy_id : cup + 1;
}

bool Engine::has_trophy(int id) const {
    if (id < 1 || id > kMaxTrophyId) return false;
    if ((s_.trophy_bits >> (id - 1)) & 1u) return true;
    return id <= kCups && s_.trophies[id - 1] > 0;  // won before trophy ids existed
}

int Engine::cup_foe() const {
    if (s_.cup_active == 0 || s_.cup_round >= cup_rounds(s_.cup_active - 1)) {
        return -1;
    }
    const CupRound r = CupRoundOf(s_.cup_active, s_.cup_round + 1);
    return (r.egg1 - 1) * kLocalSpecies + r.local1;
}

int Engine::cup_foe2() const {
    if (cup_foe() < 0) {
        return -1;
    }
    const CupRound r = CupRoundOf(s_.cup_active, s_.cup_round + 1);
    return r.mode == 2 ? (r.egg2 - 1) * kLocalSpecies + r.local2 : -1;
}

int Engine::cup_meter(int which) const {
    if (cup_foe() < 0) {
        return battle::kNeutralMeter;
    }
    const CupRound r = CupRoundOf(s_.cup_active, s_.cup_round + 1);
    return which == 2 ? (r.ai_meter2 > 0 ? r.ai_meter2 : battle::kNeutralMeter) : r.ai_meter1;
}

Result Engine::StartCup(int cup) {
    Result r;
    if (cup < 0 || cup >= kCupsAll) {
        return Fail("Unknown cup");
    }
    if (!CanBattle(r, vs::Entry::kColosseum)) {
        return r;
    }
    const Stage need = CupMinStage(cup + 1);
    if (!AtLeast(stage(), need)) {
        return Fail("%s needs Stage %s+", CupName(cup + 1), StageRoman(need));
    }
    s_.adv_area = s_.adv_wave = 0;  // one run at a time
    s_.cup_active = static_cast<uint8_t>(cup + 1);
    s_.cup_round = 0;
    const int foe = cup_foe();
    if (cup_mode(cup) == 2) {
        r = Ok(true, "%s round 1/%d: vs %s + %s", CupName(cup + 1), cup_rounds(cup), NameOf(foe),
               NameOf(cup_foe2()));
    } else {
        r = Ok(true, "%s round 1/%d: vs %s", CupName(cup + 1), cup_rounds(cup), NameOf(foe));
    }
    r.foe = static_cast<int16_t>(foe);
    return r;
}

Result Engine::QuitCup() {
    if (s_.cup_active == 0) {
        return Fail("No cup in progress");
    }
    const char* name = CupName(s_.cup_active);
    s_.cup_active = 0;
    s_.cup_round = 0;
    return Ok(false, "Left the %s", name);
}

// ============================================================== adventure

AdventureFoe Engine::AdventureFoeOf(int area, int wave) const {
    if (tables_ != nullptr && tables_->adventure.waves(area) > 0) {
        if (const AdventureFoe* f = tables_->adventure.Find(area, wave)) {
            AdventureFoe a = *f;  // an SD row may still name a retired slot (PR #65)
            a.local = static_cast<uint8_t>(LiveLocal(a.egg - 1, a.local));
            return a;
        }
    }
    return BuiltinAdventureFoe(area, wave);
}

int Engine::adventure_waves(int area) const {
    const int file = tables_ != nullptr ? tables_->adventure.waves(area) : 0;
    return file > 0 ? file : kAreaWaves;
}

int Engine::adventure_foe() const {
    if (s_.adv_area == 0 || s_.adv_wave >= adventure_waves(s_.adv_area)) {
        return -1;
    }
    const AdventureFoe f = AdventureFoeOf(s_.adv_area, s_.adv_wave + 1);
    return (f.egg - 1) * kLocalSpecies + f.local;
}

int Engine::adventure_meter() const {
    if (adventure_foe() < 0) {
        return battle::kNeutralMeter;
    }
    return AdventureFoeOf(s_.adv_area, s_.adv_wave + 1).ai_meter;
}

Result Engine::StartAdventure(int area) {
    Result r;
    if (area < 1 || area > kAreas) {
        return Fail("Areas are 1-%d", kAreas);
    }
    if (!AreaUnlocked(s_.areas_cleared, area)) {
        return Fail("Clear Area %d first", area - 1);
    }
    if (!CanBattle(r, vs::Entry::kAdventure)) {
        return r;
    }
    s_.cup_active = s_.cup_round = 0;  // one run at a time
    s_.adv_area = static_cast<uint8_t>(area);
    s_.adv_wave = 0;
    const int foe = adventure_foe();
    r = Ok(true, "Area %d wave 1/%d: vs %s", area, adventure_waves(area), NameOf(foe));
    r.foe = static_cast<int16_t>(foe);
    return r;
}

Result Engine::QuitAdventure() {
    if (s_.adv_area == 0) {
        return Fail("No adventure in progress");
    }
    const int area = s_.adv_area;
    s_.adv_area = s_.adv_wave = 0;
    return Ok(false, "Left Area %d", area);
}

// ============================================================== results

// Every battle (not TRAIN): DP, weight and the injury roll, win or lose. An
// injury ends a cup / adventure run (the pet can't fight on while sick).
void Engine::BattleCosts(Result& r) {
    s_.dp = static_cast<uint8_t>(s_.dp > kBattleDp ? s_.dp - kBattleDp : 0);
    s_.weight = static_cast<uint8_t>(std::max<int>(MinWeight(stage()), s_.weight - kBattleWeightLoss));
    if (Rand(100) < kInjuryPercent) {
        s_.sick = 1;
        s_.injuries = Add(s_.injuries, 1, 255);  // PR #59: counts toward "return to egg"
        const bool run = s_.cup_active != 0 || s_.adv_area != 0;
        s_.cup_active = s_.cup_round = 0;
        s_.adv_area = s_.adv_wave = 0;
        r.foe = -1;
        const size_t n = strlen(r.msg);
        snprintf(r.msg + n, sizeof(r.msg) - n, "%s", run ? " Injured: run over" : " Injured!");
    }
}

Result Engine::RecordBattle(int foe, bool won, BattleKind kind) {
    Result r;
    if (foe < 0 || foe >= kSpeciesTotal) {
        return Fail("Unknown foe");
    }
    if (!CanBattle(r)) {
        return r;
    }
    if (kind == BattleKind::kCup && foe != cup_foe()) {
        return Fail("That isn't this cup's next foe");
    }
    if (kind == BattleKind::kAdventure && foe != adventure_foe()) {
        return Fail("That isn't this area's next foe");
    }
    const int foe_stage = static_cast<int>(StageOf(foe % kLocalSpecies));
    if (s_.stage_battles < UINT16_MAX) s_.stage_battles++;
    s_.battles_total++;
    if (won) {
        if (s_.stage_wins < UINT16_MAX) s_.stage_wins++;
        s_.wins_total++;
    }
    s_.xp += won ? 10u + 5u * static_cast<uint32_t>(foe_stage) : 3u;
    // Base prize (unchanged) under the battle's own source, then the PR #38
    // extras per mode below.
    const earn::Source src = kind == BattleKind::kAdventure ? earn::kAdventure
                             : kind == BattleKind::kCup     ? earn::kColosseum
                                                            : earn::kSpar;
    int paid = Earn(src, won ? 5 + 5 * foe_stage : 1);
    MarkGuide(foe, won);
    if (kind == BattleKind::kCup && cup_foe2() >= 0) {
        MarkGuide(cup_foe2(), won);
    }
    s_.hunger = Add(s_.hunger, -1, kMaxStat);  // battles are hungry work
    s_.happy = Add(s_.happy, won ? 1 : -1, kMaxStat);
    if (won && s_.effort > 0 && kind != BattleKind::kSpar) {
        s_.effort--;  // a win spends an effort heart's worth of drive
    }
    if (kind == BattleKind::kWild && foe == s_.pending_foe) {
        s_.pending_foe = -1;
    }
    const char* foe_name = NameOf(foe);
    if (kind == BattleKind::kAdventure) {
        const int area = s_.adv_area;
        if (!won) {
            const unsigned wave = s_.adv_wave + 1u;
            s_.adv_area = s_.adv_wave = 0;
            r = Ok(false, "Area %d: out at wave %u", area, wave);
        } else if (++s_.adv_wave < adventure_waves(area)) {
            const int next = adventure_foe();
            paid += Earn(earn::kAdventure, earn::WavePay(area));
            r = Ok(true, "Wave %u cleared! Next: %s", static_cast<unsigned>(s_.adv_wave), NameOf(next));
            r.foe = static_cast<int16_t>(next);
            AppendCoins(r, paid);
        } else {
            const bool first = !((s_.areas_cleared >> (area - 1)) & 1u);
            s_.areas_cleared = static_cast<uint8_t>(s_.areas_cleared | (1u << (area - 1)));
            s_.adv_area = s_.adv_wave = 0;
            // Area prize (50 x area, every clear) + boss bonus + the one-time first-clear purse.
            paid += Earn(earn::kAdventure, 50 * area + earn::BossBonus(area) + (first ? earn::FirstClearPay(area) : 0));
            if (area == kAreas) {
                r = Ok(true, first ? "Area 7 CLEARED! First clear +%d CR" : "Area 7 CLEARED! +%d CR", paid);
            } else {
                r = Ok(true, first ? "Area %d cleared! New record +%d CR" : "Area %d cleared! +%d CR", area, paid);
            }
            r.celebrate = true;
        }
        BattleCosts(r);
        return r;
    }
    if (kind != BattleKind::kCup) {
        paid += Earn(earn::kSpar, earn::SparBonus(won));  // win bonus, or a consolation
        r = won ? Ok(true, "Beat %s! +%d CR (wins %d%%)", foe_name, paid, win_ratio())
                : Ok(false, "Lost to %s. +%d CR (wins %d%%)", foe_name, paid, win_ratio());
        BattleCosts(r);
        return r;
    }
    const int cup = s_.cup_active - 1;
    const int rounds = cup_rounds(cup);
    if (!won) {
        const unsigned round = s_.cup_round + 1u;
        s_.cup_active = 0;
        s_.cup_round = 0;
        r = Ok(false, "%s: out in round %u", CupName(cup + 1), round);
        BattleCosts(r);
        return r;
    }
    s_.cup_round++;
    if (s_.cup_round < rounds) {
        const int next = cup_foe();
        paid += Earn(earn::kColosseum, earn::RoundPay(cup));
        r = Ok(true, "Round %u won! Next: %s", static_cast<unsigned>(s_.cup_round), NameOf(next));
        r.foe = static_cast<int16_t>(next);
        AppendCoins(r, paid);
        BattleCosts(r);
        return r;
    }
    // Champion: trophy, credits and (first time) the cup's unlocks.
    const int trophy = cup_trophy(cup);
    s_.trophy_bits = static_cast<uint16_t>(s_.trophy_bits | (1u << (trophy - 1)));
    unsigned prize = 0;
    bool unlock = false;
    if (cup < kCups) {
        const CupInfo& c = kCupTable[cup];
        s_.trophies[cup] = Add(s_.trophies[cup], 1, 255);
        prize = c.credits;
        for (int f : {static_cast<int>(c.furn), static_cast<int>(c.furn2)}) {
            if (IsFurniturePiece(f) && !owns_furniture(f)) {
                s_.acc_owned = static_cast<uint16_t>(s_.acc_owned | (1u << f));
                unlock = true;
            }
        }
        if (c.bg >= 0 && c.bg < kBackgrounds && !owns_bg(c.bg)) {
            s_.bg_owned = static_cast<uint16_t>(s_.bg_owned | (1u << c.bg));
            unlock = true;
        }
    } else {
        prize = cup == kCups ? 400u : 1200u;  // Tag Cup / Tag Masters
    }
    paid += Earn(earn::kColosseum, static_cast<int>(prize) + earn::ChampionBonus(cup));  // purse + Mega / Tag bonus
    s_.cup_active = 0;
    s_.cup_round = 0;
    r = Ok(true, "%s CHAMPION! +%d CR%s", CupName(cup + 1), paid, unlock ? " + unlock" : "");
    r.celebrate = true;
    BattleCosts(r);
    return r;
}

}  // namespace tama

#ifndef CYBERDECK_TAMA_ENGINE_H
#define CYBERDECK_TAMA_ENGINE_H

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "tama_data.h"
#include "tama_evo_rules.h"

// [ TAMA ] virtual-pet simulation. Pure logic (no ESP-IDF / LVGL / clock), so it
// can be unit-tested on the host:
//   - the world advances in fixed one-minute care ticks (TickMinute); the
//     caller feeds RTC epochs to CatchUpTo(), which replays the minutes the
//     deck was off (capped at kMaxCatchUpMinutes) in order, with each
//     minute's local time of day, so bedtimes and evolutions land as if the
//     deck had stayed on
//   - sleep cycle: each stage has a bedtime window (SleepWindow). Asleep with
//     the lights off (or napping), hunger / happiness / poop / neglect pause;
//     asleep with the lights on raises the bedtime alert, keeps decaying and
//     costs one care mistake after kLightsOnGraceMinutes. Day care switches
//     the lights off itself. Evolutions wait until the pet is awake.
//   - every player action returns a Result with a short message for the UI log
//   - PetState is a trivially copyable POD that is saved as one NVS blob
// Not thread-safe: TamaGame wraps it in a mutex.
namespace tama {

constexpr uint32_t kSaveMagic = 0x544D4131;  // "TMA1"
constexpr uint16_t kSaveVersion = 4;  // v4: Stage I-VI, training, battles, colosseum; v3: sleep cycle;
                                      // v2: 10 meals + 10 snacks (v1 had 4 + 3)
constexpr uint32_t kMaxCatchUpMinutes = 7 * 24 * 60;
constexpr uint16_t kExploreCooldownMinutes = 20;
constexpr uint16_t kPlayCooldownMinutes = 2;
constexpr uint16_t kLightsOnGraceMinutes = 30;  // lights left on past bedtime -> 1 care mistake
constexpr uint16_t kBabyNapAfterMinutes = 60;   // a baby naps after 1 h awake ...
constexpr uint16_t kBabyNapMinutes = 30;        // ... for 30 min, then evolves
// TRAIN (PR #33, classic v-pet rules): no cooldown at all. Allowed whenever
// the pet is awake, Stage II or later and not sick. Each session burns
// kTrainWeightLoss grams (floored at MinWeight), a good one (>= 2 hits) fills
// one effort heart and one strength heart.
constexpr uint8_t kMaxStrength = 4;
constexpr uint8_t kTrainWeightLoss = 2;
constexpr uint8_t kMealWeightGain = 1;
constexpr uint8_t kSnackWeightGain = 2;
constexpr uint8_t kMaxWeight = 99;
// Lightest a pet of this stage can get (also its weight on reaching it).
constexpr uint8_t MinWeight(Stage s) {
    constexpr uint8_t kMin[kStages] = {5, 5, 10, 15, 20, 30, 40, 50};
    return kMin[static_cast<uint8_t>(s) < kStages ? static_cast<uint8_t>(s) : kStages - 1];
}
constexpr uint8_t kDisturbCooldownMinutes = 10;  // waking a sleeper counts at most every 10 min
constexpr uint16_t kWokenMinutes = 30;  // WAKE: minutes up before it falls asleep again (night)
constexpr int kGuideBytes = (kSpeciesTotal + 7) / 8;

// The v1 / v2 save layout, parameterised on the inventory sizes so older blobs
// can be described exactly and migrated by Engine::Load. Frozen: new fields go
// in PetState below.
template <int kFoodSlots, int kSnackSlots>
struct PetStateT {
    uint32_t magic;
    uint16_t version;
    uint8_t egg;           // 0 Neon Bio, 1 Chrome Core
    uint8_t local;         // species within the egg line (see tama_data.h)
    uint8_t choosing_egg;  // 1: no pet, waiting for an egg choice
    uint8_t gen;           // generation, 1-based
    uint8_t hunger;        // 0..5
    uint8_t happy;         // 0..5
    uint8_t poop;          // 0..kMaxPoop
    uint8_t sick;
    uint8_t daycare;
    uint8_t has_accent;    // inherited accent trait from the previous mate
    uint32_t accent;       // 0xRRGGBB
    uint16_t stage_cm;     // care mistakes in the current stage
    uint16_t total_cm;
    uint32_t age_min;      // minutes since hatching started
    uint32_t stage_min;    // minutes in the current stage
    uint32_t stage_steps;  // QMI8658 steps walked in the current stage
    uint32_t credits;
    uint16_t hunger_timer, happy_timer, poop_timer;
    uint16_t neglect_min;  // minutes with hunger or happiness at 0
    uint16_t dirty_min;    // minutes with poop >= 3 (-> sick)
    uint16_t explore_cd;   // minutes until the next exploration
    uint16_t play_cd;
    uint8_t food_inv[kFoodSlots];
    uint8_t snack_inv[kSnackSlots];
    uint32_t wear_owned;   // bit per wearable
    int8_t wear_equipped;  // -1: none
    uint8_t bg_equipped;
    uint16_t bg_owned;     // bit per background (bit 0 always set)
    uint8_t hearts[kNpcs];
    uint16_t npc_met;      // bit per NPC (hidden ones: unlocked)
    int32_t glitch_night;  // yyyymmdd of the night the phantom last visited
    int32_t solar_day;     // yyyymmdd of the last Solar-Kitsune visit
    int32_t steps_day;     // yyyymmdd of steps_seen
    uint32_t steps_seen;   // daily step count already converted
    uint32_t step_carry;   // steps not yet worth a credit
    uint32_t rng;
    int64_t last_epoch;    // RTC seconds of the last simulated minute (0: unknown)
    uint32_t daycare_actions;
};
using PetStateV1 = PetStateT<4, 3>;
using PetStateV2 = PetStateT<kFoods, kSnacks>;
static_assert(std::is_standard_layout_v<PetStateV2> && std::is_standard_layout_v<PetStateV1>,
              "migration copies around the inventory with offsetof");

enum class Sleep : uint8_t { kAwake = 0, kNight, kNap };

// v3: the v2 fields (a POD base, so they keep their exact offsets and the new
// fields start after its padding) + the sleep cycle. A v2 blob is the base.
// Frozen: new fields go in PetState below.
struct PetStateV3 : PetStateV2 {
    uint8_t lights_off;       // 1: the room lights are off
    uint8_t sleep;            // Sleep: state at the last simulated minute
    uint8_t napped;           // baby: had its nap this stage (evolves after it)
    uint8_t lights_cm_night;  // the lights-on care mistake was given tonight
    uint16_t awake_min;       // minutes awake since the last sleep / nap
    uint16_t nap_left;        // minutes of nap left
    uint16_t lights_late_min; // minutes asleep at night with the lights on
    uint16_t reserved;
};

// v4: Stage I-VI evolution inputs, training, battles, field guide, colosseum.
// Engine::Load copies an older blob's bytes in, then sets every field below
// to its default (the compiler may place the first ones in the v3 base's tail
// padding, so the defaults must come after the copy).
struct PetState : PetStateV3 {
    uint16_t trainings;        // training sessions in the current stage
    uint16_t trainings_total;  // this pet's lifetime
    uint8_t effort;            // effort hearts 0..kMaxEffort (a good training fills one)
    uint8_t overfeeds;         // feeding a full pet, this stage
    uint8_t disturb;           // woken up while asleep, this stage
    uint8_t disturb_cd;        // minutes until a disturbance counts again
    uint8_t strength;          // strength hearts 0..kMaxStrength (PR #33; was train_cd, 0/1)
    uint8_t cup_active;        // 0: none, else cup index + 1
    uint8_t cup_round;         // rounds won in the active cup
    uint8_t trophies[kCups];   // cups won (per cup)
    int16_t pending_foe;       // wild encounter waiting from TRAIN (species index, -1 none)
    int16_t cup_foes[kMaxCupRounds];
    uint16_t stage_battles;    // battles in the current stage
    uint16_t stage_wins;
    uint16_t evo_wait;         // minutes until a failed evolution roll may retry
    uint16_t encounters;       // wild encounters met (lifetime)
    uint32_t battles_total;    // this pet's lifetime
    uint32_t wins_total;
    uint32_t xp;
    uint8_t guide_seen[kGuideBytes];    // Field Guide: species met in battle (bit per index)
    uint8_t guide_beaten[kGuideBytes];  // species beaten
    uint16_t wake_left;  // minutes a woken sleeper stays up before dozing off again
    uint8_t weight;      // grams (PR #33; was reserved5 = 0: Load raises it to MinWeight)
    uint8_t reserved6;   // (weight + reserved6 = the old uint16_t reserved5: same layout)
};
static_assert(std::is_trivially_copyable_v<PetState>, "PetState is saved as a raw blob");
static_assert(sizeof(PetStateV3) > sizeof(PetStateV2) && sizeof(PetState) > sizeof(PetStateV3),
              "sizes tell the versions apart");

enum class BattleKind : uint8_t { kWild = 0, kSpar, kCup };

// Local bedtime window [start, end) in minutes after midnight (wraps past
// midnight). Eggs never sleep (returns false).
struct SleepWindow {
    uint16_t start, end;
};
bool SleepWindowFor(int egg, int local, SleepWindow& out);
bool InWindow(const SleepWindow& w, int minute_of_day);

// What an offline catch-up did (CatchUpTo's optional report).
struct CatchUpReport {
    uint32_t minutes = 0;          // minutes simulated
    uint32_t slept_minutes = 0;    // of which asleep (night or nap)
    uint32_t resting_minutes = 0;  // of which decay was paused (lights off / nap)
    uint16_t care_mistakes = 0;    // added
    uint32_t daycare_actions = 0;  // added
    uint8_t stage_before = 0, stage_after = 0;
    int8_t egg = 0, local_before = 0, local_after = 0;
    bool had_pet = false;          // a hatched or incubating pet (not the egg choice)
};

struct Result {
    bool ok = false;
    bool hop = false;        // hop in the habitat
    bool celebrate = false;  // favourite food: big jump + hearts
    int8_t food_icon = -1;   // eaten: 0..kFoods-1 meal, kFoods.. snack
    int16_t foe = -1;        // a foe to battle next (species index): wild encounter / cup round
    char msg[64] = {};
};

enum class Screen : uint8_t { kStatus = 0, kFeed, kToilet, kAlert, kExplore, kItem, kLove, kCare, kBattle, kCount };

class Engine {
public:
    Engine();

    // ---- lifecycle / persistence
    void Reset();  // fresh save: choose an egg
    // false: wrong size / version. A v1 blob is migrated (inventory kept).
    bool Load(const void* blob, uint32_t size);
    const PetState& state() const { return s_; }

    // ---- time
    // One care minute. `minute_of_day`: local time 0..1439, or -1 when the
    // clock is unknown (no bedtimes then; babies still nap).
    void TickMinute(int minute_of_day = -1);
    // A minute counted from uptime while the clock is unknown: also moves the
    // saved epoch on, so a later CatchUpTo() replays only the time spent off.
    void TickUptimeMinute() {
        TickMinute();
        if (s_.last_epoch > 0) {
            s_.last_epoch += 60;
        }
    }
    // Replay the minutes between the last saved epoch and `now_epoch_s`
    // (capped), in order, each with its local time of day (`tz_offset_s` is
    // local minus UTC). Returns the minutes simulated. A zero / backwards
    // clock just re-anchors without simulating.
    uint32_t CatchUpTo(int64_t now_epoch_s, int32_t tz_offset_s = 0, CatchUpReport* report = nullptr);
    // Daily QMI8658 step total (resets each day) -> stage steps + credits.
    void FeedSteps(uint32_t daily_steps, int32_t day);
    // Lift or shake at `hour` on `night` (yyyymmdd of the evening): the
    // Glitch-Phantom visits between 22:00 and 04:00, once per night.
    bool OnMotionEvent(int hour, int32_t night);
    // Evolution / event message since the last call (empty if none).
    bool TakeEvent(Result& out);

    // ---- actions
    Result ChooseEgg(int egg);
    Result Feed(int food);
    Result Snack(int snack);
    Result CleanPoop();
    Result CleanRoom();
    Result Play();
    Result Explore(int destination);  // -1: random
    Result BuyFood(int food);
    Result BuySnack(int snack);
    Result BuyWear(int index);
    Result BuyBackground(int index);
    Result EquipWear(int index);  // -1: take off
    Result EquipBackground(int index);
    Result Mate(int npc);
    Result SetDaycare(bool on);
    Result SetLights(bool off);
    // WAKE: rouses a sleeping pet (night or nap). Always one sleep disturbance
    // (evo_rules.txt `disturb`). At night the lights come on and it stays up
    // kWokenMinutes, then falls asleep again; a cut-short nap counts as napped.
    Result WakeUp();
    // TRAIN: `hits` 0..3 from the training mini-game (>= 2 fills an effort
    // heart). Stage III+ may meet a wild foe (Result::foe, kept in pending_foe);
    // the chance grows with today's steps.
    Result Train(int hits);
    // A sparring / wild foe of about this pet's stage (species index).
    int WildFoe();
    // Battle needs: a hatched, awake, fed pet of Stage III or later.
    bool CanBattle(Result& r);
    // Record a finished battle against `foe`: win ratio, XP, credits, Field
    // Guide, cup progress and rewards. Evolution may follow on the next tick.
    Result RecordBattle(int foe, bool won, BattleKind kind);
    // Colosseum: enter cup 0..kCups-1 (Result::foe = round 1), or leave it.
    Result StartCup(int cup);
    Result QuitCup();
    int cup_foe() const;  // foe of the active cup's next round, -1 none
    int win_ratio() const { return WinRatioPercent(s_.wins_total, s_.battles_total); }
    // Minutes until the next evolution check (0: due now, -1: final stage).
    int32_t minutes_to_next_stage() const;
    // Why a due evolution from Stage IV up is held back (empty: nothing).
    const char* evolution_gate() const;

    // Optional SD evolution rules (evo_rules.txt). The table must stay alive and
    // unchanged while any engine (or copy) points to it; nullptr = built-in only.
    void SetEvoRules(const EvoRules* rules) { rules_ = rules; }
    const EvoRules* evo_rules() const { return rules_; }
    // The rule deciding this stage's evolution right now, nullptr = built-in.
    const EvoRule* matched_rule() const;
    EvoStats stage_stats() const;
    // Battles this stage needs without a rule (10 / 15 / 20 from Stage IV).
    static int DefaultBattles(Stage st);

    // Tap on the pet. `grant`: the caller's petting cooldown has passed, so
    // happiness goes up by one; otherwise it's just affection (no stat change,
    // but still ok + hop so the habitat reacts).
    Result Pet(bool grant);

    // ---- queries
    Stage stage() const { return StageOf(s_.local); }
    const SpeciesInfo& species() const { return Species(s_.egg, s_.local); }
    bool alert() const;
    Sleep sleep() const { return static_cast<Sleep>(s_.sleep); }
    bool asleep() const { return s_.sleep != 0; }
    // Asleep at night with the lights still on: needs LIGHTS OFF.
    bool bedtime() const { return s_.sleep == static_cast<uint8_t>(Sleep::kNight) && !s_.lights_off; }
    // Decay is paused (night with the lights off, or a nap).
    bool resting() const {
        return s_.sleep == static_cast<uint8_t>(Sleep::kNap) ||
               (s_.sleep == static_cast<uint8_t>(Sleep::kNight) && s_.lights_off);
    }
    bool owns_wear(int i) const { return (s_.wear_owned >> i) & 1u; }
    bool owns_bg(int i) const { return (s_.bg_owned >> i) & 1u; }
    bool met(int npc) const { return (s_.npc_met >> npc) & 1u; }
    bool can_mate(int npc) const;
    Favorite favorite() const { return FavoriteOf(s_.egg, s_.local); }

private:
    uint32_t Rand(uint32_t n);
    void Evolve();     // the stage's next species (gated evolutions use TryEvolve)
    void TryEvolve();  // battle-count + win-ratio gates from Stage IV up
    int NextLocal() const;
    int RandomOfStage(Stage st);
    void MarkGuide(int foe, bool beaten);
    static void InitV4(PetState& s);
    void Daycare();
    void AddHeart(int npc);
    Result Fail(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    Result Ok(bool hop, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
    bool NeedsPet(Result& r) const;
    bool Awake(Result& r);  // NeedsPet + not asleep
    void UpdateSleep(int minute_of_day);

    PetState s_ = {};
    const EvoRules* rules_ = nullptr;
    Result event_ = {};
    bool has_event_ = false;
};

}  // namespace tama

#endif  // CYBERDECK_TAMA_ENGINE_H

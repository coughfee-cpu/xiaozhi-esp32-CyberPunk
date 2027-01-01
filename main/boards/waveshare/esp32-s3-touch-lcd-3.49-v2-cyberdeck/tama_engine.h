#ifndef CYBERDECK_TAMA_ENGINE_H
#define CYBERDECK_TAMA_ENGINE_H

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "tama_battle.h"
#include "tama_data.h"
#include "tama_evo_rules.h"
#include "tama_life.h"
#include "tama_outing.h"
#include "tama_earn.h"
#include "tama_names.h"
#include "tama_season.h"
#include "tama_shop.h"
#include "tama_tables.h"
#include "tama_vs_flow.h"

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
constexpr uint16_t kSaveVersion = 8;  // v8: EXPLORE outings + earn::kExplore (PR #41);
                                      // v7: coin earnings, daily caps (PR #38);
                                      // v6: AUTO room, accessories, extra foods, supplements (PR #37);
                                      // v5: DP, adventure areas, trophy ids, tag cups (PR #35);
                                      // v4: Stage I-VI, training, battles, colosseum; v3: sleep cycle;
                                      // v2: 10 meals + 10 snacks (v1 had 4 + 3)
constexpr uint32_t kMaxCatchUpMinutes = 7 * 24 * 60;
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
// Battles (PR #35): SPAR, wild fights, ADVENTURE and COLOSSEUM each cost
// kBattleDp of the pet's DP (refilled by sleep / a nap, +1 per snack), burn
// kBattleWeightLoss grams (floored at MinWeight) and injure the pet (the sick
// flag, cured by DEEP CLEAN) kInjuryPercent of the time, win or lose. TRAIN
// costs no DP, never injures and never counts as a battle.
constexpr uint8_t kMaxDp = 10;
constexpr uint8_t kBattleDp = 1;
constexpr uint8_t kSnackDp = 1;
constexpr uint8_t kBattleWeightLoss = 4;
constexpr uint8_t kInjuryPercent = 15;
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
    uint16_t explore_cd;   // EXPLORE outing: minutes left on the trip (v8; was a cooldown)
    uint16_t play_cd;
    uint8_t food_inv[kFoodSlots];
    uint8_t snack_inv[kSnackSlots];
    uint32_t wear_owned;   // legacy wearables: mapped to furniture and cleared on Load (PR #42)
    int8_t wear_equipped;  // placed furniture: kWearables + piece (PR #42), -1: none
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
    uint16_t cm_base;         // PR #59: total_cm when "return to egg" started counting (was reserved, 0)
};

// v4: Stage I-VI evolution inputs, training, battles, field guide, colosseum.
// Engine::Load copies an older blob's bytes in, then sets every field below
// to its default (the compiler may place the first ones in the v3 base's tail
// padding, so the defaults must come after the copy). Frozen since v5: new
// fields go in PetState below.
struct PetStateV4 : PetStateV3 {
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

// v5 (PR #35): DP, adventure progress, trophy ids. Same rule as v4: Load
// copies an older blob, then InitV5() sets these (never before the copy).
// Frozen since v6: new fields go in PetState below.
struct PetStateV5 : PetStateV4 {
    uint8_t dp;             // battle stamina 0..kMaxDp
    uint8_t areas_cleared;  // bit a-1: adventure Area a cleared (bit 6 = Area 7)
    uint8_t adv_area;       // adventure in progress: area 1..7, 0 none
    uint8_t adv_wave;       // waves cleared in that area
    uint16_t trophy_bits;   // bit id-1: trophy `id` (1..16) won; 4 = Mega Masters
    uint16_t sick_awake_min;  // PR #59: awake minutes sick without a cure (was reserved7, always 0)
};

// v6 (PR #37): grouped shop. Same rule: Load copies an older blob, then
// InitV6() sets these. wear_equipped holds kWearables + furniture piece
// (PR #42; the PR #37 accessory slots), bg_equipped a festival room (..kRooms-1).
struct PetStateV6 : PetStateV5 {
    uint8_t bg_auto;                   // 1: AUTO (festival room in season, else bg_equipped)
    uint8_t sick_episodes;             // PR #59: times this pet fell sick (was reserved8, always 0)
    uint16_t acc_owned;                // bit per furniture piece (PR #42; was accessories)
    uint8_t meal_inv2[kExtraMeals];    // meals kFoods..kMeals-1
    uint8_t snack_inv2[kExtraSnacks];  // snacks kSnacks..kAllSnacks-1
    uint8_t supp_inv[kSupps];
    uint8_t reserved9[2];
};

// v7 (PR #38): coin earnings. Same rule: Load copies an older blob, then
// InitV7() sets these. The daily caps reset when the day key changes.
// Frozen since v8: the array holds exactly the v7 sources (earn::kV7Sources),
// later sources live in PetState below.
struct PetStateV7 : PetStateV6 {
    int32_t earn_day;                        // day key of earn_today (shop::SeedDay), 0 none yet
    uint16_t earn_today[earn::kV7Sources];   // credits earned today, per v7 source
    uint32_t earn_total;                     // lifetime credits earned (all sources)
    uint8_t step_ms_paid;                    // 500-step milestones paid for steps_day
    // PR #59 (were reserved10[3], always 0): battle injuries of this pet, the
    // farewell waiting for confirmation (life::Cause, 0 none), life flags
    // (kLifeArmed: cm_base is set; a pet from before PR #59 gets its current
    // care mistakes as the base on load, so an update never kills it).
    uint8_t injuries;
    uint8_t passed;
    uint8_t life_flags;
};

// v8 (PR #41): EXPLORE outings + the earn::kExplore counter. Same rule: Load
// copies an older blob, then InitV8() sets these.
struct PetState : PetStateV7 {
    uint16_t earn_explore;   // credits from earn::kExplore today (same day key)
    uint8_t outing;          // outing::State: none / away / back (CLAIM)
    uint8_t outing_dest;     // destination 0..kDestinations-1 while away / back
    uint32_t outing_steps;   // steps walked since departure
    uint16_t outing_min;     // minutes on the road so far
    uint16_t earn_rpg;       // credits from earn::kRpg today (Phase 4A: was reserved11, always 0)
};
static_assert(std::is_trivially_copyable_v<PetState>, "PetState is saved as a raw blob");
static_assert(sizeof(PetStateV3) > sizeof(PetStateV2) && sizeof(PetStateV4) > sizeof(PetStateV3) &&
                  sizeof(PetStateV5) > sizeof(PetStateV4) && sizeof(PetStateV6) > sizeof(PetStateV5) &&
                  sizeof(PetStateV7) > sizeof(PetStateV6) && sizeof(PetState) > sizeof(PetStateV7),
              "sizes tell the versions apart");

enum class BattleKind : uint8_t { kWild = 0, kSpar, kCup, kAdventure };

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
    int8_t flush = 0;        // poop piles just flushed (the habitat's WC animation)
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
    // Daily QMI8658 step total (resets each day) -> stage steps + credits
    // (1 per 50 steps) + a capped bonus per 500-step milestone.
    void FeedSteps(uint32_t daily_steps, int32_t day);
    // Local date (yyyymmdd, 0 unknown) for the daily coin caps; TamaGame
    // sets it every second. Not saved.
    void SetToday(int32_t yyyymmdd) { today_ = yyyymmdd; }
    // Pays `amount` credits from `source`, after its daily cap; returns what
    // was paid. Every credit the engine hands out goes through here.
    int Earn(earn::Source source, int amount);
    int32_t earn_day_key() const;
    int earned_today(int source) const;  // 0 after the day rolled over
    int earned_today_total() const;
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
    // PR #59: MEDICINE (was DEEP CLEAN): cures sickness / an injury for
    // kMedicinePrice, only when sick; healthy = "Not sick!" at no cost.
    // CleanRoom() is the old name (MCP clean_room alias).
    Result Medicine();
    Result CleanRoom() { return Medicine(); }
    // PR #59: the farewell after the pet passed away (life.h): opens the
    // egg picker. passed_cause() != kNone until then.
    Result Farewell();
    life::Cause passed_cause() const { return static_cast<life::Cause>(s_.passed); }
    int counted_cm() const { return s_.total_cm > s_.cm_base ? s_.total_cm - s_.cm_base : 0; }
    int neglect_score() const {
        return life::NeglectScore(counted_cm(), s_.sick_episodes, s_.injuries,
                                  static_cast<int>(s_.battles_total - s_.wins_total));
    }
    Result Play();
    // EXPLORE outings (PR #41, tama_outing.h): Explore starts a trip
    // (-1: random place), ClaimOuting rolls the find once the pet is back,
    // CancelOuting brings it home early (hunger heart refunded, no find).
    Result Explore(int destination);
    Result ClaimOuting();
    Result CancelOuting();
    outing::State outing() const { return static_cast<outing::State>(s_.outing); }
    Result BuyFood(int food);
    Result BuySnack(int snack);
    // PR #37 ids: meals 0..kMeals-1, snacks 0..kAllSnacks-1, rooms 0..kRooms-1;
    // PR #42 furniture pieces 0..kFurniture-1 (one placed at a time).
    Result BuyFurniture(int piece);    // buys and places it (owned: places it)
    Result BuyBackground(int index);
    Result PlaceFurniture(int piece);  // -1 or the placed piece again: empty room
    Result EquipBackground(int index);  // a manual room: turns AUTO off
    Result SetRoomAuto(bool on);        // AUTO: the festival room in season, else bg_equipped
    Result BuySupp(int supp);
    Result UseSupp(int supp);
    // The room the habitat shows on local date `yyyymmdd` (0: clock unknown).
    int ShownRoom(int32_t yyyymmdd) const;
    int meal_count(int meal) const;
    int snack_count(int snack) const;
    int supp_count(int supp) const { return supp >= 0 && supp < kSupps ? s_.supp_inv[supp] : 0; }
    // Today's SHOP shelf (tama_shop.h) for local date `yyyymmdd` (0: clock
    // unknown, the pet's age seeds it) and whether an id is on it.
    shop::Owned owned() const { return {s_.bg_owned, s_.acc_owned}; }
    // Consumable counts for FEED (PR #40).
    shop::Stock stock() const {
        shop::Stock st;
        for (int i = 0; i < kMeals; i++) st.meal[i] = meal_count(i);
        for (int i = 0; i < kAllSnacks; i++) st.snack[i] = snack_count(i);
        for (int i = 0; i < kSupps; i++) st.supp[i] = supp_count(i);
        return st;
    }
    shop::Shelf ShelfOf(shop::Category c, int32_t yyyymmdd) const {
        return shop::ShelfFor(c, shop::SeedDay(yyyymmdd, s_.age_min), season::FestivalOn(yyyymmdd), owned());
    }
    bool OnShelf(shop::Category c, int id, int32_t yyyymmdd) const {
        const shop::Shelf sh = ShelfOf(c, yyyymmdd);
        for (int i = 0; i < sh.count; i++) {
            if (sh.item[i] == id) return true;
        }
        return false;
    }
    // MATE (LOVE): adult, 5/5 hearts, awake, healthy and home (no EXPLORE
    // trip away or waiting to be claimed). Keeps the placed furniture.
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
    // Battle needs: an awake, healthy, fed pet of Stage II or later (PR #36,
    // like TRAIN) with DP left; vs::GateMessage words the refusal. `entry`
    // only picks the wording of the Stage II message.
    bool CanBattle(Result& r, vs::Entry entry = vs::Entry::kSpar);
    // Record a finished battle against `foe`: win ratio, XP, credits, Field
    // Guide, cup / adventure progress and rewards, then the battle costs (DP,
    // -4 g, 15 % injury). Evolution may follow on the next tick. A 2v2 tag
    // match is one call (one battle; `foe` = its first foe).
    Result RecordBattle(int foe, bool won, BattleKind kind);
    // Colosseum: enter cup 0..kCupsAll-1 (0-3 1v1, 4-5 2v2 tag; Result::foe =
    // round 1), or leave it.
    Result StartCup(int cup);
    Result QuitCup();
    int cup_foe() const;   // foe of the active cup's next round, -1 none
    int cup_foe2() const;  // its second foe (2v2), -1 none / 1v1
    int cup_meter(int which) const;  // ai meter of foe 1 / 2 this round
    int cup_mode(int cup) const;     // 1 = 1v1, 2 = 2v2 (cup 0-based)
    int cup_rounds(int cup) const;
    int cup_trophy(int cup) const;   // trophy id the cup awards
    bool has_trophy(int id) const;
    // Adventure: Area 1..7 in order (Area n opens once n - 1 is cleared),
    // kAreaWaves waves each, the last one a boss. Clearing Area 7 sets
    // area_7_cleared().
    Result StartAdventure(int area);
    Result QuitAdventure();
    int adventure_foe() const;    // next wave's foe, -1 none
    int adventure_meter() const;  // its ai meter
    int adventure_waves(int area) const;
    // Table row (SD file, else built-in): area / wave and cup / round 1-based.
    AdventureFoe AdventureFoeOf(int area, int wave) const;
    CupRound CupRoundOf(int cup, int round) const;
    bool area_7_cleared() const { return (s_.areas_cleared >> (kAreas - 1)) & 1u; }

    // ---- battle stats (battle_stats.txt, else stage-scaled power + Free)
    void SetTables(const BattleTables* tables) { tables_ = tables; }
    const BattleTables* tables() const { return tables_; }
    BattleStat stats_of(int egg, int local) const;
    Attr attr() const { return stats_of(s_.egg, s_.local).attr; }
    int effective_power() const;
    battle::Fighter PetFighter() const;
    battle::Fighter FoeFighter(int species) const;
    int tag_ally() const;  // the stage-matched CPU partner for 2v2 (species index)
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
    // Display names (PR #52): names.txt's custom name, else the built-in one.
    // Only for messages / status; rules (Nocturnal) read SpeciesInfo::name.
    void SetNames(const SpeciesNames* names) { names_ = names; }
    const char* NameOf(int species_index) const;
    const char* display_name() const { return NameOf(s_.egg * kLocalSpecies + s_.local); }
    bool alert() const;
    // Read-only care quality for the [ RPG ] buff (Phase 4A): a hatched,
    // healthy pet with >= 3 hunger and happiness hearts, under 2 poop piles and
    // at most kGoodCareMaxCm care mistakes in its current stage.
    bool good_care() const;
    static constexpr int kGoodCareMaxCm = 2;
    Sleep sleep() const { return static_cast<Sleep>(s_.sleep); }
    bool asleep() const { return s_.sleep != 0; }
    // Asleep at night with the lights still on: needs LIGHTS OFF.
    bool bedtime() const { return s_.sleep == static_cast<uint8_t>(Sleep::kNight) && !s_.lights_off; }
    // Decay is paused (night with the lights off, or a nap).
    bool resting() const {
        return s_.sleep == static_cast<uint8_t>(Sleep::kNap) ||
               (s_.sleep == static_cast<uint8_t>(Sleep::kNight) && s_.lights_off);
    }
    bool owns_furniture(int piece) const { return IsFurniturePiece(piece) && ((s_.acc_owned >> piece) & 1u); }
    int placed_furniture() const { return FurnFromStored(s_.wear_equipped); }  // -1: none
    bool owns_bg(int i) const { return i >= 0 && i < kRooms && ((s_.bg_owned >> i) & 1u); }
    bool met(int npc) const { return (s_.npc_met >> npc) & 1u; }
    bool can_mate(int npc) const;
    Favorite favorite() const { return FavoriteOf(s_.egg, s_.local); }
    // ---- [ RPG ] Phase 4B glue (no Earn: never touches the wallet) ----
    // A dish cooked in the RPG lands in FEED (+1, max 99). False for the free
    // ration / unknown ids.
    bool GiveFood(bool snack, int id);
    uint16_t furniture_bits() const { return static_cast<uint16_t>(s_.acc_owned & ((1u << kFurniture) - 1)); }
    int trophy_count() const;  // distinct trophy ids won (1..kMaxTrophyId)

private:
    uint32_t Rand(uint32_t n);
    void Evolve();     // the stage's next species (gated evolutions use TryEvolve)
    void TryEvolve();  // battle-count + win-ratio gates from Stage IV up
    int NextLocal() const;
    int RawNextLocal() const;  // NextLocal before the retired-slot mapping
    static void MigrateRetired(PetState& in);
    int RandomOfStage(Stage st);
    void MarkGuide(int foe, bool beaten);
    static void InitV4(PetState& s);
    static void InitV5(PetState& s);
    static void InitV6(PetState& s);
    static void InitV7(PetState& s);
    static void InitV8(PetState& s);
    static void MigrateFurniture(PetState& s);
    uint16_t* EarnSlot(int source);  // today's counter for a source (v7 array or v8 field)
    void OutingArrive();             // away -> back (time or steps reached)
    void PassAway(life::Cause cause);  // PR #59: farewell + egg picker
    Result OutingItem(const char* place);
    uint8_t* MealSlot(int meal);    // nullptr: free / unknown
    uint8_t* SnackSlot(int snack);
    void BattleCosts(Result& r);
    void Daycare();
    void AddHeart(int npc);
    Result Fail(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    Result Ok(bool hop, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
    bool NeedsPet(Result& r) const;
    bool Awake(Result& r);  // NeedsPet + not asleep
    void UpdateSleep(int minute_of_day);

    PetState s_ = {};
    int32_t today_ = 0;  // local yyyymmdd for the daily coin caps (SetToday), 0 unknown
    const EvoRules* rules_ = nullptr;
    const BattleTables* tables_ = nullptr;
    const SpeciesNames* names_ = nullptr;  // optional, never freed once published
    Result event_ = {};
    bool has_event_ = false;
};

}  // namespace tama

#endif  // CYBERDECK_TAMA_ENGINE_H

#ifndef CYBERDECK_TAMA_ENGINE_H
#define CYBERDECK_TAMA_ENGINE_H

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "tama_data.h"

// [ TAMA ] virtual-pet simulation. Pure logic (no ESP-IDF / LVGL / clock), so it
// can be unit-tested on the host:
//   - the world advances in fixed one-minute care ticks (TickMinute); the
//     caller feeds RTC epochs to CatchUpTo(), which replays the minutes the
//     deck was off (capped at kMaxCatchUpMinutes)
//   - every player action returns a Result with a short message for the UI log
//   - PetState is a trivially copyable POD that is saved as one NVS blob
// Not thread-safe: TamaGame wraps it in a mutex.
namespace tama {

constexpr uint32_t kSaveMagic = 0x544D4131;  // "TMA1"
constexpr uint16_t kSaveVersion = 2;  // v2: 10 meals + 10 snacks (v1 had 4 + 3)
constexpr uint32_t kMaxCatchUpMinutes = 7 * 24 * 60;
constexpr uint16_t kExploreCooldownMinutes = 20;
constexpr uint16_t kPlayCooldownMinutes = 2;

// The save layout, parameterised on the inventory sizes so older blobs can be
// described exactly (PetStateV1) and migrated by Engine::Load.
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
using PetState = PetStateT<kFoods, kSnacks>;
using PetStateV1 = PetStateT<4, 3>;
static_assert(std::is_trivially_copyable_v<PetState>, "PetState is saved as a raw blob");
static_assert(std::is_standard_layout_v<PetState> && std::is_standard_layout_v<PetStateV1>,
              "migration copies around the inventory with offsetof");

struct Result {
    bool ok = false;
    bool hop = false;        // hop in the habitat
    bool celebrate = false;  // favourite food: big jump + hearts
    int8_t food_icon = -1;   // eaten: 0..kFoods-1 meal, kFoods.. snack
    char msg[64] = {};
};

enum class Screen : uint8_t { kStatus = 0, kFeed, kToilet, kAlert, kExplore, kItem, kLove, kCare, kCount };

class Engine {
public:
    Engine();

    // ---- lifecycle / persistence
    void Reset();  // fresh save: choose an egg
    // false: wrong size / version. A v1 blob is migrated (inventory kept).
    bool Load(const void* blob, uint32_t size);
    const PetState& state() const { return s_; }

    // ---- time
    void TickMinute();
    // A minute counted from uptime while the clock is unknown: also moves the
    // saved epoch on, so a later CatchUpTo() replays only the time spent off.
    void TickUptimeMinute() {
        TickMinute();
        if (s_.last_epoch > 0) {
            s_.last_epoch += 60;
        }
    }
    // Replay the minutes between the last saved epoch and `now_epoch_s`
    // (capped). Returns the minutes simulated. A zero / backwards clock just
    // re-anchors without simulating.
    uint32_t CatchUpTo(int64_t now_epoch_s);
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
    // Tap on the pet. `grant`: the caller's petting cooldown has passed, so
    // happiness goes up by one; otherwise it's just affection (no stat change,
    // but still ok + hop so the habitat reacts).
    Result Pet(bool grant);

    // ---- queries
    Stage stage() const { return StageOf(s_.local); }
    const SpeciesInfo& species() const { return Species(s_.egg, s_.local); }
    bool alert() const;
    bool owns_wear(int i) const { return (s_.wear_owned >> i) & 1u; }
    bool owns_bg(int i) const { return (s_.bg_owned >> i) & 1u; }
    bool met(int npc) const { return (s_.npc_met >> npc) & 1u; }
    bool can_mate(int npc) const;
    const Favorite& favorite() const { return FavoriteOf(s_.egg, s_.local); }

private:
    uint32_t Rand(uint32_t n);
    void Evolve();
    void Daycare();
    void AddHeart(int npc);
    Result Fail(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
    Result Ok(bool hop, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
    bool NeedsPet(Result& r) const;

    PetState s_ = {};
    Result event_ = {};
    bool has_event_ = false;
};

}  // namespace tama

#endif  // CYBERDECK_TAMA_ENGINE_H

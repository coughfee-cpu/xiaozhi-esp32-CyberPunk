#ifndef CYBERDECK_TAMA_BATTLE_H
#define CYBERDECK_TAMA_BATTLE_H

#include <cstdint>

#include "tama_data.h"

// [ TAMA ] timing-gauge battle resolver. Pure, deterministic logic (no ESP-IDF
// / LVGL), host-tested by scripts/tests/test_cyberdeck_tama.py.
//
// Each exchange: the player stops a sweeping power gauge (0..99). The zone
// sets the hit chance and how many shots are fired:
//   0..44 WAIT (weak, 1 shot), 45..84 STRIKE (1 shot), 85..99 CRITICAL
//   (2 shots). Power difference (+-20) and the attribute triangle
//   (Vaccine > Virus > Data > Vaccine, +-10 hit, +-1 damage) adjust it.
// Then the foe answers with one shot (sometimes two). First to 0 HP loses;
// after kMaxRounds exchanges the fighter with more HP left wins (a tie is a
// loss). The RNG is a xorshift seeded by the caller, so a battle replays
// exactly from the same seed and gauge stops.
namespace tama::battle {

constexpr int kGaugeMax = 100;
constexpr int kStrikeFrom = 45;
constexpr int kCriticalFrom = 85;
constexpr int kMaxHp = 6;
constexpr int kMaxRounds = 8;

enum class Zone : uint8_t { kWait = 0, kStrike, kCritical };
Zone ZoneOf(int gauge);
const char* ZoneName(Zone z);

struct Fighter {
    int8_t egg = 0;
    int8_t local = 0;
    uint8_t power = 0;  // stage x 10 + effort + training
    int8_t hp = kMaxHp;
    Attr attr = Attr::kFree;
};
// `effort` 0..kMaxEffort hearts, `trainings` lifetime training sessions.
Fighter MakeFighter(int egg, int local, int effort, int trainings);
// A wild / colosseum foe: power from its stage plus `bonus` (cup round).
Fighter MakeFoe(int species_index, int bonus);

// Percent chance (5..95) that `att` hits `def` with a shot from zone `z`.
int HitChance(const Fighter& att, const Fighter& def, Zone z);
// Damage of one hit (1..3).
int Damage(const Fighter& att, const Fighter& def);

struct Exchange {
    Zone zone = Zone::kWait;
    uint8_t my_shots = 0, my_hits = 0, my_damage = 0;
    uint8_t foe_shots = 0, foe_hits = 0, foe_damage = 0;
    bool over = false;
    bool won = false;
};

struct Battle {
    Fighter me, foe;
    uint8_t round = 0;
    uint32_t rng = 1;
    bool over = false;
    bool won = false;

    void Start(const Fighter& mine, const Fighter& theirs, uint32_t seed);
    // One exchange from a gauge stop (0..99). No-op once over.
    Exchange Strike(int gauge);
    // Gauge stop for an automatic (voice) battle: a fair human-like spread.
    int AutoGauge();
    uint32_t Rand(uint32_t n);
};

// Whole battle with AutoGauge() stops. Returns true when `me` wins.
bool AutoResolve(const Fighter& me, const Fighter& foe, uint32_t seed, int* rounds = nullptr);

}  // namespace tama::battle

#endif  // CYBERDECK_TAMA_BATTLE_H

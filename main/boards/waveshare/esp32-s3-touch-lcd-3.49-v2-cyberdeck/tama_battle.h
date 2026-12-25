#ifndef CYBERDECK_TAMA_BATTLE_H
#define CYBERDECK_TAMA_BATTLE_H

#include <cstdint>

#include "tama_data.h"

// [ TAMA ] attribute + accuracy battle model (PR #35). Pure, deterministic
// logic (no ESP-IDF / LVGL), host-tested by scripts/tests/test_cyberdeck_tama.py.
//
// Power decides who hits, never how hard:
//   - effective power = base power (4..238) + 4 per strength heart (max +16),
//     except at weight 99 or 0 hunger hearts (then just the base power)
//   - an attacker with the attribute advantage (Vaccine > Virus > Data >
//     Vaccine; Free is neutral) adds +32 to its effective power for that shot
//   - a shot hits with att / (att + def), clamped to kMinHit..kMaxHit so
//     upsets stay possible
// The shot meter (1..100) picks the pattern; every volley is ONE hit roll
// (PR #41): 1-49 SINGLE (1 projectile, 1 HP), 50-84 DOUBLE (2 staggered
// projectiles that hit or miss together: always 2 HP on a hit, never 1),
// 85-100 CRITICAL (1 projectile, 4 HP, flagged for the white / hot-pink
// flicker). A miss is 0 HP. The same table for the player, the 2v2 ally and
// every foe's ai_meter (PR #41; PR #40 rolled each DOUBLE shot for 1 HP).
//   - 1v1 (Battle): 10 HP each, up to 6 rounds. The player shoots first, then
//     the foe if it still stands; 0 HP ends it at once. After round 6 more HP
//     wins, then higher effective power, then a coin flip.
//   - 2v2 tag (TagBattle): pet + CPU ally vs two foes, one 30 HP pool per
//     team; the pet shoots with meter 1, the ally with meter 2. One match is
//     one battle for the evolution counters.
// The RNG is a xorshift seeded by the caller, so a battle replays exactly.
namespace tama::battle {

constexpr int kGaugeMax = 100;      // the page's gauge runs 0..99 = meter 1..100
constexpr int kMeterMax = 100;
constexpr int kDoubleFromMeter = 50;
constexpr int kCriticalFromMeter = 85;
constexpr int kStrikeFrom = kDoubleFromMeter - 1;     // gauge index of the first DOUBLE
constexpr int kCriticalFrom = kCriticalFromMeter - 1;  // gauge index of the first CRITICAL
constexpr int kNeutralMeter = 50;   // no gauge input (voice / auto battles)
constexpr int kMaxHp = 10;          // 1v1
constexpr int kMaxRounds = 6;
constexpr int kTagHp = 30;          // 2v2 shared team pool
constexpr int kTagRounds = 6;
constexpr int kHitDamage = 1;     // SINGLE
constexpr int kDoubleDamage = 2;  // DOUBLE: one roll for both projectiles (PR #41)
constexpr int kCritDamage = 4;
constexpr int kMinHit = 15;         // percent
constexpr int kMaxHit = 85;
constexpr int kStrengthPower = 4;   // per strength heart
constexpr int kAttrBonus = 32;
constexpr int kMinBasePower = 4;
constexpr int kMaxBasePower = 238;
constexpr int kMaxWeightNoBonus = 99;

enum class Zone : uint8_t { kSingle = 0, kDouble, kCritical };
Zone ShotOf(int meter);                 // meter 1..100 (clamped)
inline Zone ZoneOf(int gauge) { return ShotOf(gauge + 1); }  // gauge 0..99
const char* ZoneName(Zone z);
// HP a landed volley deals (1 / 2 / 4).
inline int HitDamage(Zone z) {
    return z == Zone::kCritical ? kCritDamage : z == Zone::kDouble ? kDoubleDamage : kHitDamage;
}
// Projectiles drawn for a volley (DOUBLE: 2, both landing or both missing).
inline int ShotsOf(Zone z) { return z == Zone::kDouble ? 2 : 1; }

// Base power + strength, unless the pet is at weight 99 or starving.
int EffectivePower(int base_power, int strength_hearts, int weight, int hunger_hearts);
// Fallback base power for a slot without battle_stats.txt: by stage.
int StageBasePower(Stage s);

struct Fighter {
    int8_t egg = 0;
    int8_t local = 0;
    uint8_t base = kMinBasePower;
    uint8_t power = kMinBasePower;  // effective power (before the attribute bonus)
    int8_t hp = kMaxHp;
    Attr attr = Attr::kFree;
};
Fighter MakeFighter(int egg, int local, int base_power, Attr attr, int strength, int weight, int hunger);

// Attacker's power for one shot at `def` (+32 with the attribute advantage).
int AttackPower(const Fighter& att, const Fighter& def);
// Percent chance (kMinHit..kMaxHit) that one roll of `att` hits `def`.
int HitChance(const Fighter& att, const Fighter& def);

struct Volley {
    Zone zone = Zone::kSingle;
    uint8_t shots = 0, hits = 0, damage = 0;  // hits: projectiles that landed (0 or shots)
    bool crit = false;  // a CRITICAL that hit (renderer flicker)
};

struct Exchange {
    Zone zone = Zone::kSingle;      // the player's pattern
    Zone foe_zone = Zone::kSingle;
    uint8_t my_shots = 0, my_hits = 0, my_damage = 0;
    uint8_t foe_shots = 0, foe_hits = 0, foe_damage = 0;
    bool my_crit = false, foe_crit = false;
    bool over = false;
    bool won = false;
};

struct Rng {
    uint32_t state = 1;
    uint32_t Next(uint32_t n);
};

// Who wins a match that wasn't a KO: more HP, then more power, then a coin flip.
bool Decide(int my_hp, int foe_hp, int my_power, int foe_power, Rng& rng);

// One volley of `att` at `def` with `meter`, rolled on `rng`.
Volley Fire(const Fighter& att, const Fighter& def, int meter, Rng& rng);

struct Battle {
    Fighter me, foe;
    uint8_t round = 0;
    uint8_t foe_meter = kNeutralMeter;  // the foe's average meter (table ai_meter)
    Rng rng;
    bool over = false;
    bool won = false;

    void Start(const Fighter& mine, const Fighter& theirs, uint32_t seed, int foe_meter = kNeutralMeter);
    // One round from the player's meter (1..100). No-op once over.
    Exchange Round(int meter);
    Exchange Strike(int gauge) { return Round(gauge + 1); }  // the page's gauge 0..99
    // The foe's meter this round: its average +-20.
    int FoeMeter();
    // Gauge stop for an automatic battle with a human-like spread (0..99).
    int AutoGauge();
    uint32_t Rand(uint32_t n) { return rng.Next(n); }

private:
    void Finish();
};

// Whole 1v1 battle. `meter` > 0: that meter every round (kNeutralMeter for
// voice battles); 0: AutoGauge() stops. Returns true when `me` wins.
bool AutoResolve(const Fighter& me, const Fighter& foe, uint32_t seed, int meter = kNeutralMeter,
                 int foe_meter = kNeutralMeter, int* rounds = nullptr);

struct TagExchange {
    Volley pet, ally, foe1, foe2;  // pet -> foe1, ally -> foe2, foe1 -> pet, foe2 -> ally
    int16_t team_hp = 0, foe_hp = 0;
    bool over = false;
    bool won = false;
};

struct TagBattle {
    Fighter me, ally, foe1, foe2;
    int16_t team_hp = kTagHp, foe_hp = kTagHp;
    uint8_t round = 0;
    uint8_t foe_meter1 = kNeutralMeter, foe_meter2 = kNeutralMeter;
    Rng rng;
    bool over = false;
    bool won = false;

    void Start(const Fighter& mine, const Fighter& partner, const Fighter& f1, const Fighter& f2, uint32_t seed,
               int ai_meter1 = kNeutralMeter, int ai_meter2 = kNeutralMeter);
    // One round: the pet fires with `meter1`, the ally with `meter2` (1..100).
    TagExchange Round(int meter1, int meter2);

private:
    int Jitter(int meter);
    void Finish();
};

bool AutoResolveTag(const Fighter& me, const Fighter& ally, const Fighter& f1, const Fighter& f2, uint32_t seed,
                    int meter1 = kNeutralMeter, int meter2 = kNeutralMeter, int ai_meter1 = kNeutralMeter,
                    int ai_meter2 = kNeutralMeter, int* rounds = nullptr);

}  // namespace tama::battle

#endif  // CYBERDECK_TAMA_BATTLE_H

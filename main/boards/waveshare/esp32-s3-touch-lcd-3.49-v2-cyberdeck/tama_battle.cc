#include "tama_battle.h"

#include <algorithm>

namespace tama::battle {

Zone ShotOf(int meter) {
    meter = std::clamp(meter, 1, kMeterMax);
    return meter >= kCriticalFromMeter ? Zone::kCritical : meter >= kDoubleFromMeter ? Zone::kDouble : Zone::kSingle;
}

const char* ZoneName(Zone z) {
    switch (z) {
        case Zone::kCritical: return "CRITICAL";
        case Zone::kDouble: return "DOUBLE";
        default: return "SINGLE";
    }
}

int EffectivePower(int base_power, int strength_hearts, int weight, int hunger_hearts) {
    const int base = std::clamp(base_power, kMinBasePower, kMaxBasePower);
    if (weight >= kMaxWeightNoBonus || hunger_hearts <= 0) {
        return base;  // overweight or starving: the strength bonus is lost
    }
    return base + kStrengthPower * std::clamp(strength_hearts, 0, 4);
}

int StageBasePower(Stage s) {
    constexpr int kPower[kStages] = {4, 8, 16, 40, 80, 130, 180, 238};
    const int i = static_cast<int>(s);
    return kPower[i >= 0 && i < kStages ? i : 0];
}

Fighter MakeFighter(int egg, int local, int base_power, Attr attr, int strength, int weight, int hunger) {
    Fighter f;
    f.egg = static_cast<int8_t>(egg);
    f.local = static_cast<int8_t>(local);
    f.base = static_cast<uint8_t>(std::clamp(base_power, kMinBasePower, kMaxBasePower));
    f.power = static_cast<uint8_t>(EffectivePower(f.base, strength, weight, hunger));
    f.attr = attr;
    f.hp = kMaxHp;
    return f;
}

int AttackPower(const Fighter& att, const Fighter& def) {
    return att.power + (Advantage(att.attr, def.attr) > 0 ? kAttrBonus : 0);
}

int HitChance(const Fighter& att, const Fighter& def) {
    const int a = std::max(1, AttackPower(att, def));
    const int d = std::max(1, static_cast<int>(def.power));
    return std::clamp(a * 100 / (a + d), kMinHit, kMaxHit);
}

uint32_t Rng::Next(uint32_t n) {
    uint32_t x = state != 0 ? state : 0x2545F491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return n == 0 ? 0 : x % n;
}

Volley Fire(const Fighter& att, const Fighter& def, int meter, Rng& rng) {
    Volley v;
    v.zone = ShotOf(meter);
    v.shots = static_cast<uint8_t>(ShotsOf(v.zone));
    // One roll per volley (PR #41): a DOUBLE's two projectiles land or miss
    // together, so a landed DOUBLE is always 2 HP.
    if (static_cast<int>(rng.Next(100)) < HitChance(att, def)) {
        v.hits = v.shots;
        v.damage = static_cast<uint8_t>(HitDamage(v.zone));
    }
    v.crit = v.zone == Zone::kCritical && v.hits > 0;
    return v;
}

// ------------------------------------------------------------------ 1v1

void Battle::Start(const Fighter& mine, const Fighter& theirs, uint32_t seed, int ai_meter) {
    me = mine;
    foe = theirs;
    me.hp = kMaxHp;
    foe.hp = kMaxHp;
    round = 0;
    foe_meter = static_cast<uint8_t>(std::clamp(ai_meter, 1, kMeterMax));
    rng.state = seed != 0 ? seed : 0x2545F491u;
    over = false;
    won = false;
}

int Battle::FoeMeter() {
    return std::clamp(static_cast<int>(foe_meter) + static_cast<int>(rng.Next(41)) - 20, 1, kMeterMax);
}

bool Decide(int my_hp, int foe_hp, int my_power, int foe_power, Rng& rng) {
    if (my_hp != foe_hp) return my_hp > foe_hp;
    if (my_power != foe_power) return my_power > foe_power;
    return rng.Next(2) == 0;  // dead even: a coin flip
}

void Battle::Finish() {
    over = true;
    won = foe.hp <= 0 ? true : me.hp <= 0 ? false : Decide(me.hp, foe.hp, me.power, foe.power, rng);
}

Exchange Battle::Round(int meter) {
    Exchange ex;
    if (over) {
        ex.over = true;
        ex.won = won;
        return ex;
    }
    round++;
    const Volley mine = Fire(me, foe, meter, rng);
    ex.zone = mine.zone;
    ex.my_shots = mine.shots;
    ex.my_hits = mine.hits;
    ex.my_damage = mine.damage;
    ex.my_crit = mine.crit;
    foe.hp = static_cast<int8_t>(std::max(0, foe.hp - mine.damage));
    if (foe.hp > 0) {
        const Volley theirs = Fire(foe, me, FoeMeter(), rng);
        ex.foe_zone = theirs.zone;
        ex.foe_shots = theirs.shots;
        ex.foe_hits = theirs.hits;
        ex.foe_damage = theirs.damage;
        ex.foe_crit = theirs.crit;
        me.hp = static_cast<int8_t>(std::max(0, me.hp - theirs.damage));
    }
    if (foe.hp == 0 || me.hp == 0 || round >= kMaxRounds) {
        Finish();
    }
    ex.over = over;
    ex.won = won;
    return ex;
}

int Battle::AutoGauge() {
    // About 35 % SINGLE, 45 % DOUBLE, 20 % CRITICAL.
    const uint32_t r = rng.Next(100);
    if (r < 35) return static_cast<int>(rng.Next(kStrikeFrom));
    if (r < 80) return kStrikeFrom + static_cast<int>(rng.Next(kCriticalFrom - kStrikeFrom));
    return kCriticalFrom + static_cast<int>(rng.Next(kGaugeMax - kCriticalFrom));
}

bool AutoResolve(const Fighter& me, const Fighter& foe, uint32_t seed, int meter, int foe_meter, int* rounds) {
    Battle b;
    b.Start(me, foe, seed, foe_meter);
    while (!b.over) {
        b.Round(meter > 0 ? meter : b.AutoGauge() + 1);
    }
    if (rounds != nullptr) {
        *rounds = b.round;
    }
    return b.won;
}

// ------------------------------------------------------------------ 2v2 tag

void TagBattle::Start(const Fighter& mine, const Fighter& partner, const Fighter& f1, const Fighter& f2,
                      uint32_t seed, int ai_meter1, int ai_meter2) {
    me = mine;
    ally = partner;
    foe1 = f1;
    foe2 = f2;
    team_hp = kTagHp;
    foe_hp = kTagHp;
    round = 0;
    foe_meter1 = static_cast<uint8_t>(std::clamp(ai_meter1, 1, kMeterMax));
    foe_meter2 = static_cast<uint8_t>(std::clamp(ai_meter2, 1, kMeterMax));
    rng.state = seed != 0 ? seed : 0x2545F491u;
    over = false;
    won = false;
}

int TagBattle::Jitter(int meter) {
    return std::clamp(meter + static_cast<int>(rng.Next(41)) - 20, 1, kMeterMax);
}

void TagBattle::Finish() {
    over = true;
    won = foe_hp <= 0    ? true
          : team_hp <= 0 ? false
                         : Decide(team_hp, foe_hp, me.power + ally.power, foe1.power + foe2.power, rng);
}

TagExchange TagBattle::Round(int meter1, int meter2) {
    TagExchange ex;
    if (over) {
        ex.team_hp = team_hp;
        ex.foe_hp = foe_hp;
        ex.over = true;
        ex.won = won;
        return ex;
    }
    round++;
    ex.pet = Fire(me, foe1, meter1, rng);
    foe_hp = static_cast<int16_t>(std::max(0, foe_hp - ex.pet.damage));
    if (foe_hp > 0) {
        ex.ally = Fire(ally, foe2, meter2, rng);
        foe_hp = static_cast<int16_t>(std::max(0, foe_hp - ex.ally.damage));
    }
    if (foe_hp > 0) {
        ex.foe1 = Fire(foe1, me, Jitter(foe_meter1), rng);
        team_hp = static_cast<int16_t>(std::max(0, team_hp - ex.foe1.damage));
    }
    if (foe_hp > 0 && team_hp > 0) {
        ex.foe2 = Fire(foe2, ally, Jitter(foe_meter2), rng);
        team_hp = static_cast<int16_t>(std::max(0, team_hp - ex.foe2.damage));
    }
    if (foe_hp == 0 || team_hp == 0 || round >= kTagRounds) {
        Finish();
    }
    ex.team_hp = team_hp;
    ex.foe_hp = foe_hp;
    ex.over = over;
    ex.won = won;
    return ex;
}

bool AutoResolveTag(const Fighter& me, const Fighter& ally, const Fighter& f1, const Fighter& f2, uint32_t seed,
                    int meter1, int meter2, int ai_meter1, int ai_meter2, int* rounds) {
    TagBattle b;
    b.Start(me, ally, f1, f2, seed, ai_meter1, ai_meter2);
    while (!b.over) {
        b.Round(meter1, meter2);
    }
    if (rounds != nullptr) {
        *rounds = b.round;
    }
    return b.won;
}

}  // namespace tama::battle

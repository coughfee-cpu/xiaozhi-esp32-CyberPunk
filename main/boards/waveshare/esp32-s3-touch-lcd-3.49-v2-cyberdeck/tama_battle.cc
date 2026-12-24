#include "tama_battle.h"

#include <algorithm>

namespace tama::battle {

Zone ZoneOf(int gauge) {
    return gauge >= kCriticalFrom ? Zone::kCritical : gauge >= kStrikeFrom ? Zone::kStrike : Zone::kWait;
}

const char* ZoneName(Zone z) {
    switch (z) {
        case Zone::kCritical: return "CRITICAL";
        case Zone::kStrike: return "STRIKE";
        default: return "WAIT";
    }
}

Fighter MakeFighter(int egg, int local, int effort, int trainings) {
    Fighter f;
    f.egg = static_cast<int8_t>(egg);
    f.local = static_cast<int8_t>(local);
    const int stage = static_cast<int>(StageOf(local));
    f.power = static_cast<uint8_t>(std::clamp(stage * 10 + std::clamp(effort, 0, kMaxEffort) * 2 +
                                                  std::min(trainings, 40) / 4,
                                              0, 255));
    f.attr = AttrOf(egg, local);
    f.hp = kMaxHp;
    return f;
}

Fighter MakeFoe(int species_index, int bonus) {
    const int egg = species_index / kLocalSpecies, local = species_index % kLocalSpecies;
    // A wild foe trains like an average pet of its stage.
    Fighter f = MakeFighter(egg, local, 2, 16);
    f.power = static_cast<uint8_t>(std::clamp(f.power + bonus, 0, 255));
    return f;
}

int HitChance(const Fighter& att, const Fighter& def, Zone z) {
    const int base = z == Zone::kCritical ? 90 : z == Zone::kStrike ? 70 : 30;
    const int diff = std::clamp(static_cast<int>(att.power) - static_cast<int>(def.power), -20, 20);
    return std::clamp(base + diff + Advantage(att.attr, def.attr) * 10, 5, 95);
}

int Damage(const Fighter& att, const Fighter& def) { return 2 + Advantage(att.attr, def.attr); }

uint32_t Battle::Rand(uint32_t n) {
    uint32_t x = rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng = x;
    return n == 0 ? 0 : x % n;
}

void Battle::Start(const Fighter& mine, const Fighter& theirs, uint32_t seed) {
    me = mine;
    foe = theirs;
    me.hp = kMaxHp;
    foe.hp = kMaxHp;
    round = 0;
    rng = seed != 0 ? seed : 0x2545F491u;
    over = false;
    won = false;
}

Exchange Battle::Strike(int gauge) {
    Exchange ex;
    if (over) {
        ex.over = true;
        ex.won = won;
        return ex;
    }
    gauge = std::clamp(gauge, 0, kGaugeMax - 1);
    ex.zone = ZoneOf(gauge);
    round++;
    ex.my_shots = ex.zone == Zone::kCritical ? 2 : 1;
    const int my_chance = HitChance(me, foe, ex.zone);
    for (int i = 0; i < ex.my_shots && foe.hp > 0; i++) {
        if (static_cast<int>(Rand(100)) < my_chance) {
            const int d = Damage(me, foe);
            ex.my_hits++;
            ex.my_damage = static_cast<uint8_t>(ex.my_damage + d);
            foe.hp = static_cast<int8_t>(std::max(0, foe.hp - d));
        }
    }
    if (foe.hp > 0) {
        // The foe answers: usually one STRIKE shot, sometimes a double.
        ex.foe_shots = Rand(100) < 15 ? 2 : 1;
        const int foe_chance = HitChance(foe, me, Zone::kStrike) - 10;
        for (int i = 0; i < ex.foe_shots && me.hp > 0; i++) {
            if (static_cast<int>(Rand(100)) < foe_chance) {
                const int d = Damage(foe, me);
                ex.foe_hits++;
                ex.foe_damage = static_cast<uint8_t>(ex.foe_damage + d);
                me.hp = static_cast<int8_t>(std::max(0, me.hp - d));
            }
        }
    }
    if (foe.hp == 0 || me.hp == 0 || round >= kMaxRounds) {
        over = true;
        won = foe.hp == 0 || (me.hp > 0 && me.hp > foe.hp);
    }
    ex.over = over;
    ex.won = won;
    return ex;
}

int Battle::AutoGauge() {
    // About 30 % WAIT, 50 % STRIKE, 20 % CRITICAL.
    const uint32_t r = Rand(100);
    if (r < 30) return static_cast<int>(Rand(kStrikeFrom));
    if (r < 80) return kStrikeFrom + static_cast<int>(Rand(kCriticalFrom - kStrikeFrom));
    return kCriticalFrom + static_cast<int>(Rand(kGaugeMax - kCriticalFrom));
}

bool AutoResolve(const Fighter& me, const Fighter& foe, uint32_t seed, int* rounds) {
    Battle b;
    b.Start(me, foe, seed);
    while (!b.over) {
        b.Strike(b.AutoGauge());
    }
    if (rounds != nullptr) {
        *rounds = b.round;
    }
    return b.won;
}

}  // namespace tama::battle

#include "rpg_engine.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace rpg {

namespace {

constexpr int kAttackAnimMs = 220;
constexpr int kHitFlashMs = 160;
constexpr int kBirdScareDist = 60;
constexpr int kSpawnX = 56;  // where the player arrives in a zone

const char* const kKatoTips[] = {
    "Kato: DASH while the red bar fills.",
    "Kato: grey + green gear? SALVAGE ALL.",
    "Kato: feed your pet well, luck follows.",
    "Kato: the Docks open at Lv 15.",
};

constexpr uint8_t Bit(Input in) { return static_cast<uint8_t>(1u << static_cast<int>(in)); }

}  // namespace

const char* ItemName(const Item& it, char* out, int size) {
    if (size <= 0) return out;
    const char* rar = it.rarity < kRarities ? kRarityNames[it.rarity] : "?";
    const char* base = "?";
    switch (static_cast<LootCat>(it.cat)) {
        case LootCat::kWeapon: base = it.kind < kWeaponKinds ? kWeaponNames[it.kind] : "?"; break;
        case LootCat::kCyberware: base = it.kind < kCyberKinds ? kCyberNames[it.kind] : "?"; break;
        case LootCat::kBlueprint: base = it.kind < kBlueprintKinds ? kBlueprintNames[it.kind] : "?"; break;
        case LootCat::kDataSnack: base = it.kind < kSnackKinds ? kSnackNames[it.kind] : "?"; break;
        default: break;
    }
    if (it.cat == static_cast<uint8_t>(LootCat::kDataSnack) || it.cat == static_cast<uint8_t>(LootCat::kBlueprint)) {
        snprintf(out, static_cast<size_t>(size), "%s", base);
    } else {
        snprintf(out, static_cast<size_t>(size), "%s %s +%d", rar, base, it.power);
    }
    return out;
}

Engine::Engine() {
    s_ = NewSave();
    memset(things_, 0, sizeof(things_));
    Load(s_);
}

void Engine::Load(const SaveData& s) {
    s_ = s;
    hp_ = s_.hp == 0 ? max_hp() : std::clamp<int>(s_.hp, 1, max_hp());
    rng_ ^= s_.kills * 2654435761u + s_.patrols + 1;
    EnterZone(static_cast<Zone>(s_.zone), false);
    save_wanted_ = false;
    ev_count_ = 0;
}

// ------------------------------------------------------------------ stats

int Engine::max_hp() const {
    const JobInfo& j = kJobTable[s_.job];
    int hp = 40 + 8 * s_.level + j.hp_bonus + static_cast<int>(std::min<uint32_t>(50, s_.athletics_xp / 100));
    if (s_.cyber != kEmpty) hp += 2 * s_.inv[s_.cyber].power;
    return hp;
}

int Engine::atk() const {
    int a = 6 + 2 * s_.level + kJobTable[s_.job].atk_bonus;
    if (s_.weapon != kEmpty) a += s_.inv[s_.weapon].power;
    return a;
}

int Engine::crit_pct() const {
    int c = kJobTable[s_.job].crit_pct;
    if (s_.cyber != kEmpty) c += s_.inv[s_.cyber].power / 4;
    if (care_buff_) c += kCareCritBonus;
    if (crit_buff_ms_ > 0) c += kSkillCritBuff;
    return std::min(c, 75);
}

int Engine::skill_cooldown_max(int i) const {
    return i >= 0 && i < 2 ? kJobTable[s_.job].skill[i].cooldown_ms : 1;
}

int Engine::foe_level() const {
    const ZoneInfo& z = kZoneTable[s_.zone];
    int lv = z.min_level + static_cast<int>(std::min<uint32_t>(s_.patrols % 8, 7)) +
             std::max(0, (s_.level - z.min_level) / 2);
    return std::clamp<int>(lv, z.min_level, z.max_level);
}

int Engine::telegraph_slot() const {
    for (int i = 0; i < kMaxThings; i++) {
        const Actor& a = things_[i];
        if (a.thing == Thing::kEnemy && a.state == static_cast<uint8_t>(FoeState::kTelegraph)) return i;
    }
    return -1;
}

// ------------------------------------------------------------------ zones

bool Engine::ZoneOpen(Zone zone) const {
    const int z = static_cast<int>(zone);
    if (z < 0 || z >= kZones) return false;
    const ZoneInfo& info = kZoneTable[z];
    if (s_.level < info.min_level) return false;
    return info.needs_boss < 0 || (s_.bosses & (1u << info.needs_boss)) != 0;
}

void Engine::LockReason(Zone zone, char* out, int size) const {
    const int z = static_cast<int>(zone);
    if (size <= 0) return;
    out[0] = 0;
    if (z < 0 || z >= kZones || ZoneOpen(zone)) return;
    const ZoneInfo& info = kZoneTable[z];
    if (info.needs_boss >= 0 && (s_.bosses & (1u << info.needs_boss)) == 0) {
        const int boss = kZoneTable[info.needs_boss].boss;
        snprintf(out, static_cast<size_t>(size), "Lv %d + beat %s", info.min_level,
                 boss >= 0 ? kFoeTable[boss].name : kZoneTable[info.needs_boss].name);
    } else {
        snprintf(out, static_cast<size_t>(size), "Lv %d", info.min_level);
    }
}

bool Engine::Travel(Zone zone) {
    if (!ZoneOpen(zone)) {
        char why[48];
        LockReason(zone, why, sizeof(why));
        Say("%s is locked: %s", kZoneTable[static_cast<int>(zone) % kZones].name, why);
        return false;
    }
    if (in_combat_) {
        Say("Can't ride the Metro mid-fight!");
        return false;
    }
    EnterZone(zone, true);
    save_wanted_ = true;  // zone transition
    return true;
}

void Engine::EnterZone(Zone zone, bool announce) {
    s_.zone = static_cast<uint8_t>(zone);
    memset(things_, 0, sizeof(things_));
    px_milli_ = kSpawnX * 1000;
    walk_target_ = kSpawnX;
    facing_left_ = false;
    pending_tap_ = -1;
    in_combat_ = false;
    turret_ms_ = 0;
    SpawnPatrol();
    if (announce) {
        Push(EventType::kZone, s_.zone);
        Say("Metro: %s", kZoneTable[s_.zone].name);
    }
}

int Engine::AddThing(Thing t, uint8_t sub, int x) {
    for (int i = 0; i < kMaxThings; i++) {
        if (things_[i].thing != Thing::kNone) continue;
        Actor& a = things_[i];
        memset(&a, 0, sizeof(a));
        a.thing = t;
        a.sub = sub;
        a.x = static_cast<int16_t>(x);
        if (t == Thing::kEnemy) {
            const FoeInfo& f = kFoeTable[sub];
            const int lv = foe_level();
            a.max_hp = static_cast<int16_t>(f.hp + f.hp * 18 * (lv - 1) / 100);
            a.hp = a.max_hp;
            a.atk = static_cast<int16_t>(f.atk + f.atk * 12 * (lv - 1) / 100);
            a.state = static_cast<uint8_t>(FoeState::kIdle);
            if (f.elite || kZoneTable[s_.zone].elites) a.flags |= kFlagElite;
            if (f.boss) a.flags |= kFlagBoss | kFlagElite;
        }
        return i;
    }
    return -1;
}

void Engine::SpawnPatrol() {
    const Zone z = static_cast<Zone>(s_.zone);
    const ZoneInfo& info = kZoneTable[s_.zone];
    if (z == Zone::kNeonAlley) {
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kSafeRoom), 40 + kSpawnX + 14);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kRamenStall), 200);
        AddThing(Thing::kBird, 0, 262);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kModDoc), 320);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kFixer), 430);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kMerchant), 540);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kCitizen), 630);
        AddThing(Thing::kBird, 1, 664);
        AddThing(Thing::kKiosk, 0, 730);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kGuard), 830);
        return;
    }
    AddThing(Thing::kKiosk, 0, 20 + kSpawnX + 30);
    if (z == Zone::kUndercitySewer) {
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kHazmat), 190);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kOldKato), 460);
    }
    // Foes along the lane, a node and a crate between them, the boss (if
    // any, until... no: every patrol) near the end, then the exit.
    const int len = info.length;
    const int xs[] = {300, 420, 620, 780, 960, 1090};
    int n = 0;
    for (int x : xs) {
        if (x > len - 260) break;
        Foe f = info.pool[(n + static_cast<int>(s_.patrols)) % 3];
        // An Overload Rogue mini-boss walks the 4th slot of Chrome Docks patrols.
        if (z == Zone::kChromeDocks && n == 3) f = Foe::kOverloadRogue;
        AddThing(Thing::kEnemy, static_cast<uint8_t>(f), x);
        n++;
    }
    AddThing(Thing::kNode, 0, 520);
    AddThing(Thing::kCrate, 0, 870);
    if (info.boss >= 0) AddThing(Thing::kEnemy, static_cast<uint8_t>(info.boss), len - 150);
    AddThing(Thing::kExit, 0, len - kLaneMargin - 6);
}

// ------------------------------------------------------------------ inputs

void Engine::Walk(int dir) {
    if (dir == 0) return;
    facing_left_ = dir < 0;
    pending_tap_ = -1;
    walk_target_ = std::clamp(player_x() + (dir < 0 ? -kStride : kStride), kLaneMargin, lane_length() - kLaneMargin);
}

void Engine::StopWalk() { walk_target_ = player_x(); }

void Engine::Press(Input input) { inputs_ |= Bit(input); }

void Engine::TapLane(int world_x) {
    int best = -1, best_d = 1 << 30;
    for (int i = 0; i < kMaxThings; i++) {
        const Actor& a = things_[i];
        if (a.thing == Thing::kNone || a.thing == Thing::kExit) continue;
        if (a.thing == Thing::kEnemy && a.state == static_cast<uint8_t>(FoeState::kDead)) continue;
        const int half = a.thing == Thing::kEnemy ? 16 * kFoeTable[a.sub].scale : 26;
        const int d = std::abs(a.x - world_x);
        if (d <= half && d < best_d) {
            best = i;
            best_d = d;
        }
    }
    if (best < 0) {
        // Empty street: walk toward the tap.
        const int dir = world_x < player_x() ? -1 : 1;
        facing_left_ = dir < 0;
        pending_tap_ = -1;
        walk_target_ = std::clamp(world_x, kLaneMargin, lane_length() - kLaneMargin);
        return;
    }
    const Actor& a = things_[best];
    const int d = std::abs(a.x - player_x());
    if (a.thing == Thing::kEnemy) {
        if (d <= kMeleeGap + 12) {
            facing_left_ = a.x < player_x();
            Press(Input::kAttack);
        } else {
            facing_left_ = a.x < player_x();
            walk_target_ = std::clamp(a.x + (a.x < player_x() ? kMeleeGap : -kMeleeGap), kLaneMargin,
                                      lane_length() - kLaneMargin);
            pending_tap_ = -1;
        }
        return;
    }
    if (d <= kReach) {
        Interact(best);
        return;
    }
    facing_left_ = a.x < player_x();
    walk_target_ = std::clamp(a.x + (a.x < player_x() ? kReach - 8 : -(kReach - 8)), kLaneMargin,
                              lane_length() - kLaneMargin);
    pending_tap_ = best;
}

// ------------------------------------------------------------------ sim

void Engine::Update(uint32_t ms) {
    acc_ms_ += static_cast<int>(std::min<uint32_t>(ms, 250));  // a stall never fast-forwards a fight
    while (acc_ms_ >= kStepMs) {
        acc_ms_ -= kStepMs;
        Step();
    }
}

void Engine::Step() {
    auto dec = [](int& v) { v = std::max(0, v - kStepMs); };
    dec(attack_cd_);
    dec(attack_anim_);
    dec(dash_ms_);
    dec(dash_cd_);
    dec(skill_cd_[0]);
    dec(skill_cd_[1]);
    dec(crit_buff_ms_);
    const uint8_t in = inputs_;
    inputs_ = 0;
    if (in & Bit(Input::kDash)) Dash();
    if (in & Bit(Input::kSkill1)) UseSkill(0);
    if (in & Bit(Input::kSkill2)) UseSkill(1);
    if ((in & Bit(Input::kAttack)) && attack_cd_ == 0) {
        attack_cd_ = kAttackCooldownMs;
        auto_ms_ = 0;
        Attack(100, 1, false, 0, 0, 0);
    }
    StepPlayer();
    StepFoes();
    if (turret_ms_ > 0) {
        turret_ms_ = std::max(0, turret_ms_ - kStepMs);
        turret_acc_ += kStepMs;
        if (turret_acc_ >= 1000) {
            turret_acc_ -= 1000;
            const int t = NearestFoe(kAggro / 2);
            if (t >= 0) DamageFoe(t, std::max(1, atk() * kJobTable[s_.job].skill[0].dot_pct / 100), false,
                                  EventType::kHit);
        }
    }
    if (defeated_) {
        // Knocked out: back to Neon Alley, healed, nothing lost.
        defeated_ = false;
        s_.defeats++;
        hp_ = max_hp();
        EnterZone(Zone::kNeonAlley, false);
        Push(EventType::kDefeat);
        Say("Knocked out! Patched up in Neon Alley. Nothing lost.");
        save_wanted_ = true;
        return;
    }
    // Encounter bookkeeping: an encounter ends when nothing hostile is near.
    const bool engaged = NearestFoe(kAggro) >= 0;
    if (in_combat_ && !engaged) {
        in_combat_ = false;
        save_wanted_ = true;  // encounter end
    } else if (engaged) {
        in_combat_ = true;
    }
}

bool Engine::FoeBlocks(int dir, int* stop_x) const {
    const int px = player_x();
    int best = -1;
    for (int i = 0; i < kMaxThings; i++) {
        const Actor& a = things_[i];
        if (a.thing != Thing::kEnemy || a.state == static_cast<uint8_t>(FoeState::kDead)) continue;
        const int d = (a.x - px) * dir;
        if (d >= 0 && d <= kAggro && (best < 0 || d < (things_[best].x - px) * dir)) best = i;
    }
    if (best < 0) return false;
    *stop_x = things_[best].x - dir * kMeleeGap;
    return true;
}

void Engine::StepPlayer() {
    int px = player_x();
    if (walk_target_ != px) {
        const int dir = walk_target_ > px ? 1 : -1;
        facing_left_ = dir < 0;
        int target = walk_target_;
        int stop = 0;
        if (FoeBlocks(dir, &stop)) {
            target = dir > 0 ? std::min(target, stop) : std::max(target, stop);
            if ((target - px) * dir <= 0) {
                walk_target_ = px;  // blocked: fight first
                target = px;
            }
        }
        if (target != px) {
            px_milli_ += dir * kWalkPxPerS * kStepMs;
            const int nx = player_x();
            if ((nx - target) * dir >= 0) {
                px_milli_ = target * 1000;
                if (target != walk_target_) walk_target_ = target;
            }
        }
        px = player_x();
        if (px == walk_target_ && pending_tap_ >= 0) {
            const int slot = pending_tap_;
            pending_tap_ = -1;
            if (std::abs(things_[slot].x - px) <= kReach) Interact(slot);
        }
    }
    // Birds flutter off; the exit starts a new patrol.
    for (int i = 0; i < kMaxThings; i++) {
        Actor& a = things_[i];
        if (a.thing == Thing::kBird) {
            if (!(a.flags & kFlagFled) && std::abs(a.x - px) < kBirdScareDist) a.flags |= kFlagFled;
            if (a.flags & kFlagFled) a.timer = static_cast<int16_t>(std::min(30000, a.timer + kStepMs));
        } else if (a.thing == Thing::kExit && px >= a.x - 4 && !in_combat_) {
            s_.patrols++;
            Say("%s patrol %u clear! New patrol.", kZoneTable[s_.zone].name, static_cast<unsigned>(s_.patrols));
            EnterZone(static_cast<Zone>(s_.zone), false);
            save_wanted_ = true;
            return;
        }
    }
    // Auto-attack the enemy in reach.
    const int t = NearestFoe(kMeleeGap + 12);
    if (t >= 0) {
        facing_left_ = things_[t].x < px;
        auto_ms_ += kStepMs;
        if (auto_ms_ >= kAutoAttackMs && attack_cd_ == 0) {
            auto_ms_ = 0;
            attack_cd_ = kAttackCooldownMs;
            Attack(100, 1, false, 0, 0, 0);
        }
    } else {
        auto_ms_ = 0;
    }
}

void Engine::StepFoes() {
    const int px = player_x();
    for (int i = 0; i < kMaxThings; i++) {
        Actor& a = things_[i];
        if (a.thing != Thing::kEnemy) continue;
        a.hit_ms = static_cast<int16_t>(std::max(0, a.hit_ms - kStepMs));
        FoeState st = static_cast<FoeState>(a.state);
        if (st == FoeState::kDead) {
            a.timer = static_cast<int16_t>(a.timer - kStepMs);
            if (a.timer <= 0) a.thing = Thing::kNone;  // slot free
            continue;
        }
        if (a.dot_ms > 0) {
            a.dot_ms = static_cast<int16_t>(std::max(0, a.dot_ms - kStepMs));
            a.dot_acc = static_cast<int16_t>(a.dot_acc + kStepMs);
            if (a.dot_acc >= 1000) {
                a.dot_acc = 0;
                DamageFoe(i, std::max<int>(1, a.dot_dmg), false, EventType::kHit);
                if (a.state == static_cast<uint8_t>(FoeState::kDead)) continue;
            }
        }
        if (a.stun_ms > 0) {
            a.stun_ms = static_cast<int16_t>(std::max(0, a.stun_ms - kStepMs));
            continue;  // frozen (a stun also cancelled any telegraph)
        }
        const FoeInfo& f = kFoeTable[a.sub];
        const int d = a.x - px;
        const int dist = std::abs(d);
        switch (st) {
            case FoeState::kIdle:
                if (dist <= kAggro) a.state = static_cast<uint8_t>(FoeState::kMarch);
                break;
            case FoeState::kMarch:
                if (dist > kMeleeGap) {
                    // Integer px per step with a carry in `timer` (ms * speed).
                    a.timer = static_cast<int16_t>(a.timer + f.speed * kStepMs / 10);
                    const int move = a.timer / 100;
                    a.timer = static_cast<int16_t>(a.timer - move * 100);
                    const int step = std::min(move, dist - kMeleeGap);
                    a.x = static_cast<int16_t>(a.x + (d > 0 ? -step : step));
                } else {
                    a.state = static_cast<uint8_t>(FoeState::kReady);
                    a.timer = static_cast<int16_t>(f.ready_ms / 2);  // first strike comes a little sooner
                }
                break;
            case FoeState::kReady:
                if (dist > kMeleeGap + 16) {
                    a.state = static_cast<uint8_t>(FoeState::kMarch);
                    a.timer = 0;
                    break;
                }
                a.timer = static_cast<int16_t>(a.timer - kStepMs);
                if (a.timer <= 0) {
                    a.state = static_cast<uint8_t>(FoeState::kTelegraph);
                    a.timer = kTelegraphMs;
                    Push(EventType::kTelegraph, 0, i);
                }
                break;
            case FoeState::kTelegraph:
                a.timer = static_cast<int16_t>(a.timer - kStepMs);
                if (a.timer <= 0 && !defeated_) {
                    if (dash_ms_ > 0) {
                        Push(EventType::kDodge, 0, i);
                    } else if (dist <= kMeleeGap + 24) {
                        HurtPlayer(a.atk);
                    }
                    a.state = static_cast<uint8_t>(FoeState::kRecover);
                    a.timer = kRecoverMs;
                }
                break;
            case FoeState::kRecover:
                a.timer = static_cast<int16_t>(a.timer - kStepMs);
                if (a.timer <= 0) {
                    a.state = static_cast<uint8_t>(FoeState::kReady);
                    a.timer = static_cast<int16_t>(f.ready_ms);
                }
                break;
            case FoeState::kDead:
                break;
        }
    }
}

int Engine::NearestFoe(int max_dist) const {
    const int px = player_x();
    int best = -1, best_d = max_dist + 1;
    for (int i = 0; i < kMaxThings; i++) {
        const Actor& a = things_[i];
        if (a.thing != Thing::kEnemy || a.state == static_cast<uint8_t>(FoeState::kDead) ||
            a.state == static_cast<uint8_t>(FoeState::kIdle)) {
            continue;
        }
        const int d = std::abs(a.x - px);
        if (d < best_d) {
            best = i;
            best_d = d;
        }
    }
    return best;
}

void Engine::Attack(int mult_pct, int hits, bool aoe, int stun_ms, int dot_pct, int dot_ms) {
    attack_anim_ = kAttackAnimMs;
    const int reach = aoe ? kMeleeGap + 60 : kMeleeGap + 12;
    for (int h = 0; h < std::max(1, hits); h++) {
        for (int i = 0; i < kMaxThings; i++) {
            Actor& a = things_[i];
            if (a.thing != Thing::kEnemy || a.state == static_cast<uint8_t>(FoeState::kDead) ||
                std::abs(a.x - player_x()) > reach) {
                continue;
            }
            if (!aoe && i != NearestFoe(reach)) continue;
            if (mult_pct > 0) {
                int dmg = atk() * mult_pct / 100;
                dmg = std::max(1, dmg * RandRange(90, 110) / 100);
                const bool crit = RandRange(0, 99) < crit_pct();
                if (crit) dmg *= 2;
                DamageFoe(i, dmg, crit, crit ? EventType::kCrit : EventType::kHit);
            }
            if (a.state == static_cast<uint8_t>(FoeState::kDead)) continue;
            if (stun_ms > 0) {
                a.stun_ms = static_cast<int16_t>(stun_ms);
                if (a.state == static_cast<uint8_t>(FoeState::kTelegraph)) {
                    a.state = static_cast<uint8_t>(FoeState::kRecover);  // interrupted
                    a.timer = kRecoverMs;
                }
            }
            if (dot_pct > 0 && dot_ms > 0) {
                a.dot_ms = static_cast<int16_t>(dot_ms);
                a.dot_dmg = static_cast<int16_t>(std::max(1, atk() * dot_pct / 100));
                a.dot_acc = 0;
            }
        }
    }
}

void Engine::UseSkill(int i) {
    if (skill_cd_[i] > 0) return;
    const Skill& sk = kJobTable[s_.job].skill[i];
    const bool turret = s_.job == static_cast<uint8_t>(Job::kTechie) && i == 0;
    const bool needs_target = !turret && (sk.mult_pct > 0 || sk.stun_ms > 0 || sk.dot_pct > 0);
    if (needs_target && NearestFoe(sk.aoe ? kMeleeGap + 60 : kMeleeGap + 12) < 0) {
        Say("%s: no target in reach", sk.name);
        return;
    }
    skill_cd_[i] = sk.cooldown_ms;
    Push(EventType::kSkill, i + 1);
    if (sk.crit_buff_ms > 0) crit_buff_ms_ = sk.crit_buff_ms;
    if (sk.heal_pct > 0) {
        const int before = hp_;
        hp_ = std::min(max_hp(), hp_ + max_hp() * sk.heal_pct / 100);
        Push(EventType::kHeal, hp_ - before);
    }
    if (turret) {
        turret_ms_ = sk.dot_ms;  // the turret fires on its own
        turret_acc_ = 0;
        Say("%s deployed!", sk.name);
        return;
    }
    if (sk.mult_pct > 0 || sk.stun_ms > 0 || sk.dot_pct > 0) {
        Attack(sk.mult_pct, sk.hits, sk.aoe, sk.stun_ms, sk.dot_pct, sk.dot_ms);
    }
}

void Engine::Dash() {
    if (dash_cd_ > 0) return;
    dash_cd_ = kDashCooldownMs;
    dash_ms_ = kDashIframeMs;
    // Counter: an engaged enemy mid-telegraph is dodged and punished.
    const int px = player_x();
    for (int i = 0; i < kMaxThings; i++) {
        Actor& a = things_[i];
        if (a.thing != Thing::kEnemy || a.state != static_cast<uint8_t>(FoeState::kTelegraph) ||
            std::abs(a.x - px) > kMeleeGap + 24) {
            continue;
        }
        facing_left_ = a.x < px;
        a.state = static_cast<uint8_t>(FoeState::kRecover);
        a.timer = kRecoverMs;
        a.stun_ms = 600;
        const int dmg = std::max(1, atk() * kCounterPct / 100);
        attack_anim_ = kAttackAnimMs;
        DamageFoe(i, dmg, true, EventType::kCounter);
        return;  // one counter per dash
    }
}

void Engine::DamageFoe(int slot, int dmg, bool crit, EventType type) {
    Actor& a = things_[slot];
    (void)crit;
    a.hp = static_cast<int16_t>(std::max(0, a.hp - dmg));
    a.hit_ms = kHitFlashMs;
    Push(type, dmg, slot);
    if (a.hp == 0) KillFoe(slot);
}

void Engine::KillFoe(int slot) {
    Actor& a = things_[slot];
    const FoeInfo& f = kFoeTable[a.sub];
    a.state = static_cast<uint8_t>(FoeState::kDead);
    a.timer = kDeathMs;
    a.stun_ms = 0;
    a.dot_ms = 0;
    s_.kills++;
    const bool elite = (a.flags & kFlagElite) != 0;
    if (elite) s_.elite_kills++;
    const int lv = foe_level();
    int exp = f.exp + f.exp * (lv - 1) / 4;
    if (care_buff_) exp += exp * kCareExpBonusPct / 100;
    Push(EventType::kKill, exp, slot);
    pending_coins_ += f.coins + lv / 3;
    const int got = RollLoot(elite, (a.flags & kFlagBoss) != 0);
    if (a.flags & kFlagBoss) {
        const bool first = (s_.bosses & (1u << s_.zone)) == 0;
        s_.bosses |= static_cast<uint8_t>(1u << s_.zone);
        Push(EventType::kBoss, s_.zone);
        Say(first ? "%s down! The Metro opens new lines." : "%s down again!", f.name);
        save_wanted_ = true;
    } else if (got == -2) {
        Say("%s down. +%d EXP", f.name, exp);
    }
    GainExp(exp);
    CheckUnlocks();
}

void Engine::HurtPlayer(int dmg) {
    hp_ = std::max(0, hp_ - dmg);
    Push(EventType::kHurt, dmg);
    if (hp_ == 0) defeated_ = true;  // handled at the end of the step (the lane is rebuilt)
}

void Engine::GainExp(int exp) {
    s_.exp += static_cast<uint32_t>(std::max(0, exp));
    while (s_.level < kMaxLevel && s_.exp >= ExpToNext(s_.level)) {
        s_.exp -= ExpToNext(s_.level);
        s_.level++;
        hp_ = max_hp();
        Push(EventType::kLevelUp, s_.level);
        Say("Level up! Lv %d", s_.level);
        save_wanted_ = true;
    }
    if (s_.level >= kMaxLevel) s_.exp = std::min<uint32_t>(s_.exp, ExpToNext(kMaxLevel) - 1);
}

void Engine::CheckUnlocks() {
    for (int z = 0; z < kZones; z++) {
        if ((s_.unlocked & (1u << z)) == 0 && ZoneOpen(static_cast<Zone>(z))) {
            s_.unlocked |= static_cast<uint8_t>(1u << z);
            Say("Metro: %s unlocked!", kZoneTable[z].name);
            save_wanted_ = true;
        }
    }
}

// ------------------------------------------------------------------ loot

Rarity Engine::RarityFromRoll(int roll, bool buffed) {
    const uint16_t* w = buffed ? kRarityWeightBuffed : kRarityWeight;
    roll = std::clamp(roll, 0, 9999);
    for (int r = 0; r < kRarities; r++) {
        if (roll < w[r]) return static_cast<Rarity>(r);
        roll -= w[r];
    }
    return Rarity::kRelic;
}

int Engine::RollLoot(bool elite, bool guaranteed) {
    bool relic = false;
    if (elite) {
        if (s_.pity + 1 >= kRelicPity) {
            relic = true;  // pity: the 50th elite kill without a Relic
        } else {
            s_.pity++;
        }
    }
    if (!relic && !elite && !guaranteed && RandRange(0, 99) >= kDropPctNormal) {
        return -2;
    }
    Rarity r = relic ? Rarity::kRelic : RarityFromRoll(RandRange(0, 9999), care_buff_);
    if (r == Rarity::kRelic && elite) {
        s_.pity = 0;
    }
    if (r == Rarity::kRelic) s_.relics++;
    // Category.
    int roll = RandRange(0, 99), cat = 0;
    for (; cat < kLootCats - 1; cat++) {
        if (roll < kLootCatWeight[cat]) break;
        roll -= kLootCatWeight[cat];
    }
    if (r == Rarity::kRelic && (cat == static_cast<int>(LootCat::kMaterial) || cat == static_cast<int>(LootCat::kDataSnack))) {
        cat = static_cast<int>(LootCat::kWeapon);  // a Relic is always gear
    }
    const int ri = static_cast<int>(r);
    if (cat == static_cast<int>(LootCat::kMaterial)) {
        const int n = kSalvageScrap[ri] + RandRange(0, 2);
        s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + n));
        Push(EventType::kLoot, -1, ri);
        Say("+%d scrap", n);
        return -1;
    }
    Item it;
    it.cat = static_cast<uint8_t>(cat);
    it.rarity = static_cast<uint8_t>(ri);
    switch (static_cast<LootCat>(cat)) {
        case LootCat::kWeapon: it.kind = static_cast<uint8_t>(RandRange(0, kWeaponKinds - 1)); break;
        case LootCat::kCyberware: it.kind = static_cast<uint8_t>(RandRange(0, kCyberKinds - 1)); break;
        case LootCat::kBlueprint: it.kind = static_cast<uint8_t>(RandRange(0, kBlueprintKinds - 1)); break;
        default: it.kind = static_cast<uint8_t>(RandRange(0, kSnackKinds - 1)); break;
    }
    it.power = static_cast<uint8_t>(kRarityPower[ri] + s_.zone + RandRange(0, 1));
    if (it.cat == static_cast<uint8_t>(LootCat::kBlueprint)) s_.blueprints++;
    const int slot = AddItem(it);
    char name[40];
    if (slot >= 0) {
        Push(EventType::kLoot, slot, ri);
        Say("Loot: %s", ItemName(it, name, sizeof(name)));
    } else {
        Push(EventType::kLoot, -1, ri);
        Say("Bag full: %s -> scrap", ItemName(it, name, sizeof(name)));
    }
    return slot;
}

int Engine::AddItem(const Item& item) {
    for (int i = 0; i < kInvSlots; i++) {
        if (s_.inv[i].cat == kEmpty) {
            s_.inv[i] = item;
            return i;
        }
    }
    s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + kSalvageScrap[item.rarity % kRarities]));
    return -1;
}

bool Engine::Equip(int slot) {
    if (slot < 0 || slot >= kInvSlots || s_.inv[slot].cat == kEmpty) return false;
    const Item& it = s_.inv[slot];
    char name[40];
    uint8_t* target = nullptr;
    if (it.cat == static_cast<uint8_t>(LootCat::kWeapon)) target = &s_.weapon;
    if (it.cat == static_cast<uint8_t>(LootCat::kCyberware)) target = &s_.cyber;
    if (target == nullptr) {
        if (it.cat == static_cast<uint8_t>(LootCat::kDataSnack)) return UseSnack(slot);
        Say("%s: a Safehouse plan (Phase 4B)", ItemName(it, name, sizeof(name)));
        return false;
    }
    if (*target == slot) {
        *target = kEmpty;
        Say("Unequipped %s", ItemName(it, name, sizeof(name)));
    } else {
        *target = static_cast<uint8_t>(slot);
        Say("Equipped %s", ItemName(it, name, sizeof(name)));
    }
    hp_ = std::min(hp_, max_hp());
    save_wanted_ = true;  // equip
    return true;
}

bool Engine::UseSnack(int slot) {
    if (slot < 0 || slot >= kInvSlots || s_.inv[slot].cat != static_cast<uint8_t>(LootCat::kDataSnack)) return false;
    char name[40];
    ItemName(s_.inv[slot], name, sizeof(name));
    s_.inv[slot].cat = kEmpty;
    s_.snacks_given++;
    pending_affection_ += kSnackAffection;
    Say("Gave Anya %s: +%d AFF", name, kSnackAffection);
    save_wanted_ = true;
    return true;
}

int Engine::SalvageAll() {
    int n = 0, scrap = 0, coins = 0;
    for (int i = 0; i < kInvSlots; i++) {
        Item& it = s_.inv[i];
        if (it.cat == kEmpty || it.rarity > static_cast<uint8_t>(Rarity::kMilSpec)) continue;
        if (it.cat != static_cast<uint8_t>(LootCat::kWeapon) && it.cat != static_cast<uint8_t>(LootCat::kCyberware)) {
            continue;  // Data-Snacks and blueprints are kept
        }
        if (s_.weapon == i || s_.cyber == i) continue;  // equipped gear stays
        scrap += kSalvageScrap[it.rarity];
        coins += kSalvageCoins[it.rarity];
        it.cat = kEmpty;
        n++;
    }
    if (n == 0) {
        Say("Nothing grey or green to salvage");
        return 0;
    }
    s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + scrap));
    pending_coins_ += coins;
    Say("Salvaged %d: +%d scrap +%d CR", n, scrap, coins);
    save_wanted_ = true;  // salvage
    return n;
}

bool Engine::SetJob(Job job) {
    const int j = static_cast<int>(job);
    if (j < 0 || j >= kJobs) return false;
    if (in_combat_) {
        Say("Finish the fight first");
        return false;
    }
    if (s_.job == j) return true;
    s_.job = static_cast<uint8_t>(j);
    skill_cd_[0] = skill_cd_[1] = 0;
    turret_ms_ = 0;
    hp_ = std::min(hp_, max_hp());
    Say("Job: %s (Tier %d)", kJobTable[j].tiers[0], 1);
    save_wanted_ = true;
    return true;
}

bool Engine::SellScrap() {
    if (s_.scrap < kScrapPerSale) {
        Say("Merchant: bring %d scrap (you have %d)", kScrapPerSale, s_.scrap);
        return false;
    }
    s_.scrap = static_cast<uint16_t>(s_.scrap - kScrapPerSale);
    pending_coins_ += kScrapSaleCoins;
    Say("Merchant: %d scrap -> +%d CR", kScrapPerSale, kScrapSaleCoins);
    save_wanted_ = true;
    return true;
}

// ------------------------------------------------------------------ world

void Engine::Interact(int slot) {
    Actor& a = things_[slot];
    facing_left_ = a.x < player_x();
    switch (a.thing) {
        case Thing::kKiosk:
            ui_request_ = UiRequest::kZone;
            Say("Metro Kiosk: pick a line");
            break;
        case Thing::kNode:
            if (a.state) {
                Say("Picked clean this patrol");
                break;
            }
            a.state = 1;
            {
                const int n = 1 + RandRange(0, 2) + s_.zone;
                s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + n));
                Say("Scavenged +%d scrap", n);
            }
            break;
        case Thing::kCrate:
            if (a.state) {
                Say("Empty crate");
                break;
            }
            a.state = 1;
            RollLoot(false, true);
            break;
        case Thing::kBird:
            a.flags |= kFlagFled;
            break;
        case Thing::kNpc:
            switch (static_cast<Npc>(a.sub)) {
                case Npc::kSafeRoom:
                    Say("Safehouse builder: Phase 4B. Decorate TAMA HOME > FURN.");
                    break;
                case Npc::kRamenStall: {
                    const int before = hp_;
                    hp_ = max_hp();
                    Push(EventType::kHeal, hp_ - before);
                    Say("Veggie ramen on the house! HP full.");
                    break;
                }
                case Npc::kModDoc: {
                    int best = -1;
                    for (int i = 0; i < kInvSlots; i++) {
                        if (s_.inv[i].cat == static_cast<uint8_t>(LootCat::kCyberware) &&
                            (best < 0 || s_.inv[i].power > s_.inv[best].power)) {
                            best = i;
                        }
                    }
                    if (best < 0) {
                        Say("Mod-Doc K: no cyberware in your bag.");
                    } else if (s_.cyber == best) {
                        Say("Mod-Doc K: your best mod is already in.");
                    } else {
                        Equip(best);
                    }
                    break;
                }
                case Npc::kFixer:
                    ui_request_ = UiRequest::kJob;
                    Say("Fixer Mama-V: pick your job, choom.");
                    break;
                case Npc::kMerchant:
                    SellScrap();
                    break;
                case Npc::kHazmat:
                    Say("Hazmat: mind the acid puddles.");
                    break;
                case Npc::kOldKato:
                    Say("%s", kKatoTips[kato_tip_++ % 4]);
                    break;
                case Npc::kCitizen:
                    Say("Citizen: the Metro is open late.");
                    break;
                case Npc::kGuard:
                    Say("Guard: Akiba Grid is east of the Metro.");
                    break;
                default:
                    break;
            }
            break;
        default:
            break;
    }
}

int Engine::FeedSteps(uint32_t daily_steps, int32_t day) {
    if (day != s_.steps_day) {
        s_.steps_day = day;
        s_.last_rpg_steps = 0;
    }
    if (daily_steps < s_.last_rpg_steps) {
        s_.last_rpg_steps = daily_steps;  // counter reset under us: pay nothing twice
        return 0;
    }
    const int xp = static_cast<int>(daily_steps / 100 - s_.last_rpg_steps / 100) * 10;
    s_.last_rpg_steps = daily_steps;
    if (xp > 0) {
        const int before = max_hp();
        s_.athletics_xp += static_cast<uint32_t>(xp);
        hp_ += max_hp() - before;
        save_wanted_ = true;  // at most once per 100 steps
    }
    return xp;
}

int Engine::TakePendingCoins() {
    const int c = pending_coins_;
    pending_coins_ = 0;
    return c;
}

int Engine::TakePendingAffection() {
    const int a = pending_affection_;
    pending_affection_ = 0;
    return a;
}

UiRequest Engine::TakeUiRequest() {
    const UiRequest r = ui_request_;
    ui_request_ = UiRequest::kNone;
    return r;
}

void Engine::Push(EventType type, int a, int b) {
    Event& e = events_[(ev_head_ + ev_count_) % 16];
    if (ev_count_ == 16) {
        ev_head_ = (ev_head_ + 1) % 16;  // oldest dropped
    } else {
        ev_count_++;
    }
    e.type = type;
    e.a = static_cast<int16_t>(a);
    e.b = static_cast<int16_t>(b);
}

bool Engine::TakeEvent(Event& out) {
    if (ev_count_ == 0) return false;
    out = events_[ev_head_];
    ev_head_ = (ev_head_ + 1) % 16;
    ev_count_--;
    return true;
}

void Engine::Say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg_, sizeof(msg_), fmt, ap);
    va_end(ap);
    msg_seq_++;
}

uint32_t Engine::Rand() {
    uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x;
    return x;
}

int Engine::RandRange(int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(Rand() % static_cast<uint32_t>(hi - lo + 1));
}

}  // namespace rpg

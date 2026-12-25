#include "rpg_engine.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "tama_data.h"
#include "tama_season.h"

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
    hp += kTierHp[tier()] + kAgeHp[static_cast<int>(age_stage())];
    if (s_.cyber != kEmpty) hp += 2 * s_.inv[s_.cyber].power;
    return hp;
}

int Engine::atk() const {
    int a = 6 + 2 * s_.level + kJobTable[s_.job].atk_bonus + kTierAtk[tier()] + prestige_atk() +
            kAgeAtk[static_cast<int>(age_stage())] + rest_atk();
    if (s_.weapon != kEmpty) a += s_.inv[s_.weapon].power;
    return a;
}

int Engine::crit_pct() const {
    int c = kJobTable[s_.job].crit_pct + kTierCrit[tier()] + kAgeCrit[static_cast<int>(age_stage())];
    if (s_.cyber != kEmpty) c += s_.inv[s_.cyber].power / 4;
    if (care_buff_) c += kCareCritBonus;
    if (crit_buff_ms_ > 0) c += kSkillCritBuff;
    return std::min(c, 75);
}

int Engine::skill_cooldown_max(int i) const {
    return i >= 0 && i < 2 ? SkillOf(i).cooldown_ms : 1;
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
            if (weather_ == Weather::kDataStorm) a.atk = static_cast<int16_t>(a.atk + a.atk * kStormFoeAtkPct / 100);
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
        // The three Safehouse FURN spots stand around the door (render-side, 42..272).
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kRamenStall), 340);
        AddThing(Thing::kBird, 0, 396);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kModDoc), 440);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kFixer), 510);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kMerchant), 590);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kCitizen), 660);
        AddThing(Thing::kBird, 1, 700);
        AddThing(Thing::kKiosk, 0, 770);
        AddThing(Thing::kNpc, static_cast<uint8_t>(Npc::kGuard), 850);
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
    if (len - 260 > 700) AddThing(Thing::kNode, kNodeHerb, 700);  // Bio-Botany planter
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
    if (weather_ == Weather::kDataStorm) {  // skills recharge 25 % faster
        skill_cd_[0] = std::max(0, skill_cd_[0] - kStepMs / 4);
        skill_cd_[1] = std::max(0, skill_cd_[1] - kStepMs / 4);
    }
    dec(crit_buff_ms_);
    dec(hurt_anim_);
    dec(rest_ms_);
    StepWorld();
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
            if (t >= 0) DamageFoe(t, std::max(1, atk() * SkillOf(0).dot_pct / 100), false, EventType::kHit);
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
            if (!(a.flags & kFlagFled) && a.sub != kBirdCourier && std::abs(a.x - px) < kBirdScareDist) a.flags |= kFlagFled;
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
                    a.timer = static_cast<int16_t>(a.timer + (weather_ == Weather::kAcidSmog ? f.speed * 3 / 4 : f.speed) *
                                                                 kStepMs / 10);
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
    const Skill sk = SkillOf(i);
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
    dash_cd_ = dash_cooldown_max();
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
    exp += exp * ExpBonusPct() / 100;
    Push(EventType::kKill, exp, slot);
    pending_coins_ += f.coins + lv / 3;
    if (a.flags & kFlagBounty) {
        pending_coins_ += kBountyCoins;
        Say("Bounty collected: %s +%d CR", f.name, kBountyCoins);
    }
    // Tech/Modding parts from machines.
    if (a.sub == static_cast<uint8_t>(Foe::kRogueDrone) || a.sub == static_cast<uint8_t>(Foe::kNetSpecter) ||
        a.sub == static_cast<uint8_t>(Foe::kDeadGridWarden)) {
        const int n = 1 + (life_level(LifeSkill::kTechModding) >= 10 ? 1 : 0);
        s_.chips = static_cast<uint16_t>(std::min(kMaxChips, s_.chips + n));
        AddLifeXp(LifeSkill::kTechModding, 3);
    }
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
    hurt_anim_ = 300;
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
    const int drop_pct = kDropPctNormal + (weather_ == Weather::kNeonRain ? kRainDropBonusPct : 0);
    if (!relic && !elite && !guaranteed && RandRange(0, 99) >= drop_pct) {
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
        Say("%s: build it in MENU > GEAR (CRAFT)", ItemName(it, name, sizeof(name)));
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
    Say("Job: %s (Tier %d)", job_title(), tier() + 1);
    save_wanted_ = true;
    return true;
}

bool Engine::SellScrap() {
    if (s_.scrap < kScrapPerSale) {
        Say("Merchant: bring %d scrap (you have %d)", kScrapPerSale, s_.scrap);
        return false;
    }
    s_.scrap = static_cast<uint16_t>(s_.scrap - kScrapPerSale);
    const int coins = active_event() == WorldEvent::kMerchantSale ? 2 * kScrapSaleCoins : kScrapSaleCoins;
    pending_coins_ += coins;
    Say("Merchant: %d scrap -> +%d CR%s", kScrapPerSale, coins, coins > kScrapSaleCoins ? " (sale!)" : "");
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
            if (a.sub == kNodeHerb) {
                const int n = 1 + RandRange(0, 1) + life_level(LifeSkill::kBioBotany) / 15;
                s_.herbs = static_cast<uint16_t>(std::min(kMaxHerbs, s_.herbs + n));
                AddLifeXp(LifeSkill::kBioBotany, 8);
                Say("Harvested +%d herbs (Bio-Botany Lv %d)", n, life_level(LifeSkill::kBioBotany));
            } else {
                const int n = 1 + RandRange(0, 2) + s_.zone + life_level(LifeSkill::kScavenging) / 10;
                s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + n));
                AddLifeXp(LifeSkill::kScavenging, 8);
                Say("Scavenged +%d scrap", n);
            }
            break;
        case Thing::kCrate:
            if (a.state) {
                Say("Empty crate");
                break;
            }
            a.state = 1;
            AddLifeXp(LifeSkill::kScavenging, 5);
            RollLoot(false, true);
            break;
        case Thing::kBird:
            if (a.sub == kBirdCourier && !(a.flags & kFlagFled)) {
                Item it{static_cast<uint8_t>(LootCat::kDataSnack), 0, static_cast<uint8_t>(RandRange(0, kSnackKinds - 1)), 1};
                char name[40];
                ItemName(it, name, sizeof(name));
                Say(AddItem(it) >= 0 ? "Courier bird: a %s for Anya!" : "Courier bird: bag full (%s -> scrap)", name);
                save_wanted_ = true;
            }
            a.flags |= kFlagFled;
            break;
        case Thing::kNpc:
            switch (static_cast<Npc>(a.sub)) {
                case Npc::kSafeRoom:
                    ui_request_ = UiRequest::kHome;
                    Say("Safehouse: place FURN, rest, cook.");
                    break;
                case Npc::kRamenStall: {
                    const int before = hp_;
                    hp_ = max_hp();
                    Push(EventType::kHeal, hp_ - before);
                    ui_request_ = UiRequest::kSkill;
                    Say("Veggie ramen on the house! HP full. Cook here?");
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
                    Say(CanPromote() ? "Fixer Mama-V: you're ready to rank up, choom!" : "Fixer Mama-V: pick your job, choom.");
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
    if (s_.chest_day != day) {  // a new day: today's chests are all closed again
        s_.chest_day = day;
        s_.chest_bits = 0;
    }
    if (daily_steps < s_.last_rpg_steps) {
        s_.last_rpg_steps = daily_steps;  // counter reset under us: pay nothing twice
        if (day == 0) s_.chest_bits = 0;  // no clock: the pedometer's own reset opens a new chest day
        return 0;
    }
    const int xp = static_cast<int>(daily_steps / 100 - s_.last_rpg_steps / 100) * 10;
    s_.last_rpg_steps = daily_steps;
    if (xp > 0) {
        const int before = max_hp();
        s_.athletics_xp += static_cast<uint32_t>(xp);
        // The training slot learns alongside (+5 XP per 100 steps).
        AddLifeXp(train_slot(), xp / 10 * kTrainXpPer100Steps);
        hp_ += max_hp() - before;
        save_wanted_ = true;  // at most once per 100 steps
    }
    return xp;
}

// ================================================================== Phase 4B

// ------------------------------------------------------------------ jobs

int Engine::tier_of(Job j) const {
    const int i = static_cast<int>(j);
    return i >= 0 && i < kJobs && s_.job_tier[i] > 0 ? s_.job_tier[i] - 1 : 0;
}

bool Engine::CanPromote(char* why, int size) const {
    auto say = [&](const char* text) {
        if (why != nullptr && size > 0) snprintf(why, static_cast<size_t>(size), "%s", text);
    };
    const int next = tier() + 1;
    if (next >= kTiers || !kTierActive[next]) {
        say("top tier");
        return false;
    }
    if (s_.level < kTierLevel[next]) {
        if (why != nullptr && size > 0) snprintf(why, static_cast<size_t>(size), "Lv %d", kTierLevel[next]);
        return false;
    }
    if (in_combat_) {
        say("finish the fight");
        return false;
    }
    say("");
    return true;
}

bool Engine::Promote() {
    char why[24];
    if (!CanPromote(why, sizeof(why))) {
        Say("Promotion needs %s", why);
        return false;
    }
    s_.job_tier[s_.job]++;
    hp_ = max_hp();  // level, gear and the bag are untouched
    skill_cd_[0] = skill_cd_[1] = 0;
    Push(EventType::kPromote, tier());
    Say("Promoted: %s (Tier %d)!", job_title(), tier() + 1);
    save_wanted_ = true;  // job advance
    return true;
}

Skill Engine::SkillOf(int i) const {
    Skill sk = kJobTable[s_.job].skill[i & 1];
    const int t = tier();
    sk.mult_pct = static_cast<uint16_t>(sk.mult_pct * kTierSkillMultPct[t] / 100);
    sk.cooldown_ms = static_cast<uint16_t>(sk.cooldown_ms * kTierSkillCdPct[t] / 100);
    sk.heal_pct = static_cast<uint8_t>(std::min(90, sk.heal_pct * kTierSkillMultPct[t] / 100));
    sk.dot_pct = static_cast<uint8_t>(std::min(250, sk.dot_pct * kTierSkillMultPct[t] / 100));
    sk.stun_ms = static_cast<uint16_t>(sk.stun_ms * kTierSkillMultPct[t] / 100);
    return sk;
}

void Engine::SkillName(int i, char* out, int size) const {
    if (size <= 0) return;
    snprintf(out, static_cast<size_t>(size), "%s%s", kJobTable[s_.job].skill[i & 1].name, kTierSkillSuffix[tier()]);
}

// ------------------------------------------------------------------ life skills

uint32_t Engine::life_xp(LifeSkill k) const {
    const int i = static_cast<int>(k);
    if (i <= 0) return s_.athletics_xp;
    return i < kLifeSkills ? s_.life_xp[i - 1] : 0;
}

void Engine::AddLifeXp(LifeSkill k, int xp) {
    const int i = static_cast<int>(k);
    if (xp <= 0 || i <= 0 || i >= kLifeSkills) return;
    xp += xp * kAgeLifeXpPct[static_cast<int>(age_stage())] / 100;
    const int before = LifeLevel(s_.life_xp[i - 1]);
    s_.life_xp[i - 1] = std::min<uint32_t>(s_.life_xp[i - 1] + static_cast<uint32_t>(xp), LifeXpFor(kLifeMaxLevel));
    if (LifeLevel(s_.life_xp[i - 1]) > before) Say("%s Lv %d!", kLifeSkillNames[i], LifeLevel(s_.life_xp[i - 1]));
}

bool Engine::SetTrainSlot(LifeSkill k) {
    const int i = static_cast<int>(k);
    if (i <= 0 || i >= kLifeSkills) return false;
    if (s_.train_slot != i) {
        s_.train_slot = static_cast<uint8_t>(i);
        save_wanted_ = true;
    }
    Say("Steps now train %s", kLifeSkillNames[i]);
    return true;
}

int Engine::dash_cooldown_max() const {
    const int lv = LifeLevel(s_.athletics_xp);
    return kDashCooldownMs - std::min(kDashTrimMaxMs, kDashTrimPerLevelMs * (lv - 1));
}

bool Engine::CanCook(int recipe, char* why, int size) const {
    auto say = [&](const char* fmt, int v) {
        if (why != nullptr && size > 0) snprintf(why, static_cast<size_t>(size), fmt, v);
    };
    if (recipe < 0 || recipe >= kRecipes) return false;
    const Recipe& r = kRecipeTable[recipe];
    if (zone() != Zone::kNeonAlley) {
        say("cook in Neon Alley%.0d", 0);
        return false;
    }
    if (in_combat_) {
        say("finish the fight%.0d", 0);
        return false;
    }
    if (life_level(LifeSkill::kCooking) < r.min_level) {
        say("Cooking Lv %d", r.min_level);
        return false;
    }
    if (s_.herbs < r.herbs) {
        say("%d herbs", r.herbs);
        return false;
    }
    if (s_.scrap < r.scrap) {
        say("%d scrap", r.scrap);
        return false;
    }
    say("%.0d", 0);
    return true;
}

bool Engine::Cook(int recipe) {
    char why[32];
    if (!CanCook(recipe, why, sizeof(why))) {
        Say("Can't cook yet: %s", recipe >= 0 && recipe < kRecipes ? why : "?");
        return false;
    }
    if (food_count_ >= static_cast<int>(sizeof(food_) / sizeof(food_[0]))) {
        Say("The pet's fridge is full: wait a moment");
        return false;
    }
    const Recipe& r = kRecipeTable[recipe];
    s_.herbs = static_cast<uint16_t>(s_.herbs - r.herbs);
    s_.scrap = static_cast<uint16_t>(s_.scrap - r.scrap);
    food_[food_count_++] = FoodGift{r.snack, r.id};
    AddLifeXp(LifeSkill::kCooking, r.xp);
    Say("Cooked %s -> TAMA FEED", r.snack ? tama::SnackInfo(r.id).name : tama::MealInfo(r.id).name);
    save_wanted_ = true;  // cook
    return true;
}

bool Engine::TakeFoodGift(FoodGift& out) {
    if (food_count_ == 0) return false;
    out = food_[0];
    for (int i = 1; i < food_count_; i++) food_[i - 1] = food_[i];
    food_count_--;
    return true;
}

int Engine::CraftCost(int slot, bool* uses_chips) const {
    if (uses_chips != nullptr) *uses_chips = false;
    if (slot < 0 || slot >= kInvSlots || s_.inv[slot].cat == kEmpty) return -1;
    const Item& it = s_.inv[slot];
    const int cap = kRarityPower[it.rarity % kRarities] + 10;
    switch (static_cast<LootCat>(it.cat)) {
        case LootCat::kWeapon:
            if (it.power >= cap) return -1;
            return std::max(2, 6 + it.power - life_level(LifeSkill::kCrafting) / 10);
        case LootCat::kCyberware:
            if (it.power >= cap) return -1;
            if (uses_chips != nullptr) *uses_chips = true;
            return std::max(1, 2 + it.power / 4 - life_level(LifeSkill::kTechModding) / 15);
        case LootCat::kBlueprint: {
            const int piece = kBlueprintFurn[it.kind % kBlueprintKinds];
            if (s_.plans & (1u << piece)) return -1;
            return 12;
        }
        default:
            return -1;
    }
}

bool Engine::Craft(int slot) {
    bool chips = false;
    const int cost = CraftCost(slot, &chips);
    if (cost < 0) {
        Say(slot >= 0 && slot < kInvSlots && s_.inv[slot].cat == static_cast<uint8_t>(LootCat::kBlueprint)
                ? "Already built: place it in the Safehouse"
                : "Nothing to craft there");
        return false;
    }
    if (in_combat_) {
        Say("Finish the fight first");
        return false;
    }
    if ((chips ? s_.chips : s_.scrap) < cost) {
        Say("Needs %d %s (have %d)", cost, chips ? "chips" : "scrap", chips ? s_.chips : s_.scrap);
        return false;
    }
    Item& it = s_.inv[slot];
    char name[40];
    if (chips) {
        s_.chips = static_cast<uint16_t>(s_.chips - cost);
    } else {
        s_.scrap = static_cast<uint16_t>(s_.scrap - cost);
    }
    if (it.cat == static_cast<uint8_t>(LootCat::kBlueprint)) {
        const int piece = kBlueprintFurn[it.kind % kBlueprintKinds];
        s_.plans = static_cast<uint16_t>(s_.plans | (1u << piece));
        it.cat = kEmpty;
        AddLifeXp(LifeSkill::kCrafting, 20);
        Say("Built %s for the Safehouse", tama::FurnName(piece));
    } else {
        it.power++;
        AddLifeXp(chips ? LifeSkill::kTechModding : LifeSkill::kCrafting, 12);
        Say("Upgraded %s", ItemName(it, name, sizeof(name)));
        hp_ = std::min(hp_, max_hp());
    }
    save_wanted_ = true;  // craft
    return true;
}

// ------------------------------------------------------------------ clock

void Engine::SetClock(int32_t date, int minute, uint32_t epoch) {
    date_ = date;
    weather_ = WeatherAt(date, minute);
    clock_synced_ = epoch >= kMinValidEpoch;
    if (clock_synced_) AgeTo(epoch);
}

void Engine::AgeTo(uint32_t epoch) {
    if (s_.age_epoch == 0 || epoch < s_.age_epoch) {
        s_.age_epoch = epoch;  // first valid clock, or the clock went back: start from here
        return;
    }
    const AgeStage before = age_stage();
    const uint32_t gap = std::min(epoch - s_.age_epoch, kAgeCatchUpMaxS);  // bounded catch-up
    s_.age_s += gap;
    s_.age_epoch = epoch;
    if (age_stage() != before) {
        hp_ = std::min(max_hp(), hp_ + kAgeHp[static_cast<int>(age_stage())]);
        Say("Age: %s", kAgeNames[static_cast<int>(age_stage())]);
        save_wanted_ = true;
    }
}

int Engine::ExpBonusPct() const {
    int pct = 0;
    if (care_buff_) pct += kCareExpBonusPct;
    if (weather_ == Weather::kAcidSmog) pct += kSmogExpPct;
    if (active_event() == WorldEvent::kFestival) pct += kFestivalExpPct;
    return pct;
}

// ------------------------------------------------------------------ events

int Engine::SpawnAhead(Thing t, uint8_t sub) {
    const int dir = facing_left_ ? -1 : 1;
    int x = std::clamp(player_x() + dir * 150, kLaneMargin + 40, lane_length() - kLaneMargin - 40);
    if (std::abs(x - player_x()) < 80) x = std::clamp(player_x() - dir * 150, kLaneMargin + 40, lane_length() - kLaneMargin - 40);
    return AddThing(t, sub, x);
}

void Engine::StartEvent(WorldEvent ev) {
    event_ = ev;
    event_ms_ = 0;
    switch (ev) {
        case WorldEvent::kMerchantSale:
            event_ms_ = kEventLastMs;
            Say("Roving Merchant: double CR for scrap, 60 s!");
            break;
        case WorldEvent::kSupplyDrop:
            if (SpawnAhead(Thing::kCrate, 0) < 0) return;
            Say("Supply drop nearby!");
            break;
        case WorldEvent::kCourier:
            if (SpawnAhead(Thing::kBird, kBirdCourier) < 0) return;
            Say("A courier bird lands: tap it!");
            break;
        case WorldEvent::kBounty: {
            const int slot = SpawnAhead(Thing::kEnemy, static_cast<uint8_t>(Foe::kOverloadRogue));
            if (slot < 0) return;
            things_[slot].flags |= kFlagBounty | kFlagElite;
            Say("Bounty posted: Overload Rogue (+%d CR)", kBountyCoins);
            break;
        }
        case WorldEvent::kFestival:
            event_ms_ = kEventLastMs;
            festival_day_ = date_;
            Say("%s crossover: +%d%% EXP, 60 s!", tama::season::FestivalName(tama::season::FestivalOn(date_)),
                kFestivalExpPct);
            break;
        default:
            return;
    }
    Push(EventType::kWorld, static_cast<int>(ev));
}

void Engine::ForceEvent(WorldEvent ev) { StartEvent(ev); }

void Engine::StepWorld() {
    if (event_ms_ > 0) event_ms_ = std::max(0, event_ms_ - kStepMs);
    if (in_combat_) return;  // never interrupts a fight; the countdown waits too
    event_cd_ -= kStepMs;
    if (event_cd_ > 0) return;
    event_cd_ = kEventEveryMs + RandRange(0, kEventJitterMs);
    const bool hub = zone() == Zone::kNeonAlley;
    const bool festival = tama::season::FestivalOn(date_) != tama::season::Festival::kNone && festival_day_ != date_;
    WorldEvent ev;
    if (festival) {
        ev = WorldEvent::kFestival;
    } else {
        const int roll = RandRange(0, 99);
        ev = roll < 30 ? WorldEvent::kMerchantSale : roll < 55 ? WorldEvent::kSupplyDrop
                                                   : roll < 80 ? WorldEvent::kCourier : WorldEvent::kBounty;
        if (ev == WorldEvent::kBounty && hub) ev = WorldEvent::kCourier;  // no fights in the hub
    }
    StartEvent(ev);
}

// ------------------------------------------------------------------ chests

uint8_t Engine::chests_ready() const {
    uint8_t bits = 0;
    for (int i = 0; i < kChests; i++)
        if (s_.last_rpg_steps >= kChestSteps[i] && !(s_.chest_bits & (1u << i))) bits |= static_cast<uint8_t>(1u << i);
    return bits;
}

int Engine::chests_ready_count() const {
    int n = 0;
    for (uint8_t b = chests_ready(); b; b &= static_cast<uint8_t>(b - 1)) n++;
    return n;
}

int Engine::ClaimChests() {
    const uint8_t ready = chests_ready();
    if (ready == 0) {
        Say("No chest yet: 1k / 3k / 5k steps today");
        return 0;
    }
    int n = 0;
    for (int i = 0; i < kChests; i++) {
        if (!(ready & (1u << i))) continue;
        s_.chest_bits |= static_cast<uint8_t>(1u << i);
        n++;
        if (s_.chests_total < 255) s_.chests_total++;
        if (i == 0) {  // 1k: materials + XP
            s_.scrap = static_cast<uint16_t>(std::min(kMaxScrap, s_.scrap + 8));
            s_.herbs = static_cast<uint16_t>(std::min(kMaxHerbs, s_.herbs + 3));
            s_.chips = static_cast<uint16_t>(std::min(kMaxChips, s_.chips + 1));
            GainExp(40 + 4 * s_.level);
            continue;
        }
        // 3k: Mil-Spec or better; 5k: Prototype or better (+ Relic odds, a plan chance).
        const int floor = i == 1 ? 1 : 2;
        int r = std::max(floor, static_cast<int>(RarityFromRoll(RandRange(0, 9999), care_buff_)));
        if (i == 2 && RandRange(0, 99) < (care_buff_ ? 8 : 5)) r = static_cast<int>(Rarity::kRelic);
        Item it;
        it.cat = static_cast<uint8_t>(RandRange(0, 1) ? LootCat::kWeapon : LootCat::kCyberware);
        it.rarity = static_cast<uint8_t>(r);
        it.kind = static_cast<uint8_t>(RandRange(0, (it.cat == 0 ? kWeaponKinds : kCyberKinds) - 1));
        it.power = static_cast<uint8_t>(kRarityPower[r] + s_.zone + 1);
        if (r == static_cast<int>(Rarity::kRelic)) s_.relics++;
        AddItem(it);
        if (i == 1 && RandRange(0, 99) < 30) {
            AddItem(Item{static_cast<uint8_t>(LootCat::kDataSnack), 0, static_cast<uint8_t>(RandRange(0, kSnackKinds - 1)), 1});
        }
        if (i == 2 && RandRange(0, 99) < 25) {
            AddItem(Item{static_cast<uint8_t>(LootCat::kBlueprint), 1, static_cast<uint8_t>(RandRange(0, kBlueprintKinds - 1)), 1});
            s_.blueprints++;
        }
    }
    Push(EventType::kChest, n);
    Say("Opened %d step chest%s!", n, n == 1 ? "" : "s");
    save_wanted_ = true;  // chest claim
    return n;
}

// ------------------------------------------------------------------ safehouse

bool Engine::PlaceSafehouse(int spot, int piece) {
    if (spot < 0 || spot >= kSafeSpots) return false;
    if (piece != kNoPiece) {
        if (piece < 0 || piece >= tama::kFurniture || !(furniture_available() & (1u << piece))) {
            Say("Own it in TAMA HOME or build its plan first");
            return false;
        }
        for (int i = 0; i < kSafeSpots; i++)
            if (i != spot && s_.safehouse[i] == piece) s_.safehouse[i] = kNoPiece;  // a piece moves, never doubles
    }
    s_.safehouse[spot] = static_cast<int8_t>(piece);
    Say(piece == kNoPiece ? "%s spot cleared" : "%s: %s", kSafeSpotNames[spot], piece == kNoPiece ? "" : tama::FurnName(piece));
    save_wanted_ = true;  // Safehouse placement
    return true;
}

int Engine::NextSafehousePiece(int spot) const {
    if (spot < 0 || spot >= kSafeSpots) return kNoPiece;
    const uint16_t avail = furniture_available();
    int p = s_.safehouse[spot];
    for (int n = 0; n <= tama::kFurniture; n++) {
        p = p + 1 >= tama::kFurniture ? kNoPiece : p + 1;
        if (p == kNoPiece) return kNoPiece;
        if (avail & (1u << p)) return p;
    }
    return kNoPiece;
}

int Engine::safehouse_pieces() const {
    int n = 0;
    const uint16_t avail = furniture_available();
    for (int8_t p : s_.safehouse)
        if (p != kNoPiece && (avail & (1u << p))) n++;
    return n;
}

int Engine::rest_atk() const { return rest_ms_ > 0 ? kRestAtkPerPiece * safehouse_pieces() + 1 : 0; }

bool Engine::Rest() {
    if (zone() != Zone::kNeonAlley || in_combat_) {
        Say("Rest at the Safehouse in Neon Alley");
        return false;
    }
    rest_ms_ = kRestBuffMs;
    const int before = hp_;
    hp_ = max_hp();
    Push(EventType::kHeal, hp_ - before);
    Say("Rested: HP full, +%d ATK for 3 min", rest_atk());
    save_wanted_ = true;  // rest
    return true;
}

uint32_t Engine::safehouse_accent() const {
    static constexpr int kOrder[kSafeSpots] = {1, 0, 2};  // the back piece sets the theme
    const uint16_t avail = furniture_available();
    for (int spot : kOrder) {
        const int p = s_.safehouse[spot];
        if (p != kNoPiece && (avail & (1u << p))) return tama::kFurnTable[p].color;
    }
    return 0;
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

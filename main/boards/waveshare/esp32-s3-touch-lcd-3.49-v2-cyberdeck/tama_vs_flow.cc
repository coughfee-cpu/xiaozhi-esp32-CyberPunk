#include "tama_vs_flow.h"

#include <algorithm>

namespace tama::vs {

// ---------------------------------------------------------------- meter

void Meter::Reset() {
    value = 1;
    dir = 1;
    elapsed_ms = 0;
    locked = false;
    timed_out = false;
}

bool Meter::Step(int dt_ms) {
    if (locked) {
        return false;
    }
    elapsed_ms += std::max(0, dt_ms);
    if (elapsed_ms >= kMeterTimeoutMs) {
        // Never wait for a tap forever: a low / mid shot (SINGLE).
        value = kTimeoutMeter;
        locked = true;
        timed_out = true;
        return true;
    }
    // One sweep step per 40 ms tick, scaled for other tick lengths.
    const int steps = std::max(1, (dt_ms + 20) / 40);
    for (int i = 0; i < steps; i++) {
        value += dir * kMeterSpeed;
        if (value >= battle::kMeterMax) {
            value = battle::kMeterMax;
            dir = -1;
        } else if (value <= 1) {
            value = 1;
            dir = 1;
        }
    }
    return false;
}

int Meter::Tap() {
    locked = true;
    return value;
}

// ---------------------------------------------------------------- shot plan

namespace {

void Add(RoundPlan& p, Actor from, Actor to, const battle::Volley& v) {
    if (v.shots == 0 || p.count >= kMaxVolleys) {
        return;
    }
    PlayVolley& o = p.v[p.count++];
    o.from = from;
    o.to = to;
    o.zone = v.zone;
    o.shots = v.shots;
    o.hits = v.hits;
    o.damage = v.hits > 0 ? static_cast<uint8_t>(battle::HitDamage(v.zone)) : 0;
    o.crit = v.zone == battle::Zone::kCritical;
}

}  // namespace

RoundPlan PlanRound(const battle::Exchange& ex) {
    RoundPlan p;
    battle::Volley mine;
    mine.zone = ex.zone;
    mine.shots = ex.my_shots;
    mine.hits = ex.my_hits;
    mine.damage = ex.my_damage;
    Add(p, kPet, kFoe1, mine);
    battle::Volley theirs;
    theirs.zone = ex.foe_zone;
    theirs.shots = ex.foe_shots;
    theirs.hits = ex.foe_hits;
    theirs.damage = ex.foe_damage;
    Add(p, kFoe1, kPet, theirs);
    return p;
}

RoundPlan PlanTag(const battle::TagExchange& ex) {
    RoundPlan p;
    Add(p, kPet, kFoe1, ex.pet);
    Add(p, kAlly, kFoe2, ex.ally);
    Add(p, kFoe1, kPet, ex.foe1);
    Add(p, kFoe2, kAlly, ex.foe2);
    return p;
}

RoundPlan PlanTrain(battle::Zone zone) {
    RoundPlan p;
    PlayVolley& o = p.v[p.count++];
    o.from = kPet;
    o.to = kFoe1;
    o.zone = zone;
    o.shots = 1;
    o.hits = zone != battle::Zone::kSingle ? 1 : 0;
    o.damage = o.hits;
    o.crit = zone == battle::Zone::kCritical;
    return p;
}

int VolleyTicks(const PlayVolley& v, int shot_ticks, int impact_ticks) {
    const int shots = std::max<int>(1, v.shots);
    return shot_ticks + (shots - 1) * kStaggerTicks + impact_ticks;
}

// ---------------------------------------------------------------- run flow

void Flow::Begin(Mode m, bool is_tag, bool prompt_first) {
    mode = m;
    tag = is_tag;
    train_round = 0;
    won = next_ready = banner = false;
    volley_ready = false;
    phase_ms = 0;
    if (prompt_first) {
        phase = Phase::kPrompt;
        return;
    }
    Fight(is_tag);
}

void Flow::Fight(bool is_tag) {
    tag = is_tag;
    won = next_ready = banner = false;
    volley_ready = false;
    phase_ms = 0;
    meter_index = 0;
    meters[0] = meters[1] = battle::kNeutralMeter;
    meter.Reset();
    // TRAIN has no foe to slide in: straight to the meter.
    phase = mode == Mode::kTrain ? Phase::kMeter : Phase::kIntro;
}

namespace {

void LockCurrent(Flow& f) {
    f.meters[f.meter_index] = f.meter.value;
    f.meter.locked = true;
    if (f.tag && f.meter_index == 0) {
        f.meter_index = 1;  // meter 2: the CPU ally's shot
        f.meter.Reset();
    } else {
        f.volley_ready = true;
    }
}

}  // namespace

bool Flow::Tap() {
    switch (phase) {
        case Phase::kMeter:
            if (!volley_ready && !meter.locked) {
                meter.Tap();
                LockCurrent(*this);
            }
            return true;
        case Phase::kResult:
            if (phase_ms > 300) {
                phase_ms = kResultMs;  // skip: the next Update moves on
            }
            return true;
        case Phase::kBanner:
            if (phase_ms > 300) {
                phase_ms = kBannerMs;
            }
            return true;
        case Phase::kIntro:
        case Phase::kPlayback:
            return true;  // swallowed: nothing to lock yet
        default:
            return false;  // idle / prompt: the page decides
    }
}

void Flow::TakeVolley() {
    volley_ready = false;
    phase = Phase::kPlayback;
    phase_ms = 0;
}

void Flow::RoundPlayed(bool over) {
    if (mode == Mode::kTrain) {
        over = ++train_round >= kTrainRounds;
    }
    phase_ms = 0;
    if (over) {
        phase = Phase::kResult;  // the page records the battle and calls EndBattle
        return;
    }
    phase = Phase::kMeter;
    meter_index = 0;
    meter.Reset();
}

void Flow::EndBattle(bool did_win, bool next, bool show_banner) {
    won = did_win;
    next_ready = next;
    banner = show_banner;
}

bool Flow::Update(int dt_ms) {
    phase_ms += std::max(0, dt_ms);
    switch (phase) {
        case Phase::kIntro:
            if (phase_ms >= kIntroMs) {
                phase = Phase::kMeter;
                phase_ms = 0;
                meter_index = 0;
                meter.Reset();
                return true;
            }
            return false;
        case Phase::kMeter:
            if (!volley_ready && meter.Step(dt_ms)) {
                LockCurrent(*this);  // timed out: kTimeoutMeter
                return true;
            }
            return false;
        case Phase::kResult:
            if (phase_ms >= kResultMs) {
                phase_ms = 0;
                if (banner) {
                    phase = Phase::kBanner;
                } else if (next_ready) {
                    phase = Phase::kPrompt;
                } else {
                    Stop();
                }
                return true;
            }
            return false;
        case Phase::kBanner:
            if (phase_ms >= kBannerMs) {
                Stop();
                return true;
            }
            return false;
        default:
            return false;  // prompt waits for FIGHT / EXIT; playback is page-timed
    }
}

void Flow::Stop() {
    mode = Mode::kNone;
    phase = Phase::kIdle;
    phase_ms = 0;
    volley_ready = false;
    tag = false;
}

// ---------------------------------------------------------------- menus

const char* EntryName(Entry e) {
    switch (e) {
        case Entry::kTrain: return "TRAIN";
        case Entry::kSpar: return "SPAR";
        case Entry::kAdventure: return "ADVENTURE";
        case Entry::kColosseum: return "COLOSSEUM";
    }
    return "?";
}

const char* GateMessage(Entry e, Stage stage, uint8_t hunger, bool sick, uint8_t dp) {
    if (!AtLeast(stage, Stage::kBaby2)) {
        switch (e) {
            case Entry::kTrain: return "TRAIN unlocks at Stage II (Baby II)";
            case Entry::kSpar: return "SPAR unlocks at Stage II (Baby II)";
            case Entry::kAdventure: return "ADVENTURE unlocks at Stage II (Baby II)";
            case Entry::kColosseum: return "COLOSSEUM unlocks at Stage II (Baby II)";
        }
    }
    if (e != Entry::kTrain && hunger == 0) {
        return "Too hungry to battle: feed it first";
    }
    if (sick) {
        return "Injured: DEEP CLEAN on WC first";
    }
    if (e != Entry::kTrain && dp == 0) {
        return "No DP left: let it rest (sleep) or give a snack";
    }
    return nullptr;
}

AreaBadge AreaBadgeOf(uint8_t cleared_bits, int area) {
    if (area < 1 || area > kAreas) {
        return AreaBadge::kLocked;
    }
    if ((cleared_bits >> (area - 1)) & 1u) {
        return AreaBadge::kCleared;
    }
    return AreaUnlocked(cleared_bits, area) ? AreaBadge::kOpen : AreaBadge::kLocked;
}

const char* AreaBadgeName(AreaBadge b) {
    switch (b) {
        case AreaBadge::kLocked: return "LOCK";
        case AreaBadge::kOpen: return "OPEN";
        case AreaBadge::kCleared: return "CLEAR";
    }
    return "?";
}

}  // namespace tama::vs

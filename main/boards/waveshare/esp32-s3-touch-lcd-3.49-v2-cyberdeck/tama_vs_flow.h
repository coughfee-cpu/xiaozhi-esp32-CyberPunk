#ifndef CYBERDECK_TAMA_VS_FLOW_H
#define CYBERDECK_TAMA_VS_FLOW_H

// VS screen flow for the [ TAMA ] page (PR #36): the tap-to-lock shot meter,
// the per-round shot plan the renderer plays back, the run state machine
// (TRAIN / SPAR / ADVENTURE / COLOSSEUM, 1v1 and 2v2) and the eligibility
// messages. Pure C++ (no ESP-IDF / LVGL), host-tested by
// scripts/tests/test_cyberdeck_tama.py. The page owns one Flow and steps it
// from its LVGL timer: nothing here blocks or waits for input.

#include <cstdint>

#include "tama_battle.h"
#include "tama_data.h"
#include "tama_tables.h"

namespace tama::vs {

// ---------------------------------------------------------------- meter

constexpr int kMeterSpeed = 3;          // meter points per 40 ms tick (75 / s)
constexpr int kMeterTimeoutMs = 4000;   // no tap by then: the meter locks itself
constexpr int kTimeoutMeter = 40;       // ...at this low / mid value (SINGLE)

// The sweeping 1..100 shot meter. Step() moves it; Tap() or the timeout locks it.
struct Meter {
    int value = 1;
    int dir = 1;
    int elapsed_ms = 0;
    bool locked = false;
    bool timed_out = false;

    void Reset();
    // Advance by `dt_ms`. Returns true when this step locked it by timeout.
    bool Step(int dt_ms);
    // Lock at the current value (no-op once locked). Returns the meter.
    int Tap();
    int left_ms() const { return elapsed_ms >= kMeterTimeoutMs ? 0 : kMeterTimeoutMs - elapsed_ms; }
};

// Gauge geometry (PR #39). The page draws the three bands pixel by pixel from
// ZoneAtPx(), so each band is exactly the meters of its outcome:
//   SINGLE 1-49 (1 shot), DOUBLE 50-84 (2 staggered shots), CRITICAL 85-100
//   (1 big flickering 4 HP shot, the only best attack).
// MarkerPx() is the centre of a meter's cell, so the marker always sits in
// the band of the outcome it locks: ZoneAtPx(MarkerPx(m, w), w) == ShotOf(m)
// for every meter and any width >= kMeterMax (host-tested).
inline int ClampMeter(int meter) {
    return meter < 1 ? 1 : meter > battle::kMeterMax ? battle::kMeterMax : meter;
}
inline int MarkerPx(int meter, int w) { return ((2 * (ClampMeter(meter) - 1) + 1) * w) / (2 * battle::kMeterMax); }
inline battle::Zone ZoneAtPx(int px, int w) { return battle::ShotOf(px * battle::kMeterMax / w + 1); }
inline int FirstMeterOf(battle::Zone z) {
    return z == battle::Zone::kCritical ? battle::kCriticalFromMeter
           : z == battle::Zone::kDouble ? battle::kDoubleFromMeter
                                        : 1;
}
// First pixel of a band (the divider is drawn there).
inline int ZoneStartPx(battle::Zone z, int w) {
    return ((FirstMeterOf(z) - 1) * w + battle::kMeterMax - 1) / battle::kMeterMax;
}

// ---------------------------------------------------------------- shot plan

// Actors on the battle screen.
enum Actor : uint8_t { kPet = 0, kAlly = 1, kFoe1 = 2, kFoe2 = 3 };

// One volley as the renderer plays it: SINGLE = 1 projectile, DOUBLE = 2
// staggered projectiles (kStaggerTicks apart), CRITICAL = 1 big flickering one.
// One hit roll per volley (PR #41): hits is 0 or shots, and a landed volley
// takes `damage` HP (1 / 2 / 4) at its first projectile's impact.
struct PlayVolley {
    uint8_t from = kPet, to = kFoe1;
    battle::Zone zone = battle::Zone::kSingle;
    uint8_t shots = 0, hits = 0;  // shot i lands when i < hits (0 or shots)
    uint8_t damage = 0;           // HP the volley takes when it lands (0 on a miss)
    bool crit = false;            // flicker (CRITICAL)
};

// Projectile art (PR #52): a DOUBLE's 2nd shot (k == 1) uses the species
// folder's optional shot2.bin (B); every other shot, and a missing B, use A.
constexpr bool UsesShotB(const PlayVolley& v, int k, bool have_b) {
    return have_b && k == 1 && v.zone == battle::Zone::kDouble;
}

// Which TamaCache sprite slot holds an attacker's shots (PR #60): the pet 0,
// foe 1 1 (frame sets + shots), the 2v2 ally 2 and foe 2 3 (shots only).
constexpr int ShotSlotOf(int from) {
    return from == kPet ? 0 : from == kFoe1 ? 1 : from == kAlly ? 2 : 3;
}

constexpr int kMaxVolleys = 4;
constexpr int kStaggerTicks = 5;  // DOUBLE: the second shot leaves this much later

struct RoundPlan {
    PlayVolley v[kMaxVolleys];
    int count = 0;
};

// 1v1: the pet's volley, then the foe's (only volleys that were fired).
RoundPlan PlanRound(const battle::Exchange& ex);
// 2v2: pet -> foe 1, ally -> foe 2, foe 1 -> pet, foe 2 -> ally.
RoundPlan PlanTag(const battle::TagExchange& ex);
// TRAIN: one shot at the dummy; it lands on DOUBLE / CRITICAL.
RoundPlan PlanTrain(battle::Zone zone);
// Ticks a volley takes on screen with `shot_ticks` flight + `impact_ticks`.
int VolleyTicks(const PlayVolley& v, int shot_ticks, int impact_ticks);

// ---------------------------------------------------------------- run flow

enum class Mode : uint8_t { kNone, kTrain, kSpar, kWild, kAdventure, kCup };
enum class Phase : uint8_t {
    kIdle,      // no VS screen
    kPrompt,    // between waves / rounds: tap FIGHT or EXIT (never times out)
    kIntro,     // foes slide in
    kMeter,     // the meter sweeps (meter 1, then meter 2 in a tag cup)
    kPlayback,  // the round's volleys play
    kResult,    // the battle's win / lose pose
    kBanner,    // area cleared / cup trophy
};

constexpr int kIntroMs = 800;
constexpr int kResultMs = 1800;
constexpr int kBannerMs = 3200;
constexpr int kTrainRounds = 3;

// The page's state machine. Calls are cheap and never block; Update() drives
// every timed transition from the page timer.
struct Flow {
    Mode mode = Mode::kNone;
    Phase phase = Phase::kIdle;
    bool tag = false;      // 2v2: two meters per round
    int meter_index = 0;   // 0: meter 1 (the pet), 1: meter 2 (the ally)
    int meters[2] = {battle::kNeutralMeter, battle::kNeutralMeter};
    Meter meter;
    int phase_ms = 0;
    bool volley_ready = false;  // both meters locked: the page resolves a round
    int train_round = 0;
    // Set by EndBattle for the result phase.
    bool won = false;
    bool next_ready = false;  // the run goes on (another wave / round)
    bool banner = false;      // area clear / trophy after the result

    // A new VS screen. `prompt_first`: wait for a FIGHT tap (adventure / cup
    // between waves); otherwise the intro plays and the meter starts.
    void Begin(Mode m, bool is_tag, bool prompt_first);
    // FIGHT on the prompt (or a habitat tap there): the next battle starts.
    void Fight(bool is_tag);
    // A tap on the habitat: locks the live meter (meter 1 -> meter 2 in a tag
    // round), skips the result / banner. Returns true when it consumed it.
    bool Tap();
    // The page took the locked meters and resolved the round (volley_ready).
    void TakeVolley();
    // The round's volleys finished playing. `over`: the battle ended.
    void RoundPlayed(bool over);
    // The battle was recorded: `won`, whether the run continues to another
    // battle (`next`), and whether a banner follows (area / cup cleared).
    void EndBattle(bool did_win, bool next, bool show_banner);
    // Timed transitions. Returns true when the phase changed.
    bool Update(int dt_ms);
    void Stop();
    bool active() const { return phase != Phase::kIdle; }
    bool fighting() const { return phase == Phase::kIntro || phase == Phase::kMeter || phase == Phase::kPlayback; }
};

// ------------------------------------------------- encounter beat (PR #40)
// The classic v-pet flow: the angry pose plays once, during the intro, when
// an opponent is first met, then the fighters idle (attack on a shot, hurt on
// a hit). The beat never replays for the same opponent: not on the shot
// meter, not on FIGHT / EXIT prompts, not on later rounds.
//   key: one value per opponent of one run (EncounterKey); a fresh SPAR /
//   wild fight / new run bumps `run`, a resumed run (CONTINUE) keeps it.
inline uint32_t EncounterKey(uint32_t run, Mode m, int step, int foe) {
    return run * 2654435761u ^ (static_cast<uint32_t>(m) << 24) ^ (static_cast<uint32_t>(step & 0xFF) << 16) ^
           static_cast<uint32_t>(foe & 0xFFFF);
}
struct EncounterBeat {
    bool met = false;  // `key` holds the last opponent met
    uint32_t key = 0;
    bool live = false;
    // A fight's intro starts against opponent `k`. True when the beat plays
    // (a new opponent); false for one already met.
    bool Meet(uint32_t k) {
        if (met && k == key) {
            live = false;
            return false;
        }
        met = true;
        key = k;
        live = true;
        return true;
    }
    // Every page tick: the beat ends with the intro.
    void Update(Phase p) {
        if (p != Phase::kIntro) live = false;
    }
    bool showing(Phase p) const { return live && p == Phase::kIntro; }
};

// ---------------------------------------------------------------- menus

enum class Entry : uint8_t { kTrain, kSpar, kAdventure, kColosseum };
const char* EntryName(Entry e);

// Why a VS entry can't start now (nullptr: it can). Order: stage (Egg and
// Stage I: "unlocks at Stage II"), hunger, injury, DP. TRAIN only checks the
// stage and the injury (it costs no DP).
const char* GateMessage(Entry e, Stage stage, uint8_t hunger, bool sick, uint8_t dp);

enum class AreaBadge : uint8_t { kLocked, kOpen, kCleared };
AreaBadge AreaBadgeOf(uint8_t cleared_bits, int area);
const char* AreaBadgeName(AreaBadge b);  // "LOCK" / "OPEN" / "CLEAR"

}  // namespace tama::vs

#endif  // CYBERDECK_TAMA_VS_FLOW_H

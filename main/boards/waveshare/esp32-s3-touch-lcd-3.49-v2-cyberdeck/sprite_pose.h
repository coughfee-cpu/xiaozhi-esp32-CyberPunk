#ifndef CYBERDECK_SPRITE_POSE_H
#define CYBERDECK_SPRITE_POSE_H

#include <cstdint>

// Which SD pose frame the habitat draws for the pet (PR #37). Pure, host-tested.
// Frame numbers match TamaCache::SpriteFrame (static_assert'ed there) and the
// file names of /sdcard/tama_sprites/<species>/<pose>.bin.
namespace tama::pose {

enum Frame : uint8_t {
    kIdle0 = 0, kIdle1, kEat0, kEat1, kSleep0, kSleep1, kRefuse, kHappy, kAngry,
    kHurt0, kHurt1, kAttack, kSad, kCutin, kSick0, kSick1, kAngry0, kAngry1, kFrames
};
constexpr uint32_t Bit(int frame) { return 1u << frame; }

struct Pick {
    int frame;      // SD frame to draw, or -1: the species has no SD frames (built-in art)
    bool distress;  // sick, drawn from a healthy frame: tint + wobble on top of the skull
};

// `have`: bit per SD frame present for the pet's species (0: none loaded).
// `want`: the pose the habitat asks for; `phase` 0 / 1 alternates the pair.
// Healthy: want, else its idle frame, else idle_0, else built-in.
// Angry (PR #39 chain; since PR #40 only the one-time encounter beat):
// angry.bin, else angry_0 / angry_1
// (alternating, one alone stays), else the SD idle frame, else the SD attack
// frame, else built-in.
// Sick or injured (PR #37 order):
//   1. hurt_0 / hurt_1 (the battle hit frames), alternating; one alone stays
//   2. sick_0 / sick_1 (optional), alternating the same way
//   3. the SD idle frame with the distress cue (tint + wobble)
//   4. -1: built-in art, only when the species has no SD frames at all
// The skull icon is drawn on top in every case.
inline int PickPair(uint32_t have, int f0, int f1, int phase) {
    const int first = phase ? f1 : f0, other = phase ? f0 : f1;
    if (have & Bit(first)) return first;
    if (have & Bit(other)) return other;
    return -1;
}

inline Pick PickPetPose(uint32_t have, int want, int phase, bool sick) {
    const int idle = phase ? kIdle1 : kIdle0;
    if (sick) {
        if (int f = PickPair(have, kHurt0, kHurt1, phase); f >= 0) return {f, false};
        if (int f = PickPair(have, kSick0, kSick1, phase); f >= 0) return {f, false};
        if (have & Bit(idle)) return {idle, true};
        if (have & Bit(kIdle0)) return {kIdle0, true};
        return {-1, false};
    }
    if (want == kAngry) {
        if (have & Bit(kAngry)) return {kAngry, false};
        if (int f = PickPair(have, kAngry0, kAngry1, phase); f >= 0) return {f, false};
        if (have & Bit(idle)) return {idle, false};
        if (have & Bit(kIdle0)) return {kIdle0, false};
        if (have & Bit(kAttack)) return {kAttack, false};
        return {-1, false};
    }
    if (want >= 0 && want < kFrames && (have & Bit(want))) return {want, false};
    if (have & Bit(idle)) return {idle, false};
    if (have & Bit(kIdle0)) return {kIdle0, false};
    return {-1, false};
}

// The pose a battle actor asks for (PR #40, the classic v-pet flow; PR #39
// held angry for the whole standoff). In order:
//   `hit`        it was just hit: hurt_0 / hurt_1
//   `attacking`  its own volley is in the air (each shot of a DOUBLE, the
//                CRITICAL burst): the attack frame
//   `banner` / `result`  the battle is decided: happy for the winning side,
//                hurt for the defeated one (`won_side`)
//   `encounter`  the one-time beat when this opponent is first met
//                (vs::EncounterBeat, the intro only): angry
//   otherwise    idle_0 / idle_1 (`anim`): the shot meter, standby, prompts,
//                the other side's volley
// A sick pet still gets its hurt / sick frames (PickPetPose).
inline int BattleWant(bool hit, bool attacking, bool result, bool banner, bool won_side, bool encounter, int anim) {
    if (hit) return anim ? kHurt1 : kHurt0;
    if (attacking) return kAttack;
    if (banner || result) return won_side ? kHappy : (anim ? kHurt1 : kHurt0);
    if (encounter) return kAngry;
    return anim ? kIdle1 : kIdle0;
}

}  // namespace tama::pose

#endif  // CYBERDECK_SPRITE_POSE_H

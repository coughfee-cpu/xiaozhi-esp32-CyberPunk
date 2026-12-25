#ifndef CYBERDECK_TAMA_ANIM_H
#define CYBERDECK_TAMA_ANIM_H

#include <cstdint>

// Habitat body language (PR #38). Pure (no LVGL / ESP-IDF), host-tested,
// stepped from the TAMA page timer with the elapsed milliseconds: nothing here
// waits or blocks, and neither animation changes game state.
namespace tama::anim {

// Refuse: a left-right head shake. kSegments facing segments of kSegmentMs
// (8 x 200 ms = 1.6 s = 4 flips), starting with the opposite side and ending
// on the original facing, then idle.
class RefuseShake {
public:
    static constexpr int kSegments = 8;
    static constexpr int kSegmentMs = 200;
    static constexpr int kTotalMs = kSegments * kSegmentMs;

    void Start(bool face_left) {
        orig_left_ = face_left;
        elapsed_ = 0;
        active_ = true;
    }
    void Cancel() { active_ = false; }
    // Advances by `dt_ms`; returns true while still shaking.
    bool Update(int dt_ms) {
        if (!active_) return false;
        elapsed_ += dt_ms > 0 ? dt_ms : 0;
        if (elapsed_ >= kTotalMs) active_ = false;
        return active_;
    }
    bool active() const { return active_; }
    int segment() const { return active_ ? elapsed_ / kSegmentMs : kSegments; }
    // Even segments face away, odd ones back; idle = the original facing.
    bool face_left() const { return active_ && (segment() % 2 == 0) ? !orig_left_ : orig_left_; }

private:
    bool active_ = false;
    bool orig_left_ = false;
    int elapsed_ = 0;
};

// Edge patrol: arriving at a habitat wall while idle and healthy, the pet
// stops, faces the wall, plays its attack pose twice, then roams back inward.
// Purely cosmetic: no projectile, flash, sound or counter. Once per arrival:
// it re-arms only after the pet has walked kRearmPx back inside.
class EdgePatrol {
public:
    enum class Phase : uint8_t { kArmed, kTurn, kAttack1, kGap, kAttack2, kDone, kDisarmed };
    static constexpr int kTurnMs = 250;
    static constexpr int kAttackMs = 375;
    static constexpr int kGapMs = 250;
    static constexpr int kRearmPx = 24;
    static constexpr int kLungePx = 4;  // toward the wall, inside the 6 px roam margin

    // `min_x` / `max_x`: the pet's roam limits (left edge of its 64 px box).
    EdgePatrol(int min_x = 0, int max_x = 0) : min_x_(min_x), max_x_(max_x) {}
    void SetBounds(int min_x, int max_x) {
        min_x_ = min_x;
        max_x_ = max_x;
    }

    // One page tick: `x` the pet's position, `at_rest` it has stopped walking,
    // `eligible` awake + healthy + not eating / flushing / refusing / in a
    // fight. Returns true on the tick the sequence finishes (the page then
    // sends the pet back inward).
    bool Update(int x, bool at_rest, bool eligible, int dt_ms) {
        if (phase_ == Phase::kDisarmed || phase_ == Phase::kDone) {
            phase_ = Inside(x) ? Phase::kArmed : Phase::kDisarmed;
        }
        if (phase_ == Phase::kArmed) {
            if (eligible && at_rest && AtWall(x)) {
                wall_left_ = x <= min_x_;
                phase_ = Phase::kTurn;
                elapsed_ = 0;
                attacks_ = 0;
            }
            return false;
        }
        if (!eligible) {  // sick / asleep / a fight / eating...: stop, no re-trigger here
            phase_ = Phase::kDisarmed;
            return false;
        }
        elapsed_ += dt_ms > 0 ? dt_ms : 0;
        const int limit = phase_ == Phase::kTurn ? kTurnMs : phase_ == Phase::kGap ? kGapMs : kAttackMs;
        if (elapsed_ < limit) return false;
        elapsed_ -= limit;
        switch (phase_) {
            case Phase::kTurn: phase_ = Phase::kAttack1; break;
            case Phase::kAttack1: attacks_++; phase_ = Phase::kGap; break;
            case Phase::kGap: phase_ = Phase::kAttack2; break;
            case Phase::kAttack2:
                attacks_++;
                phase_ = Phase::kDone;
                return true;
            default: break;
        }
        return false;
    }
    void Cancel() {
        if (running()) phase_ = Phase::kDisarmed;
    }

    Phase phase() const { return phase_; }
    // Turn / attacks: the page holds the pet still and faces the wall.
    bool running() const {
        return phase_ == Phase::kTurn || phase_ == Phase::kAttack1 || phase_ == Phase::kGap ||
               phase_ == Phase::kAttack2;
    }
    bool attacking() const { return phase_ == Phase::kAttack1 || phase_ == Phase::kAttack2; }
    bool face_left() const { return wall_left_; }
    int attacks() const { return attacks_; }  // completed attack poses this arrival
    // Lunge offset (x) during an attack pose, toward the wall.
    int lunge() const { return attacking() ? (wall_left_ ? -kLungePx : kLungePx) : 0; }
    bool AtWall(int x) const { return x <= min_x_ || x >= max_x_; }

private:
    bool Inside(int x) const { return x >= min_x_ + kRearmPx && x <= max_x_ - kRearmPx; }

    int min_x_, max_x_;
    Phase phase_ = Phase::kArmed;
    bool wall_left_ = false;
    int elapsed_ = 0;
    int attacks_ = 0;
};

}  // namespace tama::anim

#endif  // CYBERDECK_TAMA_ANIM_H

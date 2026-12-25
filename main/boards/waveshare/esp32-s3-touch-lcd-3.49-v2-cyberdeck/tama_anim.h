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
// it re-arms only after the pet has walked kRearmPx back inside. Since PR #39
// every arrival attacks (kAttackPercent) and RoamPicker sends the pet to a
// wall regularly.
class EdgePatrol {
public:
    enum class Phase : uint8_t { kArmed, kTurn, kAttack1, kGap, kAttack2, kDone, kDisarmed };
    static constexpr int kTurnMs = 250;
    static constexpr int kAttackMs = 375;
    static constexpr int kGapMs = 250;
    static constexpr int kRearmPx = 24;
    static constexpr int kLungePx = 4;  // toward the wall, inside the 6 px roam margin
    static constexpr int kAttackPercent = 100;  // PR #39: every wall arrival attacks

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
    // `roll` 0..99: the arrival attacks when roll < kAttackPercent (100 =
    // every arrival). A skipped arrival still disarms until the pet is back
    // inside, so it never re-rolls while standing at the wall.
    bool Update(int x, bool at_rest, bool eligible, int dt_ms, int roll = 0) {
        if (phase_ == Phase::kDisarmed || phase_ == Phase::kDone) {
            phase_ = Inside(x) ? Phase::kArmed : Phase::kDisarmed;
        }
        if (phase_ == Phase::kArmed) {
            if (eligible && at_rest && AtWall(x) && roll >= kAttackPercent) {
                phase_ = Phase::kDisarmed;
                return false;
            }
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

// Where the pet walks next (PR #39). Every kWallEvery-th walk ends at a wall:
// the first one the wall farther from the pet, then strictly alternating left
// / right. The walks in between go at least 1 / kMinTravelDiv of the room
// away (toward the farther side), so the pet crosses the habitat instead of
// hovering mid-room. `r` is any random number.
class RoamPicker {
public:
    static constexpr int kWallEvery = 2;     // walk 2, 4, 6, ...: a wall
    static constexpr int kMinTravelDiv = 3;  // other walks: >= 1/3 of the room

    int Next(int x, int min_x, int max_x, uint32_t r) {
        walks_++;
        const int span = max_x - min_x;
        if (span <= 0) return min_x;
        const bool left_far = (x - min_x) >= (max_x - x);  // the left wall is farther
        if (walks_ % kWallEvery == 0) {
            const bool left = walls_ == 0 ? left_far : !last_wall_left_;
            walls_++;
            last_wall_left_ = left;
            return left ? min_x : max_x;
        }
        const int min_travel = span / kMinTravelDiv;
        // Candidates on the far side: [min_x, x - min_travel] or [x + min_travel, max_x].
        int lo, hi;
        if (left_far) {
            lo = min_x;
            hi = x - min_travel;
        } else {
            lo = x + min_travel;
            hi = max_x;
        }
        if (hi < lo) return left_far ? min_x : max_x;
        return lo + static_cast<int>(r % static_cast<uint32_t>(hi - lo + 1));
    }
    int walks() const { return walks_; }

private:
    int walks_ = 0;
    int walls_ = 0;
    bool last_wall_left_ = false;
};

}  // namespace tama::anim

#endif  // CYBERDECK_TAMA_ANIM_H

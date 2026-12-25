#ifndef CYBERDECK_TAMA_FLUSH_H
#define CYBERDECK_TAMA_FLUSH_H

#include <algorithm>

// WC flush animation (PR #37): pure state, stepped once per habitat tick
// (TamaPage's LVGL timer, 125 ms), never waited on. The engine has already
// cleared the poop when it starts; the animation only remembers how many
// piles to wash away.
//   rise    water floods in along the floor
//   sweep   a wave front runs left -> right, pushing every pile off the
//           right edge, foam and droplets at its crest
//   sparkle the water drains, sparkles on the clean floor
namespace tama {

class FlushAnim {
public:
    static constexpr int kRiseTicks = 4;
    static constexpr int kSweepTicks = 12;
    static constexpr int kSparkleTicks = 6;
    static constexpr int kTotalTicks = kRiseTicks + kSweepTicks + kSparkleTicks;
    static constexpr int kMaxPiles = 4;

    enum class Phase { kIdle, kRise, kSweep, kSparkle };

    void Start(int piles) {
        tick_ = 0;
        piles_ = std::clamp(piles, 0, kMaxPiles);
    }
    void Stop() { tick_ = -1; }
    bool active() const { return tick_ >= 0; }
    int tick() const { return tick_; }
    int piles() const { return active() && phase() != Phase::kSparkle ? piles_ : 0; }

    Phase phase() const {
        if (tick_ < 0) return Phase::kIdle;
        if (tick_ < kRiseTicks) return Phase::kRise;
        if (tick_ < kRiseTicks + kSweepTicks) return Phase::kSweep;
        return Phase::kSparkle;
    }
    // One habitat tick. Returns true on the tick the animation ends.
    bool Step() {
        if (tick_ < 0) return false;
        if (++tick_ >= kTotalTicks) {
            tick_ = -1;
            return true;
        }
        return false;
    }
    // Water depth above the floor, 0..max_h: rises, holds, drains.
    int WaterHeight(int max_h) const {
        switch (phase()) {
            case Phase::kRise: return max_h * (tick_ + 1) / kRiseTicks;
            case Phase::kSweep: return max_h;
            case Phase::kSparkle: {
                const int left = kTotalTicks - tick_ - 1;  // kSparkleTicks - 1 .. 0
                return max_h * left / (2 * kSparkleTicks);
            }
            default: return 0;
        }
    }
    // The wave's crest, x in 0..width + margin (past the right edge at the end).
    int FrontX(int width, int margin = 48) const {
        switch (phase()) {
            case Phase::kRise: return 0;
            case Phase::kSweep: return (width + margin) * (tick_ - kRiseTicks + 1) / kSweepTicks;
            case Phase::kSparkle: return width + margin;
            default: return 0;
        }
    }
    // Where a pile resting at base_x is drawn: pushed ahead of the crest.
    int PileX(int base_x, int width, int pile_w) const {
        return std::max(base_x, FrontX(width) - pile_w / 2);
    }

private:
    int tick_ = -1;
    int piles_ = 0;
};

}  // namespace tama

#endif  // CYBERDECK_TAMA_FLUSH_H

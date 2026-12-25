#ifndef CYBERDECK_TAMA_EVO_RULES_H
#define CYBERDECK_TAMA_EVO_RULES_H

// Optional user evolution rules (/sdcard/tama_sprites/evo_rules.txt).
// Pure C++ (no ESP-IDF / LVGL), host-tested by test_cyberdeck_tama.py.
//
// One rule per line, CSV, '#' starts a comment, blank lines are ignored:
//   egg,from_local,to_local,min_cm,max_cm,min_train,max_train,
//   min_overfeed,max_overfeed,min_disturb,max_disturb,min_battles[,min_area]
// egg is 1..7 (egg<E> of the species ids), locals are slots 0..19, and -1
// means "no limit". All counts are for the current stage. min_battles = -1
// keeps the stage's default battle requirement (10 / 15 / 20 from Stage IV,
// none below); a number replaces it. The optional 13th column min_area
// (PR #35, -1 or 0..7) needs that many adventure areas cleared in order
// (Area 1..n); 12-column files work exactly as before. The first matching
// rule in file order wins; with no match the built-in branches decide.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace tama {

struct EvoRule {
    uint8_t egg;         // 1..7
    uint8_t from_local;  // 0..19
    uint8_t to_local;    // 0..19, a later stage than from_local
    int16_t min_cm, max_cm;
    int16_t min_train, max_train;
    int16_t min_overfeed, max_overfeed;
    int16_t min_disturb, max_disturb;
    int16_t min_battles;  // -1: the stage's default requirement
    int8_t min_area;      // -1: none; else highest adventure area cleared (PR #35)
};

// Per-stage counters a rule is checked against.
struct EvoStats {
    int cm;
    int trainings;
    int overfeeds;
    int disturb;
    int battles;
    int areas = 0;  // highest adventure area cleared in order (0..7)
};

struct EvoParseReport {
    int rules = 0;           // accepted
    int bad_lines = 0;       // rejected (wrong field count, bad number, out of range)
    int first_bad_line = 0;  // 1-based, 0 = none
};

class EvoRules {
public:
    static constexpr int kFields = 12;
    static constexpr int kMaxFields = 13;  // + optional min_area
    static constexpr int kMaxRules = 512;

    // Replaces the table with the rules in `text` (not NUL-terminated).
    EvoParseReport Parse(const char* text, size_t len);

    // First rule for (egg 0..6, local) whose limits all hold. `default_battles`
    // is the stage's own requirement, used when a rule's min_battles is -1.
    const EvoRule* Find(int egg, int local, const EvoStats& st, int default_battles) const;
    bool HasRulesFor(int egg, int local) const;

    int size() const { return static_cast<int>(rules_.size()); }
    const EvoRule& at(int i) const { return rules_[static_cast<size_t>(i)]; }

private:
    std::vector<EvoRule> rules_;
};

}  // namespace tama

#endif  // CYBERDECK_TAMA_EVO_RULES_H

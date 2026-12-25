#ifndef CYBERDECK_TAMA_TABLES_H
#define CYBERDECK_TAMA_TABLES_H

// Optional battle tables from /sdcard/tama_sprites/ (PR #35). Pure C++ (no
// ESP-IDF / LVGL), host-tested by test_cyberdeck_tama.py. Same rules as
// evo_rules.txt: CSV, '#' starts a comment, blank lines and a header line
// (starting with a letter) are skipped, a bad line is skipped and counted.
// Eggs are 1..7 (egg<E> of the species ids), locals are slots 0..19.
//
//   battle_stats.txt  egg,local,attr,base_power
//                     attr: vaccine | data | virus | free; base_power 4..238
//   adventure.txt     area,wave,egg,local,is_boss,ai_meter
//                     area 1..7, wave 1..3, is_boss 0/1, ai_meter 1..100
//   colosseum.txt     cup,mode,round,egg1,local1,egg2,local2,ai_meter1,ai_meter2,trophy_id
//                     cup 1..6, mode 1v1 | 2v2, round 1..4, trophy_id 1..16;
//                     1v1 rows have egg2 = local2 = ai_meter2 = 0
// Missing files (or a slot / area / cup the file doesn't cover) fall back to
// the built-in values (stage-scaled power + Free, BuiltinAdventureFoe,
// BuiltinCupRound). Each table holds at most kMaxRows rows.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "tama_data.h"

namespace tama {

struct TableReport {
    int rows = 0;            // accepted
    int bad_lines = 0;       // rejected (field count, bad value, out of range, table full)
    int first_bad_line = 0;  // 1-based, 0 = none
};

constexpr int kAreas = 7;
constexpr int kAreaWaves = 3;
constexpr int kCupsAll = 6;       // 4 1v1 cups (kCupTable) + 2 tag cups (kTagCupTable)
constexpr int kMaxTrophyId = 16;
constexpr int kTrophyMegaMasters = 4;  // Super Ultimate needs this trophy

struct BattleStat {
    uint8_t egg;    // 1..7
    uint8_t local;  // 0..19
    Attr attr;
    uint8_t base_power;
};

class BattleStatsTable {
public:
    static constexpr int kMaxRows = 160;  // 7 lines x 20 slots, with room to spare
    TableReport Parse(const char* text, size_t len);
    const BattleStat* Find(int egg, int local) const;  // egg 0..6; the last row for a slot wins
    int size() const { return static_cast<int>(rows_.size()); }

private:
    std::vector<BattleStat> rows_;
};

struct AdventureFoe {
    uint8_t area;      // 1..7
    uint8_t wave;      // 1..3
    uint8_t egg;       // 1..7
    uint8_t local;     // 0..19
    uint8_t is_boss;   // 0 / 1
    uint8_t ai_meter;  // 1..100
};

class AdventureTable {
public:
    static constexpr int kMaxRows = 64;
    TableReport Parse(const char* text, size_t len);
    const AdventureFoe* Find(int area, int wave) const;  // first row
    int waves(int area) const;  // highest consecutive wave from 1 in the file (0 = area not in file)
    int size() const { return static_cast<int>(rows_.size()); }

private:
    std::vector<AdventureFoe> rows_;
};

struct CupRound {
    uint8_t cup;    // 1..6
    uint8_t mode;   // 1 = 1v1, 2 = 2v2
    uint8_t round;  // 1..4
    uint8_t egg1, local1, egg2, local2;  // eggs 1..7 (egg2 = 0 for 1v1)
    uint8_t ai_meter1, ai_meter2;
    uint8_t trophy_id;  // 1..16
};

class ColosseumTable {
public:
    static constexpr int kMaxRows = 64;
    TableReport Parse(const char* text, size_t len);
    const CupRound* Find(int cup, int round) const;  // cup 1..6, round 1..4; first row
    int rounds(int cup) const;  // consecutive rounds from 1 in the file (0 = cup not in file)
    int size() const { return static_cast<int>(rows_.size()); }

private:
    std::vector<CupRound> rows_;
};

// All three tables (owned by TamaGame, never freed once published).
struct BattleTables {
    BattleStatsTable stats;
    AdventureTable adventure;
    ColosseumTable colosseum;
};

// Built-in fallbacks.
// Adventure: Area a wave w (1-based); wave 3 is the area boss.
AdventureFoe BuiltinAdventureFoe(int area, int wave);
// Cup (1-based) round (1-based): mode, foes and meters. Foes are fixed per
// (cup, round), stage-matched to the cup's bracket.
CupRound BuiltinCupRound(int cup, int round);
int BuiltinCupRounds(int cup);
int BuiltinCupMode(int cup);  // 1 or 2
Stage CupMinStage(int cup);   // 1-based
const char* CupName(int cup);  // 1-based

// Which areas are open: area 1 always, area n once n - 1 is cleared.
inline bool AreaUnlocked(uint8_t cleared_bits, int area) {
    return area == 1 || (area >= 2 && area <= kAreas && ((cleared_bits >> (area - 2)) & 1u));
}
// Highest consecutive area cleared from 1 (0 = none).
inline int HighestArea(uint8_t cleared_bits) {
    int a = 0;
    while (a < kAreas && ((cleared_bits >> a) & 1u)) a++;
    return a;
}

}  // namespace tama

#endif  // CYBERDECK_TAMA_TABLES_H

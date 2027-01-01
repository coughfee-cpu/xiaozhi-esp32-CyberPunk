#include "tama_tables.h"

#include <cstdlib>
#include <cstring>

namespace tama {

namespace {

constexpr int kMaxFields = 12;

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

struct Field {
    const char* b;
    const char* e;
};

// Calls `row(fields, n)` for every non-blank, non-comment, non-header line;
// `row` returns false for a bad line. Fills the report's bad-line counts.
template <typename RowFn>
void ForEachRow(const char* text, size_t len, TableReport& rep, RowFn row) {
    const char* p = text;
    const char* end = text + len;
    int line_no = 0;
    while (p < end) {
        const char* eol = p;
        while (eol < end && *eol != '\n') eol++;
        line_no++;
        const char* b = p;
        const char* e = eol;
        p = eol < end ? eol + 1 : end;
        if (const void* hash = memchr(b, '#', static_cast<size_t>(e - b)); hash != nullptr) {
            e = static_cast<const char*>(hash);
        }
        while (b < e && IsSpace(*b)) b++;
        while (e > b && IsSpace(e[-1])) e--;
        if (b == e) continue;
        if ((*b >= 'a' && *b <= 'z') || (*b >= 'A' && *b <= 'Z')) continue;  // header line
        Field f[kMaxFields];
        int n = 0;
        bool ok = true;
        const char* s = b;
        for (const char* c = b;; c++) {
            if (c == e || *c == ',') {
                if (n >= kMaxFields) {
                    ok = false;
                    break;
                }
                const char* fb = s;
                const char* fe = c;
                while (fb < fe && IsSpace(*fb)) fb++;
                while (fe > fb && IsSpace(fe[-1])) fe--;
                f[n++] = {fb, fe};
                if (c == e) break;
                s = c + 1;
            }
        }
        if (!ok || !row(f, n)) {
            rep.bad_lines++;
            if (rep.first_bad_line == 0) rep.first_bad_line = line_no;
        }
    }
}

bool Int(const Field& f, int lo, int hi, int* out) {
    const long len = f.e - f.b;
    if (len <= 0 || len > 6) return false;
    char buf[8];
    memcpy(buf, f.b, static_cast<size_t>(len));
    buf[len] = 0;
    char* end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    if (end == buf || *end != 0 || v < lo || v > hi) return false;
    *out = static_cast<int>(v);
    return true;
}

bool Word(const Field& f, const char* w) {
    const size_t n = strlen(w);
    if (static_cast<size_t>(f.e - f.b) != n) return false;
    for (size_t i = 0; i < n; i++) {
        char c = f.b[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != w[i]) return false;
    }
    return true;
}

bool ParseAttr(const Field& f, Attr* out) {
    if (Word(f, "vaccine")) *out = Attr::kVaccine;
    else if (Word(f, "data")) *out = Attr::kData;
    else if (Word(f, "virus")) *out = Attr::kVirus;
    else if (Word(f, "free")) *out = Attr::kFree;
    else return false;
    return true;
}

// Species of `stage` in line `egg` (0-based), the `pick`-th slot of the stage.
// A live slot of stage `st` in line `egg` (0-based; retired slots skipped, PR #65).
void PickOfStage(Stage st, int egg, int pick, uint8_t* local) {
    *local = static_cast<uint8_t>(LiveSlotOfStage(egg, st, static_cast<uint32_t>(pick)));
}

struct TagCupInfo {
    const char* name;
    Stage min_stage;
    uint8_t rounds;
    Stage foes[4];
};
constexpr TagCupInfo kTagCups[2] = {
    {"Tag Cup", Stage::kAdult, 3, {Stage::kAdult, Stage::kAdult, Stage::kPerfect, Stage::kPerfect}},
    {"Tag Masters", Stage::kUltimate, 4, {Stage::kPerfect, Stage::kUltimate, Stage::kUltimate, Stage::kSuper}},
};

}  // namespace

// ------------------------------------------------------------------ battle_stats.txt

TableReport BattleStatsTable::Parse(const char* text, size_t len) {
    TableReport rep;
    rows_.clear();
    ForEachRow(text, len, rep, [this](const Field* f, int n) {
        int egg, local, power;
        Attr attr;
        if (n != 4 || !Int(f[0], 1, kEggTypes, &egg) || !Int(f[1], 0, kLocalSpecies - 1, &local) ||
            !ParseAttr(f[2], &attr) || !Int(f[3], 4, 238, &power) || static_cast<int>(rows_.size()) >= kMaxRows) {
            return false;
        }
        rows_.push_back({static_cast<uint8_t>(egg), static_cast<uint8_t>(local), attr, static_cast<uint8_t>(power)});
        return true;
    });
    rep.rows = size();
    return rep;
}

const BattleStat* BattleStatsTable::Find(int egg, int local) const {
    const BattleStat* hit = nullptr;
    for (const BattleStat& r : rows_) {
        if (r.egg == egg + 1 && r.local == local) hit = &r;
    }
    return hit;
}

// ------------------------------------------------------------------ adventure.txt

TableReport AdventureTable::Parse(const char* text, size_t len) {
    TableReport rep;
    rows_.clear();
    ForEachRow(text, len, rep, [this](const Field* f, int n) {
        int area, wave, egg, local, boss, meter;
        if (n != 6 || !Int(f[0], 1, kAreas, &area) || !Int(f[1], 1, kAreaWaves, &wave) ||
            !Int(f[2], 1, kEggTypes, &egg) || !Int(f[3], 0, kLocalSpecies - 1, &local) || !Int(f[4], 0, 1, &boss) ||
            !Int(f[5], 1, 100, &meter) || static_cast<int>(rows_.size()) >= kMaxRows) {
            return false;
        }
        rows_.push_back({static_cast<uint8_t>(area), static_cast<uint8_t>(wave), static_cast<uint8_t>(egg),
                         static_cast<uint8_t>(local), static_cast<uint8_t>(boss), static_cast<uint8_t>(meter)});
        return true;
    });
    rep.rows = size();
    return rep;
}

const AdventureFoe* AdventureTable::Find(int area, int wave) const {
    for (const AdventureFoe& r : rows_) {
        if (r.area == area && r.wave == wave) return &r;
    }
    return nullptr;
}

int AdventureTable::waves(int area) const {
    int w = 0;
    while (w < kAreaWaves && Find(area, w + 1) != nullptr) w++;
    return w;
}

// ------------------------------------------------------------------ colosseum.txt

TableReport ColosseumTable::Parse(const char* text, size_t len) {
    TableReport rep;
    rows_.clear();
    ForEachRow(text, len, rep, [this](const Field* f, int n) {
        if (n != 10) return false;
        int cup, round, egg1, local1, egg2, local2, m1, m2, trophy;
        int mode = Word(f[1], "1v1") ? 1 : Word(f[1], "2v2") ? 2 : 0;
        if (mode == 0 || !Int(f[0], 1, kCupsAll, &cup) || !Int(f[2], 1, kMaxCupRounds, &round) ||
            !Int(f[3], 1, kEggTypes, &egg1) || !Int(f[4], 0, kLocalSpecies - 1, &local1) ||
            !Int(f[7], 1, 100, &m1) || !Int(f[9], 1, kMaxTrophyId, &trophy) ||
            static_cast<int>(rows_.size()) >= kMaxRows) {
            return false;
        }
        if (mode == 1) {
            // 1v1: the second foe's fields must be 0.
            if (!Int(f[5], 0, 0, &egg2) || !Int(f[6], 0, 0, &local2) || !Int(f[8], 0, 0, &m2)) return false;
        } else if (!Int(f[5], 1, kEggTypes, &egg2) || !Int(f[6], 0, kLocalSpecies - 1, &local2) ||
                   !Int(f[8], 1, 100, &m2)) {
            return false;
        }
        CupRound r;
        r.cup = static_cast<uint8_t>(cup);
        r.mode = static_cast<uint8_t>(mode);
        r.round = static_cast<uint8_t>(round);
        r.egg1 = static_cast<uint8_t>(egg1);
        r.local1 = static_cast<uint8_t>(local1);
        r.egg2 = static_cast<uint8_t>(egg2);
        r.local2 = static_cast<uint8_t>(local2);
        r.ai_meter1 = static_cast<uint8_t>(m1);
        r.ai_meter2 = static_cast<uint8_t>(m2);
        r.trophy_id = static_cast<uint8_t>(trophy);
        rows_.push_back(r);
        return true;
    });
    rep.rows = size();
    return rep;
}

const CupRound* ColosseumTable::Find(int cup, int round) const {
    for (const CupRound& r : rows_) {
        if (r.cup == cup && r.round == round) return &r;
    }
    return nullptr;
}

int ColosseumTable::rounds(int cup) const {
    int r = 0;
    while (r < kMaxCupRounds && Find(cup, r + 1) != nullptr) r++;
    return r;
}

// ------------------------------------------------------------------ built-in fallbacks

AdventureFoe BuiltinAdventureFoe(int area, int wave) {
    // Each area is a step up: stages climb from III (area 1) to Super (area 7
    // boss); the meter (how often the foe lands DOUBLE / CRITICAL) climbs too.
    static constexpr Stage kStages[kAreas][kAreaWaves] = {
        {Stage::kTeen, Stage::kTeen, Stage::kAdult},          {Stage::kTeen, Stage::kAdult, Stage::kAdult},
        {Stage::kAdult, Stage::kAdult, Stage::kPerfect},      {Stage::kAdult, Stage::kPerfect, Stage::kPerfect},
        {Stage::kPerfect, Stage::kPerfect, Stage::kUltimate}, {Stage::kPerfect, Stage::kUltimate, Stage::kUltimate},
        {Stage::kUltimate, Stage::kUltimate, Stage::kSuper},
    };
    area = area < 1 ? 1 : area > kAreas ? kAreas : area;
    wave = wave < 1 ? 1 : wave > kAreaWaves ? kAreaWaves : wave;
    AdventureFoe f;
    f.area = static_cast<uint8_t>(area);
    f.wave = static_cast<uint8_t>(wave);
    f.egg = static_cast<uint8_t>((area * 3 + wave) % kEggTypes + 1);
    PickOfStage(kStages[area - 1][wave - 1], f.egg - 1, area + wave, &f.local);
    f.is_boss = wave == kAreaWaves ? 1 : 0;
    const int meter = 30 + area * 8 + wave * 3 + (f.is_boss ? 10 : 0);
    f.ai_meter = static_cast<uint8_t>(meter > 100 ? 100 : meter);
    return f;
}

int BuiltinCupRounds(int cup) {
    if (cup >= 1 && cup <= kCups) return kCupTable[cup - 1].rounds;
    if (cup > kCups && cup <= kCupsAll) return kTagCups[cup - kCups - 1].rounds;
    return 0;
}

int BuiltinCupMode(int cup) { return cup > kCups ? 2 : 1; }

Stage CupMinStage(int cup) {
    if (cup >= 1 && cup <= kCups) return kCupTable[cup - 1].min_stage;
    if (cup > kCups && cup <= kCupsAll) return kTagCups[cup - kCups - 1].min_stage;
    return Stage::kSuper;
}

const char* CupName(int cup) {
    if (cup >= 1 && cup <= kCups) return kCupTable[cup - 1].name;
    if (cup > kCups && cup <= kCupsAll) return kTagCups[cup - kCups - 1].name;
    return "?";
}

CupRound BuiltinCupRound(int cup, int round) {
    CupRound r = {};
    if (cup < 1 || cup > kCupsAll) return r;
    const int rounds = BuiltinCupRounds(cup);
    round = round < 1 ? 1 : round > rounds ? rounds : round;
    const Stage st = cup <= kCups ? kCupTable[cup - 1].foes[round - 1] : kTagCups[cup - kCups - 1].foes[round - 1];
    r.cup = static_cast<uint8_t>(cup);
    r.mode = static_cast<uint8_t>(BuiltinCupMode(cup));
    r.round = static_cast<uint8_t>(round);
    r.egg1 = static_cast<uint8_t>((cup * 3 + round * 5) % kEggTypes + 1);
    PickOfStage(st, r.egg1 - 1, cup + round, &r.local1);
    const int meter = 35 + cup * 6 + round * 6;
    r.ai_meter1 = static_cast<uint8_t>(meter > 100 ? 100 : meter);
    if (r.mode == 2) {
        r.egg2 = static_cast<uint8_t>((r.egg1 + 2) % kEggTypes + 1);
        PickOfStage(st, r.egg2 - 1, cup + round + 1, &r.local2);
        r.ai_meter2 = static_cast<uint8_t>(meter > 95 ? 100 : meter + 5);
    }
    r.trophy_id = static_cast<uint8_t>(cup);  // Mega Masters (cup 4) = trophy 4
    return r;
}

}  // namespace tama

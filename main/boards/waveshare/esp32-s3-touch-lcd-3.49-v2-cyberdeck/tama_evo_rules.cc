#include "tama_evo_rules.h"

#include <cstdlib>

#include "tama_data.h"

namespace tama {

namespace {

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

// Parses one integer field [b, e) (surrounding blanks allowed).
bool ParseInt(const char* b, const char* e, int* out) {
    while (b < e && IsSpace(*b)) b++;
    while (e > b && IsSpace(e[-1])) e--;
    if (b == e || e - b > 6) {
        return false;
    }
    char buf[8];
    int n = 0;
    for (const char* p = b; p < e; p++) {
        buf[n++] = *p;
    }
    buf[n] = 0;
    char* end = nullptr;
    long v = std::strtol(buf, &end, 10);
    if (end == buf || *end != 0) {
        return false;
    }
    *out = static_cast<int>(v);
    return true;
}

bool InRange(int v, int lo, int hi) { return v >= lo && v <= hi; }

// min / max pair: each -1 or 0..9999, and min <= max when both are set.
bool ValidPair(int lo, int hi) {
    if (!InRange(lo, -1, 9999) || !InRange(hi, -1, 9999)) return false;
    return lo < 0 || hi < 0 || lo <= hi;
}

bool Within(int v, int lo, int hi) { return (lo < 0 || v >= lo) && (hi < 0 || v <= hi); }

}  // namespace

EvoParseReport EvoRules::Parse(const char* text, size_t len) {
    EvoParseReport rep;
    rules_.clear();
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
        for (const char* c = b; c < e; c++) {  // strip a comment
            if (*c == '#') {
                e = c;
                break;
            }
        }
        while (b < e && IsSpace(*b)) b++;
        while (e > b && IsSpace(e[-1])) e--;
        if (b == e) {
            continue;
        }
        if (*b == 'e' || *b == 'E') {  // a header line ("egg,from_local,...")
            continue;
        }
        int v[kMaxFields];
        int n = 0;
        bool ok = true;
        const char* f = b;
        for (const char* c = b; ok; c++) {
            if (c == e || *c == ',') {
                if (n >= kMaxFields || !ParseInt(f, c, &v[n])) {
                    ok = false;
                    break;
                }
                n++;
                if (c == e) break;
                f = c + 1;
            }
        }
        if (ok && n == kFields) {
            v[kFields] = -1;  // 12 columns: no area requirement
        }
        ok = ok && (n == kFields || n == kMaxFields) && InRange(v[kFields], -1, 7) && InRange(v[0], 1, kEggTypes) && InRange(v[1], 0, kLocalSpecies - 1) &&
             InRange(v[2], 0, kLocalSpecies - 1) &&
             static_cast<int>(StageOf(v[2])) > static_cast<int>(StageOf(v[1])) && ValidPair(v[3], v[4]) &&
             ValidPair(v[5], v[6]) && ValidPair(v[7], v[8]) && ValidPair(v[9], v[10]) && InRange(v[11], -1, 9999) &&
             static_cast<int>(rules_.size()) < kMaxRules;
        if (!ok) {
            rep.bad_lines++;
            if (rep.first_bad_line == 0) rep.first_bad_line = line_no;
            continue;
        }
        EvoRule r;
        r.egg = static_cast<uint8_t>(v[0]);
        r.from_local = static_cast<uint8_t>(v[1]);
        r.to_local = static_cast<uint8_t>(v[2]);
        r.min_cm = static_cast<int16_t>(v[3]);
        r.max_cm = static_cast<int16_t>(v[4]);
        r.min_train = static_cast<int16_t>(v[5]);
        r.max_train = static_cast<int16_t>(v[6]);
        r.min_overfeed = static_cast<int16_t>(v[7]);
        r.max_overfeed = static_cast<int16_t>(v[8]);
        r.min_disturb = static_cast<int16_t>(v[9]);
        r.max_disturb = static_cast<int16_t>(v[10]);
        r.min_battles = static_cast<int16_t>(v[11]);
        r.min_area = static_cast<int8_t>(v[12]);
        rules_.push_back(r);
    }
    rep.rules = static_cast<int>(rules_.size());
    return rep;
}

const EvoRule* EvoRules::Find(int egg, int local, const EvoStats& st, int default_battles) const {
    for (const EvoRule& r : rules_) {
        if (r.egg != egg + 1 || r.from_local != local) continue;
        if (!Within(st.cm, r.min_cm, r.max_cm) || !Within(st.trainings, r.min_train, r.max_train) ||
            !Within(st.overfeeds, r.min_overfeed, r.max_overfeed) ||
            !Within(st.disturb, r.min_disturb, r.max_disturb)) {
            continue;
        }
        const int need = r.min_battles >= 0 ? r.min_battles : default_battles;
        if (st.battles < need) continue;
        if (r.min_area >= 0 && st.areas < r.min_area) continue;
        return &r;
    }
    return nullptr;
}

bool EvoRules::HasRulesFor(int egg, int local) const {
    for (const EvoRule& r : rules_) {
        if (r.egg == egg + 1 && r.from_local == local) return true;
    }
    return false;
}

}  // namespace tama

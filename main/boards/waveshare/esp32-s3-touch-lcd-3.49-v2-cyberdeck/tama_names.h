#ifndef CYBERDECK_TAMA_NAMES_H
#define CYBERDECK_TAMA_NAMES_H

// Optional cosmetic species names (/sdcard/tama_sprites/names.txt, PR #52).
// Pure C++ (no ESP-IDF / LVGL), header-only, host-tested by
// test_cyberdeck_tama_names.py.
//
// One name per line, '#' starts a comment, blank lines are ignored:
//   egg1_01=CustomName
// The key is the species folder id egg<E>_<NN> (E 1..7, NN 0..19), split from
// the name on the first '='; spaces / tabs around both are trimmed. A name is
// 1..kMaxNameBytes bytes with no control characters. Later lines for the same
// id replace earlier ones. Names are display-only: the save keeps slot numbers
// and game rules (e.g. the night-owl bedtime) keep reading the built-in names.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "tama_data.h"

namespace tama {

struct NamesReport {
    int names = 0;           // accepted entries
    int bad_lines = 0;       // rejected (no '=', bad id, empty / long / control chars)
    int first_bad_line = 0;  // 1-based, 0 = none
    bool had_bom = false;    // PR #59: a UTF-8 BOM was skipped
};

class SpeciesNames {
public:
    static constexpr int kMaxNameBytes = 23;
    static constexpr int kMaxEntries = kSpeciesTotal;  // 140: one per species slot
    static constexpr size_t kMaxFileBytes = 8 * 1024;

    // Parses `text` (not NUL-terminated) into the table, replacing it.
    NamesReport Parse(const char* text, size_t len) {
        NamesReport rep;
        memset(names_, 0, sizeof(names_));
        count_ = 0;
        if (text == nullptr) {
            return rep;
        }
        if (len > kMaxFileBytes) {
            len = kMaxFileBytes;  // the loader refuses bigger files; never read past this
        }
        // PR #59: Windows editors save UTF-8 with a BOM; skip it so the first
        // line still parses.
        if (len >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
            text += 3;
            len -= 3;
            rep.had_bom = true;
        }
        int line_no = 0;
        size_t pos = 0;
        while (pos < len) {
            size_t end = pos;
            while (end < len && text[end] != '\n') end++;
            line_no++;
            const ParsedLine p = ParseLine(text + pos, end - pos);
            if (p.kind == kBad) {
                rep.bad_lines++;
                if (rep.first_bad_line == 0) rep.first_bad_line = line_no;
            } else if (p.kind == kEntry) {
                char* dst = names_[p.index];
                if (dst[0] == '\0') count_++;
                memcpy(dst, p.name, p.len);
                dst[p.len] = '\0';
            }
            pos = end + 1;
        }
        rep.names = count_;
        return rep;
    }

    // The custom name of a species index (egg * 20 + local), nullptr = none.
    const char* Get(int species_index) const {
        if (species_index < 0 || species_index >= kSpeciesTotal) return nullptr;
        return names_[species_index][0] != '\0' ? names_[species_index] : nullptr;
    }
    int size() const { return count_; }

    // egg<E>_<NN> -> species index (E 1..7, NN 0..19, exactly two digits), -1 bad.
    static int IndexOfId(const char* s, size_t n) {
        if (n != 7 || s[0] != 'e' || s[1] != 'g' || s[2] != 'g' || s[4] != '_') return -1;
        if (s[3] < '1' || s[3] > '0' + kEggTypes) return -1;
        if (s[5] < '0' || s[5] > '9' || s[6] < '0' || s[6] > '9') return -1;
        const int local = (s[5] - '0') * 10 + (s[6] - '0');
        if (local >= kLocalSpecies) return -1;
        return (s[3] - '1') * kLocalSpecies + local;
    }

private:
    enum Kind { kSkip, kEntry, kBad };
    struct ParsedLine {
        Kind kind;
        int index;
        const char* name;
        size_t len;
    };

    static bool Space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
    static void Trim(const char*& s, size_t& n) {
        while (n > 0 && Space(*s)) { s++; n--; }
        while (n > 0 && Space(s[n - 1])) n--;
    }

    static ParsedLine ParseLine(const char* s, size_t n) {
        Trim(s, n);
        if (n == 0 || s[0] == '#') return {kSkip, -1, nullptr, 0};
        const char* eq = static_cast<const char*>(memchr(s, '=', n));
        if (eq == nullptr) return {kBad, -1, nullptr, 0};
        const char* key = s;
        size_t key_len = static_cast<size_t>(eq - s);
        const char* val = eq + 1;
        size_t val_len = n - key_len - 1;
        Trim(key, key_len);
        Trim(val, val_len);
        const int index = IndexOfId(key, key_len);
        if (index < 0 || val_len == 0 || val_len > static_cast<size_t>(kMaxNameBytes)) {
            return {kBad, -1, nullptr, 0};
        }
        for (size_t i = 0; i < val_len; i++) {
            const unsigned char c = static_cast<unsigned char>(val[i]);
            if (c < 0x20 || c == 0x7F) return {kBad, -1, nullptr, 0};
        }
        return {kEntry, index, val, val_len};
    }

    char names_[kSpeciesTotal][kMaxNameBytes + 1] = {};
    int count_ = 0;
};

}  // namespace tama

#endif  // CYBERDECK_TAMA_NAMES_H

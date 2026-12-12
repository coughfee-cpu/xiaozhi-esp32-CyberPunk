#include "lrc.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace {

std::string TrimCopy(const std::string& s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && isspace(static_cast<unsigned char>(s[a]))) {
        a++;
    }
    while (b > a && isspace(static_cast<unsigned char>(s[b - 1]))) {
        b--;
    }
    return s.substr(a, b - a);
}

// "[mm:ss.xx]" / "[mm:ss:xx]" / "[mm:ss]" at s[pos]; returns the index after
// ']' or npos. ms receives the time stamp.
size_t ParseStamp(const std::string& s, size_t pos, uint32_t& ms) {
    if (pos >= s.size() || s[pos] != '[') {
        return std::string::npos;
    }
    size_t close = s.find(']', pos);
    if (close == std::string::npos) {
        return std::string::npos;
    }
    std::string body = s.substr(pos + 1, close - pos - 1);
    size_t colon = body.find(':');
    if (colon == std::string::npos || colon == 0) {
        return std::string::npos;
    }
    for (size_t i = 0; i < colon; i++) {
        if (!isdigit(static_cast<unsigned char>(body[i]))) {
            return std::string::npos;
        }
    }
    uint32_t minutes = static_cast<uint32_t>(atoi(body.substr(0, colon).c_str()));
    std::string rest = body.substr(colon + 1);
    size_t frac = rest.find_first_of(".:");
    std::string sec_str = rest.substr(0, frac);
    if (sec_str.empty() || !std::all_of(sec_str.begin(), sec_str.end(),
                                        [](char c) { return isdigit(static_cast<unsigned char>(c)); })) {
        return std::string::npos;
    }
    uint32_t seconds = static_cast<uint32_t>(atoi(sec_str.c_str()));
    uint32_t fraction_ms = 0;
    if (frac != std::string::npos) {
        std::string f = rest.substr(frac + 1);
        if (!f.empty() && std::all_of(f.begin(), f.end(),
                                      [](char c) { return isdigit(static_cast<unsigned char>(c)); })) {
            // ".x" tenths, ".xx" hundredths, ".xxx" milliseconds
            uint32_t v = static_cast<uint32_t>(atoi(f.substr(0, 3).c_str()));
            fraction_ms = f.size() == 1 ? v * 100 : (f.size() == 2 ? v * 10 : v);
        }
    }
    ms = (minutes * 60 + seconds) * 1000 + fraction_ms;
    return close + 1;
}

}  // namespace

int Lyrics::LineAt(uint32_t elapsed_ms, uint32_t duration_ms) const {
    if (lines.empty()) {
        return -1;
    }
    if (!synced) {
        if (duration_ms == 0) {
            return 0;
        }
        uint64_t idx = static_cast<uint64_t>(elapsed_ms) * lines.size() / duration_ms;
        return static_cast<int>(std::min<uint64_t>(idx, lines.size() - 1));
    }
    // Last line whose stamp is <= elapsed.
    int lo = 0;
    int hi = static_cast<int>(lines.size()) - 1;
    int found = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (lines[mid].ms <= elapsed_ms) {
            found = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return found;
}

namespace lrc {

Lyrics FromPlain(const std::string& text) {
    Lyrics out;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = TrimCopy(text.substr(start, end - start));
        if (!line.empty()) {
            out.lines.push_back({0, line});
        }
        start = end + 1;
    }
    return out;
}

Lyrics Parse(const std::string& text) {
    Lyrics out;
    int32_t offset_ms = 0;
    std::vector<std::string> plain;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = TrimCopy(text.substr(start, end - start));
        start = end + 1;
        if (line.empty()) {
            continue;
        }
        if (line.size() > 3 && line[0] == '\xEF' && line[1] == '\xBB' && line[2] == '\xBF') {
            line = line.substr(3);  // UTF-8 BOM
        }
        std::vector<uint32_t> stamps;
        size_t pos = 0;
        uint32_t ms = 0;
        size_t next;
        while ((next = ParseStamp(line, pos, ms)) != std::string::npos) {
            stamps.push_back(ms);
            pos = next;
        }
        if (!stamps.empty()) {
            std::string lyric = TrimCopy(line.substr(pos));
            for (uint32_t s : stamps) {
                out.lines.push_back({s, lyric});
            }
            continue;
        }
        if (line[0] == '[' && line.back() == ']') {
            size_t colon = line.find(':');
            if (colon != std::string::npos && line.compare(1, colon - 1, "offset") == 0) {
                offset_ms = static_cast<int32_t>(atoi(line.substr(colon + 1).c_str()));
            }
            continue;  // [ar:..], [ti:..], [length:..]
        }
        plain.push_back(line);
    }

    if (out.lines.empty()) {
        out.lines.clear();
        for (auto& p : plain) {
            out.lines.push_back({0, p});
        }
        out.synced = false;
        return out;
    }
    // A positive [offset] shows lyrics earlier.
    for (auto& l : out.lines) {
        int64_t v = static_cast<int64_t>(l.ms) - offset_ms;
        l.ms = v < 0 ? 0 : static_cast<uint32_t>(v);
    }
    std::stable_sort(out.lines.begin(), out.lines.end(),
                     [](const Lyrics::Line& a, const Lyrics::Line& b) { return a.ms < b.ms; });
    out.synced = true;
    return out;
}

}  // namespace lrc

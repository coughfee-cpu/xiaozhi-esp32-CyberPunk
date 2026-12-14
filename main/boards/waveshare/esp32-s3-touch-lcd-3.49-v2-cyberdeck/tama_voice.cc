#include "tama_voice.h"

#include <cctype>
#include <cstdlib>

#include "tama_data.h"

namespace tama_voice {

std::string Key(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c >= 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}

namespace {

// "3" / "#3" / "no. 3" -> 3; 0 if the query isn't just a number.
int Number(const std::string& query) {
    std::string digits;
    for (unsigned char c : query) {
        if (std::isdigit(c)) {
            digits.push_back(static_cast<char>(c));
        } else if (std::isalpha(c) && !(c == 'n' || c == 'o')) {
            return 0;
        }
    }
    if (digits.empty() || digits.size() > 3) {
        return 0;
    }
    return std::atoi(digits.c_str());
}

template <typename F>
int MatchBy(const std::string& query, int count, F name_of) {
    const std::string q = Key(query);
    if (q.empty()) {
        return -1;
    }
    for (int i = 0; i < count; i++) {
        if (Key(name_of(i)) == q) {
            return i;
        }
    }
    if (q.size() >= 3) {
        for (int i = 0; i < count; i++) {
            std::string k = Key(name_of(i));
            if (k.find(q) != std::string::npos || (k.size() >= 3 && q.find(k) != std::string::npos)) {
                return i;
            }
        }
    }
    int n = Number(query);
    return n >= 1 && n <= count ? n - 1 : -1;
}

}  // namespace

int MatchName(const std::string& query, const char* const* names, int count) {
    return MatchBy(query, count, [names](int i) { return names[i]; });
}

int MatchFood(const std::string& query) {
    return MatchBy(query, tama::kFoods, [](int i) { return tama::kFoodTable[i].name; });
}

int MatchSnack(const std::string& query) {
    return MatchBy(query, tama::kSnacks, [](int i) { return tama::kSnackTable[i].name; });
}

int MatchBackground(const std::string& query) {
    return MatchName(query, tama::kBackgroundNames, tama::kBackgrounds);
}

int MatchDestination(const std::string& query) {
    return MatchName(query, tama::kDestinationNames, tama::kDestinations);
}

int MatchNpc(const std::string& query) {
    return MatchBy(query, tama::kNpcs, [](int i) { return tama::kNpcTable[i].name; });
}

int MatchEgg(const std::string& query) {
    const std::string q = Key(query);
    if (q.empty()) {
        return -1;
    }
    if (q.find("neon") != std::string::npos || q.find("bio") != std::string::npos || q == "1" ||
        q == "first") {
        return 0;
    }
    if (q.find("chrome") != std::string::npos || q.find("core") != std::string::npos || q == "2" ||
        q == "second") {
        return 1;
    }
    return -1;
}

bool MatchWear(const std::string& query, int& kind, int& color) {
    kind = -1;
    color = -1;
    const std::string q = Key(query);
    if (q.empty()) {
        return false;
    }
    std::string rest = q;
    for (int c = 0; c < 3; c++) {
        std::string ck = Key(tama::kWearColorNames[c]);
        size_t p = rest.find(ck);
        if (p != std::string::npos) {
            color = c;
            rest.erase(p, ck.size());
            break;
        }
    }
    if (!rest.empty()) {
        // Spoken variants first, then the table ("cyber ears", "ears").
        static const struct {
            const char* word;
            int kind;
        } kAliases[] = {{"ears", 1}, {"badge", 5}, {"phones", 7}, {"headset", 7}, {"goggles", 0}};
        for (int k = 0; k < tama::kWearKinds && kind < 0; k++) {
            std::string kk = Key(tama::kWearKindNames[k]);
            if (kk == rest || (rest.size() >= 3 && (kk.find(rest) != std::string::npos ||
                                                    rest.find(kk) != std::string::npos))) {
                kind = k;
            }
        }
        for (const auto& a : kAliases) {
            if (kind < 0 && rest.find(a.word) != std::string::npos) {
                kind = a.kind;
            }
        }
        if (kind < 0 && color < 0) {
            int n = Number(query);
            if (n >= 1 && n <= tama::kWearables) {
                kind = (n - 1) / 3;
                color = (n - 1) % 3;
            }
        }
    }
    return kind >= 0;
}

}  // namespace tama_voice

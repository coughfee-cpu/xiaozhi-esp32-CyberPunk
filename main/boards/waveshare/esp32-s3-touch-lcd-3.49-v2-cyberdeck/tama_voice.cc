#include "tama_voice.h"

#include <cctype>
#include <cstdlib>

#include "tama_data.h"
#include "tama_tables.h"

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
    return MatchBy(query, tama::kMeals, [](int i) { return tama::MealInfo(i).name; });
}

int MatchSnack(const std::string& query) {
    return MatchBy(query, tama::kAllSnacks, [](int i) { return tama::SnackInfo(i).name; });
}

int MatchBackground(const std::string& query) {
    return MatchBy(query, tama::kRooms, [](int i) { return tama::RoomName(i); });
}

int MatchSupp(const std::string& query) {
    return MatchBy(query, tama::kSupps, [](int i) { return tama::kSuppTable[i].name; });
}

int MatchAccessory(const std::string& query) {
    const std::string q = Key(query);
    if (q.size() < 3) {
        return -1;
    }
    for (int k = 0; k < tama::kAccessories; k++) {
        const std::string kk = Key(tama::kAccTable[k].name);
        if (kk == q || kk.find(q) != std::string::npos || q.find(kk) != std::string::npos) {
            return tama::kWearables + k;
        }
    }
    static const struct {
        const char* word;
        int acc;
    } kAliases[] = {{"santa", 0}, {"christmas", 0}, {"party", 1}, {"lantern", 2}, {"witch", 4},
                    {"marigold", 5}, {"garland", 5}, {"shades", 6}, {"glasses", 6}, {"ribbon", 8}};
    for (const auto& a : kAliases) {
        if (q.find(a.word) != std::string::npos) {
            return tama::kWearables + a.acc;
        }
    }
    return -1;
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
    // "egg_3", "egg 3", "3", "#3", "third"
    static const char* const kOrdinals[tama::kEggTypes] = {"first", "second", "third", "fourth",
                                                           "fifth", "sixth", "seventh"};
    std::string digits;
    for (char c : q) {
        if (c >= '0' && c <= '9') digits.push_back(c);
    }
    if (digits.size() == 1 && (q == digits || q == "egg" + digits)) {
        int n = digits[0] - '0';
        return n >= 1 && n <= tama::kEggTypes ? n - 1 : -1;
    }
    for (int i = 0; i < tama::kEggTypes; i++) {
        if (q == kOrdinals[i] || q == std::string(kOrdinals[i]) + "egg") {
            return i;
        }
    }
    // Any word of the egg's name: neon / bio, chrome / core, plasma / ember, ...
    static const char* const kWords[tama::kEggTypes][2] = {
        {"neon", "bio"}, {"chrome", "core"}, {"plasma", "ember"}, {"tide", "circuit"},
        {"glitch", "void"}, {"solar", "prism"}, {"omega", "holo"}};
    for (int i = 0; i < tama::kEggTypes; i++) {
        for (const char* w : kWords[i]) {
            if (q.find(w) != std::string::npos) {
                return i;
            }
        }
    }
    return -1;
}

int MatchCup(const std::string& query) {
    const std::string q = Key(query);
    if (q.empty()) {
        return -1;
    }
    // Tag cups (2v2, PR #35) first: "tag masters" must not match "mega".
    if (q.find("tag") != std::string::npos) {
        return q.find("master") != std::string::npos ? tama::kCups + 1 : tama::kCups;
    }
    static const char* const kWords[tama::kCups] = {"rookie", "champion", "ultimate", "mega"};
    for (int i = 0; i < tama::kCups; i++) {
        if (q.find(kWords[i]) != std::string::npos) {
            return i;
        }
    }
    int n = Number(query);
    return n >= 1 && n <= tama::kCupsAll ? n - 1 : -1;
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

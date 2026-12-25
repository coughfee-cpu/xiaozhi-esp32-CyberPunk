#ifndef CYBERDECK_RPG_INDEX_H
#define CYBERDECK_RPG_INDEX_H

#include <cctype>
#include <cstring>

// /sdcard/rpg_assets/index.txt parser (Phase 4A, pure, host-tested).
// One asset per line: `id=relative/path.bin [left|right]`; `#` comments and
// blank lines are skipped. Ids are [a-z0-9_]; paths stay inside the asset
// folder (no "..", no leading '/').
namespace rpg::index {

enum class Facing : int { kUnset = -1, kRight = 0, kLeft = 1 };

struct Entry {
    char id[24];
    char path[64];
    Facing facing;
};

inline bool ParseLine(const char* line, Entry& out) {
    out.id[0] = out.path[0] = 0;
    out.facing = Facing::kUnset;
    while (*line == ' ' || *line == '\t') line++;
    if (*line == 0 || *line == '#' || *line == '\r' || *line == '\n') return false;
    int n = 0;
    while (*line != 0 && *line != '=') {
        const char c = static_cast<char>(tolower(static_cast<unsigned char>(*line)));
        if (!(isalnum(static_cast<unsigned char>(c)) || c == '_') || n >= static_cast<int>(sizeof(out.id)) - 1) return false;
        out.id[n++] = c;
        line++;
    }
    out.id[n] = 0;
    if (*line != '=' || n == 0) return false;
    line++;
    n = 0;
    while (*line != 0 && *line != ' ' && *line != '\t' && *line != '\r' && *line != '\n') {
        if (n >= static_cast<int>(sizeof(out.path)) - 1) return false;
        out.path[n++] = *line++;
    }
    out.path[n] = 0;
    if (n < 5 || out.path[0] == '/' || strstr(out.path, "..") != nullptr || strcmp(out.path + n - 4, ".bin") != 0) {
        return false;
    }
    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, "left", 4) == 0) {
        out.facing = Facing::kLeft;
    } else if (strncmp(line, "right", 5) == 0) {
        out.facing = Facing::kRight;
    }
    return true;
}

// Known ids: wpn_00..wpn_23, proj_00..proj_15, fx_exp_blue, fx_exp_org, the
// NPC asset ids in rpg_data.h (npc_*), bird_00.
constexpr int kMaxWeapons = 24;
constexpr int kMaxProjectiles = 16;

// "wpn_07" -> 7 for prefix "wpn_", else -1.
inline int Numbered(const char* id, const char* prefix, int max) {
    const size_t p = strlen(prefix);
    if (strncmp(id, prefix, p) != 0 || !isdigit(static_cast<unsigned char>(id[p])) ||
        !isdigit(static_cast<unsigned char>(id[p + 1])) || id[p + 2] != 0) {
        return -1;
    }
    const int v = (id[p] - '0') * 10 + (id[p + 1] - '0');
    return v < max ? v : -1;
}

}  // namespace rpg::index

#endif  // CYBERDECK_RPG_INDEX_H

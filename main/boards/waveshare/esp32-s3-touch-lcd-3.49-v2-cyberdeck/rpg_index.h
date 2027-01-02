#ifndef CYBERDECK_RPG_INDEX_H
#define CYBERDECK_RPG_INDEX_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "asset_state.h"
#include "rpg_asset_paths.h"
#include "rpg_data.h"
#include "rpg_loot_types.h"

// RPG v2 SD asset names (PR B, pure, host-tested). Every file is an RPGS v1
// sprite (rpg_sprite_bin.h) under /sdcard/rpg_assets/, optional: a missing or
// corrupt one means procedural art (docs/RPG_V2_ASSET_SPEC.md).
//
//   hero/h_novice.bin                Novice: job_tier 0 OR level < 10 (never
//                                    a class look before Lv 10)
//   hero/h_<van|str|cip|gho>_<1..3>.bin   the class chains' tiers; a missing
//                                    tier falls back to h_<cls>_0 (the class
//                                    base look)
//   items/w_<cls>_<001..100>.bin, items/c_<001..100>.bin  (rpg_loot_types.h)
//   mobs/mob_<region>_<n>.bin        kMobTable[region - 1][n - 1]; also
//                                    found as mobs/m_<NNN>.bin (NNN = slot)
//   npcs/npc_<key>.bin               kNpcRoleTable keys; also npcs/n_<NNN>.bin
//   maps/<zone id>.bin               640 x 150 RGB565 (raw or RPGS framed)
// Optional /sdcard/rpg_assets/index.txt (audit fix) renames any of them:
//   <canonical name>=<path under rpg_assets> [left|right]
//   mob_1_1=mobs/m_004.bin right
// and <folder>/facing.txt (left / right) sets a folder's art direction.
// A hero sprite is one frame, or a horizontal strip of square frames (w = k x h):
// 0 idle, 1-4 walk, 5 attack wind-up, 6 attack strike, 7 hurt (HeroFrameFor).
namespace rpg::index {

constexpr int kMaxHeroCandidates = 2;
// The level a class look needs (kTierLevel[1] = 10): below it the hero is a
// Novice on screen whatever the save's class / tier bytes say.
constexpr int kClassLookLevel = kTierLevel[1];
inline bool NoviceLook(PlayerClass cls, int tier, int level) {
    return tier <= 0 || cls == PlayerClass::kNovice || level < kClassLookLevel;
}

// The n-th file to try for a hero (n = 0 primary). False when there is no
// n-th candidate (buf emptied). A Novice look only ever uses h_novice.bin
// (missing = the procedural Novice, never a class sprite); a class look tries
// h_<cls>_<tier>, then h_<cls>_0.
inline bool HeroCandidate(PlayerClass cls, int tier, int level, int n, char* buf, size_t cap) {
    if (buf == nullptr || cap == 0) return false;
    buf[0] = 0;
    char rel[32];
    if (NoviceLook(cls, tier, level)) {
        if (n != 0) return false;
        snprintf(rel, sizeof(rel), "hero/h_novice.bin");
    } else {
        if (tier > 3 || n < 0 || n > 1) return false;
        snprintf(rel, sizeof(rel), "hero/h_%s_%d.bin", ClassOf(cls).key, n == 0 ? tier : 0);
    }
    return v2::AssetPath(buf, cap, rel);
}
// PR #77: which hero candidate to draw. The weaponless 8-frame motion strips
// (hero_strip_*.png -> h_novice / h_<cls>_0) carry the animation and take the
// weapon overlay by the hand; a single-frame class tier file (sliced from a
// tier sheet, which may have its weapon painted in) is only a fallback when no
// candidate is a full strip. A candidate still loading is chosen (the page
// holds the last drawn hero meanwhile) so a later one never flashes first.
constexpr int kHeroStripFrames = 8;
struct HeroCand {
    assets::LoadState state = assets::LoadState::kMissing;
    int frames = 0;  // FramesOf(w, h) once ready
};
inline int PickHeroCandidate(const HeroCand* c, int n) {
    int fallback = -1;
    for (int i = 0; i < n; i++) {
        if (c[i].state == assets::LoadState::kMissing) continue;
        if (c[i].state != assets::LoadState::kReady) return i;
        if (c[i].frames >= kHeroStripFrames) return i;
        if (fallback < 0) fallback = i;
    }
    return fallback;
}
inline bool HeroSpritePath(PlayerClass cls, int tier, int level, char* buf, size_t cap) {
    return HeroCandidate(cls, tier, level, 0, buf, cap);
}

inline bool MobSpritePath(int region, int n, char* buf, size_t cap) {
    if (buf != nullptr && cap != 0) buf[0] = 0;
    if (region < 1 || region > v2::kRegions || n < 1 || n > kMobsPerRegion) return false;
    char rel[24];
    snprintf(rel, sizeof(rel), "mobs/mob_%d_%d.bin", region, n);
    return v2::AssetPath(buf, cap, rel);
}

inline bool NpcSpritePath(int role_index, char* buf, size_t cap) {
    if (buf != nullptr && cap != 0) buf[0] = 0;
    if (role_index < 0 || role_index >= kNpcRoles) return false;
    char rel[32];
    snprintf(rel, sizeof(rel), "npcs/npc_%s.bin", kNpcRoleTable[role_index].key);
    return v2::AssetPath(buf, cap, rel);
}

// Square frames of a strip (1 for a single frame or an odd shape).
constexpr int FramesOf(int w, int h) { return h > 0 && w >= h && w % h == 0 ? w / h : 1; }

// PR C size caps per folder (RpgCache treats a bigger file as missing, so a
// stray oversized sheet can't eat the 320 KB sprite budget):
//   hero/  square frames <= 48 x 48, at most 8 in a strip (<= 384 x 48)
//   mobs/  square frames <= 64 x 64, at most 3 (idle | step | attack)
//   items/ 24 x 24 max (weapon / consumable icons)
//   npcs/  one frame, <= 32 wide x 48 tall
struct SpriteCap {
    int max_w, max_h, max_frames;
};
constexpr SpriteCap kHeroCap{48, 48, 8};
constexpr SpriteCap kMobCap{64, 64, 3};
constexpr SpriteCap kItemCap{24, 24, 1};
constexpr SpriteCap kNpcCap{32, 48, 1};
enum class AssetKind : uint8_t { kHero = 0, kMob, kItem, kNpc, kOther };
inline AssetKind KindOfPath(const char* path) {
    if (path == nullptr) return AssetKind::kOther;
    if (strstr(path, "/hero/") != nullptr) return AssetKind::kHero;
    if (strstr(path, "/mobs/") != nullptr) return AssetKind::kMob;
    if (strstr(path, "/items/") != nullptr) return AssetKind::kItem;
    if (strstr(path, "/npcs/") != nullptr) return AssetKind::kNpc;
    return AssetKind::kOther;
}
constexpr bool FitsCap(const SpriteCap& c, int w, int h) {
    if (w <= 0 || h <= 0 || h > c.max_h) return false;
    const int frames = FramesOf(w, h);
    if (frames > 1) return frames <= c.max_frames && h <= c.max_w;  // square frames of h x h
    return w <= c.max_w;
}
inline bool SpriteCapOk(const char* path, int w, int h) {
    switch (KindOfPath(path)) {
        case AssetKind::kHero: return FitsCap(kHeroCap, w, h);
        case AssetKind::kMob: return FitsCap(kMobCap, w, h);
        case AssetKind::kItem: return FitsCap(kItemCap, w, h);
        case AssetKind::kNpc: return FitsCap(kNpcCap, w, h);
        default: return true;
    }
}
// ---- audit fix: what else a canonical file may be called on the card.
// "mobs/mob_<r>_<n>.bin" -> "mobs/m_<NNN>.bin" (NNN = (r - 1) x 3 + n, 001..018);
// "npcs/npc_<key>.bin"   -> "npcs/n_<NNN>.bin" (NNN = role index + 1).
// `rel` is the path under rpg_assets. False = no numbered name.
inline bool NumberedName(const char* rel, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return false;
    out[0] = 0;
    if (rel == nullptr) return false;
    int r = 0, n = 0;
    char tail[8] = {};
    if (sscanf(rel, "mobs/mob_%d_%d.%7s", &r, &n, tail) == 3 && strcmp(tail, "bin") == 0) {
        if (r < 1 || r > v2::kRegions || n < 1 || n > kMobsPerRegion) return false;
        snprintf(out, cap, "mobs/m_%03d.bin", (r - 1) * kMobsPerRegion + n);
        return true;
    }
    if (strncmp(rel, "npcs/npc_", 9) == 0) {
        for (int i = 0; i < kNpcRoles; i++) {
            char want[40];
            snprintf(want, sizeof(want), "npcs/npc_%s.bin", kNpcRoleTable[i].key);
            if (strcmp(rel, want) == 0) {
                snprintf(out, cap, "npcs/n_%03d.bin", i + 1);
                return true;
            }
        }
    }
    return false;
}

// "<folder>/<name>.bin" -> "<name>" (the key index.txt uses). False if not that shape.
inline bool CanonicalKey(const char* rel, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return false;
    out[0] = 0;
    if (rel == nullptr) return false;
    const char* slash = strrchr(rel, '/');
    const char* name = slash != nullptr ? slash + 1 : rel;
    const char* dot = strrchr(name, '.');
    const size_t len = dot != nullptr ? static_cast<size_t>(dot - name) : strlen(name);
    if (len == 0 || len >= cap) return false;
    memcpy(out, name, len);
    out[len] = 0;
    return true;
}

// Art direction of a file: index.txt flag, else the folder's facing.txt,
// else the folder default. Heroes, mobs and NPCs are drawn facing RIGHT by
// default (like the procedural art and the weapon swing frames); item icons
// keep PR C's left default (the swing builder flips them to point right).
enum class FacingTag : int8_t { kUnset = -1, kRight = 0, kLeft = 1 };
// PR #72: item icons (weapons) point up-right like the user's sheets (handle
// bottom-left, tip top-right); they used to default left, so the swing frames
// flipped every weapon to point backwards.
inline bool DefaultFacesLeft(AssetKind k) { return k == AssetKind::kOther; }
inline bool FacesLeft(FacingTag file, FacingTag folder, AssetKind k) {
    if (file != FacingTag::kUnset) return file == FacingTag::kLeft;
    if (folder != FacingTag::kUnset) return folder == FacingTag::kLeft;
    return DefaultFacesLeft(k);
}
// facing.txt body -> tag (first word "left" / "right", case-insensitive).
inline FacingTag ParseFacingWord(const char* s) {
    if (s == nullptr) return FacingTag::kUnset;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || static_cast<unsigned char>(*s) == 0xEF ||
           static_cast<unsigned char>(*s) == 0xBB || static_cast<unsigned char>(*s) == 0xBF) {
        s++;
    }
    auto word = [&](const char* w) {
        size_t i = 0;
        for (; w[i] != 0; i++) {
            char c = s[i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            if (c != w[i]) return false;
        }
        const char e = s[i];
        return e == 0 || e == ' ' || e == '\t' || e == '\r' || e == '\n';
    };
    if (word("left")) return FacingTag::kLeft;
    if (word("right")) return FacingTag::kRight;
    return FacingTag::kUnset;
}

// ---- optional /sdcard/rpg_assets/index.txt: renames + facing per file.
// One "<key>=<path> [left|right]" per line; '#' comments, blank lines, a BOM
// and CR are ignored; the key may carry a folder / ".bin" ("mobs/mob_1_1.bin"
// = "mob_1_1"); the path is under rpg_assets (a leading "/sdcard/rpg_assets/"
// is stripped). Later lines win. Lines of Phase 4's index.txt (wpn_00=...,
// hero_00=...) are accepted and simply never asked for.
struct Alias {
    char key[24] = {};
    char rel[48] = {};
    FacingTag facing = FacingTag::kUnset;
};
struct AliasReport {
    int lines = 0, entries = 0, bad = 0, first_bad_line = 0;
    bool truncated = false;   // more entries than the table holds
};
class AliasTable {
public:
    AliasTable(Alias* storage, int capacity) : a_(storage), cap_(storage != nullptr ? capacity : 0) {}
    AliasReport Parse(const char* text, size_t len) {
        AliasReport rep;
        n_ = 0;
        if (text == nullptr) return rep;
        size_t i = 0;
        if (len >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
            static_cast<unsigned char>(text[2]) == 0xBF) {
            i = 3;
        }
        while (i < len) {
            size_t e = i;
            while (e < len && text[e] != '\n') e++;
            rep.lines++;
            ParseLine(text + i, e - i, rep);
            i = e + 1;
        }
        rep.entries = n_;
        return rep;
    }
    const Alias* Find(const char* key) const {
        if (key == nullptr) return nullptr;
        for (int i = n_ - 1; i >= 0; i--) {
            if (strcmp(a_[i].key, key) == 0) return &a_[i];
        }
        return nullptr;
    }
    int size() const { return n_; }

private:
    static bool Space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
    void ParseLine(const char* s, size_t n, AliasReport& rep) {
        while (n > 0 && Space(*s)) { s++; n--; }
        while (n > 0 && Space(s[n - 1])) n--;
        if (n == 0 || *s == '#') return;
        const char* eq = static_cast<const char*>(memchr(s, '=', n));
        if (eq == nullptr) return Bad(rep);
        // key: trim, drop a folder and ".bin"
        size_t kl = static_cast<size_t>(eq - s);
        while (kl > 0 && Space(s[kl - 1])) kl--;
        const char* k = s;
        for (size_t j = 0; j < kl; j++) {
            if (s[j] == '/' || s[j] == '\\') k = s + j + 1;
        }
        kl -= static_cast<size_t>(k - s);
        if (kl > 4 && memcmp(k + kl - 4, ".bin", 4) == 0) kl -= 4;
        // value: path, then an optional facing word
        const char* v = eq + 1;
        size_t vl = n - static_cast<size_t>(v - s);
        while (vl > 0 && Space(*v)) { v++; vl--; }
        size_t pl = 0;
        while (pl < vl && !Space(v[pl])) pl++;
        const char* rest = v + pl;
        size_t rl = vl - pl;
        while (rl > 0 && Space(*rest)) { rest++; rl--; }
        static constexpr char kRoot[] = "/sdcard/rpg_assets/";
        if (pl >= sizeof(kRoot) - 1 && memcmp(v, kRoot, sizeof(kRoot) - 1) == 0) {
            v += sizeof(kRoot) - 1;
            pl -= sizeof(kRoot) - 1;
        }
        Alias tmp;
        if (kl == 0 || kl >= sizeof(tmp.key) || pl == 0 || pl >= sizeof(tmp.rel) || *v == '/') return Bad(rep);
        for (size_t j = 0; j < pl; j++) {
            if (v[j] == '.' && j + 1 < pl && v[j + 1] == '.') return Bad(rep);  // no "../"
        }
        memcpy(tmp.key, k, kl);
        memcpy(tmp.rel, v, pl);
        for (char* c = tmp.rel; *c; c++) {
            if (*c == '\\') *c = '/';
        }
        if (rl > 0) {
            char word[8] = {};
            const size_t wl = rl < sizeof(word) - 1 ? rl : sizeof(word) - 1;
            memcpy(word, rest, wl);
            tmp.facing = ParseFacingWord(word);
            if (tmp.facing == FacingTag::kUnset) return Bad(rep);
        }
        if (n_ >= cap_) {
            rep.truncated = true;
            return;
        }
        a_[n_++] = tmp;
    }
    void Bad(AliasReport& rep) {
        rep.bad++;
        if (rep.first_bad_line == 0) rep.first_bad_line = rep.lines;
    }
    Alias* a_;
    int cap_;
    int n_ = 0;
};

// The n-th path (under rpg_assets) to try for a canonical file: n 0 the
// index.txt rename (if any), then the canonical name, then the numbered one.
// Duplicates are skipped. False = no n-th candidate.
inline bool FileCandidate(const char* rel, const AliasTable* aliases, int n, char* out, size_t cap,
                          FacingTag* tag = nullptr) {
    if (tag != nullptr) *tag = FacingTag::kUnset;
    if (out == nullptr || cap == 0 || rel == nullptr) return false;
    out[0] = 0;
    char list[3][48] = {};
    FacingTag tags[3] = {FacingTag::kUnset, FacingTag::kUnset, FacingTag::kUnset};
    int count = 0;
    char key[24];
    if (aliases != nullptr && CanonicalKey(rel, key, sizeof(key))) {
        if (const Alias* a = aliases->Find(key)) {
            snprintf(list[count], sizeof(list[count]), "%s", a->rel);
            tags[count++] = a->facing;
        }
    }
    auto add = [&](const char* p) {
        for (int i = 0; i < count; i++) {
            if (strcmp(list[i], p) == 0) return;
        }
        snprintf(list[count++], sizeof(list[0]), "%s", p);
    };
    add(rel);
    char num[40];
    if (NumberedName(rel, num, sizeof(num))) add(num);
    if (n < 0 || n >= count) return false;
    if (tag != nullptr) *tag = tags[n];
    return snprintf(out, cap, "%s", list[n]) < static_cast<int>(cap);
}

// ---- hero strip frames (audit fix: attacks show the hero's own frames).
// Layout: 0 idle, 1-4 walk, 5 attack wind-up, 6 attack strike, 7 hurt.
// Shorter strips degrade: no attack frames (< 6) = walk frame 1 while
// attacking (a stride reads as a lunge), one frame = frame 0 always.
enum class HeroAct : uint8_t { kIdle = 0, kWalk, kAttackWindup, kAttackStrike, kHurt };
constexpr int kHeroIdle = 0, kHeroWalkFirst = 1, kHeroWalkFrames = 4, kHeroAttack0 = 5, kHeroAttack1 = 6,
              kHeroHurt = 7;
constexpr int HeroFrameFor(int frames, HeroAct act, int walk_step) {
    if (frames <= 1) return 0;
    const int walk = frames - 1 < kHeroWalkFrames ? frames - 1 : kHeroWalkFrames;
    switch (act) {
        case HeroAct::kHurt:
            if (frames > kHeroHurt) return kHeroHurt;
            [[fallthrough]];
        case HeroAct::kAttackWindup:
        case HeroAct::kAttackStrike:
            if (frames > kHeroAttack0) {
                return act == HeroAct::kAttackStrike && frames > kHeroAttack1 ? kHeroAttack1 : kHeroAttack0;
            }
            return act == HeroAct::kHurt ? 0 : kHeroWalkFirst;
        case HeroAct::kWalk: return kHeroWalkFirst + ((walk_step % walk) + walk) % walk;
        default: return kHeroIdle;
    }
}

// "96x48 = 2 frames of 48x48 > hero max 8 frames of 48x48" (log text).
inline void DescribeCap(const char* path, int w, int h, char* out, size_t cap) {
    if (out == nullptr || cap == 0) return;
    SpriteCap c{0, 0, 0};
    const char* kind = "other";
    switch (KindOfPath(path)) {
        case AssetKind::kHero: c = kHeroCap; kind = "hero"; break;
        case AssetKind::kMob: c = kMobCap; kind = "mobs"; break;
        case AssetKind::kItem: c = kItemCap; kind = "items"; break;
        case AssetKind::kNpc: c = kNpcCap; kind = "npcs"; break;
        default: snprintf(out, cap, "%dx%d", w, h); return;
    }
    const int f = FramesOf(w, h);
    if (f > 1) {
        snprintf(out, cap, "%dx%d = %d frames of %dx%d, %s max %d frame(s) of %dx%d", w, h, f, h, h, kind,
                 c.max_frames, c.max_w, c.max_h);
    } else {
        snprintf(out, cap, "%dx%d (1 frame), %s max %d frame(s) of %dx%d", w, h, kind, c.max_frames, c.max_w,
                 c.max_h);
    }
}

// Worst case PSRAM per map (cache keeps RGB565 only: w x h x 2 bytes): the
// hero strip + the weapon + a region's 3 mob strips, or + the 10 NPCs of a
// safe zone. Both stay under kMapSpriteBudget, itself inside the 320 KB cache.
constexpr size_t CapBytes(const SpriteCap& c) {
    return static_cast<size_t>(c.max_w) * c.max_frames * c.max_h * 2;
}
constexpr size_t kMapSpriteBudget = 200 * 1024;
constexpr size_t kWorstHuntMapBytes = CapBytes(kHeroCap) + CapBytes(kItemCap) + kMobsPerRegion * CapBytes(kMobCap);
constexpr size_t kWorstSafeMapBytes = CapBytes(kHeroCap) + CapBytes(kItemCap) + kNpcRoles * CapBytes(kNpcCap);
static_assert(kWorstHuntMapBytes <= kMapSpriteBudget && kWorstSafeMapBytes <= kMapSpriteBudget,
              "per-map sprites fit 200 KB");

}  // namespace rpg::index

#endif  // CYBERDECK_RPG_INDEX_H

// SD asset load states and the "no fallback flash" policy (PR #46), pure C++
// (host-tested by scripts/tests/test_cyberdeck_assets_power.py).
//
// A page used to draw the built-in / procedural art while the SD art was
// still loading, then swap to the SD art a moment later: on boot, on the
// first TAMA / RPG visit and on every new encounter the original sprite
// flashed up first. Now each asset has an explicit state and the built-in art
// is drawn only once the SD art is confirmed missing:
//   kUnloaded  nothing asked for yet           -> hold (blank / previous)
//   kLoading   a loader is reading the card    -> hold (blank / previous)
//   kReady     SD art in PSRAM                 -> draw it
//   kMissing   no card, no file, bad file      -> built-in art
#pragma once

#include <cstdint>

namespace assets {

enum class LoadState : uint8_t { kUnloaded = 0, kLoading, kReady, kMissing };

enum class Show : uint8_t {
    kSd = 0,     // draw the SD art
    kHold,       // keep the previous frame (same actor, a new pose / stage still loading)
    kBlank,      // draw nothing for this actor yet (never the built-in art)
    kBuiltIn,    // SD art confirmed missing: built-in / procedural art
};

// What to draw for one actor. `have_previous` = a frame of this actor was
// already drawn from the SD art (e.g. the pet before it evolved).
constexpr Show Decide(LoadState state, bool have_previous) {
    return state == LoadState::kReady     ? Show::kSd
           : state == LoadState::kMissing ? Show::kBuiltIn
           : have_previous                ? Show::kHold
                                          : Show::kBlank;
}

constexpr const char* StateName(LoadState s) {
    return s == LoadState::kUnloaded  ? "unloaded"
           : s == LoadState::kLoading ? "loading"
           : s == LoadState::kReady   ? "ready"
                                      : "missing";
}

// ---- Two-tier preload (TamaCache / RpgCache loader tasks).
// Tier 1 runs first, right after the SD mount: the items the first screen
// needs (the active pet's frame set + its /sdcard/tama/pet sheet, the active
// RPG hero strip + the equipped weapon icon). The loader waits for the game
// to say which pet / hero is active, but never longer than kTier1CapMs: a
// slow or missing card must never hold anything up. Tier 2 (everything else:
// rooms, food, shots, other species sheets, NPC / enemy strips, maps) follows
// at idle priority.
constexpr int kTier1CapMs = 1500;
constexpr int kTier1PollMs = 20;

enum class Tier1 : uint8_t {
    kWait = 0,   // keep waiting for the active pet / hero to be known
    kGo,         // load the Tier 1 items now
    kTimedOut,   // cap reached: go on with whatever is known (maybe nothing)
};

// `known` = the game told the loader which item is active.
constexpr Tier1 Tier1Step(bool known, int elapsed_ms) {
    return known ? Tier1::kGo : elapsed_ms >= kTier1CapMs ? Tier1::kTimedOut : Tier1::kWait;
}

// Order of the loader's jobs. Tier 1 items always come before any Tier 2
// item, whatever was requested in the meantime.
enum class Job : uint8_t {
    kIndex = 0,        // one directory / index.txt scan (cached for every later lookup)
    kPetFrames,        // Tier 1: the active pet's /sdcard/tama_sprites frame set
    kPetSheet,         // Tier 1: the active pet's /sdcard/tama/pet sheet
    kHeroStrip,        // Tier 1: the active RPG job's hero strip
    kWeaponIcon,       // Tier 1: the equipped weapon icon
    kTier2,            // marker: everything after this is Tier 2
    kRooms,
    kFood,
    kShots,
    kSheets,           // the other species' /sdcard/tama/pet sheets
    kFoeWarm,          // the next likely foe's frame set (encounter warm-up)
    kNpcEnemy,         // RPG NPC / enemy / boss strips, maps, effects
    kJobs,
};

constexpr bool IsTier1(Job j) { return j > Job::kIndex && j < Job::kTier2; }

// The whole loader order: index scan, Tier 1, then Tier 2.
constexpr Job kPreloadOrder[] = {Job::kIndex,  Job::kPetFrames, Job::kPetSheet, Job::kHeroStrip,
                                 Job::kWeaponIcon, Job::kRooms, Job::kFood,     Job::kShots,
                                 Job::kSheets, Job::kFoeWarm,   Job::kNpcEnemy};
constexpr int kPreloadJobs = static_cast<int>(sizeof(kPreloadOrder) / sizeof(kPreloadOrder[0]));

// Staging buffer for SD reads: one fread per image of up to this many bytes
// (FAT32 + SDMMC are much faster in large reads than in 64-byte rows).
constexpr int kReadChunkBytes = 16 * 1024;

// ---- Optional per-species pack: /sdcard/tama_sprites/<id>/pack.bin
// (tools/convert_tama_sprites.py --pack, on by default). One file instead of
// up to 18 frame files + shot.bin: FAT32 spends a directory walk on every
// fopen, a missing frame included, so a frame set took ~19 opens. Layout
// (little endian):
//   "TPK1"  u16 frame_w (32)  u16 frame_h (32)  u32 mask
//   then one frame_w x frame_h RGB565 image per set bit 0..23 (pose order),
//   then a 16 x 16 shot if bit 31 is set.
// The individual .bin files stay supported; pack.bin wins when both exist.
constexpr uint32_t kPackShotBit = 1u << 31;
constexpr int kPackHeader = 12;

struct PackInfo {
    int frame_w = 0, frame_h = 0;
    uint32_t mask = 0;
    int frames = 0;          // set bits below 24
    bool shot = false;
    uint32_t bytes = 0;      // payload after the header
};

inline bool ParsePackHeader(const uint8_t* h, uint32_t len, int want_w, int want_h, int max_frames, int shot_px,
                            PackInfo& out) {
    out = PackInfo{};
    if (h == nullptr || len < static_cast<uint32_t>(kPackHeader) || h[0] != 'T' || h[1] != 'P' || h[2] != 'K' ||
        h[3] != '1') {
        return false;
    }
    out.frame_w = h[4] | (h[5] << 8);
    out.frame_h = h[6] | (h[7] << 8);
    out.mask = static_cast<uint32_t>(h[8]) | (static_cast<uint32_t>(h[9]) << 8) |
               (static_cast<uint32_t>(h[10]) << 16) | (static_cast<uint32_t>(h[11]) << 24);
    if (out.frame_w != want_w || out.frame_h != want_h) {
        return false;
    }
    const uint32_t frames_mask = max_frames >= 24 ? 0xFFFFFFu : ((1u << max_frames) - 1u);
    if ((out.mask & ~(frames_mask | kPackShotBit)) != 0) {
        return false;  // a frame this firmware doesn't know
    }
    out.frames = __builtin_popcount(out.mask & frames_mask);
    out.shot = (out.mask & kPackShotBit) != 0;
    out.bytes = static_cast<uint32_t>(out.frames) * want_w * want_h * 2 + (out.shot ? shot_px * 2u : 0u);
    return true;
}

}  // namespace assets

#ifndef CYBERDECK_RPG_SPRITE_CACHE_H
#define CYBERDECK_RPG_SPRITE_CACHE_H

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "asset_state.h"
#include "rpg_asset_paths.h"

// [ RPG ] v2 bounded sprite cache core (PR B). Pure C++, no heap of its own
// (host-tested by test_cyberdeck_rpg.py): a fixed table of kSlots SD paths
// with load states (asset_state.h), an LRU clock and a byte budget. The
// device wrapper (RpgCache) owns the PSRAM pixel buffers, the mutex and the
// loader task; this class only decides what to load, what to keep and what to
// free (through the FreeFn the wrapper passes in).
//   - Request(path, now, priority) finds or queues a path and touches it.
//   - A slot used within kKeepMs is never evicted, so every pointer the page
//     fetched for the frame it is composing stays valid.
//   - Commit() keeps used_bytes() <= kBudgetBytes by evicting the least
//     recently used ready slots; a sprite that still doesn't fit is dropped
//     (missing -> procedural art).
//   - Resolve() (audit fix): the page never keeps a pixel pointer between
//     frames. It keeps the PATH of the image it drew last (`held`) and asks
//     again every compose: a ready entry is touched and drawn; while the
//     wanted path loads, the held path is drawn only if it is still resident
//     (Peek touches it, so it can't be evicted under the page); an evicted
//     held entry is dropped, never drawn.
namespace rpg::cache {

constexpr int kSlots = 32;
constexpr size_t kBudgetBytes = 320 * 1024;  // RGB565 sprites (the map has its own 192,000-byte buffer)
constexpr uint32_t kKeepMs = 500;

struct Slot {
    char path[v2::kPathMax] = {};
    assets::LoadState state = assets::LoadState::kUnloaded;
    bool priority = false;        // Tier 1 (hero, equipped weapon): loaded first
    uint16_t w = 0, h = 0;
    bool faces_left = false;      // art direction (index.txt / facing.txt / folder default)
    uint16_t* px = nullptr;       // owned by the wrapper (PSRAM)
    uint32_t bytes = 0;
    uint32_t last_use = 0;
    uint32_t queued = 0;          // request order (oldest first)
    bool used() const { return path[0] != 0; }
};

class SlotTable {
public:
    using FreeFn = void (*)(void* ctx, uint16_t* px);
    explicit SlotTable(FreeFn free_fn = nullptr, void* ctx = nullptr) : free_(free_fn), ctx_(ctx) {}

    // Find or queue `path`. -1 when the path is too long or every slot is in
    // use by something touched in the last kKeepMs.
    int Request(const char* path, uint32_t now, bool priority) {
        if (path == nullptr || path[0] == 0 || strlen(path) >= sizeof(Slot::path)) return -1;
        int i = Find(path);
        if (i < 0) {
            i = Claim(now);
            if (i < 0) return -1;
            Slot& s = slots_[i];
            strncpy(s.path, path, sizeof(s.path) - 1);
            s.state = assets::LoadState::kUnloaded;
            s.queued = ++serial_;
        }
        Slot& s = slots_[i];
        s.last_use = now;
        if (priority) s.priority = true;
        return i;
    }
    const Slot* Get(int i) const { return i >= 0 && i < kSlots && slots_[i].used() ? &slots_[i] : nullptr; }
    assets::LoadState StateOf(const char* path) const {
        const int i = Find(path);
        return i < 0 ? assets::LoadState::kUnloaded : slots_[i].state;
    }
    // A ready entry for `path`, touched so it stays resident; -1 when it is
    // absent or not ready. Never queues a load.
    int Peek(const char* path, uint32_t now) {
        if (path == nullptr || path[0] == 0) return -1;
        const int i = Find(path);
        if (i < 0 || slots_[i].state != assets::LoadState::kReady) return -1;
        slots_[i].last_use = now;
        return i;
    }
    // The slot to draw for `want` this frame, or -1 (procedural / nothing).
    // `held` (held_size bytes) is the path drawn last time: updated to `want`
    // once it is ready, cleared when `want` is missing or the held entry is
    // gone. Only index / pointer reads of the returned slot are valid, and
    // only until the caller releases the wrapper's lock.
    int Resolve(const char* want, char* held, size_t held_size, uint32_t now, bool priority) {
        const int i = Request(want, now, priority);
        const Slot* s = Get(i);
        if (s != nullptr && s->state == assets::LoadState::kReady) {
            if (held != nullptr && held_size > 0) {
                strncpy(held, want, held_size - 1);
                held[held_size - 1] = 0;
            }
            return i;
        }
        if (held == nullptr || held_size == 0) return -1;
        if (s != nullptr && s->state == assets::LoadState::kMissing) {
            held[0] = 0;  // confirmed missing: procedural art, no stale frame
            return -1;
        }
        // Loading, queued or the table is busy: the previous image, if resident.
        if (held[0] != 0 && (want == nullptr || strcmp(held, want) != 0)) {
            const int h = Peek(held, now);
            if (h >= 0) return h;
        }
        held[0] = 0;
        return -1;
    }
    int Find(const char* path) const {
        for (int i = 0; i < kSlots; i++) {
            if (slots_[i].used() && strcmp(slots_[i].path, path) == 0) return i;
        }
        return -1;
    }

    // Loader: the next path to read (priority first, then the oldest request),
    // marked loading; -1 when nothing waits.
    int NextToLoad() {
        int best = -1;
        for (int i = 0; i < kSlots; i++) {
            const Slot& s = slots_[i];
            if (!s.used() || s.state != assets::LoadState::kUnloaded) continue;
            if (best < 0 || (s.priority && !slots_[best].priority) ||
                (s.priority == slots_[best].priority && s.queued < slots_[best].queued)) {
                best = i;
            }
        }
        if (best >= 0) slots_[best].state = assets::LoadState::kLoading;
        return best;
    }
    // Loader finished reading slot i into px (w x h RGB565). False: it didn't
    // fit the budget (the caller frees px; the slot reads missing).
    bool Commit(int i, uint16_t* px, int w, int h, uint32_t now, bool faces_left = false) {
        if (i < 0 || i >= kSlots || !slots_[i].used()) return false;
        const uint32_t bytes = static_cast<uint32_t>(w) * static_cast<uint32_t>(h) * 2u;
        while (used_ + bytes > kBudgetBytes) {
            const int v = Victim(now, i);
            if (v < 0) break;
            Evict(v);
        }
        Slot& s = slots_[i];
        if (used_ + bytes > kBudgetBytes || px == nullptr) {
            s.state = assets::LoadState::kMissing;
            over_budget_++;
            return false;
        }
        s.px = px;
        s.w = static_cast<uint16_t>(w);
        s.h = static_cast<uint16_t>(h);
        s.faces_left = faces_left;
        s.bytes = bytes;
        s.state = assets::LoadState::kReady;
        used_ += bytes;
        loaded_++;
        return true;
    }
    void Fail(int i) {
        if (i >= 0 && i < kSlots && slots_[i].used()) slots_[i].state = assets::LoadState::kMissing;
        failed_++;
    }

    size_t used_bytes() const { return used_; }
    int loaded() const { return loaded_; }
    int failed() const { return failed_; }
    int evictions() const { return evictions_; }
    int over_budget() const { return over_budget_; }
    int ready_count() const {
        int n = 0;
        for (const Slot& s : slots_) n += s.state == assets::LoadState::kReady ? 1 : 0;
        return n;
    }

private:
    bool Evictable(const Slot& s, uint32_t now) const {
        return s.used() && s.state != assets::LoadState::kLoading && s.last_use + kKeepMs <= now;
    }
    int Victim(uint32_t now, int keep) const {
        int best = -1;
        for (int i = 0; i < kSlots; i++) {
            const Slot& s = slots_[i];
            if (i == keep || s.state != assets::LoadState::kReady || !Evictable(s, now)) continue;
            if (best < 0 || s.last_use < slots_[best].last_use) best = i;
        }
        return best;
    }
    int Claim(uint32_t now) {
        int best = -1;
        for (int i = 0; i < kSlots; i++) {
            if (!slots_[i].used()) return i;
            if (!Evictable(slots_[i], now)) continue;
            if (best < 0 || slots_[i].last_use < slots_[best].last_use) best = i;
        }
        if (best >= 0) Evict(best);
        return best;
    }
    void Evict(int i) {
        Slot& s = slots_[i];
        if (s.px != nullptr) {
            if (free_ != nullptr) free_(ctx_, s.px);
            used_ -= s.bytes;
        }
        s = Slot{};
        evictions_++;
    }

    Slot slots_[kSlots];
    FreeFn free_;
    void* ctx_;
    size_t used_ = 0;
    uint32_t serial_ = 0;
    int loaded_ = 0, failed_ = 0, evictions_ = 0, over_budget_ = 0;
};

// RPGS pixels + mask -> the renderers' colour-key format: transparent pixels
// become `key`, an opaque pixel that happens to equal `key` moves one step.
inline void ApplyMask(uint16_t* px, const uint8_t* mask, size_t count, uint16_t key) {
    for (size_t i = 0; i < count; i++) {
        const bool opaque = (mask[i >> 3] & (0x80u >> (i & 7))) != 0;
        if (!opaque) {
            px[i] = key;
        } else if (px[i] == key) {
            px[i] = static_cast<uint16_t>(key ^ 0x0001);
        }
    }
}

// PR D.1: alpha summary of one sprite frame for `UI diag: RPG hero`.
// `opaque` = drawn pixels; `holes` = key pixels enclosed on all four sides:
// inside both their row's and their column's drawn span (see-through holes in
// the body, like PR #78's washed-out hero whose dark clothing the slicer keyed
// out). The gap between the legs isn't counted: nothing is drawn below it.
struct AlphaStats {
    int opaque = 0;
    int holes = 0;
};
constexpr int kAlphaMaxW = 128;
inline AlphaStats FrameAlpha(const uint16_t* px, int stride, int x0, int w, int h, uint16_t key) {
    AlphaStats st;
    if (px == nullptr || w <= 0 || h <= 0 || w > kAlphaMaxW) return st;
    int16_t top[kAlphaMaxW], bottom[kAlphaMaxW];
    for (int x = 0; x < w; x++) top[x] = bottom[x] = -1;
    for (int y = 0; y < h; y++) {
        const uint16_t* row = px + y * stride + x0;
        for (int x = 0; x < w; x++) {
            if (row[x] == key) continue;
            if (top[x] < 0) top[x] = static_cast<int16_t>(y);
            bottom[x] = static_cast<int16_t>(y);
            st.opaque++;
        }
    }
    for (int y = 0; y < h; y++) {
        const uint16_t* row = px + y * stride + x0;
        int first = -1, last = -1;
        for (int x = 0; x < w; x++) {
            if (row[x] != key) {
                if (first < 0) first = x;
                last = x;
            }
        }
        for (int x = first + 1; first >= 0 && x < last; x++) {
            if (row[x] == key && y > top[x] && y < bottom[x]) st.holes++;
        }
    }
    return st;
}

}  // namespace rpg::cache

#endif  // CYBERDECK_RPG_SPRITE_CACHE_H

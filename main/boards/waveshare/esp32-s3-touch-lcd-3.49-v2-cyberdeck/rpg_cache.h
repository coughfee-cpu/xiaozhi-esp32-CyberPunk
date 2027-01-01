#ifndef CYBERDECK_RPG_CACHE_H
#define CYBERDECK_RPG_CACHE_H

#include <atomic>
#include <cstdint>
#include <mutex>

#include "asset_state.h"
#include "rpg_sprite_cache.h"

// [ RPG ] v2 SD art (PR B): RPGS v1 sprites from /sdcard/rpg_assets/ (names in
// rpg_index.h) in a bounded PSRAM cache (rpg_sprite_cache.h: kSlots paths,
// kBudgetBytes of pixels, LRU), plus ONE 640 x 150 map backdrop buffer
// (192,000 bytes, re-read row by row with MapReader on a zone change). A
// low-priority loader task does every fopen; the page only asks and reads:
//   auto hold = RpgCache::GetInstance().Hold();   // around a compose
//   cache.Sprite(path, priority, &img)            // state + pixels when ready
// Missing / corrupt files read kMissing (procedural art); a file still loading
// reads kUnloaded / kLoading (the page holds the previous frame or blank,
// rule 35). No card: everything is kMissing at once.
class RpgCache {
public:
    static RpgCache& GetInstance() {
        static RpgCache instance;
        return instance;
    }

    struct Image {
        const uint16_t* px = nullptr;
        int w = 0, h = 0;
        bool faces_left = true;   // PR #46: SD sheets face left unless converted otherwise
        bool ok() const { return px != nullptr; }
    };

    // LateInitialize(), after SdVoice::Mount(). Starts the loader task, which
    // queues Tier 1 (the saved hero + equipped weapon) once RpgGame loaded
    // (<= 1.5 s), then serves the page's requests.
    void StartPreload(bool sd_mounted);
    // Tier 1 settled (or no card): the page stops drawing LOADING.
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    std::unique_lock<std::mutex> Hold() { return std::unique_lock<std::mutex>(mutex_); }

    // Under Hold(). Touches the entry and wakes the loader when it must read it.
    assets::LoadState Sprite(const char* path, bool priority, Image* out);
    // Under Hold(). What to draw for `path` this compose (audit fix, no
    // dangling pointers): `held` is the caller's path buffer of the image it
    // drew last (rpg::cache::SlotTable::Resolve). False = draw the procedural
    // art. The pixels are valid only until Hold() is released: fetch again
    // every compose, never keep `out` across frames.
    bool SpriteHeld(const char* path, bool priority, char* held, size_t held_size, Image* out);
    // The active map backdrop (zone index); under Hold().
    assets::LoadState Map(int zone, Image* out);

    // Status (any task).
    int tier1_ms() const { return tier1_ms_; }
    int loaded() const { return loaded_.load(); }
    int failed() const { return failed_.load(); }
    int used_kb() const { return used_kb_.load(); }
    bool sd() const { return sd_; }

private:
    RpgCache();
    void LoaderTask();
    void LoadSlot(int slot, const char* path);
    void LoadMap(int zone);
    void Wake();
    uint32_t NowMs() const;

    std::mutex mutex_;
    rpg::cache::SlotTable table_;
    std::atomic<bool> ready_{false};
    bool started_ = false;
    bool sd_ = false;
    void* task_ = nullptr;          // TaskHandle_t
    int tier1_ms_ = -1;
    std::atomic<int> loaded_{0};
    std::atomic<int> failed_{0};
    std::atomic<int> used_kb_{0};
    // Map backdrop: one buffer, re-used for every zone.
    uint16_t* map_px_ = nullptr;
    int map_zone_ = -1;             // zone whose pixels map_px_ holds
    int map_want_ = -1;             // zone the page asks for
    assets::LoadState map_state_ = assets::LoadState::kUnloaded;
};

#endif  // CYBERDECK_RPG_CACHE_H

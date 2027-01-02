#ifndef CYBERDECK_RPG_CACHE_H
#define CYBERDECK_RPG_CACHE_H

#include <atomic>
#include <cstdint>
#include <mutex>

#include "asset_state.h"
#include "rpg_ui_kit.h"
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
        bool faces_left = false;  // audit fix: per file (index.txt), per folder (facing.txt), else
                                  // hero / mobs / npcs right, items left (index::FacesLeft)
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
    // Under Hold(). PR #74: the load state of `path` without touching it
    // (kMissing with no card).
    assets::LoadState StateOf(const char* path) const {
        return sd_ ? table_.StateOf(path) : assets::LoadState::kMissing;
    }
    // The active map backdrop (zone index); under Hold().
    assets::LoadState Map(int zone, Image* out);
    // Under Hold(). PR #72: the wanted zone's map file was found on the card
    // and is streaming in (the page keeps the view dark, no procedural flash).
    bool MapFound() const { return map_found_; }
    // PR #72: the card is busy with RPG art that is on screen next (Tier 1 or
    // a map stream): SaveMirror waits (bounded) so its writes don't share
    // the SD bus with it. Any task.
    bool busy() const { return busy_.load(std::memory_order_relaxed); }

    // Status (any task).
    int tier1_ms() const { return tier1_ms_; }
    int loaded() const { return loaded_.load(); }
    int failed() const { return failed_.load(); }
    int used_kb() const { return used_kb_.load(); }
    bool sd() const { return sd_; }
    // Audit fix: SD art outcome since boot (UI frame line on the RPG tab):
    // files missing under every name, files rejected (bad header / size cap),
    // the current map's state and index.txt entries.
    int missing() const { return missing_.load(); }
    int rejected() const { return rejected_.load(); }
    int aliases() const { return alias_count_; }
    // "sd", "framed", "missing", "bad", "loading", "none"
    const char* map_text() const;

    // PR D: the optional UI kit (rpg_ui_kit.h, ui/*.bin). Loaded once after
    // Tier 1 into its own PSRAM buffers (never evicted, never rewritten once
    // published), so any task may read it without Hold(). nullptr = not on
    // the card / rejected / still loading: draw the built-in art.
    const Image* Ui(int id) const;
    bool ui_done() const { return ui_done_.load(std::memory_order_acquire); }
    int ui_loaded() const { return ui_loaded_; }

private:
    RpgCache();
    void LoaderTask();
    void LoadSlot(int slot, const char* path);
    void LoadMap(int zone);
    void LoadIndex();   // index.txt + <folder>/facing.txt, once, on the loader task
    void LoadUiKit();   // PR D: ui/*.bin, once, after Tier 1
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
    std::atomic<int> missing_{0};
    std::atomic<int> rejected_{0};
    std::atomic<int> map_result_{0};   // MapResult
    // index.txt renames (PSRAM, written once by the loader before any slot
    // loads, then read-only) and the folders' facing.txt tags.
    void* alias_storage_ = nullptr;     // rpg::index::Alias[kMaxAliases]
    void* alias_table_ = nullptr;       // rpg::index::AliasTable
    int alias_count_ = 0;
    int8_t folder_facing_[5] = {-1, -1, -1, -1, -1};   // by rpg::index::AssetKind
    // Map backdrop: one buffer, re-used for every zone.
    uint16_t* map_px_ = nullptr;
    int map_zone_ = -1;             // zone whose pixels map_px_ holds
    int map_want_ = -1;             // zone the page asks for
    assets::LoadState map_state_ = assets::LoadState::kUnloaded;
    bool map_found_ = false;        // map_want_'s file opened, rows streaming
    std::atomic<bool> busy_{false};
    Image ui_[rpg::uikit::kCount];
    std::atomic<bool> ui_done_{false};
    int ui_loaded_ = 0;
};

#endif  // CYBERDECK_RPG_CACHE_H

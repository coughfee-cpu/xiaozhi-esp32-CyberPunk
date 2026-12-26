#ifndef CYBERDECK_RPG_CACHE_H
#define CYBERDECK_RPG_CACHE_H

#include <atomic>
#include <cstdint>

#include "rpg_index.h"
#include "rpg_types.h"

// Optional [ RPG ] SD art (Phase 4A; hero / enemy strips Phase 4B): /sdcard/rpg_assets/ (index.txt, written
// by scripts/convert_rpg_sprites.py) and /sdcard/maps/zone_<1..5>.bin are
// read ONCE into PSRAM by a background task started after the SD mount. The
// page only reads the published buffers after ready(); nothing here is ever
// called from an LVGL callback before that, and nothing is ever freed.
class RpgCache {
public:
    static RpgCache& GetInstance() {
        static RpgCache instance;
        return instance;
    }

    struct Image {
        const uint16_t* px = nullptr;
        int w = 0, h = 0;
        bool faces_left = false;
        bool ok() const { return px != nullptr; }
    };

    // LateInitialize(), after SdVoice::Mount(). sd_mounted false: ready at once,
    // every asset missing (procedural art). PR #46: index.txt is read once,
    // Tier 1 (active hero strip + equipped weapon icon) loads before Tier 2.
    void StartPreload(bool sd_mounted);
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    int files() const { return files_; }
    int tier1_ms() const { return tier1_ms_; }
    int tier2_ms() const { return tier2_ms_; }

    // Valid after ready(); empty Image when the card has no override.
    const Image& weapon(int kind) const;      // 24 x 24
    const Image& projectile(int kind) const;  // 16 x 16
    const Image& explosion(bool blue) const;  // n x 32 frames side by side
    const Image& npc(int npc) const;          // 96 x 32 (idle | walk0 | walk1)
    const Image& bird() const;                // 96 x 32 strip, same layout
    const Image& map(int zone) const;         // w x kMapH mid layer
    // Phase 4B: hero strip for a job (n x 32, HeroPose order), enemy strip
    // (96 x 32: idle | step | telegraph). Empty: procedural art.
    const Image& hero(int job) const;
    const Image& enemy(int foe) const;
    int hero_count() const { return hero_files_; }
    int enemy_count() const { return enemy_files_; }

private:
    RpgCache() = default;
    void Load();
    void LoadEntry(const rpg::index::Entry& e);
    static bool IsTier1(const rpg::index::Entry& e, int job, int weapon);
    static bool LoadImage(const char* path, Image& out, int max_w, int max_h, int need_w, int need_h);

    std::atomic<bool> ready_{false};
    bool started_ = false;
    int files_ = 0;
    int tier1_ms_ = -1;
    int tier2_ms_ = -1;
    Image weapons_[rpg::index::kMaxWeapons];
    Image projectiles_[rpg::index::kMaxProjectiles];
    Image fx_[2];
    Image npcs_[rpg::kNpcKinds];
    Image bird_;
    Image maps_[rpg::kZones];
    Image heroes_[rpg::kJobs];
    Image hero_all_;
    Image enemies_[rpg::kFoeKinds];
    int hero_files_ = 0;
    int enemy_files_ = 0;
    Image empty_;
};

#endif  // CYBERDECK_RPG_CACHE_H

#ifndef CYBERDECK_TAMA_CACHE_H
#define CYBERDECK_TAMA_CACHE_H

#include <atomic>
#include <cstdint>

#include "tama_art.h"
#include "tama_data.h"

// Optional /sdcard/tama/ art, read once into PSRAM by a background task so the
// LVGL thread never touches the 1-bit SDMMC card (a 400 x 116 room is ~93 KB:
// tens of milliseconds over SDMMC). Only files present on the card take memory;
// a nullptr getter means "no SD file: draw the built-in procedural art".
//
// Readers check ready() first. The loader writes every slot before it
// publishes ready (release / acquire), and nothing changes after that.
class TamaCache {
public:
    static TamaCache& GetInstance() {
        static TamaCache instance;
        return instance;
    }

    // After the SD card is mounted (CyberdeckBoard::LateInitialize). Once only.
    void StartPreload();
    bool ready() const { return ready_.load(std::memory_order_acquire); }

    // 32 x 32 frame (0 / 1) of species `local` of egg `egg`.
    const uint16_t* pet(int egg, int local, int frame) const;
    const uint16_t* wear(int index) const;        // 32 x 32
    const uint16_t* background(int index) const;  // kHabitatW x kHabitatH
    const uint16_t* food(int icon) const;         // kFoodSize x kFoodSize

    // "TMA1" w h + RGB565 LE (see tama_art.h). Reads `w` x `h` into `dst`, or
    // splits a 2w x h sheet into dst / dst2 when dst2 is given.
    static bool LoadBin(const char* path, uint16_t* dst, uint16_t* dst2, int w, int h);

private:
    TamaCache() = default;
    void Load();

    static constexpr int kPets = tama::kSpeciesTotal;
    std::atomic<bool> ready_{false};
    bool started_ = false;
    uint16_t* pets_[kPets][2] = {};
    uint16_t* wear_[tama::kWearables] = {};
    uint16_t* bg_[tama::kBackgrounds] = {};
    uint16_t* food_[tama::kFoodIcons] = {};
};

#endif  // CYBERDECK_TAMA_CACHE_H

#ifndef CYBERDECK_TAMA_CACHE_H
#define CYBERDECK_TAMA_CACHE_H

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "asset_state.h"
#include "sprite_pose.h"
#include "tama_art.h"
#include "tama_data.h"

// Optional /sdcard/tama/ art, read into PSRAM by a background task so the
// LVGL thread never touches the 1-bit SDMMC card (a 400 x 116 room is ~93 KB:
// tens of milliseconds over SDMMC). Only files present on the card take memory.
//
// PR #46: every asset has a load state (asset_state.h). A nullptr getter used
// to mean "draw the built-in art", also while the card was still being read,
// so the original sprite flashed up before the SD art. Now the page asks the
// state: kLoading -> hold the previous frame / draw nothing; kMissing -> the
// built-in art. The loader runs in two tiers: Tier 1 (one directory scan, then
// the active pet's frame set + /sdcard/tama/pet sheet, waiting for TamaGame
// at most assets::kTier1CapMs), then Tier 2 (rooms, food, shots, the other
// sheets, SD tables) at idle priority. Each published buffer is written
// before its state flips (release / acquire) and never changes after that.
class TamaCache {
public:
    static TamaCache& GetInstance() {
        static TamaCache instance;
        return instance;
    }

    // After the SD mount attempt (CyberdeckBoard::LateInitialize), once only.
    // sd_mounted false: every asset is kMissing at once (built-in art).
    void StartPreload(bool sd_mounted);
    // Tier 2 done: rooms, food icons, shots and every sheet are settled.
    bool ready() const { return ready_.load(std::memory_order_acquire); }

    // 32 x 32 frame (0 / 1) of species `local` of egg `egg` (/sdcard/tama/pet),
    // nullptr unless pet_state() is kReady.
    const uint16_t* pet(int egg, int local, int frame) const;
    const uint16_t* background(int index) const;  // kHabitatW x kHabitatH
    const uint16_t* food(int icon) const;         // kFoodSize x kFoodSize
    assets::LoadState pet_state(int species_index) const;
    assets::LoadState background_state(int index) const;
    // The frame set of a sprite slot for this species: kUnloaded if the slot
    // holds another species and none was asked for, kLoading while it is read.
    assets::LoadState sprite_state(int slot, int species_index) const;
    // Diagnostics: Tier 1 time, Tier 2 time, files read, packs used.
    int tier1_ms() const { return tier1_ms_; }
    int tier2_ms() const { return tier2_ms_; }

    // ---- per-species frame sets: /sdcard/tama_sprites/<species_id>/<frame>.bin
    // (tools/convert_tama_sprites.py), each a "TMA1" 32 x 32 image. Two slots
    // (0: the pet, 1: the current foe) are loaded on demand by a background
    // task, never on the LVGL thread. sprite() returns nullptr until the
    // requested species is loaded or when that frame file is missing.
    // Numbered as tama::pose::Frame (sprite_pose.h). A sick / injured pet
    // shows hurt_0 / hurt_1, else the optional sick_0 / sick_1 (PR #37), else
    // its idle frame with a distress cue.
    enum SpriteFrame : uint8_t {
        kIdle0 = 0, kIdle1, kEat0, kEat1, kSleep0, kSleep1, kRefuse, kHappy, kAngry,
        kHurt0, kHurt1, kAttack, kSad, kCutin, kSick0, kSick1, kAngry0, kAngry1, kSpriteFrames
    };
    // Slots 0 (pet) and 1 (foe 1) hold frame sets + shots; PR #60 adds the
    // shot-only slots 2 (2v2 ally) and 3 (2v2 foe 2): shot / shot1 / shot2.bin
    // only (+1 KB PSRAM each), never frames, pack.bin or facing.
    static constexpr int kSpriteSlots = 4;
    static constexpr int kFrameSlots = 2;
    static constexpr int kSlotAlly = 2;
    static constexpr int kSlotFoe2 = 3;
    static const char* SpriteFrameName(int frame);
    // "egg3_14": egg line 1..7 and slot 00..19 (see the board README table).
    static void SpeciesId(int species_index, char* out, size_t size);
    // Any task. The newest request per slot wins; -1 clears the slot.
    void RequestSprites(int slot, int species_index);
    const uint16_t* sprite(int slot, int species_index, int frame) const;
    // True when the frames sprite() returns for this slot face left
    // (sprite_facing.h); the page mirrors them to face where it wants.
    bool sprite_faces_left(int slot, int species_index) const;
    // Bit per frame present for that slot's species (0 until it is loaded).
    uint32_t sprite_frames(int slot, int species_index) const;
    // 16 x 16 battle projectile of `species_index` firing from `slot`: the
    // species folder's shot.bin (or shot1.bin, PR #60) when that slot holds it, else
    // /sdcard/tama_sprites/fx/shot_<ShotFor>.bin, else nullptr (built-in shot).
    const uint16_t* shot(int slot, int species_index) const;
    // Optional second projectile (PR #52): the species folder's shot2.bin when
    // that slot holds it, else nullptr (a DOUBLE then fires shot() twice).
    const uint16_t* shot2(int slot, int species_index) const;

    // "TMA1" w h + RGB565 LE (see tama_art.h). Reads `w` x `h` into `dst`, or
    // splits a 2w x h sheet into dst / dst2 when dst2 is given.
    static bool LoadBin(const char* path, uint16_t* dst, uint16_t* dst2, int w, int h);

private:
    TamaCache() = default;
    void Load();
    void ScanIndex();       // one readdir per folder -> the presence bitsets below
    void LoadPetSheet(int species);
    bool LoadPack(int slot, const char* id, uint32_t& mask, bool& shot_ok);
    static bool Present(const uint32_t* bits, int i) { return (bits[i >> 5] >> (i & 31)) & 1u; }
    void LoadSprites();     // serves the pending slot requests (loader / sprite task)
    void LoadEvoRules();    // /sdcard/tama_sprites/evo_rules.txt -> TamaGame
    void LoadNames();       // /sdcard/tama_sprites/names.txt -> TamaGame (cosmetic)
    void LoadBattleTables();  // battle_stats.txt, adventure.txt, colosseum.txt -> TamaGame
    static char* ReadText(const char* name, size_t* len);
    void KickSpriteTask();  // starts the sprite task unless it is running

    static constexpr int kPets = tama::kSpeciesTotal;
    std::atomic<bool> ready_{false};
    bool started_ = false;
    bool sd_ = false;
    std::atomic<bool> indexed_{false};          // ScanIndex() done
    uint32_t pet_files_[(kPets + 31) / 32] = {};  // /sdcard/tama/pet/pet_E_NN.bin exists
    uint32_t set_dirs_[(kPets + 31) / 32] = {};   // /sdcard/tama_sprites/eggE_NN/ exists
    uint32_t bg_files_ = 0;                       // /sdcard/tama/bg/bg_NN.bin exists
    std::atomic<uint8_t> pet_state_[kPets] = {};  // assets::LoadState
    std::atomic<uint8_t> bg_state_[tama::kBackgrounds] = {};
    int tier1_ms_ = -1;
    int tier2_ms_ = -1;
    uint16_t* pets_[kPets][2] = {};
    uint16_t* bg_[tama::kBackgrounds] = {};
    uint16_t* food_[tama::kFoodIcons] = {};
    uint16_t* shots_[tama::kShots] = {};  // fx/shot_NN.bin

    std::atomic<bool> preloaded_{false};      // SD card mounted + preload done
    std::atomic<bool> sprite_task_{false};    // the sprite task is running
    std::atomic<int> sprite_want_[kSpriteSlots] = {-1, -1, -1, -1};
    std::atomic<int> sprite_have_[kSpriteSlots] = {-1, -1, -1, -1};  // -2 while loading
    uint16_t* sprites_[kSpriteSlots] = {};                    // kSpriteFrames x 32 x 32 each
    uint32_t sprite_mask_[kSpriteSlots] = {};                 // frames present
    uint16_t* sprite_shot_[kSpriteSlots] = {};                // <species>/shot.bin or shot1.bin, 16 x 16
    bool sprite_shot_ok_[kSpriteSlots] = {};
    uint16_t* sprite_shot2_[kSpriteSlots] = {};               // <species>/shot2.bin, 16 x 16 (PR #52)
    bool sprite_shot2_ok_[kSpriteSlots] = {};
    bool sprite_left_[kSpriteSlots] = {};                     // frames face left
};

static_assert(static_cast<int>(TamaCache::kSick1) == static_cast<int>(tama::pose::kSick1) &&
                  static_cast<int>(TamaCache::kHurt0) == static_cast<int>(tama::pose::kHurt0) &&
                  static_cast<int>(TamaCache::kSpriteFrames) == static_cast<int>(tama::pose::kFrames) &&
                  static_cast<int>(TamaCache::kIdle1) == static_cast<int>(tama::pose::kIdle1) &&
                  static_cast<int>(TamaCache::kSleep0) == static_cast<int>(tama::pose::kSleep0),
              "TamaCache frames must match sprite_pose.h");

#endif  // CYBERDECK_TAMA_CACHE_H

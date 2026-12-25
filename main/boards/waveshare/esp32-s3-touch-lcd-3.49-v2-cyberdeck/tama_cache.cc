#include "tama_cache.h"

#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "sprite_facing.h"
#include "tama_game.h"

#ifndef TAMA_SD_ROOT
#define TAMA_SD_ROOT "/sdcard/tama"  // overridable for host tests
#endif
#ifndef TAMA_SPRITE_ROOT
#define TAMA_SPRITE_ROOT "/sdcard/tama_sprites"
#endif

namespace {
constexpr const char* TAG = "TamaCache";
constexpr int kLoaderStack = 4096;
constexpr UBaseType_t kLoaderPriority = 1;  // idle-ish: never competes with UI or audio

uint16_t* Alloc(size_t pixels) {
    return static_cast<uint16_t*>(heap_caps_malloc(pixels * 2, MALLOC_CAP_SPIRAM));
}

// One image: PSRAM copy if the file exists and is valid, else nullptr.
uint16_t* LoadOne(const char* path, int w, int h) {
    uint16_t* buf = Alloc(static_cast<size_t>(w) * h);
    if (buf != nullptr && !TamaCache::LoadBin(path, buf, nullptr, w, h)) {
        heap_caps_free(buf);
        buf = nullptr;
    }
    return buf;
}
}  // namespace

bool TamaCache::LoadBin(const char* path, uint16_t* dst, uint16_t* dst2, int w, int h) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    uint8_t hdr[8];
    int sheet_w = dst2 != nullptr ? w * 2 : w;
    bool ok = fread(hdr, 1, 8, f) == 8 && memcmp(hdr, "TMA1", 4) == 0 &&
              (hdr[4] | (hdr[5] << 8)) == sheet_w && (hdr[6] | (hdr[7] << 8)) == h;
    if (ok && dst2 == nullptr) {
        ok = fread(dst, 2, static_cast<size_t>(w) * h, f) == static_cast<size_t>(w) * h;
    } else if (ok) {
        for (int y = 0; y < h && ok; y++) {
            ok = fread(dst + y * w, 2, w, f) == static_cast<size_t>(w) &&
                 fread(dst2 + y * w, 2, w, f) == static_cast<size_t>(w);
        }
    }
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "Ignoring %s (not a %dx%d TMA1 image)", path, sheet_w, h);
    }
    return ok;
}

void TamaCache::StartPreload() {
    if (started_) {
        return;
    }
    started_ = true;
    if (xTaskCreate(
            [](void* arg) {
                static_cast<TamaCache*>(arg)->Load();
                vTaskDelete(nullptr);
            },
            "tama_cache", kLoaderStack, this, kLoaderPriority, nullptr) != pdPASS) {
        ESP_LOGW(TAG, "No loader task: TAMA uses the built-in art");
        ready_.store(true, std::memory_order_release);
    }
}

void TamaCache::Load() {
    const int64_t t0 = esp_timer_get_time();
    char path[64];
    int files = 0;
    size_t bytes = 0;
    constexpr size_t kSpr = static_cast<size_t>(tama::art::kSprite) * tama::art::kSprite;
    for (int i = 0; i < kPets; i++) {
        snprintf(path, sizeof(path), TAMA_SD_ROOT "/pet/pet_%d_%02d.bin", i / tama::kLocalSpecies,
                 i % tama::kLocalSpecies);
        uint16_t* sheet = Alloc(kSpr * 2);
        if (sheet != nullptr && LoadBin(path, sheet, sheet + kSpr, tama::art::kSprite, tama::art::kSprite)) {
            pets_[i][0] = sheet;
            pets_[i][1] = sheet + kSpr;
            files++;
            bytes += kSpr * 4;
        } else if (sheet != nullptr) {
            heap_caps_free(sheet);
        }
    }
    for (int i = 0; i < tama::kWearables; i++) {
        snprintf(path, sizeof(path), TAMA_SD_ROOT "/wear/wear_%02d.bin", i + 1);
        if ((wear_[i] = LoadOne(path, tama::art::kSprite, tama::art::kSprite)) != nullptr) {
            files++;
            bytes += kSpr * 2;
        }
    }
    for (int i = 0; i < tama::kBackgrounds; i++) {
        snprintf(path, sizeof(path), TAMA_SD_ROOT "/bg/bg_%02d.bin", i + 1);
        if ((bg_[i] = LoadOne(path, tama::art::kHabitatW, tama::art::kHabitatH)) != nullptr) {
            files++;
            bytes += static_cast<size_t>(tama::art::kHabitatW) * tama::art::kHabitatH * 2;
        }
    }
    for (int i = 0; i < tama::kFoodIcons; i++) {
        const bool meal = i < tama::kFoods;
        snprintf(path, sizeof(path), TAMA_SD_ROOT "/food/%s_%02d.bin", meal ? "meal" : "snack",
                 (meal ? i : i - tama::kFoods) + 1);
        if ((food_[i] = LoadOne(path, tama::art::kFoodSize, tama::art::kFoodSize)) != nullptr) {
            files++;
            bytes += static_cast<size_t>(tama::art::kFoodSize) * tama::art::kFoodSize * 2;
        }
    }
    for (int i = 0; i < tama::kShots; i++) {
        snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/fx/shot_%02d.bin", i);
        if ((shots_[i] = LoadOne(path, tama::kShotSize, tama::kShotSize)) != nullptr) {
            files++;
            bytes += static_cast<size_t>(tama::kShotSize) * tama::kShotSize * 2;
        }
    }
    LoadEvoRules();
    LoadBattleTables();
    ready_.store(true, std::memory_order_release);
    preloaded_.store(true, std::memory_order_release);
    LoadSprites();  // anything the page asked for before the card was mounted
    ESP_LOGI(TAG, "%d SD images cached (%u KB PSRAM) in %lld ms", files,
             static_cast<unsigned>(bytes / 1024), static_cast<long long>((esp_timer_get_time() - t0) / 1000));
}

const uint16_t* TamaCache::pet(int egg, int local, int frame) const {
    int i = egg * tama::kLocalSpecies + local;
    if (!ready() || i < 0 || i >= kPets || frame < 0 || frame > 1) {
        return nullptr;
    }
    return pets_[i][frame];
}

const uint16_t* TamaCache::wear(int index) const {
    return ready() && index >= 0 && index < tama::kWearables ? wear_[index] : nullptr;
}

const uint16_t* TamaCache::background(int index) const {
    return ready() && index >= 0 && index < tama::kBackgrounds ? bg_[index] : nullptr;
}

const uint16_t* TamaCache::food(int icon) const {
    return ready() && icon >= 0 && icon < tama::kFoodIcons ? food_[icon] : nullptr;
}

// A small optional text file from the sprite folder, in PSRAM (nullptr if
// missing / empty / too big). The caller frees it with heap_caps_free.
char* TamaCache::ReadText(const char* name, size_t* len) {
    constexpr long kMaxBytes = 64 * 1024;
    *len = 0;
    char path[96];
    snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s", name);
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return nullptr;
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > kMaxBytes) {
        ESP_LOGW(TAG, "%s: %ld bytes, ignored (1..%ld)", name, size, kMaxBytes);
        fclose(f);
        return nullptr;
    }
    char* text = static_cast<char*>(heap_caps_malloc(static_cast<size_t>(size), MALLOC_CAP_SPIRAM));
    *len = text != nullptr ? fread(text, 1, static_cast<size_t>(size), f) : 0;
    fclose(f);
    if (*len == 0) {
        heap_caps_free(text);
        return nullptr;
    }
    return text;
}

// Optional battle tables (see tama_tables.h): battle_stats.txt, adventure.txt,
// colosseum.txt, read once with the preload. Missing files keep the built-ins.
void TamaCache::LoadBattleTables() {
    size_t n_stats = 0, n_adv = 0, n_col = 0;
    char* stats = ReadText("battle_stats.txt", &n_stats);
    char* adv = ReadText("adventure.txt", &n_adv);
    char* col = ReadText("colosseum.txt", &n_col);
    if (stats != nullptr || adv != nullptr || col != nullptr) {
        TamaGame::GetInstance().LoadBattleTables(stats, n_stats, adv, n_adv, col, n_col);
    }
    heap_caps_free(stats);
    heap_caps_free(adv);
    heap_caps_free(col);
}

// Optional evolution rules (see tama_evo_rules.h), read once with the preload.
void TamaCache::LoadEvoRules() {
    constexpr long kMaxBytes = 64 * 1024;
    FILE* f = fopen(TAMA_SPRITE_ROOT "/evo_rules.txt", "rb");
    if (f == nullptr) {
        return;  // built-in evolution branches
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > kMaxBytes) {
        ESP_LOGW(TAG, "evo_rules.txt: %ld bytes, ignored (1..%ld)", size, kMaxBytes);
        fclose(f);
        return;
    }
    char* text = static_cast<char*>(heap_caps_malloc(static_cast<size_t>(size), MALLOC_CAP_SPIRAM));
    const size_t got = text != nullptr ? fread(text, 1, static_cast<size_t>(size), f) : 0;
    fclose(f);
    if (got > 0) {
        TamaGame::GetInstance().LoadEvoRules(text, got);
    }
    heap_caps_free(text);
}

// ============================================================== frame sets

const char* TamaCache::SpriteFrameName(int frame) {
    static constexpr const char* kNames[kSpriteFrames] = {
        "idle_0", "idle_1", "eat_0", "eat_1", "sleep_0", "sleep_1", "refuse",
        "happy", "angry", "hurt_0", "hurt_1", "attack", "sad", "cutin", "sick_0", "sick_1",
        "angry_0", "angry_1"};
    return frame >= 0 && frame < kSpriteFrames ? kNames[frame] : "";
}

void TamaCache::SpeciesId(int species_index, char* out, size_t size) {
    const int egg = species_index / tama::kLocalSpecies, local = species_index % tama::kLocalSpecies;
    snprintf(out, size, "egg%d_%02d", egg + 1, local);
}

void TamaCache::RequestSprites(int slot, int species_index) {
    if (slot < 0 || slot >= kSpriteSlots || species_index >= tama::kSpeciesTotal) {
        return;
    }
    if (sprite_want_[slot].exchange(species_index) == species_index) {
        return;
    }
    if (preloaded_.load(std::memory_order_acquire)) {
        KickSpriteTask();
    }
}

const uint16_t* TamaCache::sprite(int slot, int species_index, int frame) const {
    if (slot < 0 || slot >= kSpriteSlots || frame < 0 || frame >= kSpriteFrames || species_index < 0 ||
        sprite_have_[slot].load(std::memory_order_acquire) != species_index || sprites_[slot] == nullptr ||
        ((sprite_mask_[slot] >> frame) & 1u) == 0) {
        return nullptr;
    }
    return sprites_[slot] + static_cast<size_t>(frame) * tama::art::kSprite * tama::art::kSprite;
}

uint32_t TamaCache::sprite_frames(int slot, int species_index) const {
    if (slot < 0 || slot >= kSpriteSlots || species_index < 0 || sprites_[slot] == nullptr ||
        sprite_have_[slot].load(std::memory_order_acquire) != species_index) {
        return 0;
    }
    return sprite_mask_[slot];
}

bool TamaCache::sprite_faces_left(int slot, int species_index) const {
    return slot >= 0 && slot < kSpriteSlots && species_index >= 0 &&
           sprite_have_[slot].load(std::memory_order_acquire) == species_index && sprite_left_[slot];
}

namespace {
// facing.txt -> tama::Facing (missing / unreadable = unknown).
tama::Facing ReadFacing(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return tama::Facing::kUnknown;
    }
    char text[32];
    const size_t got = fread(text, 1, sizeof(text), f);
    fclose(f);
    return tama::ParseFacing(text, got);
}
}  // namespace

const uint16_t* TamaCache::shot(int slot, int species_index) const {
    if (species_index < 0 || species_index >= tama::kSpeciesTotal) {
        return nullptr;
    }
    if (slot >= 0 && slot < kSpriteSlots && sprite_have_[slot].load(std::memory_order_acquire) == species_index &&
        sprite_shot_ok_[slot]) {
        return sprite_shot_[slot];
    }
    return ready() ? shots_[tama::ShotFor(species_index / tama::kLocalSpecies,
                                          species_index % tama::kLocalSpecies)]
                   : nullptr;
}

void TamaCache::KickSpriteTask() {
    bool expected = false;
    if (!sprite_task_.compare_exchange_strong(expected, true)) {
        return;  // running: it re-checks the requests before it exits
    }
    if (xTaskCreate(
            [](void* arg) {
                auto* self = static_cast<TamaCache*>(arg);
                for (;;) {
                    self->LoadSprites();
                    self->sprite_task_.store(false);
                    bool pending = false;
                    for (int s = 0; s < kSpriteSlots; s++) {
                        pending = pending || self->sprite_want_[s].load() != self->sprite_have_[s].load();
                    }
                    bool idle = false;
                    if (!pending || !self->sprite_task_.compare_exchange_strong(idle, true)) {
                        break;
                    }
                }
                vTaskDelete(nullptr);
            },
            "tama_sprites", kLoaderStack, this, kLoaderPriority, nullptr) != pdPASS) {
        sprite_task_.store(false);
        ESP_LOGW(TAG, "No sprite task: built-in art");
    }
}

void TamaCache::LoadSprites() {
    constexpr size_t kSpr = static_cast<size_t>(tama::art::kSprite) * tama::art::kSprite;
    char path[80];
    char id[16];
    for (int slot = 0; slot < kSpriteSlots; slot++) {
        int want = sprite_want_[slot].load();
        while (want != sprite_have_[slot].load()) {
            sprite_have_[slot].store(-2, std::memory_order_release);  // readers fall back while we write
            uint32_t mask = 0;
            bool shot_ok = false;
            bool left = false;
            if (want >= 0) {
                if (sprites_[slot] == nullptr) {
                    sprites_[slot] = Alloc(kSpr * kSpriteFrames);
                }
                SpeciesId(want, id, sizeof(id));
                for (int f = 0; f < kSpriteFrames && sprites_[slot] != nullptr; f++) {
                    snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/%s.bin", id, SpriteFrameName(f));
                    if (LoadBin(path, sprites_[slot] + kSpr * f, nullptr, tama::art::kSprite, tama::art::kSprite)) {
                        mask |= 1u << f;
                    } else if (f == kIdle0) {
                        break;  // no idle_0: no frame set for this species
                    }
                }
                // Its own projectile, with or without a frame set.
                if (sprite_shot_[slot] == nullptr) {
                    sprite_shot_[slot] = Alloc(static_cast<size_t>(tama::kShotSize) * tama::kShotSize);
                }
                snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/shot.bin", id);
                shot_ok = sprite_shot_[slot] != nullptr &&
                          LoadBin(path, sprite_shot_[slot], nullptr, tama::kShotSize, tama::kShotSize);
                if (mask != 0) {
                    // Which way the frames face (sprite_facing.h): folder, root, else left.
                    snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/facing.txt", id);
                    left = tama::FacesLeft(ReadFacing(path), ReadFacing(TAMA_SPRITE_ROOT "/facing.txt"));
                }
                if (mask != 0 || shot_ok) {
                    ESP_LOGI(TAG, "Sprites %s: %d frames%s%s", id, __builtin_popcount(static_cast<unsigned>(mask)),
                             mask != 0 ? (left ? ", facing left" : ", facing right") : "", shot_ok ? " + shot" : "");
                }
            }
            sprite_mask_[slot] = mask;
            sprite_shot_ok_[slot] = shot_ok;
            sprite_left_[slot] = left;
            sprite_have_[slot].store(want, std::memory_order_release);
            want = sprite_want_[slot].load();
        }
    }
}

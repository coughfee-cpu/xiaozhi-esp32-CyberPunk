#include "tama_cache.h"

#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#ifndef TAMA_SD_ROOT
#define TAMA_SD_ROOT "/sdcard/tama"  // overridable for host tests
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
    ready_.store(true, std::memory_order_release);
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

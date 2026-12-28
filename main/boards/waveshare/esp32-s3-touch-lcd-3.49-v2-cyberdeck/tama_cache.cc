#include "tama_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <dirent.h>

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
    const size_t px = static_cast<size_t>(w) * h;
    if (ok && dst2 == nullptr) {
        ok = fread(dst, 2, px, f) == px;  // one large read straight into PSRAM
    } else if (ok) {
        // 2w x h sheet: one read of the whole sheet, then split the rows (PR
        // #46: was 2 x h small reads of 64 bytes each).
        uint16_t* both = Alloc(px * 2);
        ok = both != nullptr && fread(both, 2, px * 2, f) == px * 2;
        for (int y = 0; ok && y < h; y++) {
            memcpy(dst + y * w, both + y * 2 * w, static_cast<size_t>(w) * 2);
            memcpy(dst2 + y * w, both + y * 2 * w + w, static_cast<size_t>(w) * 2);
        }
        heap_caps_free(both);
    }
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "Ignoring %s (not a %dx%d TMA1 image)", path, sheet_w, h);
    }
    return ok;
}

void TamaCache::StartPreload(bool sd_mounted) {
    if (started_) {
        return;
    }
    started_ = true;
    sd_ = sd_mounted;
    if (!sd_mounted) {
        // No card: nothing to wait for, every asset is the built-in art.
        for (auto& st : pet_state_) st.store(static_cast<uint8_t>(assets::LoadState::kMissing));
        for (auto& st : bg_state_) st.store(static_cast<uint8_t>(assets::LoadState::kMissing));
        indexed_.store(true, std::memory_order_release);
        preloaded_.store(true, std::memory_order_release);
        ready_.store(true, std::memory_order_release);
        tier1_ms_ = tier2_ms_ = 0;
        ESP_LOGI(TAG, "No microSD: TAMA uses the built-in art");
        return;
    }
    if (xTaskCreate(
            [](void* arg) {
                static_cast<TamaCache*>(arg)->Load();
                vTaskDelete(nullptr);
            },
            "tama_cache", kLoaderStack, this, kLoaderPriority, nullptr) != pdPASS) {
        ESP_LOGW(TAG, "No loader task: TAMA uses the built-in art");
        sd_ = false;
        for (auto& st : pet_state_) st.store(static_cast<uint8_t>(assets::LoadState::kMissing));
        for (auto& st : bg_state_) st.store(static_cast<uint8_t>(assets::LoadState::kMissing));
        indexed_.store(true, std::memory_order_release);
        preloaded_.store(true, std::memory_order_release);
        ready_.store(true, std::memory_order_release);
    }
}

namespace {
// "pet_3_07.bin" -> 3 * kLocalSpecies + 7; "egg4_12" -> (4 - 1) * kLocalSpecies + 12; -1 otherwise.
int ParsePetFile(const char* name) {
    int egg = -1, local = -1;
    char tail[8] = {};
    if (sscanf(name, "pet_%d_%d.%7s", &egg, &local, tail) != 3 || strcmp(tail, "bin") != 0) {
        return -1;
    }
    return egg >= 0 && egg < tama::kEggTypes && local >= 0 && local < tama::kLocalSpecies
               ? egg * tama::kLocalSpecies + local
               : -1;
}
int ParseSetDir(const char* name) {
    int egg = -1, local = -1;
    char extra = 0;
    if (sscanf(name, "egg%d_%d%c", &egg, &local, &extra) != 2) {
        return -1;
    }
    return egg >= 1 && egg <= tama::kEggTypes && local >= 0 && local < tama::kLocalSpecies
               ? (egg - 1) * tama::kLocalSpecies + local
               : -1;
}
}  // namespace

// One readdir per folder instead of ~150 failing fopen()s (each a FAT
// directory walk): which pet sheets, rooms and frame-set folders exist.
void TamaCache::ScanIndex() {
    if (DIR* d = opendir(TAMA_SD_ROOT "/pet"); d != nullptr) {
        while (struct dirent* e = readdir(d)) {
            const int i = ParsePetFile(e->d_name);
            if (i >= 0) pet_files_[i >> 5] |= 1u << (i & 31);
        }
        closedir(d);
    }
    if (DIR* d = opendir(TAMA_SD_ROOT "/bg"); d != nullptr) {
        while (struct dirent* e = readdir(d)) {
            int n = 0;
            char tail[8] = {};
            if (sscanf(e->d_name, "bg_%d.%7s", &n, tail) == 2 && strcmp(tail, "bin") == 0 && n >= 1 &&
                n <= tama::kBackgrounds) {
                bg_files_ |= 1u << (n - 1);
            }
        }
        closedir(d);
    }
    if (DIR* d = opendir(TAMA_SPRITE_ROOT); d != nullptr) {
        while (struct dirent* e = readdir(d)) {
            const int i = ParseSetDir(e->d_name);
            if (i >= 0) set_dirs_[i >> 5] |= 1u << (i & 31);
        }
        closedir(d);
    }
    // Nothing on the card for these: settled as missing right away.
    for (int i = 0; i < kPets; i++) {
        if (!Present(pet_files_, i)) pet_state_[i].store(static_cast<uint8_t>(assets::LoadState::kMissing));
    }
    for (int i = 0; i < tama::kBackgrounds; i++) {
        if (((bg_files_ >> i) & 1u) == 0) bg_state_[i].store(static_cast<uint8_t>(assets::LoadState::kMissing));
    }
    indexed_.store(true, std::memory_order_release);
}

void TamaCache::LoadPetSheet(int i) {
    if (i < 0 || i >= kPets ||
        pet_state_[i].load(std::memory_order_acquire) != static_cast<uint8_t>(assets::LoadState::kUnloaded)) {
        return;  // already settled (or not on the card)
    }
    constexpr size_t kSpr = static_cast<size_t>(tama::art::kSprite) * tama::art::kSprite;
    char path[64];
    snprintf(path, sizeof(path), TAMA_SD_ROOT "/pet/pet_%d_%02d.bin", i / tama::kLocalSpecies,
             i % tama::kLocalSpecies);
    uint16_t* sheet = Alloc(kSpr * 2);
    if (sheet != nullptr && LoadBin(path, sheet, sheet + kSpr, tama::art::kSprite, tama::art::kSprite)) {
        pets_[i][0] = sheet;
        pets_[i][1] = sheet + kSpr;
        pet_state_[i].store(static_cast<uint8_t>(assets::LoadState::kReady), std::memory_order_release);
    } else {
        heap_caps_free(sheet);
        pet_state_[i].store(static_cast<uint8_t>(assets::LoadState::kMissing), std::memory_order_release);
    }
}

void TamaCache::Load() {
    const int64_t t0 = esp_timer_get_time();
    char path[64];
    int files = 0;
    size_t bytes = 0;
    ScanIndex();

    // ---- Tier 1: the active pet (frame set + sheet), so the first TAMA visit
    // never shows the built-in art first. Wait for TamaGame to load the save,
    // never longer than kTier1CapMs.
    auto& game = TamaGame::GetInstance();
    for (int waited = 0;; waited += assets::kTier1PollMs) {
        const assets::Tier1 step = assets::Tier1Step(game.loaded(), waited);
        if (step == assets::Tier1::kWait) {
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(assets::kTier1PollMs)));
            continue;
        }
        if (step == assets::Tier1::kGo) {
            const tama::PetState st = game.Snapshot();
            if (!st.choosing_egg) {
                const int species = st.egg * tama::kLocalSpecies + st.local;
                sprite_want_[0].store(species);  // the page asks for the same one
                LoadSprites();                   // slot 0 (+ a foe asked for already)
                LoadPetSheet(species);
            }
        } else {
            ESP_LOGW(TAG, "Tier 1: no pet after %d ms, going on", assets::kTier1CapMs);
            LoadSprites();
        }
        break;
    }
    tier1_ms_ = static_cast<int>((esp_timer_get_time() - t0) / 1000);
    preloaded_.store(true, std::memory_order_release);
    KickSpriteTask();  // anything asked for during Tier 1 (runs beside Tier 2)

    // ---- Tier 2: everything else, at idle priority.
    for (int i = 0; i < kPets; i++) {
        LoadPetSheet(i);
        if (pets_[i][0] != nullptr) {
            files++;
            bytes += static_cast<size_t>(tama::art::kSprite) * tama::art::kSprite * 4;
        }
    }
    for (int i = 0; i < tama::kBackgrounds; i++) {
        if (bg_state_[i].load() == static_cast<uint8_t>(assets::LoadState::kMissing)) {
            continue;  // not on the card (ScanIndex)
        }
        snprintf(path, sizeof(path), TAMA_SD_ROOT "/bg/bg_%02d.bin", i + 1);
        if ((bg_[i] = LoadOne(path, tama::art::kHabitatW, tama::art::kHabitatH)) != nullptr) {
            files++;
            bytes += static_cast<size_t>(tama::art::kHabitatW) * tama::art::kHabitatH * 2;
        }
        bg_state_[i].store(static_cast<uint8_t>(bg_[i] != nullptr ? assets::LoadState::kReady
                                                                  : assets::LoadState::kMissing),
                           std::memory_order_release);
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
    LoadNames();
    LoadBattleTables();
    tier2_ms_ = static_cast<int>((esp_timer_get_time() - t0) / 1000);
    ready_.store(true, std::memory_order_release);
    KickSpriteTask();
    ESP_LOGI(TAG, "%d SD images cached (%u KB PSRAM): Tier 1 in %d ms, all in %d ms", files,
             static_cast<unsigned>(bytes / 1024), tier1_ms_, tier2_ms_);
}

const uint16_t* TamaCache::pet(int egg, int local, int frame) const {
    int i = egg * tama::kLocalSpecies + local;
    if (i < 0 || i >= kPets || frame < 0 || frame > 1 ||
        pet_state_[i].load(std::memory_order_acquire) != static_cast<uint8_t>(assets::LoadState::kReady)) {
        return nullptr;
    }
    return pets_[i][frame];
}

const uint16_t* TamaCache::background(int index) const {
    return index >= 0 && index < tama::kBackgrounds &&
                   bg_state_[index].load(std::memory_order_acquire) ==
                       static_cast<uint8_t>(assets::LoadState::kReady)
               ? bg_[index]
               : nullptr;
}

const uint16_t* TamaCache::food(int icon) const {
    return ready() && icon >= 0 && icon < tama::kFoodIcons ? food_[icon] : nullptr;
}

assets::LoadState TamaCache::pet_state(int i) const {
    if (i < 0 || i >= kPets) {
        return assets::LoadState::kMissing;
    }
    const auto st = static_cast<assets::LoadState>(pet_state_[i].load(std::memory_order_acquire));
    return st == assets::LoadState::kUnloaded ? assets::LoadState::kLoading : st;
}

assets::LoadState TamaCache::background_state(int index) const {
    if (index < 0 || index >= tama::kBackgrounds) {
        return assets::LoadState::kMissing;
    }
    const auto st = static_cast<assets::LoadState>(bg_state_[index].load(std::memory_order_acquire));
    return st == assets::LoadState::kUnloaded ? assets::LoadState::kLoading : st;
}

assets::LoadState TamaCache::sprite_state(int slot, int species) const {
    if (slot < 0 || slot >= kFrameSlots || species < 0 || species >= kPets) {
        return assets::LoadState::kMissing;  // shot-only slots have no frames
    }
    if (indexed_.load(std::memory_order_acquire) && (!sd_ || !Present(set_dirs_, species))) {
        return assets::LoadState::kMissing;  // no folder for it: no reason to wait
    }
    if (sprite_have_[slot].load(std::memory_order_acquire) == species) {
        return sprite_mask_[slot] != 0 ? assets::LoadState::kReady : assets::LoadState::kMissing;
    }
    return sprite_want_[slot].load() == species ? assets::LoadState::kLoading : assets::LoadState::kUnloaded;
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

// Optional cosmetic names (names.txt, see tama_names.h), read once with the
// evo rules. Missing / oversized / unusable: the built-in names stay.
void TamaCache::LoadNames() {
    size_t len = 0;
    char* text = ReadText("names.txt", &len);
    if (text == nullptr) {
        // PR #59: say so once, so a missing / misplaced file is easy to spot.
        ESP_LOGI(TAG, "names.txt: none at " TAMA_SPRITE_ROOT "/names.txt, using the built-in names");
        return;
    }
    if (len > tama::SpeciesNames::kMaxFileBytes) {
        ESP_LOGW(TAG, "names.txt: %u bytes, ignored (max %u)", static_cast<unsigned>(len),
                 static_cast<unsigned>(tama::SpeciesNames::kMaxFileBytes));
    } else {
        TamaGame::GetInstance().LoadNames(text, len);
    }
    heap_caps_free(text);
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

const uint16_t* TamaCache::shot2(int slot, int species_index) const {
    if (species_index < 0 || species_index >= tama::kSpeciesTotal || slot < 0 || slot >= kSpriteSlots) {
        return nullptr;
    }
    return sprite_have_[slot].load(std::memory_order_acquire) == species_index && sprite_shot2_ok_[slot]
               ? sprite_shot2_[slot]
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

// /sdcard/tama_sprites/<id>/pack.bin (asset_state.h): the whole frame set in
// one open + one read. False (nothing written) when there is no valid pack.
bool TamaCache::LoadPack(int slot, const char* id, uint32_t& mask, bool& shot_ok) {
    char path[80];
    snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/pack.bin", id);
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    constexpr size_t kSpr = static_cast<size_t>(tama::art::kSprite) * tama::art::kSprite;
    uint8_t hdr[assets::kPackHeader];
    assets::PackInfo info;
    bool ok = fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
              assets::ParsePackHeader(hdr, sizeof(hdr), tama::art::kSprite, tama::art::kSprite, kSpriteFrames,
                                      tama::kShotSize * tama::kShotSize, info) &&
              (info.mask & 1u) != 0;  // idle_0 is required, like the loose files
    uint32_t got = 0;
    for (int fr = 0; ok && fr < kSpriteFrames; fr++) {
        if (((info.mask >> fr) & 1u) && sprites_[slot] == nullptr) {
            ok = fseek(f, static_cast<long>(kSpr * 2), SEEK_CUR) == 0;  // shot-only slot (PR #60)
        } else if ((info.mask >> fr) & 1u) {
            ok = fread(sprites_[slot] + kSpr * fr, 2, kSpr, f) == kSpr;
            got |= ok ? 1u << fr : 0u;
        }
    }
    bool shot = false;
    if (ok && info.shot && sprite_shot_[slot] == nullptr) {
        sprite_shot_[slot] = Alloc(static_cast<size_t>(tama::kShotSize) * tama::kShotSize);
    }
    if (ok && info.shot && sprite_shot_[slot] != nullptr) {
        const size_t n = static_cast<size_t>(tama::kShotSize) * tama::kShotSize;
        shot = fread(sprite_shot_[slot], 2, n, f) == n;
    }
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "Ignoring %s (bad pack), reading the loose frames", path);
        return false;
    }
    mask = got;
    shot_ok = shot;
    return true;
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
            bool shot2_ok = false;
            bool left = false;
            const bool on_card = want >= 0 && want < kPets &&
                                 (!indexed_.load(std::memory_order_acquire) || Present(set_dirs_, want));
            const bool frames = slot < kFrameSlots;  // slots 2 / 3: shots only (PR #60)
            bool packed = false;
            if (on_card) {
                if (frames && sprites_[slot] == nullptr) {
                    sprites_[slot] = Alloc(kSpr * kSpriteFrames);
                }
                SpeciesId(want, id, sizeof(id));
                packed = (!frames || sprites_[slot] != nullptr) && LoadPack(slot, id, mask, shot_ok);
                for (int f = 0; !packed && f < kSpriteFrames && sprites_[slot] != nullptr; f++) {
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
                // Not in pack.bin (or no pack): the loose shot.bin, else shot1.bin
                // (PR #60: the same shot A under the name that pairs with shot2.bin).
                for (const char* name : {"shot.bin", "shot1.bin"}) {
                    if (shot_ok || sprite_shot_[slot] == nullptr) {
                        break;
                    }
                    snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/%s", id, name);
                    shot_ok = LoadBin(path, sprite_shot_[slot], nullptr, tama::kShotSize, tama::kShotSize);
                }
                // Optional second projectile (PR #52): a DOUBLE's 2nd shot. Loose
                // file only (pack.bin / TPK1 unchanged); missing = shot A twice.
                if (sprite_shot2_[slot] == nullptr) {
                    sprite_shot2_[slot] = Alloc(static_cast<size_t>(tama::kShotSize) * tama::kShotSize);
                }
                snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/shot2.bin", id);
                shot2_ok = sprite_shot2_[slot] != nullptr &&
                           LoadBin(path, sprite_shot2_[slot], nullptr, tama::kShotSize, tama::kShotSize);
                if (mask != 0) {
                    // Which way the frames face (sprite_facing.h): folder, root, else left.
                    snprintf(path, sizeof(path), TAMA_SPRITE_ROOT "/%s/facing.txt", id);
                    left = tama::FacesLeft(ReadFacing(path), ReadFacing(TAMA_SPRITE_ROOT "/facing.txt"));
                }
                if (mask != 0 || shot_ok || shot2_ok) {
                    ESP_LOGI(TAG, "Sprites %s: %d frames%s%s%s%s", id, __builtin_popcount(static_cast<unsigned>(mask)),
                             mask != 0 ? (left ? ", facing left" : ", facing right") : "", shot_ok ? " + shot" : "",
                             shot2_ok ? " + shot2" : "", packed ? " (pack.bin)" : "");
                }
            }
            sprite_mask_[slot] = mask;
            sprite_shot_ok_[slot] = shot_ok;
            sprite_shot2_ok_[slot] = shot2_ok;
            sprite_left_[slot] = left;
            sprite_have_[slot].store(want, std::memory_order_release);
            want = sprite_want_[slot].load();
        }
    }
}

#include "rpg_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "rpg_art.h"
#include "rpg_engine.h"
#include "rpg_game.h"
#include "rpg_index.h"
#include "rpg_sprite_bin.h"
#include "rpg_world_defs.h"

#define TAG "RpgCache"

namespace {
constexpr uint32_t kLoaderStack = 4096;
constexpr UBaseType_t kLoaderPriority = 1;

void FreePsram(void*, uint16_t* px) { heap_caps_free(px); }
}  // namespace

RpgCache::RpgCache() : table_(&FreePsram, nullptr) {}

uint32_t RpgCache::NowMs() const { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }

void RpgCache::Wake() {
    if (task_ != nullptr) xTaskNotifyGive(static_cast<TaskHandle_t>(task_));
}

void RpgCache::StartPreload(bool sd_mounted) {
    if (started_) {
        return;
    }
    started_ = true;
    sd_ = sd_mounted;
    if (!sd_mounted) {
        // No card: every asset is missing at once (procedural art, no wait).
        RpgGame::GetInstance().SetAssetsLoaded(false);
        tier1_ms_ = 0;
        ready_.store(true, std::memory_order_release);
        return;
    }
    TaskHandle_t handle = nullptr;
    if (xTaskCreate(
            [](void* arg) {
                static_cast<RpgCache*>(arg)->LoaderTask();
                vTaskDelete(nullptr);
            },
            "rpg_cache", kLoaderStack, this, kLoaderPriority, &handle) != pdPASS) {
        ESP_LOGW(TAG, "No loader task: RPG uses the built-in art");
        sd_ = false;
        ready_.store(true, std::memory_order_release);
        return;
    }
    task_ = handle;
}

assets::LoadState RpgCache::Sprite(const char* path, bool priority, Image* out) {
    if (out != nullptr) *out = Image{};
    if (!sd_) return assets::LoadState::kMissing;
    const int i = table_.Request(path, NowMs(), priority);
    const rpg::cache::Slot* s = table_.Get(i);
    if (s == nullptr) return assets::LoadState::kMissing;  // table busy: procedural for now
    if (s->state == assets::LoadState::kUnloaded) Wake();
    if (s->state == assets::LoadState::kReady && out != nullptr) {
        out->px = s->px;
        out->w = s->w;
        out->h = s->h;
    }
    return s->state;
}

bool RpgCache::SpriteHeld(const char* path, bool priority, char* held, size_t held_size, Image* out) {
    if (out != nullptr) *out = Image{};
    if (!sd_) {
        if (held != nullptr && held_size > 0) held[0] = 0;
        return false;
    }
    const int i = table_.Resolve(path, held, held_size, NowMs(), priority);
    const rpg::cache::Slot* s = table_.Get(i);
    if (table_.StateOf(path) == assets::LoadState::kUnloaded) Wake();
    if (s == nullptr || s->state != assets::LoadState::kReady) return false;
    if (out != nullptr) {
        out->px = s->px;
        out->w = s->w;
        out->h = s->h;
    }
    return true;
}

assets::LoadState RpgCache::Map(int zone, Image* out) {
    if (out != nullptr) *out = Image{};
    if (!sd_ || zone < 0 || zone >= rpg::v2::kZones) return assets::LoadState::kMissing;
    if (zone != map_want_) {
        map_want_ = zone;
        map_state_ = zone == map_zone_ ? assets::LoadState::kReady : assets::LoadState::kUnloaded;
        if (map_state_ == assets::LoadState::kUnloaded) Wake();
    }
    if (map_state_ == assets::LoadState::kReady && out != nullptr && map_px_ != nullptr) {
        out->px = map_px_;
        out->w = rpg::v2::kMapW;
        out->h = rpg::v2::kMapH;
        out->faces_left = false;
    }
    return map_state_;
}

// One RPGS file -> a PSRAM buffer with kKey where the mask is transparent.
void RpgCache::LoadSlot(int slot, const char* path) {
    rpg::v2::SpriteHeader hdr;
    rpg::v2::BinError err = rpg::v2::ProbeSpriteFile(path, &hdr);
    uint16_t* px = nullptr;
    uint8_t* mask = nullptr;
    // PR C: a file over its folder's size cap counts as missing (procedural art).
    if (err == rpg::v2::BinError::kOk && !rpg::index::SpriteCapOk(path, hdr.width, hdr.height)) {
        err = rpg::v2::BinError::kBadSize;
    }
    if (err == rpg::v2::BinError::kOk) {
        const size_t n = rpg::v2::SpritePixelCount(hdr.width, hdr.height);
        const size_t m = rpg::v2::SpriteMaskBytes(hdr.width, hdr.height);
        px = static_cast<uint16_t*>(heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM));
        mask = static_cast<uint8_t*>(heap_caps_malloc(m, MALLOC_CAP_SPIRAM));
        err = px == nullptr || mask == nullptr ? rpg::v2::BinError::kBufferSmall
                                               : rpg::v2::LoadSpriteFile(path, &hdr, px, n, mask, m);
        if (err == rpg::v2::BinError::kOk) rpg::cache::ApplyMask(px, mask, n, rpg::art::kKey);
    }
    heap_caps_free(mask);
    std::lock_guard<std::mutex> lock(mutex_);
    if (err != rpg::v2::BinError::kOk) {
        heap_caps_free(px);
        table_.Fail(slot);
        if (err != rpg::v2::BinError::kMissingFile) {
            ESP_LOGW(TAG, "Ignoring %s (%s)", path, rpg::v2::BinErrorName(err));
        }
        failed_.store(table_.failed());
        return;
    }
    if (!table_.Commit(slot, px, hdr.width, hdr.height, NowMs())) {
        heap_caps_free(px);
        ESP_LOGW(TAG, "%s skipped: sprite budget full", path);
    }
    loaded_.store(table_.loaded());
    used_kb_.store(static_cast<int>(table_.used_bytes() / 1024));
}

// The zone's backdrop, row by row into the single map buffer (never a second
// 192 KB buffer). While it reads, the page shows the procedural backdrop.
void RpgCache::LoadMap(int zone) {
    char rel[40], path[rpg::v2::kPathMax];
    snprintf(rel, sizeof(rel), "%s/%s.bin", rpg::v2::kDirMaps, rpg::v2::kZoneDefs[zone].id);
    rpg::v2::AssetPath(path, sizeof(path), rel);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        map_zone_ = -1;  // the buffer is about to change
        map_state_ = assets::LoadState::kLoading;
    }
    if (map_px_ == nullptr) {
        map_px_ = static_cast<uint16_t*>(heap_caps_malloc(rpg::v2::kMapBytes, MALLOC_CAP_SPIRAM));
    }
    rpg::v2::MapReader reader;
    rpg::v2::BinError err = map_px_ == nullptr ? rpg::v2::BinError::kBufferSmall : reader.Open(path);
    for (int y = 0; err == rpg::v2::BinError::kOk && y < rpg::v2::kMapH; y++) {
        err = reader.ReadRow(y, map_px_ + y * rpg::v2::kMapW, rpg::v2::kMapW);
    }
    reader.Close();
    std::lock_guard<std::mutex> lock(mutex_);
    if (err == rpg::v2::BinError::kOk) {
        map_zone_ = zone;
    } else if (err != rpg::v2::BinError::kMissingFile) {
        ESP_LOGW(TAG, "Ignoring %s (%s)", path, rpg::v2::BinErrorName(err));
    }
    if (map_want_ == zone) {
        map_state_ = err == rpg::v2::BinError::kOk ? assets::LoadState::kReady : assets::LoadState::kMissing;
    }
}

void RpgCache::LoaderTask() {
    const int64_t t0 = esp_timer_get_time();
    // ---- Tier 1: wait (at most kTier1CapMs) for the save, then queue the
    // saved hero (with its fallbacks) and the equipped weapon first.
    for (int waited = 0;; waited += assets::kTier1PollMs) {
        const assets::Tier1 step = assets::Tier1Step(RpgGame::GetInstance().loaded(), waited);
        if (step == assets::Tier1::kWait) {
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(assets::kTier1PollMs)));
            continue;
        }
        if (step == assets::Tier1::kGo) {
            const rpg::SaveData sv = RpgGame::GetInstance().Snapshot();
            std::lock_guard<std::mutex> lock(mutex_);
            char path[rpg::v2::kPathMax];
            const auto cls = static_cast<rpg::PlayerClass>(sv.player_class);
            for (int n = 0; rpg::index::HeroCandidate(cls, sv.job_tier, n, path, sizeof(path)); n++) {
                table_.Request(path, NowMs(), true);
            }
            const rpg::v2::ItemId w = rpg::v2::ItemFromKey(sv.weapon);
            if (sv.weapon != rpg::kNoItem && rpg::v2::ItemPath(w, path, sizeof(path))) {
                table_.Request(path, NowMs(), true);
            }
        }
        break;
    }
    bool tier1_done = false;
    for (;;) {
        int slot = -1, map = -1;
        char path[rpg::v2::kPathMax] = {};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            slot = table_.NextToLoad();
            if (const rpg::cache::Slot* s = table_.Get(slot)) {
                strncpy(path, s->path, sizeof(path) - 1);
                if (!s->priority && !tier1_done) {
                    tier1_done = true;  // every Tier 1 entry is settled
                }
            } else if (map_want_ >= 0 && map_state_ == assets::LoadState::kUnloaded) {
                map = map_want_;
            } else if (!tier1_done) {
                tier1_done = true;
            }
        }
        if (tier1_done && !ready_.load()) {
            tier1_ms_ = static_cast<int>((esp_timer_get_time() - t0) / 1000);
            ESP_LOGI(TAG, "RPG art: Tier 1 in %d ms (%d sprite(s) in PSRAM)", tier1_ms_, loaded_.load());
            ready_.store(true, std::memory_order_release);
        }
        if (slot >= 0) {
            LoadSlot(slot, path);
            RpgGame::GetInstance().SetAssetsLoaded(loaded_.load() > 0);
        } else if (map >= 0) {
            LoadMap(map);
        } else {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // idle until the page asks for something
        }
    }
}

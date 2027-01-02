#include "rpg_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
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
constexpr int kMaxAliases = 160;          // index.txt renames kept (~12 KB PSRAM)
constexpr long kMaxIndexBytes = 16 * 1024;
enum MapResult : int { kMapNone = 0, kMapLoading, kMapSd, kMapFramed, kMapMissing, kMapBad };

void FreePsram(void*, uint16_t* px) { heap_caps_free(px); }

// "/sdcard/rpg_assets/<rel>" -> "<rel>".
const char* RelOf(const char* path) {
    const size_t n = strlen(rpg::v2::kAssetRoot);
    return path != nullptr && strncmp(path, rpg::v2::kAssetRoot, n) == 0 && path[n] == '/' ? path + n + 1 : path;
}

// Whole small text file into a heap buffer (NUL-terminated), nullptr if absent.
char* ReadSmallText(const char* path, long max, long* out_len) {
    *out_len = -1;
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return nullptr;
    fseek(f, 0, SEEK_END);
    const long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    *out_len = len;
    if (len <= 0 || len > max) {
        fclose(f);
        return nullptr;
    }
    char* buf = static_cast<char*>(malloc(static_cast<size_t>(len) + 1));
    if (buf != nullptr) {
        const size_t got = fread(buf, 1, static_cast<size_t>(len), f);
        buf[got] = 0;
    }
    fclose(f);
    return buf;
}
}  // namespace

const char* RpgCache::map_text() const {
    switch (map_result_.load()) {
        case kMapLoading: return "loading";
        case kMapSd: return "sd";
        case kMapFramed: return "sd (RPGS)";
        case kMapMissing: return "missing";
        case kMapBad: return "bad";
        default: return "none";
    }
}

// Audit fix: /sdcard/rpg_assets/index.txt (renames + facing per file) and
// <folder>/facing.txt, read once before the first sprite. Never in an LVGL
// callback: this runs on the rpg_cache loader task.
void RpgCache::LoadIndex() {
    char path[rpg::v2::kPathMax];
    long len = -1;
    rpg::v2::AssetPath(path, sizeof(path), "index.txt");
    char* text = ReadSmallText(path, kMaxIndexBytes, &len);
    if (text == nullptr) {
        if (len > kMaxIndexBytes) {
            ESP_LOGW(TAG, "UI diag: RPG %s is %ld bytes, ignored (max %ld)", path, len, kMaxIndexBytes);
        } else {
            ESP_LOGI(TAG, "UI diag: RPG %s: none (fixed names + numbered m_NNN / n_NNN only)", path);
        }
    } else {
        alias_storage_ = heap_caps_calloc(kMaxAliases, sizeof(rpg::index::Alias), MALLOC_CAP_SPIRAM);
        if (alias_storage_ != nullptr) {
            auto* table = new rpg::index::AliasTable(static_cast<rpg::index::Alias*>(alias_storage_), kMaxAliases);
            const rpg::index::AliasReport rep = table->Parse(text, strlen(text));
            alias_table_ = table;
            alias_count_ = rep.entries;
            if (rep.bad > 0 || rep.truncated) {
                ESP_LOGW(TAG, "UI diag: RPG index.txt: %d rename(s), %d bad line(s) (first: line %d)%s",
                         rep.entries, rep.bad, rep.first_bad_line, rep.truncated ? ", table full" : "");
            } else {
                ESP_LOGI(TAG, "UI diag: RPG index.txt: %d rename(s)", rep.entries);
            }
        }
        free(text);
    }
    static constexpr const char* kFolders[4] = {"hero", "mobs", "items", "npcs"};  // AssetKind order
    for (int k = 0; k < 4; k++) {
        char rel[24];
        snprintf(rel, sizeof(rel), "%s/facing.txt", kFolders[k]);
        rpg::v2::AssetPath(path, sizeof(path), rel);
        char* t = ReadSmallText(path, 64, &len);
        if (t == nullptr) continue;
        folder_facing_[k] = static_cast<int8_t>(rpg::index::ParseFacingWord(t));
        ESP_LOGI(TAG, "UI diag: RPG %s: %s", rel,
                 folder_facing_[k] == static_cast<int8_t>(rpg::index::FacingTag::kLeft)    ? "art faces left"
                 : folder_facing_[k] == static_cast<int8_t>(rpg::index::FacingTag::kRight) ? "art faces right"
                                                                                           : "unreadable, ignored");
        free(t);
    }
}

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
        out->faces_left = s->faces_left;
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
        out->faces_left = s->faces_left;
    }
    return true;
}

assets::LoadState RpgCache::Map(int zone, Image* out) {
    if (out != nullptr) *out = Image{};
    if (!sd_ || zone < 0 || zone >= rpg::v2::kZones) return assets::LoadState::kMissing;
    if (zone != map_want_) {
        map_want_ = zone;
        map_found_ = false;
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
// `path` is the canonical name the page asked for; the file read may be its
// index.txt rename or its numbered name (index::FileCandidate). Every
// outcome but success is logged once per slot ("UI diag: RPG asset ...").
void RpgCache::LoadSlot(int slot, const char* path) {
    const char* rel = RelOf(path);
    const auto* aliases = static_cast<const rpg::index::AliasTable*>(alias_table_);
    char file[rpg::v2::kPathMax] = {};
    char tried[160] = {};
    rpg::index::FacingTag tag = rpg::index::FacingTag::kUnset;
    rpg::v2::SpriteHeader hdr;
    rpg::v2::BinError err = rpg::v2::BinError::kMissingFile;
    char cand[48];
    for (int n = 0; rpg::index::FileCandidate(rel, aliases, n, cand, sizeof(cand), &tag); n++) {
        rpg::v2::AssetPath(file, sizeof(file), cand);
        err = rpg::v2::ProbeSpriteFile(file, &hdr);
        if (err != rpg::v2::BinError::kMissingFile) break;  // this name exists: use it (or report it)
        const size_t used = strlen(tried);
        snprintf(tried + used, sizeof(tried) - used, "%s%s", used > 0 ? ", " : "", cand);
    }
    const rpg::index::AssetKind kind = rpg::index::KindOfPath(path);
    const int k = static_cast<int>(kind);
    const bool faces_left = rpg::index::FacesLeft(
        tag, k < 4 ? static_cast<rpg::index::FacingTag>(folder_facing_[k]) : rpg::index::FacingTag::kUnset, kind);
    uint16_t* px = nullptr;
    uint8_t* mask = nullptr;
    bool over_cap = false;
    // PR C: a file over its folder's size cap counts as missing (procedural art).
    if (err == rpg::v2::BinError::kOk && !rpg::index::SpriteCapOk(path, hdr.width, hdr.height)) {
        err = rpg::v2::BinError::kBadSize;
        over_cap = true;
    }
    if (err == rpg::v2::BinError::kOk) {
        const size_t n = rpg::v2::SpritePixelCount(hdr.width, hdr.height);
        const size_t m = rpg::v2::SpriteMaskBytes(hdr.width, hdr.height);
        px = static_cast<uint16_t*>(heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM));
        mask = static_cast<uint8_t*>(heap_caps_malloc(m, MALLOC_CAP_SPIRAM));
        err = px == nullptr || mask == nullptr ? rpg::v2::BinError::kBufferSmall
                                               : rpg::v2::LoadSpriteFile(file, &hdr, px, n, mask, m);
        if (err == rpg::v2::BinError::kOk) rpg::cache::ApplyMask(px, mask, n, rpg::art::kKey);
    }
    heap_caps_free(mask);
    if (err != rpg::v2::BinError::kOk) {
        char why[112];
        if (err == rpg::v2::BinError::kMissingFile) {
            missing_.fetch_add(1);
            ESP_LOGI(TAG, "UI diag: RPG asset missing: %s (tried %s) -> built-in art", rel, tried);
        } else if (over_cap) {
            rejected_.fetch_add(1);
            rpg::index::DescribeCap(path, hdr.width, hdr.height, why, sizeof(why));
            ESP_LOGW(TAG, "UI diag: RPG asset too big: %s: %s -> built-in art", RelOf(file), why);
        } else {
            rejected_.fetch_add(1);
            rpg::v2::DescribeBinFile(file, why, sizeof(why));
            ESP_LOGW(TAG, "UI diag: RPG asset bad: %s (%s): %s -> built-in art", RelOf(file),
                     rpg::v2::BinErrorName(err), why);
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (err != rpg::v2::BinError::kOk) {
        heap_caps_free(px);
        table_.Fail(slot);
        failed_.store(table_.failed());
        return;
    }
    if (!table_.Commit(slot, px, hdr.width, hdr.height, NowMs(), faces_left)) {
        heap_caps_free(px);
        ESP_LOGW(TAG, "UI diag: RPG asset %s skipped: sprite budget full", RelOf(file));
    }
    loaded_.store(table_.loaded());
    used_kb_.store(static_cast<int>(table_.used_bytes() / 1024));
}

// The zone's backdrop, row by row into the single map buffer (never a second
// 192 KB buffer). While it reads, the page shows the procedural backdrop.
// Tries the index.txt rename of the zone id, then maps/<zone id>.bin; the
// result is logged (missing / bad with the byte count) so a dark-fade
// fallback always says why.
void RpgCache::LoadMap(int zone) {
    char rel[40], path[rpg::v2::kPathMax];
    snprintf(rel, sizeof(rel), "%s/%s.bin", rpg::v2::kDirMaps, rpg::v2::kZoneDefs[zone].id);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        map_zone_ = -1;  // the buffer is about to change
        map_state_ = assets::LoadState::kLoading;
    }
    map_result_.store(kMapLoading);
    if (map_px_ == nullptr) {
        map_px_ = static_cast<uint16_t*>(heap_caps_malloc(rpg::v2::kMapBytes, MALLOC_CAP_SPIRAM));
    }
    const auto* aliases = static_cast<const rpg::index::AliasTable*>(alias_table_);
    rpg::v2::MapReader reader;
    rpg::v2::BinError err = map_px_ == nullptr ? rpg::v2::BinError::kBufferSmall : rpg::v2::BinError::kMissingFile;
    char tried[96] = {};
    char cand[48];
    for (int n = 0; map_px_ != nullptr && rpg::index::FileCandidate(rel, aliases, n, cand, sizeof(cand)); n++) {
        rpg::v2::AssetPath(path, sizeof(path), cand);
        err = reader.Open(path);
        if (err == rpg::v2::BinError::kOk) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (map_want_ == zone) map_found_ = true;  // PR #72: the page stays dark until it's in
        }
        if (err != rpg::v2::BinError::kMissingFile) break;
        const size_t used = strlen(tried);
        snprintf(tried + used, sizeof(tried) - used, "%s%s", used > 0 ? ", " : "", cand);
    }
    for (int y = 0; err == rpg::v2::BinError::kOk && y < rpg::v2::kMapH; y++) {
        err = reader.ReadRow(y, map_px_ + y * rpg::v2::kMapW, rpg::v2::kMapW);
    }
    const bool framed = reader.framed();
    const long bytes = reader.file_bytes();
    char head[112] = {};
    if (err != rpg::v2::BinError::kOk && err != rpg::v2::BinError::kMissingFile) {
        rpg::v2::DescribeBinHead(reader.head(), reader.head_len(), bytes, head, sizeof(head));
    }
    reader.Close();
    if (err == rpg::v2::BinError::kOk) {
        map_result_.store(framed ? kMapFramed : kMapSd);
        ESP_LOGI(TAG, "UI diag: RPG map %s: loaded (%s)", RelOf(path), framed ? "RPGS 640x150" : "raw 640x150");
    } else if (err == rpg::v2::BinError::kMissingFile) {
        map_result_.store(kMapMissing);
        ESP_LOGI(TAG, "UI diag: RPG map missing: %s (tried %s) -> procedural backdrop", rel, tried);
    } else {
        map_result_.store(kMapBad);
        ESP_LOGW(TAG,
                 "UI diag: RPG map bad: %s (%s): %s; need %u bytes raw RGB565 640x150 or %u bytes RPGS 640x150 "
                 "-> procedural backdrop",
                 RelOf(path), rpg::v2::BinErrorName(err), head, static_cast<unsigned>(rpg::v2::kMapBytes),
                 static_cast<unsigned>(rpg::v2::kFramedMapBytes));
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (err == rpg::v2::BinError::kOk) map_zone_ = zone;
    if (map_want_ == zone) {
        map_state_ = err == rpg::v2::BinError::kOk ? assets::LoadState::kReady : assets::LoadState::kMissing;
    }
}

const RpgCache::Image* RpgCache::Ui(int id) const {
    if (id < 0 || id >= rpg::uikit::kCount || !ui_done_.load(std::memory_order_acquire)) return nullptr;
    return ui_[id].ok() ? &ui_[id] : nullptr;
}

// PR D: every rpg_ui_kit.h entry into its own PSRAM buffers. Missing files
// are normal (the drawn fallbacks stay); a file over its cap or with a bad
// header is logged once and skipped. Published with one release store.
void RpgCache::LoadUiKit() {
    int loaded = 0, missing = 0, bad = 0;
    if (sd_) {
        for (int i = 0; i < rpg::uikit::kCount; i++) {
            if (!rpg::uikit::kEntries[i].wired) continue;  // sliced for later screens: no PSRAM now
            char file[rpg::v2::kPathMax];
            rpg::v2::AssetPath(file, sizeof(file), rpg::uikit::kEntries[i].file);
            rpg::v2::SpriteHeader hdr;
            rpg::v2::BinError err = rpg::v2::ProbeSpriteFile(file, &hdr);
            if (err == rpg::v2::BinError::kMissingFile) {
                missing++;
                continue;
            }
            if (err == rpg::v2::BinError::kOk && !rpg::uikit::FitsCap(i, hdr.width, hdr.height)) {
                err = rpg::v2::BinError::kBadSize;
            }
            uint16_t* px = nullptr;
            uint8_t* mask = nullptr;
            if (err == rpg::v2::BinError::kOk) {
                const size_t n = rpg::v2::SpritePixelCount(hdr.width, hdr.height);
                const size_t m = rpg::v2::SpriteMaskBytes(hdr.width, hdr.height);
                px = static_cast<uint16_t*>(heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM));
                mask = static_cast<uint8_t*>(heap_caps_malloc(m, MALLOC_CAP_SPIRAM));
                err = px == nullptr || mask == nullptr ? rpg::v2::BinError::kBufferSmall
                                                       : rpg::v2::LoadSpriteFile(file, &hdr, px, n, mask, m);
                if (err == rpg::v2::BinError::kOk) rpg::cache::ApplyMask(px, mask, n, rpg::art::kKey);
            }
            heap_caps_free(mask);
            if (err != rpg::v2::BinError::kOk) {
                heap_caps_free(px);
                bad++;
                ESP_LOGW(TAG, "UI diag: RPG ui kit %s rejected (%s, %dx%d, cap %ux%u) -> built-in",
                         rpg::uikit::kEntries[i].file, rpg::v2::BinErrorName(err), hdr.width, hdr.height,
                         static_cast<unsigned>(rpg::uikit::kEntries[i].max_w),
                         static_cast<unsigned>(rpg::uikit::kEntries[i].max_h));
                continue;
            }
            ui_[i].px = px;
            ui_[i].w = hdr.width;
            ui_[i].h = hdr.height;
            ui_[i].faces_left = false;
            loaded++;
        }
    }
    ui_loaded_ = loaded;
    int wired = 0;
    for (const rpg::uikit::Entry& e : rpg::uikit::kEntries) wired += e.wired ? 1 : 0;
    ESP_LOGI(TAG, "UI diag: RPG ui kit %d loaded, %d missing, %d rejected (of %d in use)", loaded, missing, bad, wired);
    ui_done_.store(true, std::memory_order_release);
}

void RpgCache::LoaderTask() {
    const int64_t t0 = esp_timer_get_time();
    LoadIndex();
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
            for (int n = 0; rpg::index::HeroCandidate(cls, sv.job_tier, sv.level, n, path, sizeof(path)); n++) {
                table_.Request(path, NowMs(), true);
            }
            const rpg::v2::ItemId w = rpg::v2::ItemFromKey(sv.weapon);
            if (sv.weapon != rpg::kNoItem && rpg::v2::ItemPath(w, path, sizeof(path))) {
                table_.Request(path, NowMs(), true);
            }
            // PR #72: the saved zone's map is Tier 1 too, so the first RPG
            // frame already has it (no procedural backdrop, then a swap).
            char id[sizeof(sv.map_id) + 1] = {};
            memcpy(id, sv.map_id, sizeof(sv.map_id));
            const int zone = rpg::ZoneIndex(id);
            if (zone >= 0 && map_want_ < 0) {
                map_want_ = zone;
                map_found_ = false;
                map_state_ = assets::LoadState::kUnloaded;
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
            const rpg::cache::Slot* s = table_.Get(slot);
            const bool map_due = map_want_ >= 0 && map_state_ == assets::LoadState::kUnloaded;
            // PR #72: the wanted map goes before every non-priority sprite
            // (mobs, NPCs, items): it covers the whole view, and it loading
            // last is what let the 300 ms dark hold run out on a zone entry.
            if (map_due && (s == nullptr || !s->priority)) {
                slot = -1;
                map = map_want_;
            } else if (s != nullptr) {
                strncpy(path, s->path, sizeof(path) - 1);
                if (!s->priority && !tier1_done) {
                    tier1_done = true;  // every Tier 1 entry (and the map) is settled
                }
            } else if (!tier1_done) {
                tier1_done = true;
            }
            busy_.store(!tier1_done || map >= 0, std::memory_order_relaxed);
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
            busy_.store(!tier1_done, std::memory_order_relaxed);
        } else if (tier1_done && !ui_done_.load()) {
            LoadUiKit();  // PR D: once, when nothing on screen waits for the card
        } else {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);  // idle until the page asks for something
        }
    }
}

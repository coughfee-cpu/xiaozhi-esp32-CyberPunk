#include "save_mirror.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "config.h"
#include "cyberdeck_settings.h"
#include "rpg_cache.h"
#include "rpg_game.h"
#include "save_file_io.h"
#include "save_format.h"
#include "save_guard.h"
#include "tama_game.h"

#define TAG "SaveMirror"

namespace {

constexpr const char* kDir = SD_MOUNT_POINT "/save";
constexpr const char* kSettingsPath = SD_MOUNT_POINT "/save/settings.txt";
constexpr const char* kTamaPath = SD_MOUNT_POINT "/save/tama.sav";
constexpr const char* kRpgPath = SD_MOUNT_POINT "/save/rpg.sav";
constexpr size_t kMaxSettingsFile = 2048;
constexpr uint32_t kTaskStack = 5120;  // FATFS write path + a PetState copy
constexpr UBaseType_t kTaskPriority = 1;

bool ValidSettings(const uint8_t* data, size_t len) {
    save_format::SettingsMirror m;
    return save_format::ParseSettings(reinterpret_cast<const char*>(data), len, m);
}

bool ValidTama(const uint8_t* data, size_t len) {
    const uint8_t* payload = nullptr;
    size_t n = 0;
    return save_format::UnframeBlob(data, len, &payload, &n);
}

bool ValidRpg(const uint8_t* data, size_t len) {
    rpg::SaveData s;
    return rpg::UnframeSave(data, len, s);
}

// The first valid copy of `path` (the file, a leftover .tmp, then the .bak).
bool ReadFile(const char* path, std::vector<uint8_t>& out, size_t max_bytes, save_io::Validator valid) {
    save_io::Source from = save_io::Source::kNone;
    if (!save_io::ReadValid(path, max_bytes, valid, out, &from)) {
        return false;
    }
    if (from != save_io::Source::kMain) {
        ESP_LOGW(TAG, "%s unreadable: using its %s copy", path, save_io::SourceName(from));
    }
    return true;
}

// <path>.tmp, fsync, then replace <path>. The first replace of each file per
// boot keeps the old one as <path>.bak (one generation).
bool WriteFileAtomic(const char* path, const void* data, size_t len, bool& bak_done) {
    mkdir(kDir, 0775);  // EEXIST is fine
    const save_io::WriteResult r = save_io::WriteReplace(path, data, len, !bak_done);
    if (r == save_io::WriteResult::kFailed) {
        ESP_LOGW(TAG, "Can't write %s", path);
        return false;
    }
    if (!bak_done) {
        bak_done = true;
        if (r == save_io::WriteResult::kWrittenBak) {
            ESP_LOGI(TAG, "Previous %s kept as .bak", path);
        }
    }
    return true;
}

}  // namespace

void SaveMirror::RestoreAndStart(bool sd_mounted, const std::function<void(int volume)>& on_settings_restored) {
    if (!sd_mounted) {
        ESP_LOGI(TAG, "No microSD: saves stay in NVS only");
        return;
    }
    auto& settings = CyberdeckSettings::GetInstance();
    std::vector<uint8_t> data;
    if (settings.nvs_was_empty()) {
        save_format::SettingsMirror m;
        if (ReadFile(kSettingsPath, data, kMaxSettingsFile, ValidSettings) &&
            save_format::ParseSettings(reinterpret_cast<const char*>(data.data()), data.size(), m)) {
            settings.ApplyMirror(m.brightness, m.volume, m.timeout_s, m.dnd, m.lock_voice, m.mp3_repeat, m.mp3_viz,
                                 m.affection);
            ESP_LOGI(TAG, "NVS was empty: settings restored from %s (brightness %d, volume %d, timeout %d)",
                     kSettingsPath, m.brightness, m.volume, m.timeout_s);
            if (on_settings_restored) {
                on_settings_restored(m.volume);
            }
        } else {
            ESP_LOGI(TAG, "NVS was empty and %s is missing / invalid: defaults", kSettingsPath);
        }
    }
    // The pet: TamaGame uses it when NVS has no valid "tama"/"pet" blob, or only
    // a brand-new one while the card holds progress (save_guard.h).
    const uint8_t* payload = nullptr;
    size_t len = 0;
    if (ReadFile(kTamaPath, data, save_format::kBlobHeader + save_format::kMaxBlob, ValidTama) &&
        save_format::UnframeBlob(data.data(), data.size(), &payload, &len)) {
        TamaGame::GetInstance().SetSdFallback(payload, len);
    }
    // The [ RPG ] character: same rule (save_guard.h).
    if (ReadFile(kRpgPath, data, save_format::kBlobHeader + save_format::kMaxBlob, ValidRpg)) {
        RpgGame::GetInstance().SetSdFallback(data.data(), data.size());
    }
    ready_.store(true);
    if (xTaskCreatePinnedToCore([](void* arg) { static_cast<SaveMirror*>(arg)->Task(); }, "save_mirror",
                                kTaskStack, this, kTaskPriority, &task_, 0) != pdPASS) {
        task_ = nullptr;
        ready_.store(false);
        ESP_LOGW(TAG, "No writer task: saves stay in NVS only");
        return;
    }
    // A first backup right away (current NVS values, or the restored ones).
    // The pet is written once TamaGame has loaded it (see WriteTama).
    RequestSettings();
    RequestTama();
}

void SaveMirror::RequestSettings() {
    want_settings_.store(true);
    if (TaskHandle_t t = task_; t != nullptr) {
        xTaskNotifyGive(t);
    }
}

void SaveMirror::RequestTama() {
    want_tama_.store(true);
    if (TaskHandle_t t = task_; t != nullptr) {
        xTaskNotifyGive(t);
    }
}

void SaveMirror::RequestRpg() {
    want_rpg_.store(true);
    if (TaskHandle_t t = task_; t != nullptr) {
        xTaskNotifyGive(t);
    }
}

void SaveMirror::Task() {
    for (;;) {
        // Wake on a request, or after a minute to retry a rate-limited pet write.
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60 * 1000));
        // PR #72: while the RPG loads the art it shows next (Tier 1, a zone's
        // map), wait so the two don't share the SD bus; bounded, so a mirror
        // write is late by at most kDeferCapMs, never dropped. FlushNow (PWR
        // power-off) never waits.
        // PR #76: also while a fight is on screen (at most kCombatDeferCapMs).
        const int64_t t0 = esp_timer_get_time();
        for (;;) {
            const int waited = static_cast<int>((esp_timer_get_time() - t0) / 1000);
            const int wait = std::max(save_guard::DeferMs(RpgCache::GetInstance().busy(), waited),
                                      save_guard::CombatDeferMs(combat(), waited));
            if (wait <= 0) break;
            vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(wait)));
        }
        WritePending(false);
    }
}

void SaveMirror::FlushNow() {
    if (!ready_.load()) {
        return;
    }
    WritePending(true);
}

void SaveMirror::WritePending(bool force_tama) {
    std::unique_lock<std::timed_mutex> lock(io_mutex_, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(1000))) {
        return;
    }
    // PR #76: `writing` + start / end for the UI render spike line (only when
    // something is pending: the minute wake-ups write nothing).
    const bool any = want_settings_.load() || want_rpg_.load() || want_tama_.load();
    if (any) {
        sd_start_us_.store(esp_timer_get_time(), std::memory_order_relaxed);
        writing_.store(true, std::memory_order_relaxed);
    }
    if (want_settings_.exchange(false) && !WriteSettings()) {
        want_settings_.store(true);  // retried on the next request / minute
    }
    if (want_rpg_.exchange(false) && !WriteRpg() && RpgGame::GetInstance().loaded()) {
        want_rpg_.store(true);
    }
    if (want_tama_.load()) {
        const int64_t now = esp_timer_get_time();
        if (force_tama || last_tama_us_ == 0 || now - last_tama_us_ >= kTamaMinIntervalUs) {
            want_tama_.store(false);
            if (WriteTama()) {
                last_tama_us_ = now;
            } else if (TamaGame::GetInstance().loaded()) {
                want_tama_.store(true);
            }
        }
    }
    if (any) {
        writing_.store(false, std::memory_order_relaxed);
        sd_end_us_.store(esp_timer_get_time(), std::memory_order_relaxed);
    }
}

bool SaveMirror::WriteSettings() {
    auto& settings = CyberdeckSettings::GetInstance();
    const CyberdeckConfig cfg = settings.Get();
    save_format::SettingsMirror m;
    m.brightness = static_cast<int>(cfg.brightness);
    m.volume = static_cast<int>(cfg.volume);
    m.timeout_s = static_cast<int>(cfg.screen_timeout_s);
    m.dnd = cfg.dnd ? 1 : 0;
    m.lock_voice = cfg.lock_voice_wake ? 1 : 0;
    m.mp3_repeat = static_cast<int>(cfg.mp3_repeat);
    m.mp3_viz = static_cast<int>(cfg.mp3_viz);
    m.affection = static_cast<int>(settings.affection());
    const std::string text = save_format::FormatSettings(m);
    return WriteFileAtomic(kSettingsPath, text.data(), text.size(), bak_settings_);
}

bool SaveMirror::WriteTama() {
    auto& game = TamaGame::GetInstance();
    if (!game.loaded()) {
        return false;  // never back up the blank engine before the pet loaded
    }
    const tama::PetState st = game.Snapshot();
    const std::vector<uint8_t> framed = save_format::FrameBlob(&st, sizeof(st));
    if (!WriteFileAtomic(kTamaPath, framed.data(), framed.size(), bak_tama_)) {
        return false;
    }
    ESP_LOGI(TAG, "Pet mirrored to %s", kTamaPath);
    return true;
}

bool SaveMirror::WriteRpg() {
    auto& game = RpgGame::GetInstance();
    if (!game.loaded()) {
        return false;  // never back up a blank character before the save loaded
    }
    const rpg::SaveData st = game.Snapshot();
    const std::vector<uint8_t> framed = rpg::FrameSave(st);
    if (!WriteFileAtomic(kRpgPath, framed.data(), framed.size(), bak_rpg_)) {
        return false;
    }
    ESP_LOGI(TAG, "RPG mirrored to %s", kRpgPath);
    return true;
}

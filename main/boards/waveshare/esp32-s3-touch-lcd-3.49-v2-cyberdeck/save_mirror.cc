#include "save_mirror.h"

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
#include "rpg_game.h"
#include "save_format.h"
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

// Reads `path`, or `path`.tmp when the rename after a write didn't happen.
bool ReadFile(const char* path, std::vector<uint8_t>& out, size_t max_bytes) {
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    for (const char* p : {path, static_cast<const char*>(tmp)}) {
        FILE* f = fopen(p, "rb");
        if (f == nullptr) {
            continue;
        }
        out.clear();
        uint8_t buf[256];
        size_t n = 0;
        bool too_big = false;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            if (out.size() + n > max_bytes) {
                too_big = true;
                break;
            }
            out.insert(out.end(), buf, buf + n);
        }
        fclose(f);
        if (!too_big && !out.empty()) {
            return true;
        }
    }
    return false;
}

// <path>.tmp, fsync, then replace <path>.
bool WriteFileAtomic(const char* path, const void* data, size_t len) {
    mkdir(kDir, 0775);  // EEXIST is fine
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE* f = fopen(tmp, "wb");
    if (f == nullptr) {
        ESP_LOGW(TAG, "Can't write %s", tmp);
        return false;
    }
    const bool ok = fwrite(data, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "Short write: %s", tmp);
        unlink(tmp);
        return false;
    }
    unlink(path);  // FAT rename() won't replace an existing file
    if (rename(tmp, path) != 0) {
        ESP_LOGW(TAG, "rename %s failed (kept the .tmp)", tmp);
        return false;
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
        if (ReadFile(kSettingsPath, data, kMaxSettingsFile) &&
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
    // The pet: TamaGame uses it only if NVS has no valid "tama"/"pet" blob.
    const uint8_t* payload = nullptr;
    size_t len = 0;
    if (ReadFile(kTamaPath, data, save_format::kBlobHeader + save_format::kMaxBlob) &&
        save_format::UnframeBlob(data.data(), data.size(), &payload, &len)) {
        TamaGame::GetInstance().SetSdFallback(payload, len);
    }
    // The [ RPG ] character: RpgGame uses it only if NVS "rpg" has none.
    if (ReadFile(kRpgPath, data, save_format::kBlobHeader + save_format::kMaxBlob)) {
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
    return WriteFileAtomic(kSettingsPath, text.data(), text.size());
}

bool SaveMirror::WriteTama() {
    auto& game = TamaGame::GetInstance();
    if (!game.loaded()) {
        return false;  // never back up the blank engine before the pet loaded
    }
    const tama::PetState st = game.Snapshot();
    const std::vector<uint8_t> framed = save_format::FrameBlob(&st, sizeof(st));
    if (!WriteFileAtomic(kTamaPath, framed.data(), framed.size())) {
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
    if (!WriteFileAtomic(kRpgPath, framed.data(), framed.size())) {
        return false;
    }
    ESP_LOGI(TAG, "RPG mirrored to %s", kRpgPath);
    return true;
}

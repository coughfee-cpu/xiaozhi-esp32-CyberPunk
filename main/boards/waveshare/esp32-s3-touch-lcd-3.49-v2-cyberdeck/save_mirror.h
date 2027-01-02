#ifndef CYBERDECK_SAVE_MIRROR_H
#define CYBERDECK_SAVE_MIRROR_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// MicroSD mirror of the NVS saves, so a full-chip flash (merged-binary.bin at
// 0x0 erases NVS) doesn't lose the pet or the settings:
//   /sdcard/save/settings.txt  brightness, volume, screen timeout, DND, LOCK
//                              VOICE WAKE, MP3 repeat / VIZ, ANYA affection
//   /sdcard/save/tama.sav      the [ TAMA ] PetState blob (NVS "tama"/"pet")
//   /sdcard/save/rpg.sav       the [ RPG ] SaveData blob (NVS "rpg"/"save", Phase 4A;
//                              written after each RPG NVS save, never rate-limited)
// NVS stays the primary store. At boot (main task, after the SD mount, before
// AnyaBehaviorManager loads the pet) RestoreAndStart() restores the settings
// only if NVS cyberdeck_cfg was empty, and hands TamaGame / RpgGame the card
// copies, which they use when NVS has none or only a brand-new save while the
// card holds progress (save_guard.h: a card-less boot after a full flash must
// never end with a new egg / Lv 1 save over the card). Afterwards every NVS
// save asks the low-priority `save_mirror` task (core 0) to rewrite the file:
// settings at once, the pet at most once a minute. Files are written as
// <name>.tmp, then renamed; the first replace of each file per boot keeps the
// old one as <name>.bak. Reads take the first valid copy of the file, a
// leftover .tmp, then the .bak (save_file_io.h). No card: NVS only.
// Never called from the LVGL task; no SD I/O happens in the callers.
class SaveMirror {
public:
    static SaveMirror& GetInstance() {
        static SaveMirror instance;
        return instance;
    }

    // `on_settings_restored` runs (caller's task) when settings came from the
    // card, so the board can re-apply brightness / volume.
    void RestoreAndStart(bool sd_mounted, const std::function<void(int volume)>& on_settings_restored);
    void RequestSettings();  // any task: cheap (flag + task notification)
    void RequestTama();      // any task: cheap
    void RequestRpg();       // any task: cheap
    // PWR power-off: write whatever is pending now, on the caller's task
    // (waits at most ~1 s for a write in progress).
    void FlushNow();
    bool active() const { return ready_.load(); }

    // PR #76: a fight is on screen (set by the display with GameRealtime).
    // Routine NVS saves (RPG, TAMA, steps) and mirror writes wait while it is
    // on (save_guard.h caps); urgent saves and FlushNow never wait.
    void SetCombat(bool on) { combat_.store(on, std::memory_order_relaxed); }
    bool combat() const { return combat_.load(std::memory_order_relaxed); }
    // PR #76 diagnostics: the last NVS commit (tag is a string literal) and
    // the SD mirror writes, for the `UI render spike` line.
    void NoteFlashWrite(const char* tag, int64_t start_us, int64_t end_us) {
        flash_tag_.store(tag, std::memory_order_relaxed);
        flash_start_us_.store(start_us, std::memory_order_relaxed);
        flash_end_us_.store(end_us, std::memory_order_relaxed);
    }
    const char* flash_tag() const { return flash_tag_.load(std::memory_order_relaxed); }
    int64_t flash_start_us() const { return flash_start_us_.load(std::memory_order_relaxed); }
    int64_t flash_end_us() const { return flash_end_us_.load(std::memory_order_relaxed); }
    bool writing() const { return writing_.load(std::memory_order_relaxed); }
    int64_t sd_start_us() const { return sd_start_us_.load(std::memory_order_relaxed); }
    int64_t sd_end_us() const { return sd_end_us_.load(std::memory_order_relaxed); }

    static constexpr int64_t kTamaMinIntervalUs = 60LL * 1000 * 1000;

private:
    SaveMirror() = default;
    void Task();
    void WritePending(bool force_tama);
    bool WriteSettings();
    bool WriteTama();
    bool WriteRpg();

    std::atomic<bool> ready_{false};
    std::atomic<bool> want_settings_{false};
    std::atomic<bool> want_tama_{false};
    std::atomic<bool> want_rpg_{false};
    std::atomic<bool> combat_{false};
    std::atomic<bool> writing_{false};
    std::atomic<const char*> flash_tag_{nullptr};
    std::atomic<int64_t> flash_start_us_{0};
    std::atomic<int64_t> flash_end_us_{0};
    std::atomic<int64_t> sd_start_us_{0};
    std::atomic<int64_t> sd_end_us_{0};
    std::timed_mutex io_mutex_;
    TaskHandle_t task_ = nullptr;
    int64_t last_tama_us_ = 0;
    // The first replace of each file this boot keeps the old one as .bak
    // (written only under io_mutex_).
    bool bak_settings_ = false;
    bool bak_tama_ = false;
    bool bak_rpg_ = false;
};

#endif  // CYBERDECK_SAVE_MIRROR_H

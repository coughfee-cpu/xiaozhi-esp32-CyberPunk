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

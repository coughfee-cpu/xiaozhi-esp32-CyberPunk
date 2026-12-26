#ifndef CYBERDECK_SFX_PLAYER_H
#define CYBERDECK_SFX_PLAYER_H

#include <atomic>
#include <cstdint>
#include <mutex>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "audio_guard.h"

// PR #48: TAMA / RPG sound effects. The page callbacks (LVGL task) only
// Post() a sound id: a short mutex + a task notification, never the codec,
// the speaker open or the main task. The "sfx" task (PSRAM stack) re-checks
// the speaker gate at play time (screen_policy.h StateAllowsSfx, music, SD
// clip, DND) and starts the sound with Application::PlaySound. A sound older
// than audioguard::kSfxTtlUs (400 ms) is dropped, never played late; while the
// previous sound is still being decoded / played it waits (up to the TTL).
//
// Before PR #48 each sound was an Application::Schedule(PlaySound) whose Opus
// packets then waited for the stock prio-2 decoder; with the MultiNet wake
// word running and TAMA redrawing, they sat undecoded until the ANYA tab freed
// the CPU and then burst out together.
class SfxPlayer {
public:
    enum Sound : uint8_t { kPopup = 0, kExclamation, kVibration, kSuccess, kSoundCount };

    static SfxPlayer& GetInstance() {
        static SfxPlayer instance;
        return instance;
    }

    // Starts the task (LateInitialize, after the audio service).
    void Start();
    // Any task, never blocks on audio. Returns false when the player isn't
    // running (the sound is dropped).
    bool Post(Sound sound);

    int queued();
    uint32_t played() const { return played_.load(); }
    // Full queue + expired + refused by the gate at play time.
    uint32_t dropped();

private:
    SfxPlayer() = default;
    void Task();

    std::mutex mutex_;
    audioguard::SfxQueue queue_;
    TaskHandle_t task_ = nullptr;
    std::atomic<uint32_t> played_{0};
    std::atomic<uint32_t> blocked_{0};
};

#endif  // CYBERDECK_SFX_PLAYER_H

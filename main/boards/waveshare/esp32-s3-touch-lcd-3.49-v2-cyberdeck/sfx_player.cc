#include "sfx_player.h"

#include <string_view>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "application.h"
#include "assets/lang_config.h"
#include "config.h"
#include "cyberdeck_settings.h"
#include "frame_policy.h"
#include "music_player.h"
#include "screen_policy.h"
#include "sd_voice.h"

#define TAG "SfxPlayer"

namespace {

constexpr uint32_t kSfxTaskStack = 4096;  // PSRAM: OGG demux + the codec open
constexpr UBaseType_t kSfxTaskPriority = framepolicy::kSfxPriority;  // above LVGL (3), on core 0
constexpr int kRetryMs = 20;                 // speaker busy: look again

std::string_view SoundOf(uint8_t sound) {
    switch (sound) {
        case SfxPlayer::kExclamation:
            return Lang::Sounds::OGG_EXCLAMATION;
        case SfxPlayer::kVibration:
            return Lang::Sounds::OGG_VIBRATION;
        case SfxPlayer::kSuccess:
            return Lang::Sounds::OGG_SUCCESS;
        default:
            return Lang::Sounds::OGG_POPUP;
    }
}

}  // namespace

void SfxPlayer::Start() {
    if (task_ != nullptr) {
        return;
    }
    auto* stack = static_cast<StackType_t*>(heap_caps_malloc(kSfxTaskStack, MALLOC_CAP_SPIRAM));
    auto* tcb = static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (stack == nullptr || tcb == nullptr) {
        heap_caps_free(stack);
        heap_caps_free(tcb);
        ESP_LOGE(TAG, "No memory for the SFX task: TAMA / RPG sounds are off");
        return;
    }
    task_ = xTaskCreateStaticPinnedToCore([](void* arg) { static_cast<SfxPlayer*>(arg)->Task(); }, "sfx",
                                          kSfxTaskStack, this, kSfxTaskPriority, stack, tcb,
                                          framepolicy::kAudioCore);  // PR #49: never on the UI core
    if (task_ == nullptr) {
        ESP_LOGE(TAG, "Failed to start the SFX task");
    }
}

bool SfxPlayer::Post(Sound sound) {
    if (task_ == nullptr) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = esp_timer_get_time();
        queue_.ExpireAll(now);  // PR #53: a starved task never leaves stale sounds "queued"
        queue_.Push(static_cast<uint8_t>(sound), now);
        active_until_us_.store(now + static_cast<int64_t>(framepolicy::kSfxActiveMs) * 1000);
    }
    xTaskNotifyGive(task_);
    return true;
}

int SfxPlayer::queued() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.ExpireAll(esp_timer_get_time());  // PR #53: only sounds that can still play
    return queue_.size();
}

uint32_t SfxPlayer::dropped() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.ExpireAll(esp_timer_get_time());
    return queue_.dropped() + queue_.expired() + blocked_.load();
}

uint32_t SfxPlayer::expired() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.ExpireAll(esp_timer_get_time());
    return queue_.expired();
}

uint32_t SfxPlayer::full() {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.dropped();
}

void SfxPlayer::Task() {
    auto& app = Application::GetInstance();
    TickType_t wait = portMAX_DELAY;
    while (true) {
        ulTaskNotifyTake(pdTRUE, wait);
        audioguard::SfxItem item;
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.ExpireOlderThan(esp_timer_get_time());
            have = queue_.Front(&item);
        }
        if (!have) {
            wait = portMAX_DELAY;
            continue;
        }
        auto& music = MusicPlayer::GetInstance();
        const bool music_audible = music.state() == MusicPlayer::State::kPlaying && !music.held();
        const audioguard::SfxBlock block = audioguard::SfxGate(
            cyberdeck::StateAllowsSfx(app.GetDeviceState()), music_audible, SdVoice::GetInstance().IsPlaying(),
            CyberdeckSettings::GetInstance().Get().dnd, app.GetAudioService().IsPlaybackIdle());
        if (audioguard::SfxShouldWait(block)) {
            {
                // PR #58: handled once, now waiting behind a sound: the 1.2 s cap applies.
                std::lock_guard<std::mutex> lock(mutex_);
                queue_.MarkWaiting();
            }
            wait = audioguard::SleepTicks(kRetryMs, configTICK_RATE_HZ);  // until it frees up or expires
            continue;
        }
        bool play = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            play = queue_.Pop(esp_timer_get_time(), &item);
        }
        if (!play) {
            wait = 0;  // it expired meanwhile: look at the next one
            continue;
        }
        if (block != audioguard::SfxBlock::kNone) {
            blocked_.fetch_add(1);
        } else {
            app.PlaySound(SoundOf(item.sound));
            played_.fetch_add(1);
            active_until_us_.store(esp_timer_get_time() + static_cast<int64_t>(framepolicy::kSfxActiveMs) * 1000);
            const int64_t delay_us = esp_timer_get_time() - item.at_us;
            const uint32_t delay_ms = delay_us > 0 ? static_cast<uint32_t>(delay_us / 1000) : 0;
            uint32_t worst = worst_delay_ms_.load();
            while (delay_ms > worst && !worst_delay_ms_.compare_exchange_weak(worst, delay_ms)) {
            }
        }
        wait = 0;  // drain the rest of the queue
    }
}

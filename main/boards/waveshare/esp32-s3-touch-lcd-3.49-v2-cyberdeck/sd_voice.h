#ifndef CYBERDECK_SD_VOICE_H
#define CYBERDECK_SD_VOICE_H

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

class AudioCodec;

// MicroSD (SPI mode) + offline voice clip player for /sdcard/voice/*.wav.
//
// Clips are named "<event>_master.wav" and "<event>_coughfee.wav"; PlayVoice()
// picks one variant at random (esp_random() % 2) and falls back to the other
// variant, then to "<event>.wav", if a file is missing.
//
// Playback writes 16-bit PCM straight to the codec from a dedicated task. It
// only starts while the device is idle and the XiaoZhi playback path is empty,
// so it never fights TTS for the ES8311.
class SdVoice {
public:
    static SdVoice& GetInstance() {
        static SdVoice instance;
        return instance;
    }

    bool Mount();
    bool mounted() const { return mounted_; }

    // Queue an offline clip, e.g. PlayVoice("henshin"). Returns false if the
    // clip could not be queued (no card, no such clip, busy, not idle). Never
    // touches the card: the clip list is read at mount, the file is opened on
    // the sd_voice task (safe from LVGL callbacks).
    bool PlayVoice(const std::string& event);
    bool IsPlaying() const { return playing_; }
    void Stop() { stop_requested_ = true; }

    // Last nickname variant chosen by PlayVoice(): "Master" or "Coughfee".
    const char* last_nickname() const { return last_nickname_; }

private:
    SdVoice() = default;
    void Task();
    bool PlayWav(const std::string& path, AudioCodec* codec);
    std::string ResolveClip(const std::string& event);
    void ScanClips();
    bool HasClip(const std::string& event) const;

    bool mounted_ = false;
    std::atomic<bool> playing_{false};
    std::atomic<bool> stop_requested_{false};
    const char* last_nickname_ = "Master";
    QueueHandle_t queue_ = nullptr;
    std::vector<std::string> clip_files_;  // /sdcard/voice, listed once at mount
    std::mutex missing_mutex_;
    std::vector<std::string> missing_logged_;
};

#endif  // CYBERDECK_SD_VOICE_H

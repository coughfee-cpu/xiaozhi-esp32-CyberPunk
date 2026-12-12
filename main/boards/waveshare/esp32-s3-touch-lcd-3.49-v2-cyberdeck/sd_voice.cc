#include "sd_voice.h"

#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include <driver/sdmmc_host.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "config.h"

#define TAG "SdVoice"

namespace {
struct ClipRequest {
    char path[96];
};

bool FileExists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}
}  // namespace

bool SdVoice::Mount() {
    if (mounted_) {
        return true;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_1;
    host.flags = (host.flags & ~(SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_8BIT)) | SDMMC_HOST_FLAG_1BIT;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;

    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_cfg.width = 1;
    slot_cfg.clk = SD_PIN_CLK;
    slot_cfg.cmd = SD_PIN_CMD;
    slot_cfg.d0 = SD_PIN_D0;
    slot_cfg.d1 = GPIO_NUM_NC;
    slot_cfg.d2 = GPIO_NUM_NC;
    slot_cfg.d3 = GPIO_NUM_NC;
    slot_cfg.cd = SDMMC_SLOT_NO_CD;
    slot_cfg.wp = SDMMC_SLOT_NO_WP;
    slot_cfg.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_mount_config_t mount_cfg = {};
    mount_cfg.format_if_mount_failed = false;
    mount_cfg.max_files = 8;  // voice clip + MP3 player + cover/lyrics I/O
    mount_cfg.allocation_unit_size = 16 * 1024;

    sdmmc_card_t* card = nullptr;
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot_cfg, &mount_cfg, &card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MicroSD not mounted (%s) - offline voice clips disabled",
                 esp_err_to_name(err));
        return false;
    }
    mounted_ = true;
    ESP_LOGI(TAG, "MicroSD mounted at %s", SD_MOUNT_POINT);

    queue_ = xQueueCreate(2, sizeof(ClipRequest));
    if (queue_ == nullptr ||
        xTaskCreate([](void* arg) { static_cast<SdVoice*>(arg)->Task(); }, "sd_voice",
                    SD_VOICE_TASK_STACK, this, 3, nullptr) != pdPASS) {
        ESP_LOGE(TAG, "Failed to start SD voice task");
        if (queue_ != nullptr) {
            vQueueDelete(queue_);
            queue_ = nullptr;
        }
    }
    return true;
}

std::string SdVoice::ResolveClip(const std::string& event) {
    const std::string base = std::string(SD_MOUNT_POINT) + "/voice/" + event;
    bool pick_master = (esp_random() % 2) == 0;
    const std::string first = base + (pick_master ? "_master.wav" : "_coughfee.wav");
    const std::string second = base + (pick_master ? "_coughfee.wav" : "_master.wav");
    if (FileExists(first)) {
        last_nickname_ = pick_master ? "Master" : "Coughfee";
        return first;
    }
    if (FileExists(second)) {
        last_nickname_ = pick_master ? "Coughfee" : "Master";
        return second;
    }
    if (FileExists(base + ".wav")) {
        return base + ".wav";
    }
    return "";
}

bool SdVoice::PlayVoice(const std::string& event) {
    if (!mounted_ || queue_ == nullptr || playing_) {
        return false;
    }
    auto& app = Application::GetInstance();
    if (app.GetDeviceState() != kDeviceStateIdle || !app.GetAudioService().IsPlaybackIdle()) {
        return false;
    }
    std::string path = ResolveClip(event);
    if (path.empty()) {
        ESP_LOGW(TAG, "No clip for event '%s'", event.c_str());
        return false;
    }
    ClipRequest req = {};
    strncpy(req.path, path.c_str(), sizeof(req.path) - 1);
    return xQueueSend(queue_, &req, 0) == pdTRUE;
}

void SdVoice::Task() {
    ClipRequest req;
    while (true) {
        if (xQueueReceive(queue_, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        auto codec = Board::GetInstance().GetAudioCodec();
        if (codec == nullptr) {
            continue;
        }
        playing_ = true;
        stop_requested_ = false;
        PlayWav(req.path, codec);
        playing_ = false;
    }
}

bool SdVoice::PlayWav(const std::string& path, AudioCodec* codec) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }

    // Walk RIFF chunks to find "fmt " and "data".
    uint8_t hdr[12];
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        ESP_LOGW(TAG, "%s is not a WAV file", path.c_str());
        fclose(f);
        return false;
    }
    uint16_t channels = 1, bits = 16;
    uint32_t sample_rate = 16000, data_size = 0;
    bool have_fmt = false, have_data = false;
    while (!have_data) {
        uint8_t ch[8];
        if (fread(ch, 1, 8, f) != 8) {
            break;
        }
        uint32_t size = ch[4] | (ch[5] << 8) | (ch[6] << 16) | (static_cast<uint32_t>(ch[7]) << 24);
        if (memcmp(ch, "fmt ", 4) == 0) {
            uint8_t fmt[16];
            if (size < 16 || fread(fmt, 1, 16, f) != 16) {
                break;
            }
            uint16_t format = fmt[0] | (fmt[1] << 8);
            channels = fmt[2] | (fmt[3] << 8);
            sample_rate = fmt[4] | (fmt[5] << 8) | (fmt[6] << 16) | (static_cast<uint32_t>(fmt[7]) << 24);
            bits = fmt[14] | (fmt[15] << 8);
            have_fmt = (format == 1);  // PCM
            fseek(f, size - 16 + (size & 1), SEEK_CUR);
        } else if (memcmp(ch, "data", 4) == 0) {
            data_size = size;
            have_data = true;
        } else {
            fseek(f, size + (size & 1), SEEK_CUR);
        }
    }
    if (!have_fmt || !have_data || bits != 16 || channels == 0 || channels > 2 || sample_rate == 0) {
        ESP_LOGW(TAG, "%s: need 16-bit PCM mono/stereo WAV", path.c_str());
        fclose(f);
        return false;
    }

    const int out_rate = codec->output_sample_rate();
    const int out_channels = codec->output_channels();
    if (!codec->output_enabled()) {
        codec->EnableOutput(true);
    }

    constexpr size_t kInFrames = 512;
    std::vector<int16_t> in(kInFrames * channels);
    std::vector<int16_t> out;
    out.reserve((kInFrames * out_rate / sample_rate + 2) * out_channels);
    // Fixed-point resampling position (16.16) carried across chunks.
    uint32_t step = static_cast<uint32_t>((static_cast<uint64_t>(sample_rate) << 16) / out_rate);
    uint32_t pos = 0;
    uint32_t remaining = data_size;
    auto& app = Application::GetInstance();

    while (remaining > 0 && !stop_requested_) {
        // Yield the speaker as soon as XiaoZhi needs it (wake word / TTS).
        if (app.GetDeviceState() != kDeviceStateIdle) {
            break;
        }
        size_t want = std::min<size_t>(in.size() * sizeof(int16_t), remaining);
        size_t got = fread(in.data(), 1, want, f);
        if (got == 0) {
            break;
        }
        remaining -= got;
        size_t frames = got / (sizeof(int16_t) * channels);
        out.clear();
        while ((pos >> 16) < frames) {
            size_t idx = (pos >> 16) * channels;
            int32_t s = channels == 2 ? (in[idx] + in[idx + 1]) / 2 : in[idx];
            for (int c = 0; c < out_channels; c++) {
                out.push_back(static_cast<int16_t>(s));
            }
            pos += step;
        }
        pos -= static_cast<uint32_t>(frames) << 16;
        if (!out.empty()) {
            codec->OutputData(out);
        }
    }
    fclose(f);
    return true;
}

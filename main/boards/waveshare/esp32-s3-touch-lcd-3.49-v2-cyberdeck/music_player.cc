#include "music_player.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

#include <cJSON.h>
#include <esp_ae_rate_cvt.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mp3_dec.h>
#include <esp_timer.h>
#include <wifi_manager.h>

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "config.h"
#include "cover_art.h"
#include "cyberdeck_settings.h"
#include "sd_voice.h"
#include "web_search_format.h"

#define TAG "MusicPlayer"

namespace {

constexpr size_t kInBufSize = 16 * 1024;
constexpr size_t kRefillBelow = 4096;       // keep >= 2 max-size MP3 frames buffered
constexpr size_t kReadChunk = 8 * 1024;     // SD read size per refill
constexpr size_t kRingSamples = 32 * 1024;  // 64 KB PSRAM ring, ~1.4 s at 24 kHz
constexpr size_t kRingLowWater = 4096;      // decode only when this much room is free
constexpr size_t kWriteChunk = 1024;        // ~43 ms at 24 kHz per write (I2S DMA holds 60 ms)
constexpr size_t kMaxTracks = 256;
constexpr size_t kMaxCoverBytes = 2 * 1024 * 1024;
constexpr size_t kMaxLrcBytes = 128 * 1024;
constexpr size_t kMaxLrclibBytes = 256 * 1024;
constexpr int kMaxDecodeErrors = 4000;      // consecutive bad bytes/frames before skipping
const char* const kUserAgent = "XiaoZhi-Cyberdeck/1.0";
const float kBandHz[MusicPlayer::kBands] = {60, 150, 400, 1000, 2500, 5000, 8000, 11000};

// pdMS_TO_TICKS() rounds down: at the default 100 Hz tick, anything under
// 10 ms is 0 ticks, and vTaskDelay(0) only yields to tasks of equal or higher
// priority. That turned the writer's "wait 5 ms" into a busy loop that starved
// the (lower priority, same core) decoder and froze playback. Always sleep at
// least one tick.
inline TickType_t Ticks(uint32_t ms) {
    TickType_t t = pdMS_TO_TICKS(ms);
    return t > 0 ? t : 1;
}

bool HasAudioExtension(const char* name) {
    const char* dot = strrchr(name, '.');
    return dot != nullptr && (strcasecmp(dot, ".mp3") == 0 || strcasecmp(dot, ".wav") == 0);
}

bool IsDirectory(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void ScanDir(const std::string& dir, int depth, std::vector<std::string>& out) {
    DIR* d = opendir(dir.c_str());
    if (d == nullptr) {
        return;
    }
    std::vector<std::string> subdirs;
    while (struct dirent* e = readdir(d)) {
        if (e->d_name[0] == '.' || out.size() >= kMaxTracks) {
            continue;
        }
        std::string path = dir + "/" + e->d_name;
        bool is_dir = e->d_type == DT_DIR || (e->d_type == DT_UNKNOWN && IsDirectory(path));
        if (is_dir) {
            if (depth > 0) {
                subdirs.push_back(path);
            }
        } else if (HasAudioExtension(e->d_name)) {
            out.push_back(path);
        }
    }
    closedir(d);
    for (const auto& sub : subdirs) {
        ScanDir(sub, depth - 1, out);
    }
}

// Reads at most max_bytes of a file (or a slice of it) into PSRAM.
struct PsramBuffer {
    uint8_t* data = nullptr;
    size_t size = 0;
    ~PsramBuffer() {
        if (data != nullptr) {
            heap_caps_free(data);
        }
    }
};

bool ReadSlice(const std::string& path, uint32_t offset, size_t length, PsramBuffer& buf) {
    if (length == 0) {
        return false;
    }
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    bool ok = false;
    buf.data = static_cast<uint8_t*>(heap_caps_malloc(length + 1, MALLOC_CAP_SPIRAM));
    if (buf.data != nullptr && fseek(f, offset, SEEK_SET) == 0) {
        buf.size = fread(buf.data, 1, length, f);
        buf.data[buf.size] = 0;
        ok = buf.size == length;
    }
    fclose(f);
    return ok;
}

bool ReadWholeFile(const std::string& path, size_t max_bytes, std::string& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    char chunk[512];
    out.clear();
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0 && out.size() < max_bytes) {
        out.append(chunk, n);
    }
    fclose(f);
    return true;
}

std::string StripExtension(const std::string& path) {
    size_t slash = path.rfind('/');
    size_t dot = path.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return path;
    }
    return path.substr(0, dot);
}

std::string ParentDir(const std::string& path) {
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

std::string UrlEncode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

const char* JsonString(cJSON* obj, const char* key) {
    cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return (cJSON_IsString(item) && item->valuestring != nullptr && item->valuestring[0] != 0)
               ? item->valuestring
               : nullptr;
}

// Pulls lyrics out of one LRCLIB record. raw receives text for the .lrc cache.
bool LyricsFromRecord(cJSON* rec, Lyrics& out, std::string& raw) {
    if (const char* synced = JsonString(rec, "syncedLyrics")) {
        raw = synced;
        out = lrc::Parse(raw);
        if (!out.lines.empty()) {
            return true;
        }
    }
    if (const char* plain = JsonString(rec, "plainLyrics")) {
        raw = plain;
        out = lrc::FromPlain(raw);
        if (!out.lines.empty()) {
            return true;
        }
    }
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(rec, "instrumental"))) {
        raw = "[00:00.00]~ instrumental ~";
        out = lrc::Parse(raw);
        out.instrumental = true;
        return true;
    }
    return false;
}

// Creates a task whose stack lives in PSRAM (TCB stays internal).
bool CreatePsramTask(TaskFunction_t fn, const char* name, uint32_t stack, void* arg,
                     UBaseType_t prio, TaskHandle_t* handle, BaseType_t core = tskNO_AFFINITY) {
    auto* stack_mem = static_cast<StackType_t*>(heap_caps_malloc(stack, MALLOC_CAP_SPIRAM));
    auto* tcb = static_cast<StaticTask_t*>(
        heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (stack_mem == nullptr || tcb == nullptr) {
        heap_caps_free(stack_mem);
        heap_caps_free(tcb);
        return false;
    }
    TaskHandle_t h = xTaskCreateStaticPinnedToCore(fn, name, stack, arg, prio, stack_mem, tcb, core);
    if (handle != nullptr) {
        *handle = h;
    }
    return h != nullptr;
}

}  // namespace

// ============================================================== public API

void MusicPlayer::Start() {
    if (started_) {
        return;
    }
    started_ = true;
    repeat_ = static_cast<Repeat>(CyberdeckSettings::GetInstance().Get().mp3_repeat);

    cover_ = static_cast<uint16_t*>(
        heap_caps_calloc(kCoverSize * kCoverSize, sizeof(uint16_t), MALLOC_CAP_SPIRAM));
    in_buf_ = static_cast<uint8_t*>(heap_caps_malloc(kInBufSize, MALLOC_CAP_SPIRAM));
    pcm_cap_ = 1152 * 2 * sizeof(int16_t);
    pcm_buf_ = static_cast<uint8_t*>(heap_caps_malloc(pcm_cap_, MALLOC_CAP_SPIRAM));
    queue_ = xQueueCreate(8, sizeof(Command));
    auto* ring = static_cast<int16_t*>(
        heap_caps_malloc(kRingSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM));
    ring_.Init(ring, kRingSamples);
    for (int i = 0; i < kWindow; i++) {
        hann_[i] = 0.5f - 0.5f * std::cos(2.0f * static_cast<float>(M_PI) * i / (kWindow - 1));
    }
    if (cover_ == nullptr || in_buf_ == nullptr || pcm_buf_ == nullptr || queue_ == nullptr ||
        ring == nullptr) {
        ESP_LOGE(TAG, "Out of memory - MP3 player disabled");
        state_ = State::kNoCard;
        return;
    }
    // Writer first (internal stack: it lives in the I2S path), then the decoder.
    TaskHandle_t writer = nullptr;
    if (xTaskCreatePinnedToCore([](void* arg) { static_cast<MusicPlayer*>(arg)->WriterTask(); },
                                "music_out", MUSIC_WRITER_TASK_STACK, this,
                                MUSIC_WRITER_PRIORITY, &writer, MUSIC_TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "Failed to start music writer task");
        return;
    }
    writer_task_ = writer;
    if (!CreatePsramTask([](void* arg) { static_cast<MusicPlayer*>(arg)->PlayerTask(); },
                         "music_dec", MUSIC_TASK_STACK, this, MUSIC_DECODE_PRIORITY, nullptr,
                         MUSIC_TASK_CORE)) {
        ESP_LOGE(TAG, "Failed to start music decoder task");
        return;
    }
    if (!CreatePsramTask([](void* arg) { static_cast<MusicPlayer*>(arg)->LyricsTask(); },
                         "lyrics", LYRICS_TASK_STACK, this, 2, &lyrics_task_)) {
        ESP_LOGW(TAG, "Failed to start lyrics task - online lyrics disabled");
    }
}

void MusicPlayer::Send(Cmd cmd, int32_t arg) {
    if (queue_ == nullptr) {
        return;
    }
    Command c = {cmd, arg};
    xQueueSend(queue_, &c, 0);
}

void MusicPlayer::Rescan() { Send(Cmd::kRescan); }
void MusicPlayer::PlayIndex(int index) { Send(Cmd::kPlay, index); }
void MusicPlayer::TogglePlay() { Send(Cmd::kToggle); }
void MusicPlayer::Next() { Send(Cmd::kNext); }
void MusicPlayer::Prev() { Send(Cmd::kPrev); }
void MusicPlayer::Stop() { Send(Cmd::kStop); }
void MusicPlayer::Pause() { Send(Cmd::kPause); }
void MusicPlayer::Resume() { Send(Cmd::kResume); }

std::vector<std::string> MusicPlayer::GetTrackPaths() {
    std::lock_guard<std::mutex> lock(info_mutex_);
    return tracks_;
}

MusicPlayer::TrackLabel MusicPlayer::DescribeTrack(const std::string& path, bool read_tags) {
    TrackLabel label;
    label.path = path;
    TrackMeta meta;
    if (read_tags && id3::ReadTrack(path, meta)) {
        label.title = meta.title;
        label.artist = meta.artist;
        label.duration_ms = meta.duration_ms;
    }
    if (label.title.empty() || label.artist.empty()) {
        std::string f_artist, f_title;
        id3::ParseFileName(path, f_artist, f_title);
        if (label.artist.empty() && !label.title.empty()) {
            // "Artist - Title" in the title tag itself
            std::string t_artist, t_title;
            if (id3::SplitArtistTitle(label.title, t_artist, t_title)) {
                label.artist = t_artist;
                label.title = t_title;
            }
        }
        if (label.title.empty()) {
            label.title = f_title;
        }
        if (label.artist.empty()) {
            label.artist = f_artist;
        }
    }
    return label;
}
void MusicPlayer::SeekPermille(int permille) { Send(Cmd::kSeek, std::clamp(permille, 0, 1000)); }

void MusicPlayer::SetRepeat(Repeat repeat) {
    repeat_ = repeat;
    CyberdeckSettings::GetInstance().SetMp3Repeat(static_cast<int32_t>(repeat));
}

void MusicPlayer::GetBands(uint8_t* out) const {
    for (int i = 0; i < kBands; i++) {
        out[i] = bands_[i];
    }
}

MusicPlayer::Info MusicPlayer::GetInfo() {
    std::lock_guard<std::mutex> lock(info_mutex_);
    return info_;
}

bool MusicPlayer::CopyCover(uint16_t* dst) {
    std::lock_guard<std::mutex> lock(cover_mutex_);
    if (!has_cover_ || cover_ == nullptr || dst == nullptr) {
        return false;
    }
    memcpy(dst, cover_, kCoverSize * kCoverSize * sizeof(uint16_t));
    return true;
}

Lyrics MusicPlayer::GetLyrics() {
    std::lock_guard<std::mutex> lock(lyrics_mutex_);
    return lyrics_;
}

// ============================================================== player task

bool MusicPlayer::WaitForCommand(uint32_t ms) {
    Command c = {};
    if (xQueueReceive(queue_, &c, Ticks(ms)) == pdTRUE) {
        Handle(c);
        return true;
    }
    return false;
}

// Decoder: file -> decode -> resample -> ring. Never touches the codec or LVGL.
void MusicPlayer::PlayerTask() {
    decoder_task_ = xTaskGetCurrentTaskHandle();
    Scan();
    Command c = {};
    while (true) {
        if (file_ == nullptr || state_ != State::kPlaying) {
            // Stopped or paused: the ring keeps its audio for an instant resume.
            if (xQueueReceive(queue_, &c, portMAX_DELAY) == pdTRUE) {
                Handle(c);
            }
            continue;
        }
        while (xQueueReceive(queue_, &c, 0) == pdTRUE) {
            Handle(c);
        }
        if (file_ == nullptr || state_ != State::kPlaying) {
            continue;
        }
        if (draining_) {
            // End of file: switch tracks only once the listener has heard the tail.
            if (ring_.size() == 0) {
                draining_ = false;
                OnTrackEnd();
            } else {
                WaitForCommand(20);
            }
            continue;
        }
        if (ring_.free_space() < kRingLowWater) {
            // Ring full: sleep until the writer frees space, a command
            // arrives, or 20 ms pass. Blocks; never spins.
            if (uxQueueMessagesWaiting(queue_) == 0) {
                ulTaskNotifyTake(pdTRUE, Ticks(20));
            }
            continue;
        }
        auto codec = Board::GetInstance().GetAudioCodec();
        if (codec == nullptr) {
            WaitForCommand(100);
            continue;
        }
        if (!PumpAudio(codec)) {
            draining_ = true;
        }
    }
}

// Writer: ring -> codec. Highest music priority; owns hold/resume, the level
// meter and wake-word suppression. Never takes the LVGL lock.
void MusicPlayer::WriterTask() {
    std::vector<int16_t> mono(kWriteChunk);
    std::vector<int16_t> out;
    bool was_held = false;
    // Real-time pacing: audio written since the stream (re)started vs. wall
    // clock. Measured over the whole stream, so loop overhead and preemption
    // never accumulate (the old per-write measure drifted and slept ~70 ms
    // every few seconds: longer than the 60 ms DMA, i.e. audible dropouts).
    int64_t stream_start_us = 0;
    int64_t written_us = 0;
    while (true) {
        const bool playing = state_ == State::kPlaying;
        const bool hold = playing && ShouldHold();
        SuppressWakeWord(playing && !hold);
        if (hold != was_held) {
            ESP_LOGI(TAG, "%s", hold ? "Holding playback for voice / TTS" : "Resuming playback");
            was_held = hold;
        }
        held_ = hold;
        if (!playing || hold) {
            level_ = 0;
            if (!playing) {
                for (auto& b : bands_) {
                    b = 0;
                }
            }
            stream_start_us = 0;
            // Woken early by the decoder when playback (re)starts.
            ulTaskNotifyTake(pdTRUE, Ticks(20));
            continue;
        }
        auto codec = Board::GetInstance().GetAudioCodec();
        size_t n = codec != nullptr ? ring_.Read(mono.data(), mono.size()) : 0;
        const int rate = std::max(out_rate_.load(), 8000);
        if (n == 0) {
            // Underrun / track start: sleep until the decoder signals new
            // audio (or 10 ms). Never spin: the decoder shares this core at a
            // lower priority and must get CPU to fill the ring.
            level_ = level_ > 16 ? level_ - 16 : 0;
            stream_start_us = 0;
            ulTaskNotifyTake(pdTRUE, Ticks(10));
            continue;
        }
        if (TaskHandle_t dec = decoder_task_.load(); dec != nullptr) {
            xTaskNotifyGive(dec);  // room in the ring
        }
        Analyze(mono.data(), n, rate);
        Application::GetInstance().GetAudioService().NotifyExternalOutput();
        const int out_ch = std::max(codec->output_channels(), 1);
        out.resize(n * out_ch);
        for (size_t i = 0; i < n; i++) {
            for (int ch = 0; ch < out_ch; ch++) {
                out[i * out_ch + ch] = mono[i];
            }
        }
        if (stream_start_us == 0) {
            stream_start_us = esp_timer_get_time();
            written_us = 0;
        }
        if (codec->output_enabled()) {
            codec->OutputData(out);  // blocks on I2S DMA: this is what paces playback
        }
        written_us += static_cast<int64_t>(n) * 1000000 / rate;
        // Guard only: with I2S blocking, writes can be at most DMA (60 ms) +
        // one chunk ahead of the clock. Far beyond that means the codec is
        // not consuming (output off / write error): keep to real time
        // ourselves so this task never monopolises core 1.
        const int64_t ahead_us = written_us - (esp_timer_get_time() - stream_start_us);
        if (ahead_us > 250000) {
            vTaskDelay(Ticks(static_cast<uint32_t>((ahead_us - 150000) / 1000)));
        } else if (ahead_us < -500000) {
            stream_start_us = 0;  // fell behind (e.g. a long stall): rebase
        }
        // Elapsed = newest decoded position minus what is still queued.
        uint32_t queued_ms = static_cast<uint32_t>(ring_.size() * 1000 / rate);
        uint32_t decoded = decoded_ms_;
        elapsed_ms_ = decoded > queued_ms ? decoded - queued_ms : 0;
    }
}

void MusicPlayer::SuppressWakeWord(bool suppress) {
    auto& app = Application::GetInstance();
    if (suppress) {
        // Only from idle: in any other state XiaoZhi owns the audio engine.
        if (app.GetDeviceState() != kDeviceStateIdle ||
            !app.GetAudioService().IsWakeWordRunning()) {
            return;
        }
        int64_t now = esp_timer_get_time();
        if (now - last_ww_request_us_ < 500000) {
            return;  // a request is already queued on the main task
        }
        last_ww_request_us_ = now;
        if (!ww_suppressed_) {
            ESP_LOGI(TAG, "Pausing wake-word / AFE inference during playback");
        }
        ww_suppressed_ = true;
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (a.GetDeviceState() == kDeviceStateIdle) {
                a.GetAudioService().EnableWakeWordDetection(false);
            }
        });
    } else if (ww_suppressed_) {
        ww_suppressed_ = false;
        ESP_LOGI(TAG, "Restoring wake-word detection");
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (a.GetDeviceState() == kDeviceStateIdle &&
                !a.GetAudioService().IsWakeWordRunning()) {
                a.GetAudioService().EnableWakeWordDetection(true);
            }
        });
    }
}

bool MusicPlayer::ShouldHold() {
    auto& app = Application::GetInstance();
    switch (app.GetDeviceState()) {
        case kDeviceStateConnecting:
        case kDeviceStateListening:
        case kDeviceStateSpeaking:
        case kDeviceStateNotifying:
        case kDeviceStateUpgrading:
        case kDeviceStateActivating:
        case kDeviceStateAudioTesting:
            return true;
        default:
            break;
    }
    return SdVoice::GetInstance().IsPlaying() || !app.GetAudioService().IsPlaybackIdle();
}

void MusicPlayer::Handle(const Command& c) {
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        count = static_cast<int>(tracks_.size());
    }
    auto open_from = [&](int start, int step) {
        // Skip unreadable files, but give up after one full lap.
        for (int i = 0; i < count; i++) {
            int idx = ((start + step * i) % count + count) % count;
            if (OpenTrack(idx)) {
                return;
            }
        }
        CloseTrack();
        state_ = State::kStopped;
    };
    switch (c.cmd) {
        case Cmd::kPlay:
            if (count > 0) {
                open_from(std::clamp<int>(c.arg, 0, count - 1), 1);
            }
            break;
        case Cmd::kToggle:
            if (file_ == nullptr) {
                if (count > 0) {
                    open_from(current_ >= 0 ? current_ : 0, 1);
                }
            } else {
                state_ = state_ == State::kPlaying ? State::kPaused : State::kPlaying;
            }
            break;
        case Cmd::kNext:
            if (count > 0) {
                open_from(current_ + 1, 1);
            }
            break;
        case Cmd::kPrev:
            if (file_ != nullptr && elapsed_ms_ > 3000) {
                SeekTo(0);
            } else if (count > 0) {
                open_from(current_ - 1, -1);
            }
            break;
        case Cmd::kSeek:
            if (file_ != nullptr && duration_ms_ > 0) {
                SeekTo(static_cast<uint32_t>(static_cast<uint64_t>(duration_ms_) * c.arg / 1000));
            }
            break;
        case Cmd::kRescan:
            CloseTrack();
            Scan();
            break;
        case Cmd::kPause:
            if (file_ != nullptr && state_ == State::kPlaying) {
                state_ = State::kPaused;
            }
            break;
        case Cmd::kResume:
            if (file_ == nullptr) {
                if (count > 0) {
                    open_from(current_ >= 0 ? current_ : 0, 1);
                }
            } else if (state_ == State::kPaused) {
                state_ = State::kPlaying;
            }
            break;
        case Cmd::kStop:
            CloseTrack();
            if (state_ == State::kPlaying || state_ == State::kPaused) {
                state_ = State::kStopped;
            }
            break;
    }
}

void MusicPlayer::Scan() {
    state_ = State::kScanning;
    BumpInfo();
    auto& sd = SdVoice::GetInstance();
    if (!sd.mounted()) {
        sd.Mount();  // card inserted after boot
    }
    std::vector<std::string> found;
    if (sd.mounted()) {
        ScanDir(std::string(SD_MOUNT_POINT) + "/music", 1, found);
        ScanDir(SD_MOUNT_POINT, 0, found);
        std::sort(found.begin(), found.end(), [](const std::string& a, const std::string& b) {
            return strcasecmp(a.c_str(), b.c_str()) < 0;
        });
        found.erase(std::unique(found.begin(), found.end()), found.end());
    }
    ESP_LOGI(TAG, "Scan: %u track(s)%s", static_cast<unsigned>(found.size()),
             sd.mounted() ? "" : " (no SD card)");
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        tracks_ = std::move(found);
        info_ = Info();
        info_.count = static_cast<int>(tracks_.size());
    }
    current_ = -1;
    elapsed_ms_ = 0;
    duration_ms_ = 0;
    {
        std::lock_guard<std::mutex> lock(lyrics_mutex_);
        lyrics_ = Lyrics();
    }
    {
        std::lock_guard<std::mutex> lock(cover_mutex_);
        has_cover_ = false;
        cover_dir_cache_.clear();
    }
    generation_++;
    lyrics_version_++;
    cover_version_++;
    state_ = !sd.mounted() ? State::kNoCard : (info_.count == 0 ? State::kEmpty : State::kStopped);
    BumpInfo();
}

void MusicPlayer::CloseTrack() {
    if (file_ != nullptr) {
        fclose(file_);
        file_ = nullptr;
    }
    in_len_ = in_pos_ = 0;
    eof_ = false;
    draining_ = false;
    ring_.Clear();
    level_ = 0;
}

bool MusicPlayer::OpenTrack(int index) {
    CloseTrack();
    std::string path;
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        if (index < 0 || index >= static_cast<int>(tracks_.size())) {
            return false;
        }
        path = tracks_[index];
        count = static_cast<int>(tracks_.size());
    }
    TrackMeta meta;
    if (!id3::ReadTrack(path, meta) || (meta.is_wav && meta.wav_bits != 16)) {
        ESP_LOGW(TAG, "Unplayable: %s", path.c_str());
        return false;
    }
    file_ = fopen(path.c_str(), "rb");
    if (file_ == nullptr || fseek(file_, meta.audio_start, SEEK_SET) != 0) {
        CloseTrack();
        return false;
    }
    if (!meta.is_wav) {
        if (mp3_ == nullptr) {
            if (esp_mp3_dec_open(nullptr, 0, &mp3_) != ESP_AUDIO_ERR_OK) {
                mp3_ = nullptr;
                ESP_LOGE(TAG, "MP3 decoder open failed");
                CloseTrack();
                return false;
            }
        } else {
            esp_mp3_dec_reset(mp3_);
        }
    }
    meta_ = meta;
    file_pos_ = meta.audio_start;
    src_rate_ = meta.sample_rate;
    base_ms_ = 0;
    frames_played_ = 0;
    decode_errors_ = 0;
    current_ = index;
    elapsed_ms_ = 0;
    decoded_ms_ = 0;
    duration_ms_ = meta.duration_ms;

    std::string artist = meta.artist;
    std::string title = meta.title;
    if (title.empty() || artist.empty()) {
        std::string f_artist, f_title;
        id3::ParseFileName(path, f_artist, f_title);
        if (title.empty()) {
            title = f_title;
        }
        if (artist.empty()) {
            artist = f_artist;
        }
    }
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        info_.title = title;
        info_.artist = artist;
        info_.album = meta.album;
        info_.lyrics_note.clear();
        info_.index = index;
        info_.count = count;
    }
    generation_++;
    BumpInfo();
    ESP_LOGI(TAG, "Play %d/%d: %s - %s (%u Hz, %u ms)", index + 1, count, artist.c_str(),
             title.c_str(), static_cast<unsigned>(meta.sample_rate),
             static_cast<unsigned>(meta.duration_ms));

    LoadCover(path, meta);
    LoadLyrics(path, meta, artist, title);
    state_ = State::kPlaying;
    return true;
}

void MusicPlayer::LoadCover(const std::string& path, const TrackMeta& meta) {
    auto tmp = std::unique_ptr<uint16_t, decltype(&heap_caps_free)>(
        static_cast<uint16_t*>(
            heap_caps_malloc(kCoverSize * kCoverSize * sizeof(uint16_t), MALLOC_CAP_SPIRAM)),
        &heap_caps_free);
    if (!tmp) {
        return;
    }
    bool ok = false;
    std::string dir_key;
    if (meta.cover_length > 0 && meta.cover_length <= kMaxCoverBytes &&
        meta.cover_mime != "image/png") {
        PsramBuffer buf;
        if (ReadSlice(path, meta.cover_offset, meta.cover_length, buf)) {
            ok = cover_art::DecodeJpeg(buf.data, buf.size, tmp.get());
        }
    }
    if (!ok) {
        // Folder art: reuse the decoded picture while the folder stays the same.
        std::string dir = ParentDir(path);
        {
            std::lock_guard<std::mutex> lock(cover_mutex_);
            if (has_cover_ && cover_dir_cache_ == dir) {
                return;
            }
        }
        for (const char* name : {"cover.jpg", "Cover.jpg", "COVER.JPG", "folder.jpg", "Folder.jpg",
                                 "FOLDER.JPG", "cover.jpeg"}) {
            std::string art = dir + "/" + name;
            struct stat st;
            if (stat(art.c_str(), &st) != 0 || st.st_size <= 0 ||
                static_cast<size_t>(st.st_size) > kMaxCoverBytes) {
                continue;
            }
            PsramBuffer buf;
            if (ReadSlice(art, 0, st.st_size, buf) &&
                cover_art::DecodeJpeg(buf.data, buf.size, tmp.get())) {
                ok = true;
                dir_key = dir;
                break;
            }
        }
    }
    std::lock_guard<std::mutex> lock(cover_mutex_);
    if (ok) {
        memcpy(cover_, tmp.get(), kCoverSize * kCoverSize * sizeof(uint16_t));
    }
    if (ok || has_cover_) {
        cover_version_++;
    }
    has_cover_ = ok;
    cover_dir_cache_ = dir_key;
}

void MusicPlayer::PublishLyrics(uint32_t generation, Lyrics lyrics, const char* note) {
    if (generation != generation_) {
        return;  // the track changed meanwhile
    }
    {
        std::lock_guard<std::mutex> lock(lyrics_mutex_);
        lyrics_ = std::move(lyrics);
    }
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        info_.lyrics_note = note;
    }
    lyrics_version_++;
    BumpInfo();
}

void MusicPlayer::LoadLyrics(const std::string& path, const TrackMeta& meta,
                             const std::string& artist, const std::string& title) {
    const uint32_t gen = generation_;
    const std::string base = StripExtension(path);
    for (const char* ext : {".lrc", ".LRC"}) {
        std::string text;
        if (ReadWholeFile(base + ext, kMaxLrcBytes, text)) {
            Lyrics lyrics = lrc::Parse(text);
            if (!lyrics.lines.empty()) {
                PublishLyrics(gen, std::move(lyrics), "LRC");
                return;
            }
        }
    }
    auto cfg = CyberdeckSettings::GetInstance().Get();
    bool online = cfg.wifi_enabled && WifiManager::GetInstance().IsConnected();
    bool known_miss;
    {
        std::lock_guard<std::mutex> lock(lyrics_mutex_);
        known_miss = lyrics_misses_.count(path) > 0;
    }
    if (title.empty() || known_miss || lyrics_task_ == nullptr) {
        PublishLyrics(gen, Lyrics(), "NO LYRICS");
        return;
    }
    if (!online) {
        PublishLyrics(gen, Lyrics(), "OFFLINE");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(lyrics_mutex_);
        lyrics_job_.generation = gen;
        lyrics_job_.audio_path = path;
        lyrics_job_.artist = artist;
        lyrics_job_.title = id3::CleanTitleForSearch(title);
        lyrics_job_.album = meta.album;
        lyrics_job_.duration_ms = meta.duration_ms;
        lyrics_job_pending_ = true;
    }
    PublishLyrics(gen, Lyrics(), "FETCHING");
    xTaskNotifyGive(lyrics_task_);
}

// ============================================================== decoding

bool MusicPlayer::PumpAudio(AudioCodec* codec) {
    if (meta_.is_wav) {
        const size_t align = std::max<size_t>(meta_.wav_block_align, 2);
        size_t want = (4096 / align) * align;
        if (file_pos_ >= meta_.audio_end) {
            return false;
        }
        want = std::min<size_t>(want, meta_.audio_end - file_pos_);
        size_t got = fread(in_buf_, 1, want, file_);
        if (got < align) {
            return false;
        }
        file_pos_ += got;
        const int ch = std::max<int>(meta_.channels, 1);
        const size_t frames = got / align;
        mono_.resize(frames);
        const int16_t* s = reinterpret_cast<const int16_t*>(in_buf_);
        for (size_t i = 0; i < frames; i++) {
            mono_[i] = ch >= 2 ? static_cast<int16_t>((s[i * ch] + s[i * ch + 1]) / 2) : s[i * ch];
        }
        Output(codec, mono_.data(), frames);
        return true;
    }

    // MP3: keep the input buffer topped up.
    if (!eof_ && in_len_ - in_pos_ < kRefillBelow) {
        if (in_pos_ > 0) {
            memmove(in_buf_, in_buf_ + in_pos_, in_len_ - in_pos_);
            in_len_ -= in_pos_;
            in_pos_ = 0;
        }
        size_t room = kInBufSize - in_len_;
        size_t left = meta_.audio_end > file_pos_ ? meta_.audio_end - file_pos_ : 0;
        size_t want = std::min({room, left, kReadChunk});
        size_t got = want > 0 ? fread(in_buf_ + in_len_, 1, want, file_) : 0;
        in_len_ += got;
        file_pos_ += got;
        if (got == 0) {
            eof_ = true;
        }
    }
    if (in_pos_ >= in_len_) {
        return !eof_;
    }

    esp_audio_dec_in_raw_t raw = {};
    raw.buffer = in_buf_ + in_pos_;
    raw.len = in_len_ - in_pos_;
    raw.frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE;
    esp_audio_dec_out_frame_t frame = {};
    frame.buffer = pcm_buf_;
    frame.len = pcm_cap_;
    esp_audio_dec_info_t info = {};
    esp_audio_err_t ret = esp_mp3_dec_decode(mp3_, &raw, &frame, &info);
    if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && frame.needed_size > pcm_cap_) {
        auto* bigger = static_cast<uint8_t*>(heap_caps_malloc(frame.needed_size, MALLOC_CAP_SPIRAM));
        if (bigger == nullptr) {
            return false;
        }
        heap_caps_free(pcm_buf_);
        pcm_buf_ = bigger;
        pcm_cap_ = frame.needed_size;
        return true;  // retry with the bigger buffer
    }
    in_pos_ += std::min<size_t>(raw.consumed, in_len_ - in_pos_);

    if (ret == ESP_AUDIO_ERR_OK && frame.decoded_size > 0) {
        decode_errors_ = 0;
        const int ch = std::max<int>(info.channel, 1);
        if (info.sample_rate > 0 && info.sample_rate != src_rate_) {
            // Rate changed mid-stream (or the probe was off): keep the clock right.
            if (src_rate_ > 0) {
                base_ms_ += static_cast<uint32_t>(frames_played_ * 1000 / src_rate_);
            }
            frames_played_ = 0;
            src_rate_ = info.sample_rate;
        }
        const size_t frames = frame.decoded_size / (sizeof(int16_t) * ch);
        mono_.resize(frames);
        const int16_t* s = reinterpret_cast<const int16_t*>(pcm_buf_);
        for (size_t i = 0; i < frames; i++) {
            mono_[i] = ch >= 2 ? static_cast<int16_t>((s[i * ch] + s[i * ch + 1]) / 2) : s[i * ch];
        }
        Output(codec, mono_.data(), frames);
        return true;
    }

    if (raw.consumed == 0) {
        // Not enough data for a frame, or garbage the decoder will not skip.
        if (eof_) {
            return false;  // trailing bytes
        }
        if (in_len_ - in_pos_ >= kRefillBelow) {
            in_pos_++;  // buffer holds plenty: this byte is junk
        }
    }
    if (++decode_errors_ > kMaxDecodeErrors) {
        ESP_LOGW(TAG, "Too many decode errors - skipping track");
        return false;
    }
    return true;
}

void MusicPlayer::Output(AudioCodec* codec, const int16_t* mono, size_t samples) {
    if (samples == 0 || src_rate_ == 0) {
        return;
    }
    frames_played_ += samples;
    const int dst_rate = codec->output_sample_rate();
    out_rate_ = dst_rate;
    const int16_t* data = mono;
    size_t count = samples;
    if (static_cast<int>(src_rate_) != dst_rate) {
        if (resampler_ == nullptr || resampler_src_rate_ != src_rate_ ||
            resampler_dst_rate_ != dst_rate) {
            if (resampler_ != nullptr) {
                esp_ae_rate_cvt_close(static_cast<esp_ae_rate_cvt_handle_t>(resampler_));
                resampler_ = nullptr;
            }
            esp_ae_rate_cvt_cfg_t cfg = {};
            cfg.src_rate = src_rate_;
            cfg.dest_rate = static_cast<uint32_t>(dst_rate);
            cfg.channel = 1;
            cfg.bits_per_sample = ESP_AUDIO_BIT16;
            cfg.complexity = 2;
            cfg.perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED;
            esp_ae_rate_cvt_handle_t h = nullptr;
            esp_ae_rate_cvt_open(&cfg, &h);
            if (h == nullptr) {
                ESP_LOGE(TAG, "Resampler %u -> %d failed", static_cast<unsigned>(src_rate_),
                         dst_rate);
                return;
            }
            resampler_ = h;
            resampler_src_rate_ = src_rate_;
            resampler_dst_rate_ = dst_rate;
        }
        auto h = static_cast<esp_ae_rate_cvt_handle_t>(resampler_);
        uint32_t max_out = 0;
        esp_ae_rate_cvt_get_max_out_sample_num(h, samples, &max_out);
        resampled_.resize(max_out);
        uint32_t out_samples = max_out;
        esp_ae_rate_cvt_process(h, (esp_ae_sample_t)mono, samples, (esp_ae_sample_t)resampled_.data(),
                                &out_samples);
        data = resampled_.data();
        count = out_samples;
    }
    // Into the ring; if it is full, wait, but give way to new commands.
    size_t done = 0;
    while (done < count) {
        done += ring_.Write(data + done, count - done);
        if (done < count) {
            if (uxQueueMessagesWaiting(queue_) > 0) {
                break;  // seek / skip / pause pending: the rest is stale anyway
            }
            ulTaskNotifyTake(pdTRUE, Ticks(20));  // woken when the writer frees space
        }
    }
    decoded_ms_ = base_ms_ + static_cast<uint32_t>(frames_played_ * 1000 / src_rate_);
    if (TaskHandle_t writer = writer_task_.load(); writer != nullptr && done > 0) {
        xTaskNotifyGive(writer);
    }
}

void MusicPlayer::Analyze(const int16_t* mono, size_t samples, int rate) {
    if (samples == 0) {
        return;
    }
    // Level: RMS of this chunk, -48..0 dBFS -> 0..255.
    double sum = 0;
    for (size_t i = 0; i < samples; i++) {
        sum += static_cast<double>(mono[i]) * mono[i];
    }
    float rms = std::sqrt(static_cast<float>(sum / samples)) / 32768.0f;
    float db = 20.0f * std::log10(std::max(rms, 1e-5f));
    level_ = static_cast<uint8_t>(std::clamp((db + 48.0f) / 48.0f * 255.0f, 0.0f, 255.0f));

    // Keep the newest kWindow samples for the spectrum.
    if (samples >= static_cast<size_t>(kWindow)) {
        memcpy(window_, mono + samples - kWindow, sizeof(window_));
        window_fill_ = kWindow;
    } else {
        int keep = std::min(window_fill_, kWindow - static_cast<int>(samples));
        memmove(window_, window_ + window_fill_ - keep, keep * sizeof(int16_t));
        memcpy(window_ + keep, mono, samples * sizeof(int16_t));
        window_fill_ = keep + static_cast<int>(samples);
    }
    if (window_fill_ < kWindow) {
        return;
    }
    // Goertzel per band over a precomputed Hann window. -60..0 dB -> 0..255.
    if (rate != coeff_rate_) {
        coeff_rate_ = rate;
        for (int b = 0; b < kBands; b++) {
            coeff_[b] = kBandHz[b] * 2 < rate
                            ? 2.0f * std::cos(2.0f * static_cast<float>(M_PI) * kBandHz[b] / rate)
                            : 0.0f;
        }
    }
    for (int b = 0; b < kBands; b++) {
        if (kBandHz[b] * 2 >= rate) {
            bands_[b] = 0;
            continue;
        }
        const float coeff = coeff_[b];
        float s1 = 0, s2 = 0;
        for (int i = 0; i < kWindow; i++) {
            float s0 = hann_[i] * window_[i] * (1.0f / 32768.0f) + coeff * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        float power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
        float mag = std::sqrt(std::max(power, 0.0f)) / (kWindow / 4);
        float bdb = 20.0f * std::log10(std::max(mag, 1e-6f));
        bands_[b] = static_cast<uint8_t>(std::clamp((bdb + 60.0f) / 60.0f * 255.0f, 0.0f, 255.0f));
    }
}

void MusicPlayer::SeekTo(uint32_t ms) {
    if (file_ == nullptr) {
        return;
    }
    if (duration_ms_ > 0) {
        ms = std::min(ms, duration_ms_ > 500 ? duration_ms_ - 500 : 0);
    }
    uint32_t span = meta_.audio_end - meta_.audio_start;
    uint32_t offset;
    if (meta_.is_wav) {
        const uint32_t align = std::max<uint32_t>(meta_.wav_block_align, 2);
        uint64_t bytes = static_cast<uint64_t>(meta_.sample_rate) * align * ms / 1000;
        offset = static_cast<uint32_t>(std::min<uint64_t>(bytes / align * align, span));
    } else {
        offset = duration_ms_ > 0
                     ? static_cast<uint32_t>(static_cast<uint64_t>(span) * ms / duration_ms_)
                     : 0;
    }
    file_pos_ = meta_.audio_start + offset;
    fseek(file_, file_pos_, SEEK_SET);
    in_len_ = in_pos_ = 0;
    eof_ = false;
    draining_ = false;
    decode_errors_ = 0;
    ring_.Clear();
    decoded_ms_ = ms;
    if (!meta_.is_wav && mp3_ != nullptr) {
        esp_mp3_dec_reset(mp3_);
    }
    base_ms_ = ms;
    frames_played_ = 0;
    elapsed_ms_ = ms;
}

void MusicPlayer::OnTrackEnd() {
    int count;
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        count = static_cast<int>(tracks_.size());
    }
    Repeat repeat = repeat_;
    if (repeat == Repeat::kOne && file_ != nullptr) {
        SeekTo(0);
        return;
    }
    if (count > 0 && (repeat == Repeat::kAll || current_ + 1 < count)) {
        Command c = {Cmd::kNext, 0};
        Handle(c);
        return;
    }
    // Repeat OFF and the last track finished.
    CloseTrack();
    elapsed_ms_ = 0;
    state_ = State::kStopped;
}

// ============================================================== lyrics task

void MusicPlayer::LyricsTask() {
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        LyricsJob job;
        {
            std::lock_guard<std::mutex> lock(lyrics_mutex_);
            if (!lyrics_job_pending_) {
                continue;
            }
            job = lyrics_job_;
            lyrics_job_pending_ = false;
        }
        // Stay off the network while a voice session is open (up to 2 min):
        // the TLS handshake would compete with the voice websocket for heap
        // and CPU. This task never touches the Application main loop.
        for (int i = 0; i < 240 && job.generation == generation_; i++) {
            auto state = Application::GetInstance().GetDeviceState();
            if (state != kDeviceStateConnecting && state != kDeviceStateListening &&
                state != kDeviceStateSpeaking) {
                break;
            }
            vTaskDelay(Ticks(500));
        }
        if (job.generation != generation_) {
            continue;  // skipped past this track already
        }
        Lyrics lyrics;
        std::string raw;
        if (!FetchLrclib(job, lyrics, raw)) {
            PublishLyrics(job.generation, Lyrics(), "NO LYRICS");
            continue;
        }
        // Cache beside the track so the next play works offline.
        std::string cache = StripExtension(job.audio_path) + ".lrc";
        if (FILE* f = fopen(cache.c_str(), "wb")) {
            fwrite(raw.data(), 1, raw.size(), f);
            fclose(f);
            ESP_LOGI(TAG, "Cached lyrics: %s", cache.c_str());
        } else {
            ESP_LOGW(TAG, "Could not write %s", cache.c_str());
        }
        PublishLyrics(job.generation, std::move(lyrics), "LRCLIB");
    }
}

bool MusicPlayer::FetchLrclib(const LyricsJob& job, Lyrics& out, std::string& raw) {
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    bool network_error = false;
    auto get = [&](const std::string& url, std::string& body) -> int {
        auto http = network->CreateHttp(2);
        if (!http) {
            network_error = true;
            return -1;
        }
        http->SetTimeout(10000);
        http->SetHeader("User-Agent", kUserAgent);
        http->SetHeader("Accept", "application/json");
        if (auto opened = http->Open("GET", url); !opened) {
            ESP_LOGW(TAG, "LRCLIB connect failed: %s", opened.error().ToString().c_str());
            network_error = true;
            return -1;
        }
        auto status = http->GetStatusCode();
        if (!status) {
            http->Close();
            network_error = true;
            return -1;
        }
        int code = *status;
        if (code == 200) {
            auto read = ReadBounded(*http, kMaxLrclibBytes);
            if (!read) {
                ESP_LOGW(TAG, "LRCLIB read failed: %s", read.error().c_str());
                code = -1;
                network_error = true;
            } else {
                body = std::move(*read);
            }
        }
        http->Close();
        return code;
    };

    // 1) Exact match.
    if (!job.artist.empty()) {
        std::string url = "https://lrclib.net/api/get?artist_name=" + UrlEncode(job.artist) +
                          "&track_name=" + UrlEncode(job.title);
        if (!job.album.empty()) {
            url += "&album_name=" + UrlEncode(job.album);
        }
        if (job.duration_ms > 0) {
            url += "&duration=" + std::to_string((job.duration_ms + 500) / 1000);
        }
        std::string body;
        int code = get(url, body);
        ESP_LOGI(TAG, "LRCLIB get -> %d", code);
        if (code == 200) {
            cJSON* root = cJSON_Parse(body.c_str());
            bool ok = root != nullptr && LyricsFromRecord(root, out, raw);
            cJSON_Delete(root);
            if (ok) {
                return true;
            }
        } else if (code < 0) {
            return false;  // offline / TLS error: try again next play
        }
    }

    // 2) Search fallbacks: track + artist, then free text ("artist title").
    std::vector<std::string> searches;
    {
        std::string url = "https://lrclib.net/api/search?track_name=" + UrlEncode(job.title);
        if (!job.artist.empty()) {
            url += "&artist_name=" + UrlEncode(job.artist);
        }
        searches.push_back(url);
        std::string q = job.artist.empty() ? job.title : job.artist + " " + job.title;
        searches.push_back("https://lrclib.net/api/search?q=" + UrlEncode(q));
    }
    for (const auto& url : searches) {
        std::string body;
        int code = get(url, body);
        ESP_LOGI(TAG, "LRCLIB search -> %d (%u bytes)", code, static_cast<unsigned>(body.size()));
        if (code < 0) {
            return false;  // offline / TLS error: try again next play
        }
        if (code != 200) {
            continue;
        }
        cJSON* root = cJSON_Parse(body.c_str());
        cJSON* best = nullptr;
        int best_score = 0;
        if (cJSON_IsArray(root)) {
            cJSON* rec = nullptr;
            cJSON_ArrayForEach(rec, root) {
                int score = 0;
                if (JsonString(rec, "syncedLyrics")) {
                    score += 4;
                } else if (JsonString(rec, "plainLyrics")) {
                    score += 2;
                } else if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(rec, "instrumental"))) {
                    score += 1;
                }
                cJSON* dur = cJSON_GetObjectItemCaseSensitive(rec, "duration");
                if (score > 0 && job.duration_ms > 0 && cJSON_IsNumber(dur) &&
                    std::fabs(dur->valuedouble - job.duration_ms / 1000.0) <= 4.0) {
                    score += 3;
                }
                if (score > best_score) {
                    best_score = score;
                    best = rec;
                }
            }
        }
        bool ok = best != nullptr && LyricsFromRecord(best, out, raw);
        cJSON_Delete(root);
        if (ok) {
            return true;
        }
    }
    if (!network_error) {
        std::lock_guard<std::mutex> lock(lyrics_mutex_);
        lyrics_misses_.insert(job.audio_path);
    }
    return false;
}

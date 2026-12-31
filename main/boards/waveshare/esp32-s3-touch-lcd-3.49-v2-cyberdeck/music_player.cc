#include "music_player.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

#include <esp_aac_dec.h>
#include <esp_ae_rate_cvt.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mp3_dec.h>
#include <esp_timer.h>

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "config.h"
#include "cover_art.h"
#include "cyberdeck_power.h"
#include "cyberdeck_settings.h"
#include "sd_voice.h"
#include "stream_util.h"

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
constexpr int kMaxDecodeErrors = 4000;      // consecutive bad bytes/frames before skipping
constexpr size_t kStreamPrebuffer = 24 * 1024;      // compressed bytes before (re)starting a stream
constexpr size_t kLivePrebuffer = 24 * 1024;        // live radio too: rides out TCP / TLS jitter
constexpr int64_t kLiveStaleAfterUs = 3000000;      // a hold longer than this makes live audio stale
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

std::string ParentDir(const std::string& path) {
    size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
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

void MusicPlayer::ExitStream() { Send(Cmd::kExitStream); }
void MusicPlayer::Pause() { Send(Cmd::kPause); }
void MusicPlayer::Resume() { Send(Cmd::kResume); }

void MusicPlayer::PlayStream(const StreamRequest& request) {
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        pending_stream_ = request;
    }
    Send(Cmd::kPlayStream);
}

void MusicPlayer::SetStreamSkipHandler(std::function<void(int dir)> handler) {
    std::lock_guard<std::mutex> lock(hook_mutex_);
    skip_handler_ = std::move(handler);
}

void MusicPlayer::SetTrackEndHandler(std::function<bool(bool was_stream)> handler) {
    std::lock_guard<std::mutex> lock(hook_mutex_);
    end_handler_ = std::move(handler);
}

void MusicPlayer::ArmVoiceGate(uint32_t timeout_ms) {
    gate_saw_session_ = false;
    gate_deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
}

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
    bool pumped_prev = false;  // PR #62: the last pass decoded without waiting
    while (true) {
        const bool streak = pumped_prev;
        pumped_prev = false;
        const bool have_source = file_ != nullptr || streaming_;
        if (!have_source || state_ != State::kPlaying) {
            // Stopped or paused: the ring keeps its audio for an instant resume.
            if (xQueueReceive(queue_, &c, portMAX_DELAY) == pdTRUE) {
                Handle(c);
            }
            continue;
        }
        while (xQueueReceive(queue_, &c, 0) == pdTRUE) {
            Handle(c);
        }
        if ((file_ == nullptr && !streaming_) || state_ != State::kPlaying) {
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
        if (streaming_ && !StreamGate()) {
            continue;  // buffering: StreamGate waited for data or a command
        }
        auto codec = Board::GetInstance().GetAudioCodec();
        if (codec == nullptr) {
            WaitForCommand(100);
            continue;
        }
        // PR #62: this task (core 1, prio 6) outranks LVGL. A stream that never
        // fills the ring (decoding slower than real time, or no audio at all)
        // would never block: give core 1 one tick every 50 ms of decoding, and
        // stop such a stream cleanly instead of freezing the deck.
        int64_t t0 = esp_timer_get_time();
        if (streaming_) {
            if (!streak) {
                decode_guard_.OnBlocked(t0);
            } else if (decode_guard_.ShouldYield(t0)) {
                vTaskDelay(Ticks(10));  // >= 1 tick (rule 11)
                decode_guard_.CountYield();
                t0 = esp_timer_get_time();
                decode_guard_.OnBlocked(t0);
            }
        }
        pump_audio_us_ = 0;
        bool ok = PumpAudio(codec);
        if (streaming_ && ok) {
            const int64_t t1 = esp_timer_get_time();
            const auto fault = decode_guard_.OnPump(t1, t1 - t0, pump_audio_us_);
            if (fault != stream_util::DecodeGuard::Fault::kNone) {
                ESP_LOGW(TAG, "Stream guard: %s (%d yields)", stream_util::DecodeFaultText(fault),
                         decode_guard_.yields());
                SetStreamError(stream_util::DecodeFaultText(fault));
                ok = false;
            }
        }
        pumped_prev = true;
        if (!ok) {
            draining_ = true;
        }
    }
}

// Decoder, while a stream plays: buffering, live refresh after a hold, ICY
// titles and errors. False: nothing to decode yet (already waited).
bool MusicPlayer::StreamGate() {
    if (flush_live_.exchange(false) && stream_live_) {
        FlushLiveStream();
    }
    PollStreamMeta();
    if (stream_.failed() && stream_.available() == 0 && in_len_ - in_pos_ < 64) {
        SetStreamError(stream_.error());
        draining_ = true;  // ends like a track: the end handler may play something else
        return false;
    }
    if (buffering_) {
        const size_t need = stream_live_ ? kLivePrebuffer : kStreamPrebuffer;
        if (!stream_.ready() && !stream_.finished() && decode_guard_.OpenExpired(esp_timer_get_time())) {
            // PR #62: a connect / redirect chain that never delivers audio.
            SetStreamError("no audio 20 s after opening: stream stopped");
            draining_ = true;
            return false;
        }
        if (!stream_.finished() && (!stream_.ready() || stream_.available() < need)) {
            WaitForCommand(50);
            return false;
        }
        if (!stream_.ready()) {
            SetStreamError(stream_.error().empty() ? "stream ended" : stream_.error());
            draining_ = true;
            return false;
        }
        if (buffering_) {
            ESP_LOGI(TAG, "Stream buffered (%u bytes, %s, underruns %d)", static_cast<unsigned>(stream_.available()),
                     stream_util::FormatName(stream_.format()), stream_underruns_);
        }
        buffering_ = false;
        const bool aac = stream_.format() == stream_util::Format::kAac;
        if (aac != use_aac_ || (aac ? aac_ == nullptr : mp3_ == nullptr)) {
            use_aac_ = aac;
        }
        void*& dec = use_aac_ ? aac_ : mp3_;
        if (dec == nullptr) {
            esp_audio_err_t err;
            if (use_aac_) {
                esp_aac_dec_cfg_t cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
                cfg.aac_plus_enable = true;  // HE-AAC ("aacp") radio
                err = esp_aac_dec_open(&cfg, sizeof(cfg), &dec);
            } else {
                err = esp_mp3_dec_open(nullptr, 0, &dec);
            }
            if (err != ESP_AUDIO_ERR_OK) {
                dec = nullptr;
                SetStreamError(use_aac_ ? "AAC decoder open failed" : "MP3 decoder open failed");
                draining_ = true;
                return false;
            }
        }
    }
    return true;
}

void MusicPlayer::PollStreamMeta() {
    uint32_t v = stream_.meta_version();
    if (v == stream_meta_seen_) {
        return;
    }
    stream_meta_seen_ = v;
    std::string meta = stream_.meta_title();
    if (meta.empty()) {
        return;
    }
    std::string artist, title;
    stream_util::SplitArtistTitle(meta, artist, title);
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        info_.title = title;
        info_.artist = artist;
    }
    stream_meta_version_++;
    BumpInfo();
}

// Live radio after a long hold / pause: drop the stale audio and re-buffer.
void MusicPlayer::FlushLiveStream() {
    ESP_LOGI(TAG, "Live stream: skipping stale audio");
    stream_.DropBuffered();
    ring_.Clear();
    in_len_ = in_pos_ = 0;
    if (use_aac_ && aac_ != nullptr) {
        esp_aac_dec_reset(aac_);
    } else if (mp3_ != nullptr) {
        esp_mp3_dec_reset(mp3_);
    }
    buffering_ = true;
}

void MusicPlayer::SetStreamError(const std::string& error) {
    ESP_LOGW(TAG, "Stream: %s", error.c_str());
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        info_.error = error.empty() ? "stream error" : error;
    }
    BumpInfo();
}

// Writer: ring -> codec. Highest music priority; owns hold/resume, the level
// meter and wake-word suppression. Never takes the LVGL lock.
void MusicPlayer::WriterTask() {
    std::vector<int16_t> mono(kWriteChunk);
    std::vector<int16_t> out;
    bool was_held = false;
    bool was_audible = false;
    // Real-time pacing: audio written since the stream (re)started vs. wall
    // clock. Measured over the whole stream, so loop overhead and preemption
    // never accumulate (the old per-write measure drifted and slept ~70 ms
    // every few seconds: longer than the 60 ms DMA, i.e. audible dropouts).
    int64_t stream_start_us = 0;
    int64_t written_us = 0;
    int64_t hold_since_us = 0;
    while (true) {
        const bool playing = state_ == State::kPlaying;
        const bool hold = playing && ShouldHold();
        // PR #60: also while held in idle (a reply's last audio still draining
        // before the music starts). With MultiNet running, core 0 starved the
        // p4 opus / audio_output tasks on the MP3 tab, the drain never ended and
        // the player sat on HOLD: VOICE until a static tab freed the CPU.
        SuppressWakeWord(playing && (!hold || Application::GetInstance().GetDeviceState() == kDeviceStateIdle));
        if ((playing && !hold) != was_audible) {
            // Take / drop the full-clock, no-light-sleep audio lock right away
            // (the screen-lock policy would otherwise notice within 500 ms).
            was_audible = playing && !hold;
            CyberdeckPower::GetInstance().Update();
        }
        if (hold != was_held) {
            ESP_LOGI(TAG, "%s", hold ? "Holding playback for voice / TTS" : "Resuming playback");
            was_held = hold;
            if (hold) {
                hold_since_us = esp_timer_get_time();
            } else if (stream_live_ && esp_timer_get_time() - hold_since_us > kLiveStaleAfterUs) {
                flush_live_ = true;  // the decoder skips what queued up meanwhile
                if (TaskHandle_t dec = decoder_task_.load(); dec != nullptr) {
                    xTaskNotifyGive(dec);
                }
            }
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
            // Stopped / paused: block until Handle() or OpenTrack() changes the
            // state (WakeWriter) or the decoder adds audio. A 20 ms poll here
            // (PR #50 log: core 1 state R while locked) kept FreeRTOS from ever
            // idling the 30 ms tickless light sleep needs. Only a voice hold
            // still polls, to resume on time when the session ends.
            ulTaskNotifyTake(pdTRUE, hold ? Ticks(kHoldPollMs) : portMAX_DELAY);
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
            // Screen locked with LOCK VOICE WAKE off: CyberdeckPower keeps it
            // parked and restores it when the screen wakes.
            if (a.GetDeviceState() == kDeviceStateIdle && !CyberdeckPower::GetInstance().mic_parked() &&
                !a.GetAudioService().IsWakeWordRunning()) {
                a.GetAudioService().EnableWakeWordDetection(true);
            }
        });
    }
}

bool MusicPlayer::ShouldHold() {
    auto& app = Application::GetInstance();
    const DeviceState device_state = app.GetDeviceState();
    if (int64_t gate = gate_deadline_us_; gate != 0) {
        // DJ intro: wait for the voice session to start and finish.
        const bool session = device_state == kDeviceStateConnecting ||
                             device_state == kDeviceStateListening ||
                             device_state == kDeviceStateSpeaking;
        if (session) {
            gate_saw_session_ = true;
            return true;
        }
        if (gate_saw_session_ || esp_timer_get_time() > gate) {
            gate_deadline_us_ = 0;
        } else {
            return true;
        }
    }
    switch (device_state) {
        case kDeviceStateConnecting:
        case kDeviceStateListening:
        case kDeviceStateSpeaking:
        case kDeviceStateNotifying:
        case kDeviceStateUpgrading:
        case kDeviceStateActivating:
        case kDeviceStateAudioTesting:
            drain_since_us_ = 0;
            return true;
        default:
            break;
    }
    if (SdVoice::GetInstance().IsPlaying()) {
        return true;
    }
    if (app.GetAudioService().IsPlaybackIdle()) {
        drain_since_us_ = 0;
        return false;
    }
    // Idle, a reply's audio still playing out. PR #60 safety net: never sit on
    // HOLD: VOICE for more than kDrainHoldCapUs once the session is over.
    const int64_t now = esp_timer_get_time();
    if (drain_since_us_ == 0) {
        drain_since_us_ = now;
    }
    if (now - drain_since_us_ > kDrainHoldCapUs) {
        if (drain_since_us_ > 0) {
            ESP_LOGW(TAG, "Voice playback still draining after %d ms: starting the music",
                     static_cast<int>(kDrainHoldCapUs / 1000));
            drain_since_us_ = -1;  // logged; cleared when playback is idle
        }
        return false;
    }
    return true;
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
    auto skip_stream = [&](int dir) {
        std::function<void(int)> handler;
        {
            std::lock_guard<std::mutex> lock(hook_mutex_);
            handler = skip_handler_;
        }
        if (handler) {
            handler(dir);  // posts a job to OnlineAudio; never blocks here
        }
    };
    switch (c.cmd) {
        case Cmd::kPlay:
            if (count > 0) {
                open_from(std::clamp<int>(c.arg, 0, count - 1), 1);
            }
            break;
        case Cmd::kPlayStream:
            OpenStream();
            break;
        case Cmd::kExitStream:
            if (streaming_) {
                ESP_LOGI(TAG, "Leaving the online stream: back to the microSD playlist");
                CloseTrack();
                state_ = State::kStopped;
                Scan();  // not streaming any more: resets the info and reloads the card
            } else if (state_ == State::kNoCard || state_ == State::kEmpty) {
                Scan();
            }
            break;
        case Cmd::kToggle:
            if (streaming_) {
                const bool resume = state_ != State::kPlaying;
                state_ = resume ? State::kPlaying : State::kPaused;
                if (resume && stream_live_) {
                    FlushLiveStream();
                }
            } else if (file_ == nullptr) {
                if (count > 0) {
                    open_from(current_ >= 0 ? current_ : 0, 1);
                }
            } else {
                state_ = state_ == State::kPlaying ? State::kPaused : State::kPlaying;
            }
            break;
        case Cmd::kNext:
            if (streaming_) {
                skip_stream(1);
            } else if (count > 0) {
                open_from(current_ + 1, 1);
            }
            break;
        case Cmd::kPrev:
            if (streaming_) {
                skip_stream(-1);
            } else if (file_ != nullptr && elapsed_ms_ > 3000) {
                SeekTo(0);
            } else if (count > 0) {
                open_from(current_ - 1, -1);
            }
            break;
        case Cmd::kSeek:
            if (!streaming_ && file_ != nullptr && duration_ms_ > 0) {
                SeekTo(static_cast<uint32_t>(static_cast<uint64_t>(duration_ms_) * c.arg / 1000));
            }
            break;
        case Cmd::kRescan:
            if (!streaming_) {
                CloseTrack();
            }
            Scan();
            break;
        case Cmd::kPause:
            if ((file_ != nullptr || streaming_) && state_ == State::kPlaying) {
                state_ = State::kPaused;
            }
            break;
        case Cmd::kResume:
            if (streaming_) {
                if (state_ == State::kPaused) {
                    state_ = State::kPlaying;
                    if (stream_live_) {
                        FlushLiveStream();
                    }
                }
            } else if (file_ == nullptr) {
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
    // Every playback state change happens here (or in OpenTrack): wake the
    // writer, which blocks without a timeout while nothing plays.
    WakeWriter();
}

void MusicPlayer::WakeWriter() {
    if (TaskHandle_t writer = writer_task_.load(); writer != nullptr) {
        xTaskNotifyGive(writer);
    }
}

void MusicPlayer::Scan() {
    if (!streaming_) {
        state_ = State::kScanning;
    }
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
    const bool keep_stream = streaming_;  // a rescan never interrupts online audio
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        tracks_ = std::move(found);
        if (!keep_stream) {
            info_ = Info();
        }
        info_.count = static_cast<int>(tracks_.size());
    }
    current_ = -1;
    if (keep_stream) {
        BumpInfo();
        return;
    }
    elapsed_ms_ = 0;
    duration_ms_ = 0;
    {
        std::lock_guard<std::mutex> lock(cover_mutex_);
        has_cover_ = false;
        cover_dir_cache_.clear();
    }
    generation_++;
    cover_version_++;
    state_ = !sd.mounted() ? State::kNoCard : (info_.count == 0 ? State::kEmpty : State::kStopped);
    BumpInfo();
}

void MusicPlayer::CloseTrack() {
    if (file_ != nullptr) {
        fclose(file_);
        file_ = nullptr;
    }
    use_aac_ = false;
    if (streaming_) {
        stream_.Stop();
        streaming_ = false;
        buffering_ = false;
        stream_live_ = false;
        std::lock_guard<std::mutex> lock(info_mutex_);
        info_.source.clear();
        info_.live = false;
    }
    in_len_ = in_pos_ = 0;
    eof_ = false;
    draining_ = false;
    ring_.Clear();
    level_ = 0;
}

void MusicPlayer::OpenStream() {
    StreamRequest req;
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        req = pending_stream_;
    }
    CloseTrack();
    if (req.url.empty()) {
        return;
    }
    meta_ = TrackMeta();
    src_rate_ = 0;
    aac_shape_logged_ = false;
    aac_shape_.Reset();
    stream_underruns_ = 0;
    decode_guard_.Reset(esp_timer_get_time());  // PR #62
    base_ms_ = 0;
    frames_played_ = 0;
    decode_errors_ = 0;
    elapsed_ms_ = 0;
    decoded_ms_ = 0;
    duration_ms_ = 0;
    duration_known_ = false;
    use_aac_ = false;
    stream_meta_seen_ = 0;
    if (!stream_.Start(req.url, req.live)) {
        SetStreamError("could not start the stream");
        state_ = State::kStopped;
        return;
    }
    streaming_ = true;
    stream_live_ = req.live;
    buffering_ = true;
    flush_live_ = false;
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        info_.title = req.title;
        info_.artist = req.artist;
        info_.album = req.album;
        info_.source = req.source.empty() ? "ONLINE" : req.source;
        info_.live = req.live;
        info_.error.clear();
        info_.index = -1;
    }
    {
        std::lock_guard<std::mutex> lock(cover_mutex_);
        has_cover_ = false;
        cover_dir_cache_.clear();
    }
    cover_version_++;
    generation_++;
    BumpInfo();
    ESP_LOGI(TAG, "Stream %s: %s - %s", req.source.c_str(), req.artist.c_str(), req.title.c_str());
    state_ = State::kPlaying;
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
        info_.error.clear();
        info_.index = index;
        info_.count = count;
    }
    generation_++;
    BumpInfo();
    ESP_LOGI(TAG, "Play %d/%d: %s - %s (%u Hz, %u ms)", index + 1, count, artist.c_str(),
             title.c_str(), static_cast<unsigned>(meta.sample_rate),
             static_cast<unsigned>(meta.duration_ms));

    LoadCover(path, meta);
    state_ = State::kPlaying;
    WakeWriter();  // also reached from OnTrackEnd (next / repeat), outside Handle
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

    // MP3 / AAC: keep the input buffer topped up (file or stream).
    bool starving = false;
    if (!eof_ && in_len_ - in_pos_ < kRefillBelow) {
        if (in_pos_ > 0) {
            memmove(in_buf_, in_buf_ + in_pos_, in_len_ - in_pos_);
            in_len_ -= in_pos_;
            in_pos_ = 0;
        }
        size_t room = kInBufSize - in_len_;
        size_t got = 0;
        if (streaming_) {
            got = stream_.Read(in_buf_ + in_len_, std::min(room, kReadChunk));
            if (got == 0) {
                if (stream_.finished()) {
                    eof_ = true;
                } else {
                    starving = true;  // the network is behind
                }
            }
        } else {
            size_t left = meta_.audio_end > file_pos_ ? meta_.audio_end - file_pos_ : 0;
            size_t want = std::min({room, left, kReadChunk});
            got = want > 0 ? fread(in_buf_ + in_len_, 1, want, file_) : 0;
            file_pos_ += got;
            if (got == 0) {
                eof_ = true;
            }
        }
        in_len_ += got;
    }
    if (in_pos_ >= in_len_) {
        if (starving) {
            buffering_ = true;  // underrun: re-buffer before decoding again
            if (streaming_) {
                stream_underruns_++;  // PR #61: shown on the next "Stream buffered" line
            }
        }
        return !eof_;
    }
    void* dec = use_aac_ ? aac_ : mp3_;
    if (dec == nullptr) {
        return false;
    }

    const uint8_t* frame_start = in_buf_ + in_pos_;  // valid until the next refill
    esp_audio_dec_in_raw_t raw = {};
    raw.buffer = in_buf_ + in_pos_;
    raw.len = in_len_ - in_pos_;
    raw.frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE;
    esp_audio_dec_out_frame_t frame = {};
    frame.buffer = pcm_buf_;
    frame.len = pcm_cap_;
    esp_audio_dec_info_t info = {};
    esp_audio_err_t ret = use_aac_ ? esp_aac_dec_decode(dec, &raw, &frame, &info)
                                   : esp_mp3_dec_decode(dec, &raw, &frame, &info);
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
        if (streaming_ && !stream_live_ && !duration_known_ && info.bitrate > 0) {
            // Finite stream: duration from the size and the first frame's bitrate.
            duration_known_ = true;
            int64_t len = stream_.content_length();
            if (len > 0) {
                duration_ms_ = static_cast<uint32_t>(len * 8000 / info.bitrate);
            }
        }
        int ch = std::max<int>(info.channel, 1);
        int rate = static_cast<int>(info.sample_rate);
        if (use_aac_) {
            // PR #60 / #61: HE-AAC radio (Radio Browser lookups; PR #62 dropped the
            // AAC presets). The decoder reports 0 Hz / 0 channels here, so the PCM's
            // shape comes from the ADTS frame timing, locked once per stream.
            stream_util::AdtsHeader adts;
            if (stream_util::FindAdts(frame_start, raw.consumed, adts)) {
                const size_t values = frame.decoded_size / sizeof(int16_t);
                const auto shape = aac_shape_.Feed(static_cast<int>(info.sample_rate), info.channel, values, adts);
                if (aac_shape_.locked() && !aac_shape_logged_) {
                    aac_shape_logged_ = true;
                    ESP_LOGI(TAG,
                             "AAC: PCM %d Hz x%d, %u values (%u bytes) per frame; ADTS core %d Hz x%d, %d block(s); "
                             "decoder reports %d Hz x%d; SBR %s, PS %s%s",
                             shape.rate, shape.channels, static_cast<unsigned>(values),
                             static_cast<unsigned>(frame.decoded_size), adts.core_rate, adts.channels, adts.blocks,
                             static_cast<int>(info.sample_rate), info.channel,
                             shape.rate > adts.core_rate ? "yes" : "no",
                             (adts.channels == 1 && shape.channels == 2) ? "yes" : "no",
                             aac_shape_.ambiguous() ? " (stereo header: stereo at the core rate)" : "");
                }
                rate = shape.rate;
                ch = shape.channels;
            }
        }
        if (rate > 0 && static_cast<uint32_t>(rate) != src_rate_) {
            // Rate changed mid-stream (or the probe was off): keep the clock right.
            if (src_rate_ > 0) {
                base_ms_ += static_cast<uint32_t>(frames_played_ * 1000 / src_rate_);
            }
            frames_played_ = 0;
            src_rate_ = static_cast<uint32_t>(rate);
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
        if (streaming_ && in_len_ - in_pos_ < kRefillBelow) {
            if (stream_.available() == 0) {
                buffering_ = !stream_.finished();  // wait for the network, not an error
            }
            return true;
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
    pump_audio_us_ += static_cast<int64_t>(samples) * 1000000 / src_rate_;  // PR #62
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
    if (file_ == nullptr || streaming_) {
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
    std::function<bool(bool)> handler;
    {
        std::lock_guard<std::mutex> lock(hook_mutex_);
        handler = end_handler_;
    }
    const bool was_stream = streaming_;
    if (handler && handler(was_stream)) {
        // DJ mode / the online queue queued what plays next (a command, or an
        // online lookup that ends in PlayStream / Stop). Drop the old source.
        CloseTrack();
        BumpInfo();
        return;
    }
    if (was_stream) {
        CloseTrack();
        elapsed_ms_ = 0;
        state_ = State::kStopped;
        BumpInfo();
        return;
    }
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

#ifndef CYBERDECK_MUSIC_PLAYER_H
#define CYBERDECK_MUSIC_PLAYER_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "id3_reader.h"
#include "net_stream.h"
#include "pcm_ring.h"
#include "stream_util.h"

class AudioCodec;

// microSD music player for the [ MP3 ] tab.
//
// - Playlist: *.mp3 / *.wav in /sdcard/music (and its sub-folders, one level)
//   plus the /sdcard root, sorted by path.
// - Decoding: a decoder task (core 1, priority above LVGL, PSRAM stack) reads
//   the card in <= 8 KB chunks, decodes MP3 (esp_audio_codec) / 16-bit PCM WAV,
//   mixes to mono, resamples (esp_ae_rate_cvt) to the ES8311 rate and fills a
//   64 KB PSRAM PCM ring (~1.4 s). A separate writer task (core 1, highest)
//   drains the ring into the codec, so SD or UI latency never starves I2S DMA.
//   The ring is lock-free; the two tasks wake each other with task
//   notifications and every wait is at least one tick, so neither can spin.
// - While music is actually audible, wake-word / AFE inference is paused to
//   free CPU; it comes back when playback pauses, stops or yields to voice.
// - Audio arbitration: playback holds (and resumes by itself) while XiaoZhi is
//   connecting / listening / speaking, while an offline voice clip plays, or
//   while the TTS queue is busy.
// - Metadata, cover art (APIC or cover.jpg), level + 8 spectrum bands for the
//   visualizers. No lyrics.
// - Online audio (PlayStream): the same decoder reads an HTTP(S) MP3 / AAC
//   stream from a NetStream (fetched on core 0) instead of a file. Live radio
//   shows its ICY StreamTitle; after a voice-chat hold it skips the stale
//   buffer so it is live again. Online lookups live in OnlineAudio.
//
// All public methods are non-blocking and safe to call from the LVGL task.
class MusicPlayer {
public:
    enum class Repeat : uint8_t { kOff = 0, kAll, kOne };
    enum class State : uint8_t { kNoCard = 0, kScanning, kEmpty, kStopped, kPlaying, kPaused };
    static constexpr int kBands = 8;
    static constexpr int kCoverSize = 96;

    static MusicPlayer& GetInstance() {
        static MusicPlayer instance;
        return instance;
    }

    // Starts the player tasks and the first scan. Call once, after
    // the SD card mount attempt.
    void Start();

    void Rescan();             // also retries the SD mount
    void PlayIndex(int index);
    void TogglePlay();
    void Next();
    void Prev();
    void SeekPermille(int permille);
    void Stop();
    void Pause();   // no-op unless playing
    void Resume();  // resumes, or starts the current / first track
    // [ MP3 ] SD CARD: stops any online stream, rescans the card and leaves
    // the SD playlist stopped (tap PLAY). Local playback is left alone.
    void ExitStream();

    // ---- online audio (online_audio.h resolves the URL)
    struct StreamRequest {
        std::string url;
        std::string title;   // shown until ICY metadata arrives
        std::string artist;
        std::string album;   // station / podcast / album name
        std::string source;  // "RADIO", "PODCAST", "ONLINE"
        bool live = false;   // radio: no duration, no seek
    };
    void PlayStream(const StreamRequest& request);
    bool streaming() const { return streaming_; }
    bool buffering() const { return buffering_; }
    bool stream_live() const { return stream_live_; }
    // ICY StreamTitle of the current live stream (DJ radio commentary).
    uint32_t stream_meta_version() const { return stream_meta_version_; }
    // Called on the player task: NEXT / PREV while a stream plays (dir +1 / -1),
    // and at the end of a track (true: the handler started something else).
    void SetStreamSkipHandler(std::function<void(int dir)> handler);
    void SetTrackEndHandler(std::function<bool(bool was_stream)> handler);
    // Holds the next playback until a voice session has come and gone (a DJ
    // intro), or `timeout_ms` passes without one starting.
    void ArmVoiceGate(uint32_t timeout_ms);

    // For the MCP tools (call from a normal task, not LVGL: may read the card).
    struct TrackLabel {
        std::string path;
        std::string title;
        std::string artist;
        uint32_t duration_ms = 0;
    };
    std::vector<std::string> GetTrackPaths();
    // Title / artist from tags (read_tags) with the file-name fallback.
    static TrackLabel DescribeTrack(const std::string& path, bool read_tags);

    void SetRepeat(Repeat repeat);
    Repeat repeat() const { return repeat_; }

    State state() const { return state_; }
    bool held() const { return held_; }  // paused for voice chat / TTS
    uint32_t elapsed_ms() const { return elapsed_ms_; }
    uint32_t duration_ms() const { return duration_ms_; }
    uint8_t level() const { return level_; }
    void GetBands(uint8_t* out) const;

    struct Info {
        std::string title;
        std::string artist;
        std::string album;
        std::string source;  // "" = microSD, else "RADIO" / "PODCAST" / "ONLINE"
        std::string error;   // last stream error, shown on the MP3 tab
        bool live = false;
        int index = -1;      // SD track, -1 when none (or streaming)
        int count = 0;       // SD tracks
    };
    // Version counters change whenever the matching data changes.
    uint32_t info_version() const { return info_version_; }
    uint32_t cover_version() const { return cover_version_; }
    Info GetInfo();
    // Copies the current cover (kCoverSize^2 RGB565). False: show the fallback.
    bool CopyCover(uint16_t* dst);

private:
    MusicPlayer() = default;

    enum class Cmd : uint8_t { kPlay, kToggle, kNext, kPrev, kSeek, kRescan, kStop, kPause, kResume, kPlayStream, kExitStream };
    struct Command {
        Cmd cmd;
        int32_t arg;
    };

    void Send(Cmd cmd, int32_t arg = 0);
    void PlayerTask();
    void Handle(const Command& c);
    void WakeWriter();                       // notify the writer of a state change
    static constexpr uint32_t kHoldPollMs = 20;  // writer poll while held for voice
    static constexpr int64_t kDrainHoldCapUs = 6000000;  // idle drain hold cap (PR #60)
    int64_t drain_since_us_ = 0;  // writer task only: idle drain hold start, -1 = cap logged
    void Scan();
    bool OpenTrack(int index);
    void OpenStream();
    void CloseTrack();
    bool StreamGate();                          // decoder: false = wait for data
    void PollStreamMeta();
    void FlushLiveStream();
    void SetStreamError(const std::string& error);
    void LoadCover(const std::string& path, const TrackMeta& meta);
    bool PumpAudio(AudioCodec* codec);  // false at end of stream
    void Output(AudioCodec* codec, const int16_t* mono, size_t samples);  // -> ring
    void WriterTask();
    void Analyze(const int16_t* mono, size_t samples, int rate);  // writer task
    void SuppressWakeWord(bool suppress);                          // writer task
    bool WaitForCommand(uint32_t ms);  // decoder: true if a command arrived
    void SeekTo(uint32_t ms);
    void OnTrackEnd();
    bool ShouldHold();
    void SetState(State s) { state_ = s; }
    void BumpInfo() { info_version_++; }

    QueueHandle_t queue_ = nullptr;
    std::atomic<TaskHandle_t> writer_task_{nullptr};   // notified when the ring gains audio
    std::atomic<TaskHandle_t> decoder_task_{nullptr};  // notified when the ring gains room
    bool started_ = false;

    // Playlist (player task writes, UI reads count/index through Info)
    std::mutex info_mutex_;
    std::vector<std::string> tracks_;
    Info info_;
    std::atomic<uint32_t> info_version_{1};

    // Cover (kCoverSize^2 RGB565 in PSRAM)
    std::mutex cover_mutex_;
    uint16_t* cover_ = nullptr;
    bool has_cover_ = false;
    std::string cover_dir_cache_;  // folder whose cover.jpg is in `cover_`
    std::atomic<uint32_t> cover_version_{1};

    std::atomic<uint32_t> generation_{0};

    // Live playback state
    std::atomic<State> state_{State::kNoCard};
    std::atomic<Repeat> repeat_{Repeat::kOff};
    std::atomic<bool> held_{false};
    std::atomic<uint32_t> elapsed_ms_{0};
    std::atomic<uint32_t> duration_ms_{0};
    std::atomic<uint8_t> level_{0};
    std::atomic<uint8_t> bands_[kBands] = {};

    // Online stream
    std::mutex hook_mutex_;
    std::function<void(int)> skip_handler_;
    std::function<bool(bool)> end_handler_;
    StreamRequest pending_stream_;  // info_mutex_
    NetStream stream_;              // player task
    std::atomic<bool> streaming_{false};
    std::atomic<bool> buffering_{false};
    std::atomic<bool> stream_live_{false};
    std::atomic<bool> flush_live_{false};  // writer -> decoder: skip stale live audio
    std::atomic<uint32_t> stream_meta_version_{0};
    uint32_t stream_meta_seen_ = 0;
    bool use_aac_ = false;
    void* aac_ = nullptr;
    bool duration_known_ = false;
    std::atomic<int64_t> gate_deadline_us_{0};
    std::atomic<bool> gate_saw_session_{false};

    // Player task only
    int current_ = -1;
    FILE* file_ = nullptr;
    TrackMeta meta_;
    void* mp3_ = nullptr;
    void* resampler_ = nullptr;
    uint32_t resampler_src_rate_ = 0;
    int resampler_dst_rate_ = 0;
    uint8_t* in_buf_ = nullptr;
    size_t in_len_ = 0;   // bytes in in_buf_
    size_t in_pos_ = 0;   // read position in in_buf_
    uint32_t file_pos_ = 0;
    bool eof_ = false;
    uint8_t* pcm_buf_ = nullptr;
    size_t pcm_cap_ = 0;
    std::vector<int16_t> mono_;
    std::vector<int16_t> resampled_;
    uint32_t src_rate_ = 0;
    bool aac_shape_logged_ = false;  // PR #61: one AAC shape line per stream, once locked
    stream_util::AacShapeLock aac_shape_;  // PR #61: one PCM shape per stream
    int stream_underruns_ = 0;             // PR #61: re-buffers since the stream opened
    stream_util::DecodeGuard decode_guard_;  // PR #62: yields core 1, stops a stalled stream
    int64_t pump_audio_us_ = 0;              // PR #62: PCM produced by the current PumpAudio call
    uint32_t base_ms_ = 0;        // elapsed at the last seek
    uint64_t frames_played_ = 0;  // source frames since the last seek
    int decode_errors_ = 0;
    int failed_opens_ = 0;
    bool draining_ = false;       // EOF reached; waiting for the ring to empty

    // Decoder -> writer PCM ring (mono, codec output rate, PSRAM)
    PcmRing ring_;
    std::atomic<uint32_t> decoded_ms_{0};  // position of the newest sample in the ring
    std::atomic<int> out_rate_{24000};

    // Writer task only: analysis (output rate, mono) and wake-word suppression
    static constexpr int kWindow = 512;
    int16_t window_[kWindow] = {};
    int window_fill_ = 0;
    float hann_[kWindow] = {};
    float coeff_[kBands] = {};
    int coeff_rate_ = 0;
    bool ww_suppressed_ = false;
    int64_t last_ww_request_us_ = 0;
};

#endif  // CYBERDECK_MUSIC_PLAYER_H

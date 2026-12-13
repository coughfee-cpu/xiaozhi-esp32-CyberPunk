#ifndef CYBERDECK_MUSIC_PLAYER_H
#define CYBERDECK_MUSIC_PLAYER_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "id3_reader.h"
#include "lrc.h"
#include "pcm_ring.h"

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
//   visualizers, and lyrics: <track>.lrc on the card, otherwise LRCLIB
//   (lrclib.net) when Wi-Fi is up; downloads are cached back as <track>.lrc.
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

    // Starts the player + lyrics tasks and the first scan. Call once, after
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
        std::string lyrics_note;  // "", "LRC", "LRCLIB", "FETCHING", "NO LYRICS", "OFFLINE"
        int index = -1;
        int count = 0;
    };
    // Version counters change whenever the matching data changes.
    uint32_t info_version() const { return info_version_; }
    uint32_t cover_version() const { return cover_version_; }
    uint32_t lyrics_version() const { return lyrics_version_; }
    Info GetInfo();
    // Copies the current cover (kCoverSize^2 RGB565). False: show the fallback.
    bool CopyCover(uint16_t* dst);
    Lyrics GetLyrics();

private:
    MusicPlayer() = default;

    enum class Cmd : uint8_t { kPlay, kToggle, kNext, kPrev, kSeek, kRescan, kStop, kPause, kResume };
    struct Command {
        Cmd cmd;
        int32_t arg;
    };
    struct LyricsJob {
        uint32_t generation = 0;
        std::string audio_path;
        std::string artist;
        std::string title;
        std::string album;
        uint32_t duration_ms = 0;
    };

    void Send(Cmd cmd, int32_t arg = 0);
    void PlayerTask();
    void LyricsTask();
    void Handle(const Command& c);
    void Scan();
    bool OpenTrack(int index);
    void CloseTrack();
    void LoadCover(const std::string& path, const TrackMeta& meta);
    void LoadLyrics(const std::string& path, const TrackMeta& meta, const std::string& artist,
                    const std::string& title);
    void PublishLyrics(uint32_t generation, Lyrics lyrics, const char* note);
    bool PumpAudio(AudioCodec* codec);  // false at end of stream
    void Output(AudioCodec* codec, const int16_t* mono, size_t samples);  // -> ring
    void WriterTask();
    void Analyze(const int16_t* mono, size_t samples, int rate);  // writer task
    void SuppressWakeWord(bool suppress);                          // writer task
    bool WaitForCommand(uint32_t ms);  // decoder: true if a command arrived
    void SeekTo(uint32_t ms);
    void OnTrackEnd();
    bool ShouldHold();
    bool FetchLrclib(const LyricsJob& job, Lyrics& out, std::string& raw);
    void SetState(State s) { state_ = s; }
    void BumpInfo() { info_version_++; }

    QueueHandle_t queue_ = nullptr;
    TaskHandle_t lyrics_task_ = nullptr;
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

    // Lyrics
    std::mutex lyrics_mutex_;
    Lyrics lyrics_;
    LyricsJob lyrics_job_;
    bool lyrics_job_pending_ = false;
    std::set<std::string> lyrics_misses_;  // tracks LRCLIB had nothing for (this boot)
    std::atomic<uint32_t> lyrics_version_{1};
    std::atomic<uint32_t> generation_{0};

    // Live playback state
    std::atomic<State> state_{State::kNoCard};
    std::atomic<Repeat> repeat_{Repeat::kOff};
    std::atomic<bool> held_{false};
    std::atomic<uint32_t> elapsed_ms_{0};
    std::atomic<uint32_t> duration_ms_{0};
    std::atomic<uint8_t> level_{0};
    std::atomic<uint8_t> bands_[kBands] = {};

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

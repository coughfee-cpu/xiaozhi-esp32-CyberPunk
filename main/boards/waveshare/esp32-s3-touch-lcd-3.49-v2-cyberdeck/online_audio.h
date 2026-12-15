#ifndef CYBERDECK_ONLINE_AUDIO_H
#define CYBERDECK_ONLINE_AUDIO_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

#include "stream_util.h"

// Online audio for the [ MP3 ] tab and the self.audio.* MCP tools:
//   - music search through a user-configured Music API (NeteaseCloudMusicApi,
//     Meting, GD Studio style api.php or a XiaoZhi music proxy; QQ / NetEase /
//     Kugou / Kuwo / Baidu through the API's `source`), streamed as MP3
//   - global radio: the curated stations in stream_util plus Radio Browser
//     search by name, country or genre (MP3 / AAC, no HLS)
//   - podcasts: iTunes podcast search, then the feed's newest MP3 episodes
//   - Radio DJ Host Mode: Anya introduces the show and talks between tracks
//     (a [DJ_*] wake-word invocation, then the music waits for her to finish)
// Lookups run on one worker task (core 0, PSRAM stack); MusicPlayer does the
// streaming. The Play*() calls are for the MCP tools (main task): they wait at
// most `wait_ms` for the lookup, then report "still searching" and let it
// finish in the background. Nothing here touches LVGL except ShowNotification.
class OnlineAudio {
public:
    static OnlineAudio& GetInstance() {
        static OnlineAudio instance;
        return instance;
    }

    // Starts the worker and registers the player hooks. Call once.
    void Start();

    struct Outcome {
        bool ok = false;
        bool pending = false;  // still looking it up; starts by itself
        std::string title;
        std::string artist;
        std::string source;    // RADIO / PODCAST / ONLINE
        std::string detail;    // station / podcast name, or the error
    };
    Outcome PlayMusic(const std::string& query, uint32_t wait_ms);
    Outcome PlayRadio(const std::string& query, int index, uint32_t wait_ms);
    Outcome PlayPodcast(const std::string& query, int episode, uint32_t wait_ms);
    // [ MP3 ] RADIO list: plays a built-in station without waiting.
    void PlayStationAsync(int index);
    // [ MP3 ] SD CARD: leaves online mode. Stops DJ mode and the stream,
    // clears the online queue, cancels lookups still in flight (they never
    // start a stream afterwards) and reloads the microSD playlist.
    void ExitToSd();

    // Music API (saved in cyberdeck_cfg). An SD file /sdcard/music_api.txt
    // (lines: url, type, source) is imported at boot when present.
    std::string SetMusicApi(const std::string& url, const std::string& type, const std::string& source);
    bool music_api_configured() const;
    std::string music_api_summary() const;

    // ---- Radio DJ Host Mode
    enum class DjSource : uint8_t { kSd = 0, kRadio, kMusic, kPodcast };
    // From the MCP tool (mid-conversation): queues the first track behind a
    // voice gate and returns the intro brief for the assistant's reply.
    std::string StartDj(DjSource source, const std::string& query);
    void StopDj();
    bool dj_active() const { return dj_active_; }
    // Voice "next" in DJ mode: the next track starts after the reply; returns
    // what it is so the assistant can introduce it.
    std::string DjSkip();

    // Battery % and daily steps for the DJ's patter (set by the board).
    void SetStatusProvider(std::function<void(int& battery, int& steps)> provider);

private:
    OnlineAudio() = default;

    enum class JobKind : uint8_t { kMusic, kRadio, kPodcast, kStation, kSkip, kDjNext, kNotify };
    // Shared by the waiting caller and the worker; whoever drops it last
    // deletes the semaphore, so a caller that timed out is never a problem.
    struct Result {
        Outcome outcome;
        SemaphoreHandle_t done = nullptr;  // given when `outcome` is final
        Result();
        ~Result();
    };
    struct Job {
        JobKind kind;
        std::string query;
        int arg = 0;
        std::shared_ptr<Result> result;  // null: nobody waits
        uint32_t epoch = 0;              // epoch_ when queued (ExitToSd cancels)
    };
    // A playable item of the current online queue (search results, episodes).
    struct Item {
        std::string title, artist, album, url, id;
        std::string source;  // RADIO / PODCAST / ONLINE
        bool live = false;
    };

    Outcome Run(JobKind kind, const std::string& query, int arg, uint32_t wait_ms);
    void Post(JobKind kind, const std::string& query = "", int arg = 0);
    void WorkerTask();
    void Handle(Job& job);
    Outcome DoMusic(const std::string& query);
    Outcome DoRadio(const std::string& query, int index);
    Outcome DoPodcast(const std::string& query, int episode);
    Outcome PlayItem(size_t index);  // resolves a lazy URL, then MusicPlayer::PlayStream
    bool ResolveItemUrl(Item& item, std::string& error);
    void Skip(int dir);
    bool OnTrackEnd(bool was_stream);  // player task
    void DjAnnounce(stream_util::DjCue cue, const std::string& title, const std::string& artist);
    void DjTick();  // worker, ~1 Hz: radio title commentary
    int PickSdTrack(int after);
    void Notify(const std::string& text);
    void ImportSdConfig();

    QueueHandle_t queue_ = nullptr;
    bool started_ = false;

    std::mutex mutex_;          // queue state below
    std::vector<Item> items_;
    int item_index_ = -1;
    int station_index_ = -1;    // built-in station playing (-1: other)
    std::string queue_kind_;    // "music" / "podcast" / "radio"

    std::atomic<uint32_t> epoch_{0};  // bumped by ExitToSd
    uint32_t job_epoch_ = 0;          // worker: epoch of the job being handled
    void ClearQueue();
    bool Cancelled() const { return job_epoch_ != epoch_.load(); }

    std::atomic<bool> dj_active_{false};
    std::atomic<uint8_t> dj_source_{0};
    int64_t dj_last_talk_us_ = 0;
    uint32_t dj_meta_seen_ = 0;
    int dj_sd_last_ = -1;
    std::function<void(int&, int&)> status_provider_;
};

#endif  // CYBERDECK_ONLINE_AUDIO_H

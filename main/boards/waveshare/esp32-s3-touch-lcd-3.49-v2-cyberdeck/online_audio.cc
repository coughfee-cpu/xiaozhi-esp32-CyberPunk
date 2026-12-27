#include "online_audio.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/task.h>

#include "application.h"
#include "board.h"
#include "config.h"
#include "cyberdeck_settings.h"
#include "display.h"
#include "music_player.h"
#include "net_stream.h"
#include "sd_voice.h"

#define TAG "OnlineAudio"

using stream_util::MusicApi;

namespace {

constexpr size_t kJsonMax = 128 * 1024;
constexpr size_t kRssMax = 3 * 1024 * 1024;  // stop reading a feed after 3 MB
const char* const kRadioBrowserHosts[] = {"de1.api.radio-browser.info", "de2.api.radio-browser.info",
                                          "fi1.api.radio-browser.info", "nl1.api.radio-browser.info"};

inline TickType_t Ticks(uint32_t ms) {
    TickType_t t = pdMS_TO_TICKS(ms);
    return t > 0 ? t : 1;
}

std::string JsonStr(const cJSON* obj, const char* key) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v) && v->valuestring != nullptr) {
        return v->valuestring;
    }
    if (cJSON_IsNumber(v)) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%.0f", v->valuedouble);
        return buf;
    }
    return "";
}

int JsonInt(const cJSON* obj, const char* key) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(v)) {
        return v->valueint;
    }
    if (cJSON_IsString(v) && v->valuestring != nullptr) {
        return atoi(v->valuestring);
    }
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v) ? 1 : 0;
    }
    return 0;
}

// "a" or ["a", "b"] or [{"name": "a"}, ...] -> "a, b".
std::string JsonNames(const cJSON* v) {
    if (cJSON_IsString(v) && v->valuestring != nullptr) {
        return v->valuestring;
    }
    std::string out;
    if (cJSON_IsArray(v)) {
        const cJSON* e = nullptr;
        cJSON_ArrayForEach(e, v) {
            std::string name = cJSON_IsString(e) ? std::string(e->valuestring) : JsonStr(e, "name");
            if (name.empty()) continue;
            if (!out.empty()) out += ", ";
            out += name;
        }
    }
    return out;
}

bool NetworkUsable() {
    return CyberdeckSettings::GetInstance().Get().wifi_enabled;
}

}  // namespace

OnlineAudio::Result::Result() { done = xSemaphoreCreateBinary(); }
OnlineAudio::Result::~Result() {
    if (done != nullptr) {
        vSemaphoreDelete(done);
    }
}

// ============================================================== lifecycle

void OnlineAudio::Start() {
    if (started_) {
        return;
    }
    started_ = true;
    queue_ = xQueueCreate(8, sizeof(Job*));
    constexpr uint32_t kStack = ONLINE_AUDIO_TASK_STACK;
    auto* stack = static_cast<StackType_t*>(heap_caps_malloc(kStack, MALLOC_CAP_SPIRAM));
    auto* tcb = static_cast<StaticTask_t*>(
        heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    TaskHandle_t h = nullptr;
    if (queue_ != nullptr && stack != nullptr && tcb != nullptr) {
        h = xTaskCreateStaticPinnedToCore(
            [](void* arg) { static_cast<OnlineAudio*>(arg)->WorkerTask(); }, "online_audio", kStack,
            this, ONLINE_AUDIO_TASK_PRIORITY, stack, tcb, ONLINE_AUDIO_TASK_CORE);
    }
    if (h == nullptr) {
        heap_caps_free(stack);
        heap_caps_free(tcb);
        ESP_LOGE(TAG, "Failed to start the online audio worker");
        return;
    }
    auto& player = MusicPlayer::GetInstance();
    player.SetStreamSkipHandler([](int dir) { OnlineAudio::GetInstance().Post(JobKind::kSkip, "", dir); });
    player.SetTrackEndHandler([](bool was_stream) { return OnlineAudio::GetInstance().OnTrackEnd(was_stream); });
    ImportSdConfig();
}

void OnlineAudio::Post(JobKind kind, const std::string& query, int arg) {
    if (queue_ == nullptr) {
        return;
    }
    auto* job = new Job{kind, query, arg, nullptr, epoch_.load()};
    if (xQueueSend(queue_, &job, 0) != pdTRUE) {
        delete job;
    }
}

OnlineAudio::Outcome OnlineAudio::Run(JobKind kind, const std::string& query, int arg, uint32_t wait_ms) {
    Outcome out;
    if (queue_ == nullptr) {
        out.detail = "online audio is not running";
        return out;
    }
    if (!NetworkUsable()) {
        out.detail = "Wi-Fi is off";
        return out;
    }
    auto result = std::make_shared<Result>();
    if (result->done == nullptr) {
        out.detail = "out of memory";
        return out;
    }
    auto* job = new Job{kind, query, arg, result, epoch_.load()};
    if (xQueueSend(queue_, &job, 0) != pdTRUE) {
        delete job;
        out.detail = "busy, try again";
        return out;
    }
    if (xSemaphoreTake(result->done, Ticks(wait_ms)) == pdTRUE) {
        return result->outcome;
    }
    out.ok = true;
    out.pending = true;
    out.detail = "still searching; it starts by itself when found";
    return out;
}

void OnlineAudio::WorkerTask() {
    while (true) {
        Job* job = nullptr;
        // PR #58: blocks until a job arrives (the DJ radio check woke it every second).
        if (xQueueReceive(queue_, &job, portMAX_DELAY) == pdTRUE && job != nullptr) {
            Handle(*job);
            if (job->result != nullptr) {
                xSemaphoreGive(job->result->done);
            }
            delete job;
        }
    }
}

void OnlineAudio::Handle(Job& job) {
    Outcome out;
    job_epoch_ = job.epoch;
    if (Cancelled() && job.kind != JobKind::kNotify) {
        // Queued before SD CARD was tapped: drop it quietly.
        if (job.result != nullptr) {
            job.result->outcome.detail = "cancelled: back to the microSD card";
        }
        return;
    }
    switch (job.kind) {
        case JobKind::kMusic:
            out = DoMusic(job.query);
            break;
        case JobKind::kRadio:
            out = DoRadio(job.query, job.arg);
            break;
        case JobKind::kStation:
            out = DoRadio("", job.arg + 1);
            break;
        case JobKind::kPodcast:
            out = DoPodcast(job.query, job.arg);
            break;
        case JobKind::kSkip:
            Skip(job.arg);
            return;
        case JobKind::kNotify:
            Notify(job.query);
            return;
    }
    if (!out.ok && !out.pending && job.result == nullptr && !Cancelled()) {
        Notify(out.detail.empty() ? "Online audio: not found" : out.detail);
    }
    if (job.result != nullptr) {
        job.result->outcome = out;
    }
}

void OnlineAudio::Notify(const std::string& text) {
    ESP_LOGI(TAG, "%s", text.c_str());
    if (auto display = Board::GetInstance().GetDisplay(); display != nullptr) {
        display->ShowNotification(text, 4000);
    }
}

// ============================================================== public play calls

OnlineAudio::Outcome OnlineAudio::PlayMusic(const std::string& query, uint32_t wait_ms) {
    if (!music_api_configured()) {
        Outcome out;
        out.detail =
            "no Music API configured: set one with self.audio.set_music_api (a self-hosted "
            "NeteaseCloudMusicApi / Meting / music proxy URL) or /sdcard/music_api.txt";
        return out;
    }
    return Run(JobKind::kMusic, query, 0, wait_ms);
}

OnlineAudio::Outcome OnlineAudio::PlayRadio(const std::string& query, int index, uint32_t wait_ms) {
    return Run(JobKind::kRadio, query, index, wait_ms);
}

OnlineAudio::Outcome OnlineAudio::PlayPodcast(const std::string& query, int episode, uint32_t wait_ms) {
    return Run(JobKind::kPodcast, query, std::max(episode, 1), wait_ms);
}

void OnlineAudio::PlayStationAsync(int index) {
    if (!NetworkUsable()) {
        Notify("Wi-Fi is off: radio needs the network");
        return;
    }
    Post(JobKind::kStation, "", index);
}

// ============================================================== music API

bool OnlineAudio::music_api_configured() const {
    return !CyberdeckSettings::GetInstance().Get().music_api_url.empty();
}

std::string OnlineAudio::music_api_summary() const {
    auto cfg = CyberdeckSettings::GetInstance().Get();
    if (cfg.music_api_url.empty()) {
        return "not set";
    }
    MusicApi type = MusicApi::kAuto;
    stream_util::ParseMusicApi(cfg.music_api_type, type);
    if (type == MusicApi::kAuto) {
        type = stream_util::DetectMusicApi(cfg.music_api_url);
    }
    return stream_util::HostOf(cfg.music_api_url) + " (" + stream_util::MusicApiName(type) + ", " +
           stream_util::NormalizeMusicSource(cfg.music_source) + ")";
}

std::string OnlineAudio::SetMusicApi(const std::string& url_in, const std::string& type_in,
                                     const std::string& source_in) {
    std::string url = stream_util::Trim(url_in);
    if (!url.empty() && url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) {
        return "error: the URL must start with http:// or https://";
    }
    MusicApi type = MusicApi::kAuto;
    if (!stream_util::ParseMusicApi(type_in, type)) {
        return "error: type must be auto, netease, meting, gd or xiaozhi";
    }
    std::string source = stream_util::NormalizeMusicSource(source_in);
    CyberdeckSettings::GetInstance().SetMusicApi(url, stream_util::MusicApiName(type), source);
    return url.empty() ? "ok: Music API cleared" : "ok: Music API " + music_api_summary();
}

void OnlineAudio::ImportSdConfig() {
    if (!SdVoice::GetInstance().mounted()) {
        return;
    }
    FILE* f = fopen(SD_MOUNT_POINT "/music_api.txt", "r");
    if (f == nullptr) {
        return;
    }
    std::vector<std::string> lines;
    char line[384];
    while (fgets(line, sizeof(line), f) != nullptr && lines.size() < 3) {
        std::string l = stream_util::Trim(line);
        if (!l.empty() && l[0] != '#') {
            lines.push_back(l);
        }
    }
    fclose(f);
    if (lines.empty()) {
        return;
    }
    auto cfg = CyberdeckSettings::GetInstance().Get();
    std::string type = lines.size() > 1 ? lines[1] : "auto";
    std::string source = lines.size() > 2 ? lines[2] : "netease";
    if (cfg.music_api_url == lines[0] && cfg.music_api_type == type &&
        cfg.music_source == stream_util::NormalizeMusicSource(source)) {
        return;
    }
    ESP_LOGI(TAG, "music_api.txt: %s", SetMusicApi(lines[0], type, source).c_str());
}

OnlineAudio::Outcome OnlineAudio::DoMusic(const std::string& query) {
    Outcome out;
    out.source = "ONLINE";
    auto cfg = CyberdeckSettings::GetInstance().Get();
    if (cfg.music_api_url.empty()) {
        out.detail = "no Music API configured";
        return out;
    }
    MusicApi type = MusicApi::kAuto;
    stream_util::ParseMusicApi(cfg.music_api_type, type);
    if (type == MusicApi::kAuto) {
        type = stream_util::DetectMusicApi(cfg.music_api_url);
    }
    const std::string url =
        stream_util::MusicSearchUrl(cfg.music_api_url, type, cfg.music_source, query);
    std::string body, error;
    net::GetOptions opt;
    opt.max_bytes = kJsonMax;
    opt.accept = "application/json";
    if (!net::HttpGet(url, body, &error, opt)) {
        out.detail = "music search failed: " + error;
        return out;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        out.detail = "music search: the API did not return JSON";
        return out;
    }
    std::vector<Item> found;
    auto add = [&](const std::string& title, const std::string& artist, const std::string& album,
                   const std::string& stream_url, const std::string& id) {
        if (title.empty() || (stream_url.empty() && id.empty()) || found.size() >= 8) {
            return;
        }
        Item it;
        it.title = title;
        it.artist = artist;
        it.album = album;
        it.url = stream_url.empty() ? "" : stream_util::ResolveUrl(url, stream_url);
        it.id = id;
        it.source = "ONLINE";
        found.push_back(it);
    };
    const cJSON* e = nullptr;
    switch (type) {
        case MusicApi::kXiaozhi:
            add(JsonStr(root, "title"), JsonStr(root, "artist"), "", JsonStr(root, "audio_url"), "");
            break;
        case MusicApi::kMeting:
        case MusicApi::kGd:
            if (cJSON_IsArray(root)) {
                cJSON_ArrayForEach(e, root) {
                    std::string title = JsonStr(e, "name");
                    if (title.empty()) title = JsonStr(e, "title");
                    const cJSON* artist = cJSON_GetObjectItemCaseSensitive(e, "artist");
                    if (artist == nullptr) artist = cJSON_GetObjectItemCaseSensitive(e, "author");
                    std::string album = JsonNames(cJSON_GetObjectItemCaseSensitive(e, "album"));
                    add(title, JsonNames(artist), album, type == MusicApi::kMeting ? JsonStr(e, "url") : "",
                        type == MusicApi::kGd ? JsonStr(e, "id") : "");
                }
            }
            break;
        default: {
            const cJSON* result = cJSON_GetObjectItemCaseSensitive(root, "result");
            const cJSON* songs = cJSON_GetObjectItemCaseSensitive(result, "songs");
            cJSON_ArrayForEach(e, songs) {
                const cJSON* ar = cJSON_GetObjectItemCaseSensitive(e, "ar");
                if (ar == nullptr) ar = cJSON_GetObjectItemCaseSensitive(e, "artists");
                const cJSON* al = cJSON_GetObjectItemCaseSensitive(e, "al");
                if (al == nullptr) al = cJSON_GetObjectItemCaseSensitive(e, "album");
                add(JsonStr(e, "name"), JsonNames(ar), JsonStr(al, "name"), "", JsonStr(e, "id"));
            }
            break;
        }
    }
    std::string api_error = JsonStr(root, "error");
    if (api_error.empty()) api_error = JsonStr(root, "msg");
    cJSON_Delete(root);
    if (found.empty()) {
        out.detail = "no song found for \"" + query + "\"" + (api_error.empty() ? "" : " (" + api_error + ")");
        return out;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        items_ = std::move(found);
        item_index_ = -1;
        station_index_ = -1;
        queue_kind_ = "music";
    }
    // Some results are unplayable (VIP / region locked): try the first three.
    for (size_t i = 0; i < 3; i++) {
        out = PlayItem(i);
        if (out.ok || out.detail == "end of the list") {
            break;
        }
        ESP_LOGW(TAG, "Result %u unplayable: %s", static_cast<unsigned>(i + 1), out.detail.c_str());
    }
    return out;
}

bool OnlineAudio::ResolveItemUrl(Item& item, std::string& error) {
    if (!item.url.empty()) {
        return true;
    }
    auto cfg = CyberdeckSettings::GetInstance().Get();
    MusicApi type = MusicApi::kAuto;
    stream_util::ParseMusicApi(cfg.music_api_type, type);
    if (type == MusicApi::kAuto) {
        type = stream_util::DetectMusicApi(cfg.music_api_url);
    }
    std::string url = stream_util::MusicSongUrl(cfg.music_api_url, type, cfg.music_source, item.id);
    if (url.empty()) {
        error = "no stream URL";
        return false;
    }
    std::string body;
    net::GetOptions opt;
    opt.max_bytes = 32 * 1024;
    opt.accept = "application/json";
    if (!net::HttpGet(url, body, &error, opt)) {
        return false;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    std::string stream;
    if (root != nullptr) {
        if (type == MusicApi::kNetease) {
            const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
            const cJSON* first = cJSON_IsArray(data) ? cJSON_GetArrayItem(data, 0) : data;
            stream = JsonStr(first, "url");
        } else {
            stream = JsonStr(root, "url");
        }
        cJSON_Delete(root);
    }
    if (stream.empty()) {
        error = "not available (VIP-only or region locked)";
        return false;
    }
    item.url = stream_util::ResolveUrl(url, stream);
    return true;
}

OnlineAudio::Outcome OnlineAudio::PlayItem(size_t index) {
    Outcome out;
    Item item;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (index >= items_.size()) {
            out.detail = "end of the list";
            return out;
        }
        item = items_[index];
    }
    std::string error;
    if (!ResolveItemUrl(item, error)) {
        out.detail = item.title + ": " + error;
        return out;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (index < items_.size()) {
            items_[index].url = item.url;
        }
        item_index_ = static_cast<int>(index);
    }
    if (Cancelled()) {
        // SD CARD was tapped while this lookup ran: never start the stream.
        out.detail = "cancelled: back to the microSD card";
        return out;
    }
    MusicPlayer::StreamRequest req;
    req.url = item.url;
    req.title = item.title;
    req.artist = item.artist;
    req.album = item.album;
    req.source = item.source;
    req.live = item.live;
    MusicPlayer::GetInstance().PlayStream(req);
    out.ok = true;
    out.title = item.title;
    out.artist = item.artist;
    out.source = item.source;
    out.detail = item.album;
    return out;
}

// ============================================================== radio

namespace {

// One Radio Browser query. `capped`: only streams up to kRbMaxKbps (bitrate 0,
// unknown, still passes); hidebroken drops stations whose last check failed.
bool RadioBrowserQuery(const std::string& params, bool capped, std::vector<stream_util::RbStation>& out,
                       std::string& error) {
    for (const char* host : kRadioBrowserHosts) {
        std::string url = std::string("https://") + host + "/json/stations/search?" + params +
                          "&hidebroken=true&order=votes&reverse=true&limit=20";
        if (capped) {
            url += "&bitrateMax=" + std::to_string(stream_util::kRbMaxKbps);
        }
        std::string body;
        net::GetOptions opt;
        opt.max_bytes = 96 * 1024;
        opt.timeout_ms = 6000;
        opt.accept = "application/json";
        if (!net::HttpGet(url, body, &error, opt)) {
            ESP_LOGW(TAG, "Radio Browser %s: %s", host, error.c_str());
            continue;
        }
        cJSON* root = cJSON_Parse(body.c_str());
        if (!cJSON_IsArray(root)) {
            cJSON_Delete(root);
            error = "Radio Browser returned no list";
            continue;
        }
        const cJSON* e = nullptr;
        cJSON_ArrayForEach(e, root) {
            stream_util::RbStation st;
            st.name = stream_util::Trim(JsonStr(e, "name"));
            st.url = JsonStr(e, "url_resolved");
            if (st.url.empty()) st.url = JsonStr(e, "url");
            st.codec = JsonStr(e, "codec");
            st.country = JsonStr(e, "countrycode");
            st.bitrate = JsonInt(e, "bitrate");
            st.votes = JsonInt(e, "votes");
            st.hls = JsonInt(e, "hls") != 0;
            st.last_check_ok = JsonInt(e, "lastcheckok") != 0;
            out.push_back(st);
        }
        cJSON_Delete(root);
        return true;
    }
    return false;
}

// Prefers light streams (<= 128 kbit/s: high bitrates broke up over Wi-Fi):
// capped first, then uncapped only if the capped search found nothing
// playable. PickRadioBrowser() still ranks the results by bitrate.
bool RadioBrowserSearch(const std::string& params, std::vector<stream_util::RbStation>& out,
                        std::string& error) {
    const size_t before = out.size();
    bool ok = RadioBrowserQuery(params, true, out, error);
    for (size_t i = before; i < out.size(); i++) {
        if (stream_util::RbPlayable(out[i])) {
            return true;
        }
    }
    return RadioBrowserQuery(params, false, out, error) || ok;
}

}  // namespace

OnlineAudio::Outcome OnlineAudio::DoRadio(const std::string& query_in, int index) {
    Outcome out;
    out.source = "RADIO";
    std::string query = stream_util::Trim(query_in);
    int station = -1;
    if (index > 0 && index <= stream_util::kStationCount) {
        station = index - 1;
    } else if (query.empty()) {
        station = 0;
    } else {
        station = stream_util::FindStation(query);
    }
    std::vector<Item> list;
    if (station >= 0) {
        const auto& st = stream_util::kStations[station];
        std::string url = st.url;
        if (url.empty()) {
            std::vector<stream_util::RbStation> results;
            std::string error;
            std::string params = "name=" + stream_util::UrlEncode(st.rb_name);
            if (st.rb_country[0] != '\0') {
                params += "&countrycode=" + std::string(st.rb_country);
            }
            if (RadioBrowserSearch(params, results, error)) {
                int pick = stream_util::PickRadioBrowser(results);
                if (pick >= 0) {
                    url = results[pick].url;
                }
            }
            if (url.empty()) {
                out.detail = std::string(st.name) + ": no playable stream found on Radio Browser";
                return out;
            }
        }
        // The built-in list is the queue: NEXT / PREV step through it.
        for (int i = 0; i < stream_util::kStationCount; i++) {
            Item it;
            it.title = stream_util::kStations[i].name;
            it.album = std::string(stream_util::kStations[i].region) + " // " + stream_util::kStations[i].genre;
            it.url = i == station ? url : std::string(stream_util::kStations[i].url);
            it.id = std::to_string(i);  // resolved through Radio Browser when the URL is empty
            it.source = "RADIO";
            it.live = true;
            list.push_back(it);
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            items_ = std::move(list);
            station_index_ = station;
            queue_kind_ = "radio";
        }
        out = PlayItem(static_cast<size_t>(station));
        return out;
    }
    // Not a built-in station: Radio Browser by country, genre (tag) or name.
    std::vector<stream_util::RbStation> results;
    std::string error;
    std::string cc = stream_util::CountryCodeFor(query);
    bool ok = false;
    if (!cc.empty()) {
        ok = RadioBrowserSearch("countrycode=" + cc, results, error);
    }
    if (results.empty()) {
        ok = RadioBrowserSearch("name=" + stream_util::UrlEncode(query), results, error) || ok;
    }
    if (results.empty() || stream_util::PickRadioBrowser(results) < 0) {
        std::string tag = stream_util::Lower(query);
        for (const char* noise : {" radio", " station", " music", " fm"}) {
            if (size_t p = tag.find(noise); p != std::string::npos) tag.erase(p, strlen(noise));
        }
        ok = RadioBrowserSearch("tag=" + stream_util::UrlEncode(stream_util::Trim(tag)), results, error) || ok;
    }
    // Playable results, best first.
    std::vector<stream_util::RbStation> rest = results;
    while (list.size() < 8) {
        int pick = stream_util::PickRadioBrowser(rest);
        if (pick < 0) break;
        Item it;
        it.title = rest[pick].name;
        it.album = rest[pick].country + " // " + rest[pick].codec + " " + std::to_string(rest[pick].bitrate) + "k";
        it.url = rest[pick].url;
        it.source = "RADIO";
        it.live = true;
        list.push_back(it);
        rest.erase(rest.begin() + pick);
    }
    if (list.empty()) {
        out.detail = ok ? "no playable radio station for \"" + query + "\""
                        : "Radio Browser unreachable: " + error;
        return out;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        items_ = std::move(list);
        station_index_ = -1;
        queue_kind_ = "radio";
    }
    return PlayItem(0);
}

// ============================================================== podcasts

OnlineAudio::Outcome OnlineAudio::DoPodcast(const std::string& query, int episode) {
    Outcome out;
    out.source = "PODCAST";
    std::string body, error;
    net::GetOptions opt;
    opt.max_bytes = kJsonMax;
    opt.accept = "application/json";
    const std::string search = "https://itunes.apple.com/search?media=podcast&entity=podcast&limit=4&term=" +
                               stream_util::UrlEncode(query);
    if (!net::HttpGet(search, body, &error, opt)) {
        out.detail = "podcast search failed: " + error;
        return out;
    }
    cJSON* root = cJSON_Parse(body.c_str());
    body.clear();
    const cJSON* results = cJSON_GetObjectItemCaseSensitive(root, "results");
    struct Show {
        std::string feed, name, author;
    };
    std::vector<Show> shows;
    const cJSON* e = nullptr;
    cJSON_ArrayForEach(e, results) {
        Show s{JsonStr(e, "feedUrl"), JsonStr(e, "collectionName"), JsonStr(e, "artistName")};
        if (!s.feed.empty()) shows.push_back(s);
    }
    cJSON_Delete(root);
    if (shows.empty()) {
        out.detail = "no podcast found for \"" + query + "\"";
        return out;
    }
    for (const auto& show : shows) {
        stream_util::RssScanner rss(static_cast<size_t>(episode) + 8);
        net::GetOptions feed_opt;
        feed_opt.max_bytes = kRssMax;
        feed_opt.timeout_ms = 10000;
        feed_opt.accept = "application/rss+xml, application/xml, text/xml, */*";
        feed_opt.sink = [&rss](const char* data, size_t len) {
            rss.Feed(data, len);
            return !rss.done();
        };
        std::string unused;
        if (!net::HttpGet(show.feed, unused, &error, feed_opt) && rss.episodes().empty()) {
            ESP_LOGW(TAG, "Feed %s: %s", show.feed.c_str(), error.c_str());
            continue;
        }
        std::vector<Item> list;
        for (const auto& ep : rss.episodes()) {
            if (!stream_util::IsPlayableEpisode(ep)) continue;
            Item it;
            it.title = ep.title.empty() ? show.name : ep.title;
            it.artist = show.author;
            it.album = show.name;
            it.url = ep.url;
            it.source = "PODCAST";
            list.push_back(it);
        }
        if (list.empty()) {
            continue;  // e.g. only video / M4A episodes
        }
        size_t pick = std::min<size_t>(static_cast<size_t>(episode - 1), list.size() - 1);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            items_ = std::move(list);
            station_index_ = -1;
            queue_kind_ = "podcast";
        }
        return PlayItem(pick);
    }
    out.detail = "no MP3 episodes found for \"" + query + "\"";
    return out;
}

// ============================================================== queue

void OnlineAudio::Skip(int dir) {
    size_t next;
    std::string kind;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        kind = queue_kind_;
        if (items_.empty()) {
            return;
        }
        const int n = static_cast<int>(items_.size());
        int i = item_index_ < 0 ? 0 : item_index_ + (dir >= 0 ? 1 : -1);
        if (kind != "podcast") {
            i = (i % n + n) % n;  // music results and stations wrap around
        } else if (i < 0 || i >= n) {
            return;
        }
        next = static_cast<size_t>(i);
    }
    // Stations from the built-in list may need a Radio Browser lookup first.
    for (int tries = 0; tries < 4; tries++) {
        Item item;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (next >= items_.size()) return;
            item = items_[next];
        }
        if (item.url.empty() && kind == "radio" && !item.id.empty()) {
            const auto& st = stream_util::kStations[std::clamp(atoi(item.id.c_str()), 0, stream_util::kStationCount - 1)];
            std::vector<stream_util::RbStation> results;
            std::string error;
            std::string params = "name=" + stream_util::UrlEncode(st.rb_name);
            if (st.rb_country[0] != '\0') params += "&countrycode=" + std::string(st.rb_country);
            if (RadioBrowserSearch(params, results, error)) {
                int pick = stream_util::PickRadioBrowser(results);
                if (pick >= 0) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    items_[next].url = results[pick].url;
                }
            }
        }
        Outcome out = PlayItem(next);
        if (out.ok) {
            return;
        }
        ESP_LOGW(TAG, "Skip: %s", out.detail.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        next = (next + (dir >= 0 ? 1 : items_.size() - 1)) % items_.size();
    }
    Notify("Online audio: nothing playable nearby in the list");
}

// Player task: never blocks; anything with I/O beyond SD tags is posted.
bool OnlineAudio::OnTrackEnd(bool was_stream) {
    std::string kind;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        kind = queue_kind_;
    }
    if (!was_stream) {
        return false;
    }
    if (kind == "music") {
        Post(JobKind::kSkip, "", 1);  // play through the search results
        return true;
    }
    auto info = MusicPlayer::GetInstance().GetInfo();
    if (!info.error.empty()) {
        Post(JobKind::kNotify, (info.source.empty() ? std::string("Stream") : info.source) + ": " + info.error);
    }
    return false;
}

void OnlineAudio::ClearQueue() {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.clear();
    item_index_ = -1;
    station_index_ = -1;
    queue_kind_.clear();
}

void OnlineAudio::ExitToSd() {
    ESP_LOGI(TAG, "Exit online audio: back to the microSD playlist");
    epoch_++;
    ClearQueue();
    MusicPlayer::GetInstance().ExitStream();
}


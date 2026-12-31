#include "net_stream.h"

#include <algorithm>
#include <cstring>

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "config.h"

#define TAG "NetStream"

namespace {

constexpr char kUserAgent[] = "XiaoZhi-Cyberdeck/1.0";
constexpr size_t kStreamRingBytes = 128 * 1024;  // ~8 s at 128 kbit/s
constexpr size_t kChunk = 4096;
constexpr int kMaxHops = 6;          // redirects + playlist indirections
constexpr int kMaxReconnects = 6;
constexpr size_t kMaxPlaylistBytes = 16 * 1024;
constexpr int kAudioOpenTimeoutMs = 10000;  // PR #60: was 6 s (far-away radio CDNs)

// PR #63: see net::BeginNetworkOff().
std::atomic<bool> g_net_off{false};
std::atomic<int> g_open_conns{0};
std::atomic<bool> g_fetch_busy{false};

inline TickType_t Ticks(uint32_t ms) {
    TickType_t t = pdMS_TO_TICKS(ms);
    return t > 0 ? t : 1;
}

// Response headers we care about, captured by the client's event handler.
struct Headers {
    std::string content_type;
    std::string location;
    std::string icy_name;
    uint32_t icy_metaint = 0;
    void Clear() { *this = Headers(); }
};

esp_err_t OnHttpEvent(esp_http_client_event_t* evt) {
    if (evt->event_id != HTTP_EVENT_ON_HEADER || evt->user_data == nullptr ||
        evt->header_key == nullptr || evt->header_value == nullptr) {
        return ESP_OK;
    }
    auto* h = static_cast<Headers*>(evt->user_data);
    std::string key = stream_util::Lower(evt->header_key);
    if (key == "content-type") {
        h->content_type = evt->header_value;
    } else if (key == "location") {
        h->location = evt->header_value;
    } else if (key == "icy-metaint") {
        h->icy_metaint = static_cast<uint32_t>(strtoul(evt->header_value, nullptr, 10));
    } else if (key == "icy-name") {
        h->icy_name = evt->header_value;
    }
    return ESP_OK;
}

// An opened GET with the headers read. Close() / destructor release it.
struct Conn {
    esp_http_client_handle_t client = nullptr;
    Headers headers;
    int status = 0;
    int64_t length = -1;
    ~Conn() { Close(); }
    void Close() {
        if (client != nullptr) {
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            client = nullptr;
            g_open_conns.fetch_sub(1);
        }
    }
    // One request, no redirects followed. False: connection failure.
    bool Open(const std::string& url, int timeout_ms, const char* accept, bool icy,
              int64_t range_from, std::string* error) {
        Close();
        headers.Clear();
        if (g_net_off) {
            if (error) *error = "Wi-Fi off";
            return false;
        }
        esp_http_client_config_t cfg = {};
        cfg.url = url.c_str();
        cfg.timeout_ms = timeout_ms;
        cfg.buffer_size = 4096;
        cfg.buffer_size_tx = 2048;
        cfg.user_agent = kUserAgent;
        cfg.event_handler = OnHttpEvent;
        cfg.user_data = &headers;
        cfg.disable_auto_redirect = true;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
        cfg.keep_alive_enable = true;
        client = esp_http_client_init(&cfg);
        if (client == nullptr) {
            if (error) *error = "http client init failed";
            return false;
        }
        g_open_conns.fetch_add(1);  // until Close(): the socket may hold Wi-Fi buffers
        esp_http_client_set_header(client, "Accept", accept);
        if (icy) {
            esp_http_client_set_header(client, "Icy-MetaData", "1");
        }
        if (range_from > 0) {
            char range[40];
            snprintf(range, sizeof(range), "bytes=%lld-", static_cast<long long>(range_from));
            esp_http_client_set_header(client, "Range", range);
        }
        esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) {
            if (error) *error = std::string("connect failed: ") + esp_err_to_name(err);
            Close();
            return false;
        }
        length = esp_http_client_fetch_headers(client);
        status = esp_http_client_get_status_code(client);
        if (length < 0) {
            length = -1;
        }
        if (esp_http_client_is_chunked_response(client)) {
            length = -1;
        }
        return true;
    }
    bool IsRedirect() const {
        return (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) &&
               !headers.location.empty();
    }
};

}  // namespace

// ============================================================== HttpGet

namespace net {

bool HttpGet(const std::string& start_url, std::string& body, std::string* error,
             const GetOptions& options, std::string* content_type) {
    body.clear();
    std::string url = start_url;
    Conn conn;
    for (int hop = 0; hop < kMaxHops; hop++) {
        if (!conn.Open(url, options.timeout_ms, options.accept, false, 0, error)) {
            return false;
        }
        if (conn.IsRedirect()) {
            url = stream_util::ResolveUrl(url, conn.headers.location);
            continue;
        }
        if (conn.status != 200) {
            if (error) *error = "HTTP " + std::to_string(conn.status);
            return false;
        }
        if (content_type != nullptr) {
            *content_type = conn.headers.content_type;
        }
        auto* buf = static_cast<char*>(heap_caps_malloc(kChunk, MALLOC_CAP_SPIRAM));
        if (buf == nullptr) {
            if (error) *error = "out of memory";
            return false;
        }
        size_t total = 0;
        bool ok = true;
        while (total < options.max_bytes) {
            if (g_net_off) {
                ok = false;
                if (error) *error = "Wi-Fi off";
                break;
            }
            int n = esp_http_client_read(conn.client, buf,
                                         static_cast<int>(std::min(kChunk, options.max_bytes - total)));
            if (n < 0) {
                ok = total > 0 && options.sink != nullptr;  // partial RSS is still useful
                if (!ok && error) *error = "read failed";
                break;
            }
            if (n == 0) {
                break;
            }
            total += static_cast<size_t>(n);
            if (options.sink) {
                if (!options.sink(buf, static_cast<size_t>(n))) {
                    break;  // the consumer has what it needs
                }
            } else {
                body.append(buf, static_cast<size_t>(n));
            }
        }
        heap_caps_free(buf);
        return ok;
    }
    if (error) *error = "too many redirects";
    return false;
}

void BeginNetworkOff() { g_net_off = true; }
void EndNetworkOff() { g_net_off = false; }
bool Busy() { return g_open_conns.load() > 0 || g_fetch_busy.load(); }

}  // namespace net

// ============================================================== NetStream

struct NetStream::Shared {
    std::string url;
    bool live = false;
    std::atomic<bool> stop{false};
    bool halted() const { return stop || g_net_off; }  // PR #63: Wi-Fi OFF ends it too
    std::atomic<bool> ready{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> failed{false};
    std::atomic<uint8_t> format{0};
    std::atomic<int64_t> length{-1};
    std::atomic<uint32_t> meta_version{0};
    ByteRing ring;
    uint8_t* storage = nullptr;
    mutable std::mutex mutex;  // strings below
    std::string error;
    std::string meta_title;
    std::string station;

    ~Shared() {
        if (storage != nullptr) {
            heap_caps_free(storage);
        }
    }
    void Fail(const std::string& why) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            error = why;
        }
        failed = true;
        ESP_LOGW(TAG, "Stream failed: %s", why.c_str());
    }
};

namespace {

// Opens `url`, following redirects and playlists, until an audio body.
bool OpenAudio(NetStream::Shared& s, Conn& conn, std::string& url, int64_t range_from,
               stream_util::Format& fmt, std::string& error) {
    bool tried_plain = false;
    for (int hop = 0; hop < kMaxHops && !s.halted(); hop++) {
        if (!conn.Open(url, kAudioOpenTimeoutMs, "audio/mpeg, audio/aac, audio/*;q=0.8, */*;q=0.5", true,
                       range_from, &error)) {
            // PR #60: a live radio whose HTTPS connection fails (TLS / timeout,
            // e.g. Huaiji's CDN) gets one try over plain HTTP, same path.
            std::string plain = s.live && !tried_plain ? stream_util::PlainHttpFallback(url) : std::string();
            if (plain.empty() || s.halted()) {
                return false;
            }
            ESP_LOGW(TAG, "%s; retrying over plain HTTP", error.c_str());
            tried_plain = true;
            url = plain;
            error.clear();
            hop--;
            continue;
        }
        if (conn.IsRedirect()) {
            url = stream_util::ResolveUrl(url, conn.headers.location);
            ESP_LOGI(TAG, "Redirect -> %s", url.c_str());
            continue;
        }
        if (conn.status != 200 && conn.status != 206) {
            error = "HTTP " + std::to_string(conn.status);
            return false;
        }
        fmt = stream_util::FormatFromContentType(conn.headers.content_type);
        if (fmt == stream_util::Format::kUnknown) {
            fmt = stream_util::FormatFromUrl(url);
        }
        if (fmt == stream_util::Format::kPlaylist || fmt == stream_util::Format::kHls) {
            std::string body;
            char buf[512];
            while (body.size() < kMaxPlaylistBytes) {
                int n = esp_http_client_read(conn.client, buf, sizeof(buf));
                if (n <= 0) break;
                body.append(buf, n);
            }
            std::string next = stream_util::FirstPlaylistUrl(body);
            if (next.empty()) {
                error = stream_util::IsHlsPlaylist(body) || fmt == stream_util::Format::kHls
                            ? "HLS (.m3u8) streams are not supported"
                            : "empty playlist";
                return false;
            }
            url = stream_util::ResolveUrl(url, next);
            ESP_LOGI(TAG, "Playlist -> %s", url.c_str());
            range_from = 0;
            continue;
        }
        if (fmt == stream_util::Format::kUnsupported) {
            error = "unsupported stream type: " + conn.headers.content_type;
            return false;
        }
        return true;  // MP3 / AAC / unknown (sniffed on the first bytes)
    }
    if (error.empty()) error = "too many redirects";
    return false;
}

void RunStream(NetStream::Shared& s) {

    auto* buf = static_cast<uint8_t*>(heap_caps_malloc(kChunk, MALLOC_CAP_SPIRAM));
    Conn conn;
    std::string url = s.url;
    int64_t received = 0;  // raw body bytes (Range resumes)
    int reconnects = 0;
    bool first_bytes = true;
    size_t id3_skip = 0;
    stream_util::IcyDemux icy;
    ESP_LOGI(TAG, "Open %s (%s)", url.c_str(), s.live ? "live" : "file");

    while (buf != nullptr && !s.halted()) {
        std::string error;
        stream_util::Format fmt = stream_util::Format::kUnknown;
        const int64_t from = s.live ? 0 : received;
        if (!OpenAudio(s, conn, url, from, fmt, error)) {
            if (s.halted()) break;
            if (!s.ready || ++reconnects > kMaxReconnects) {
                s.Fail(error.empty() ? "open failed" : error);
                break;
            }
            vTaskDelay(Ticks(1000 * reconnects));
            continue;
        }
        if (!s.ready) {
            s.length = conn.length;
            std::lock_guard<std::mutex> lock(s.mutex);
            s.station = conn.headers.icy_name;
        }
        if (!s.live && from > 0 && conn.status == 200) {
            // The server ignored Range: skip what we already have.
            int64_t skip = from;
            while (skip > 0 && !s.halted()) {
                int n = esp_http_client_read(conn.client, reinterpret_cast<char*>(buf),
                                             static_cast<int>(std::min<int64_t>(kChunk, skip)));
                if (n <= 0) break;
                skip -= n;
            }
        }
        icy.Reset(conn.headers.icy_metaint);
        if (fmt != stream_util::Format::kUnknown && !s.ready) {
            s.format = static_cast<uint8_t>(fmt);
        }

        bool eof = false;
        while (!s.halted()) {
            // Room for a whole chunk? Files wait (back-pressure); live streams
            // read anyway and drop the newest audio while the player holds.
            const bool full = s.ring.free_space() < kChunk;
            if (full && !s.live) {
                vTaskDelay(Ticks(30));
                continue;
            }
            int n = esp_http_client_read(conn.client, reinterpret_cast<char*>(buf), kChunk);
            if (n < 0) {
                ESP_LOGW(TAG, "Read error %d after %lld bytes", n, static_cast<long long>(received));
                break;
            }
            if (n == 0) {
                if (esp_http_client_is_complete_data_received(conn.client) ||
                    (conn.length > 0 && received >= from + conn.length)) {
                    eof = true;
                }
                break;
            }
            received += n;
            reconnects = 0;
            size_t len = icy.Process(buf, static_cast<size_t>(n));
            if (icy.version() != s.meta_version) {
                {
                    std::lock_guard<std::mutex> lock(s.mutex);
                    s.meta_title = icy.title();
                }
                s.meta_version = icy.version();
                ESP_LOGI(TAG, "Now playing: %s", icy.title().c_str());
            }
            uint8_t* data = buf;
            if (first_bytes && len > 0) {
                first_bytes = false;
                if (!s.ready) {
                    stream_util::Format sniffed = stream_util::SniffFormat(data, len);
                    if (fmt == stream_util::Format::kUnknown) {
                        fmt = sniffed;
                    }
                    if (fmt != stream_util::Format::kMp3 && fmt != stream_util::Format::kAac) {
                        s.Fail(std::string("not an MP3 / AAC stream (") +
                               stream_util::FormatName(sniffed) + ")");
                        s.stop = true;
                        break;
                    }
                    s.format = static_cast<uint8_t>(fmt);
                    id3_skip = stream_util::Id3v2Size(data, len);
                    if (id3_skip > 0) {
                        ESP_LOGI(TAG, "Skipping a %u byte ID3v2 tag", static_cast<unsigned>(id3_skip));
                    }
                    s.ready = true;
                }
            }
            if (id3_skip > 0) {
                size_t k = std::min(id3_skip, len);
                data += k;
                len -= k;
                id3_skip -= k;
            }
            if (len > 0 && !full) {
                s.ring.Write(data, len);
            }
        }
        conn.Close();
        if (eof || s.halted()) {
            break;
        }
        if (++reconnects > kMaxReconnects) {
            s.Fail("connection lost");
            break;
        }
        ESP_LOGW(TAG, "Reconnecting (%d)...", reconnects);
        vTaskDelay(Ticks(500 * reconnects));
    }
    if (buf == nullptr) {
        s.Fail("out of memory");
    }
    heap_caps_free(buf);
    if (g_net_off && !s.stop && !s.failed) {
        s.Fail("Wi-Fi off");  // the player stops instead of waiting on a dead network
    } else if (!s.ready && !s.failed) {
        s.Fail("stopped");
    }
    s.finished = true;
    ESP_LOGI(TAG, "Fetch done (%lld bytes)", static_cast<long long>(received));
}

// One long-lived fetch task runs one stream at a time. Start() hands it the
// newest stream (an older one that has not started yet is dropped); a stopped
// stream ends within one HTTP read.
std::mutex g_next_mutex;
std::shared_ptr<NetStream::Shared> g_next;
TaskHandle_t g_fetch_task = nullptr;

void FetchTask(void*) {
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (true) {
            std::shared_ptr<NetStream::Shared> job;
            {
                std::lock_guard<std::mutex> lock(g_next_mutex);
                job = std::move(g_next);
                g_next.reset();
            }
            if (job == nullptr) {
                break;
            }
            if (job->stop) {
                job->finished = true;
                continue;
            }
            g_fetch_busy = true;
            RunStream(*job);
            g_fetch_busy = false;
        }
    }
}

bool EnsureFetchTask() {
    if (g_fetch_task != nullptr) {
        return true;
    }
    // PSRAM stack: the TLS handshake and HTTP parsing need room, and nothing
    // here runs with the flash cache disabled. Created once, never deleted.
    constexpr uint32_t kStack = NET_STREAM_TASK_STACK;
    auto* stack = static_cast<StackType_t*>(heap_caps_malloc(kStack, MALLOC_CAP_SPIRAM));
    auto* tcb = static_cast<StaticTask_t*>(
        heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (stack != nullptr && tcb != nullptr) {
        g_fetch_task = xTaskCreateStaticPinnedToCore(FetchTask, "net_audio", kStack, nullptr,
                                                     NET_STREAM_TASK_PRIORITY, stack, tcb,
                                                     NET_STREAM_TASK_CORE);
    }
    if (g_fetch_task == nullptr) {
        heap_caps_free(stack);
        heap_caps_free(tcb);
        ESP_LOGE(TAG, "Failed to start the stream task");
        return false;
    }
    return true;
}

}  // namespace

bool NetStream::Start(const std::string& url, bool live) {
    Stop();
    auto s = std::make_shared<Shared>();
    s->url = url;
    s->live = live;
    s->storage = static_cast<uint8_t*>(heap_caps_malloc(kStreamRingBytes, MALLOC_CAP_SPIRAM));
    if (s->storage == nullptr) {
        ESP_LOGE(TAG, "No PSRAM for the stream buffer");
        return false;
    }
    s->ring.Init(s->storage, kStreamRingBytes);
    if (!EnsureFetchTask()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_next_mutex);
        g_next = s;
    }
    xTaskNotifyGive(g_fetch_task);
    state_ = std::move(s);
    return true;
}

void NetStream::Stop() {
    if (state_ != nullptr) {
        state_->stop = true;  // the fetch task exits on its own and drops its reference
        state_.reset();
    }
}

size_t NetStream::Read(uint8_t* dst, size_t len) {
    return state_ != nullptr ? state_->ring.Read(dst, len) : 0;
}

size_t NetStream::available() const { return state_ != nullptr ? state_->ring.size() : 0; }

void NetStream::DropBuffered() {
    if (state_ != nullptr) {
        state_->ring.Clear();
    }
}

bool NetStream::ready() const { return state_ != nullptr && state_->ready; }
bool NetStream::finished() const { return state_ == nullptr || state_->finished; }
bool NetStream::failed() const { return state_ != nullptr && state_->failed; }

std::string NetStream::error() const {
    if (state_ == nullptr) {
        return "";
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->error;
}

stream_util::Format NetStream::format() const {
    return state_ != nullptr ? static_cast<stream_util::Format>(state_->format.load())
                             : stream_util::Format::kUnknown;
}

bool NetStream::live() const { return state_ != nullptr && state_->live; }
int64_t NetStream::content_length() const { return state_ != nullptr ? state_->length.load() : -1; }
uint32_t NetStream::meta_version() const { return state_ != nullptr ? state_->meta_version.load() : 0; }

std::string NetStream::meta_title() const {
    if (state_ == nullptr) {
        return "";
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->meta_title;
}

std::string NetStream::station_name() const {
    if (state_ == nullptr) {
        return "";
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->station;
}

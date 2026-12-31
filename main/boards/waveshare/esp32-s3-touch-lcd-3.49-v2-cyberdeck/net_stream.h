#ifndef CYBERDECK_NET_STREAM_H
#define CYBERDECK_NET_STREAM_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "pcm_ring.h"
#include "stream_util.h"

// HTTP(S) for online audio. Everything here runs off the LVGL and audio tasks.
//
// HttpGet(): a bounded GET for the resolvers (JSON APIs, playlists, RSS), with
// manual redirects, the ESP-IDF certificate bundle and a User-Agent. `sink`
// receives the body in chunks instead of `body` (return false to stop early).
namespace net {

struct GetOptions {
    size_t max_bytes = 64 * 1024;
    int timeout_ms = 8000;
    const char* accept = "*/*";
    std::function<bool(const char* data, size_t len)> sink;
};
bool HttpGet(const std::string& url, std::string& body, std::string* error = nullptr,
             const GetOptions& options = GetOptions(), std::string* content_type = nullptr);

// PR #63 (Wi-Fi OFF crash): BeginNetworkOff() makes every open stream / GET end
// after its current read (a stream fails with "Wi-Fi off") and refuses new
// connections; Busy() is true while any HTTP connection is still open or the
// stream task is still running one. The board stops the station only once
// Busy() is false. EndNetworkOff() allows connections again (Wi-Fi ON).
void BeginNetworkOff();
void EndNetworkOff();
bool Busy();

}  // namespace net

// One online audio stream: a fetch task (core 0, PSRAM stack) downloads the
// body into a 128 KB PSRAM ByteRing that the music decoder reads with Read().
//   - follows redirects and .m3u / .pls playlists (HLS is rejected)
//   - strips ICY metadata and exposes StreamTitle (live radio)
//   - skips a leading ID3v2 tag (podcasts) so the decoder starts on audio
//   - live streams keep reading while the ring is full (the newest bytes are
//     dropped), so the connection survives a voice-chat hold and the audio is
//     live again on resume; finite files wait instead (TCP back-pressure)
//   - reconnects on errors: live streams afresh, files with a Range request
//     from the last byte received
// Start/Stop return at once: a stopped fetch task winds down on its own (it
// holds its own reference to the shared state), so the decoder never blocks
// on the network.
class NetStream {
public:
    NetStream() = default;
    ~NetStream() { Stop(); }
    NetStream(const NetStream&) = delete;
    NetStream& operator=(const NetStream&) = delete;

    bool Start(const std::string& url, bool live);
    void Stop();
    bool active() const { return state_ != nullptr; }

    // Consumer (decoder task).
    size_t Read(uint8_t* dst, size_t len);
    size_t available() const;
    void DropBuffered();  // live audio after a pause: skip what is stale

    bool ready() const;     // headers parsed and the audio format known
    bool finished() const;  // the fetch task is done (EOF or error)
    bool failed() const;    // finished with an error before / instead of EOF
    std::string error() const;
    stream_util::Format format() const;
    bool live() const;
    int64_t content_length() const;  // audio body bytes, -1 if unknown
    uint32_t meta_version() const;
    std::string meta_title() const;  // ICY StreamTitle
    std::string station_name() const;  // icy-name header

    struct Shared;  // fetch-task state (net_stream.cc)

private:
    std::shared_ptr<Shared> state_;
};

#endif  // CYBERDECK_NET_STREAM_H

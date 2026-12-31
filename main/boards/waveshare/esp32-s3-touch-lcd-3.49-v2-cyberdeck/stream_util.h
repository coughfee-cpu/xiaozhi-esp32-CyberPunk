#ifndef CYBERDECK_STREAM_UTIL_H
#define CYBERDECK_STREAM_UTIL_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Pure helpers for online audio (no ESP-IDF / LVGL / network), host-tested by
// scripts/tests/test_cyberdeck_stream.py:
//   - URLs, stream formats (content type / extension / sniffing), ID3v2 size
//   - ICY (Shoutcast / Icecast) in-band metadata demuxer and StreamTitle
//   - .m3u / .pls playlist resolution (HLS is rejected: not supported)
//   - an incremental RSS scanner for podcast <item> / <enclosure> URLs
//   - the curated radio station table, country / genre matching and the
//     choice among Radio Browser results
//   - Music API (NeteaseCloudMusicApi, Meting, GD Studio style, XiaoZhi music
//     proxy) request URLs
//   - the [DJ_*] text sent to the assistant in Radio DJ Host Mode
namespace stream_util {

std::string Lower(std::string s);
std::string Trim(const std::string& s);
std::string UrlEncode(const std::string& s);
// Absolute URL for `ref` found in a response from `base` ("/a", "a", "//h/a", "http...").
std::string ResolveUrl(const std::string& base, const std::string& ref);
std::string HostOf(const std::string& url);
// &amp; &lt; &gt; &quot; &apos; &#39; &#NNN; and <![CDATA[...]]>.
std::string DecodeXmlText(const std::string& s);

// ------------------------------------------------------------ formats
enum class Format : uint8_t { kUnknown = 0, kMp3, kAac, kPlaylist, kHls, kUnsupported };
const char* FormatName(Format f);
Format FormatFromContentType(const std::string& content_type);
Format FormatFromUrl(const std::string& url);
// From the first bytes of a body: ID3 / MP3 frame sync / ADTS / #EXTM3U /
// [playlist] / HTML or JSON (unsupported).
Format SniffFormat(const uint8_t* data, size_t len);
// Total size of a leading ID3v2 tag (header + body + footer), 0 if none.
size_t Id3v2Size(const uint8_t* data, size_t len);
// Playlist body (.m3u / .pls): the first http(s) URL, or "" (none / HLS).
bool IsHlsPlaylist(const std::string& body);
std::string FirstPlaylistUrl(const std::string& body);

// ------------------------------------------------------------ ICY metadata
// Removes in-band metadata blocks (every `metaint` audio bytes) from a byte
// stream in place. Process() may be fed arbitrary chunk sizes.
class IcyDemux {
public:
    explicit IcyDemux(uint32_t metaint = 0) { Reset(metaint); }
    void Reset(uint32_t metaint);
    // Compacts `buf` to audio only; returns the audio byte count.
    size_t Process(uint8_t* buf, size_t len);
    // StreamTitle of the newest metadata block; `version` changes with it.
    const std::string& title() const { return title_; }
    uint32_t version() const { return version_; }

private:
    uint32_t metaint_ = 0;
    uint32_t audio_left_ = 0;  // audio bytes until the next length byte
    int meta_left_ = -1;       // -1: expecting the length byte; >= 0 metadata bytes left
    std::string meta_;
    std::string title_;
    uint32_t version_ = 0;
};
// StreamTitle='...'; -> text (may be empty).
std::string ParseStreamTitle(const std::string& meta);
// "Artist - Title" -> artist / title (false: no separator; title = whole text).
bool SplitArtistTitle(const std::string& text, std::string& artist, std::string& title);

// ------------------------------------------------------------ podcasts (RSS)
struct Episode {
    std::string title;
    std::string url;
    std::string type;  // enclosure MIME type
};
// Feed the RSS body in chunks; stops collecting once `max_items` items with
// an enclosure have been seen (the newest come first in a feed).
class RssScanner {
public:
    explicit RssScanner(size_t max_items = 8) : max_items_(max_items) {}
    void Feed(const char* data, size_t len);
    bool done() const { return episodes_.size() >= max_items_; }
    const std::string& channel_title() const { return channel_title_; }
    const std::vector<Episode>& episodes() const { return episodes_; }
    // The n-th (1-based) newest episode this device can play (MP3), or nullptr.
    const Episode* Playable(int n) const;

private:
    void Scan();
    std::string window_;
    size_t pos_ = 0;
    bool in_item_ = false;
    Episode cur_;
    std::string channel_title_;
    size_t max_items_;
    std::vector<Episode> episodes_;
};
bool IsPlayableEpisode(const Episode& e);

// ------------------------------------------------------------ radio
struct Station {
    const char* name;
    const char* region;    // shown in the RADIO list
    const char* genre;
    const char* url;       // direct stream ("" = look it up on Radio Browser)
    const char* rb_name;   // Radio Browser name search
    const char* rb_country;  // ISO 3166-1 alpha-2, "" = any
};
extern const Station kStations[];
extern const int kStationCount;
// A built-in station by name, region or genre words; -1 if none matches.
int FindStation(const std::string& query);
// "malaysia" / "japan" / "uk" ... -> "MY" / "JP" / "GB" ...; "" if not a country.
std::string CountryCodeFor(const std::string& query);
// One Radio Browser search result.
struct RbStation {
    std::string name;
    std::string url;      // url_resolved
    std::string codec;    // "MP3", "AAC", "AAC+", ...
    std::string country;
    int bitrate = 0;
    int votes = 0;
    bool hls = false;
    bool last_check_ok = true;
};
bool RbPlayable(const RbStation& s);
// Radio Browser searches ask for streams up to this bitrate first.
constexpr int kRbMaxKbps = 128;
// Best playable result (MP3 / AAC, not HLS, last check ok); -1 if none.
// Bitrate tiers come first: <= kRbMaxKbps, then unknown (0), then higher
// (high bitrates broke up over Wi-Fi); votes, then MP3, decide within a tier.
int PickRadioBrowser(const std::vector<RbStation>& results);

// ------------------------------------------------------------ music API
enum class MusicApi : uint8_t { kAuto = 0, kNetease, kMeting, kGd, kXiaozhi };
const char* MusicApiName(MusicApi t);
bool ParseMusicApi(const std::string& name, MusicApi& out);
// kAuto -> a concrete type from the URL shape.
MusicApi DetectMusicApi(const std::string& base_url);
// "netease" / "tencent" (QQ) / "kugou" / "kuwo" / "baidu" (Qianqian).
std::string NormalizeMusicSource(const std::string& source);
std::string MusicSearchUrl(const std::string& base, MusicApi type, const std::string& source,
                           const std::string& query);
// Second request for a playable URL ("" when the search result already has it).
std::string MusicSongUrl(const std::string& base, MusicApi type, const std::string& source,
                         const std::string& id);

// PR #60: "http://..." for an "https://..." radio URL (the same public audio
// path), tried once when the TLS connection itself fails (a far-away CDN such
// as Huaiji's timing out or offering a chain the bundle lacks); "" otherwise.
std::string PlainHttpFallback(const std::string& url);

// ---- AAC output shape (PR #60) ----------------------------------------
// HE-AAC (SBR, "aacp") radio doubles the output rate over the ADTS header's
// core rate, and HE-AAC v2 (PS) turns a mono header into stereo PCM. When the
// decoder's reported rate / channels don't match the PCM it wrote, the player
// ran at half speed an octave low ("ghastly") and the slow drain stuttered.
// Every ADTS frame lasts 1024 * blocks / core_rate seconds whatever the SBR /
// PS state, so the PCM's real shape follows from its sample count.
struct AdtsHeader {
    int core_rate = 0;    // from sampling_frequency_index
    int channels = 0;     // channel_configuration (0 = in-band PCE)
    int frame_len = 0;    // bytes, header included
    int blocks = 1;       // raw data blocks in the frame
};
bool ParseAdts(const uint8_t* p, size_t n, AdtsHeader& out);
// The first ADTS frame that fits in the `consumed` bytes the decoder ate.
bool FindAdts(const uint8_t* p, size_t consumed, AdtsHeader& out);
struct PcmShape {
    int rate = 0;
    int channels = 1;
    bool corrected = false;  // differs from what the decoder reported
};
// `samples` = int16 values the decoder wrote for this frame (all channels).
// info_rate / info_channels 0 = the decoder reported nothing (PR #61: the
// esp_aac_dec build on the board fills neither): the ADTS channel count is
// tried first then, and only a rate of core or 2 x core (SBR) is accepted.
PcmShape AacOutputShape(int info_rate, int info_channels, size_t samples, const AdtsHeader& h);

// ---- AAC shape lock (PR #61) -------------------------------------------
// One shape per stream. PR #60 re-derived it every frame from whatever the
// decoder reported, so a decoder that fills its info on some frames and not
// on others flipped the rate / channel count frame by frame (resampler
// rebuilt, PCM read with the wrong interleave: the "ghastly" stutter).
// - A consistent decoder report wins (and is kept for the frames it reports
//   nothing on); else the frame timing (AacOutputShape).
// - A stereo ADTS header with 2 x 1024 values per frame is stereo at the core
//   rate (SBR not applied), never mono at 2 x core: decoders output the
//   header's channel count. PR #60 read it as mono at 44.1 kHz.
// - Locks after kLockFrames identical frames; a locked shape changes only after
//   kChangeFrames identical different ones (a real mid-stream format change).
class AacShapeLock {
public:
    static constexpr int kLockFrames = 8;
    static constexpr int kChangeFrames = 24;

    // samples = the frame's int16 values (all channels).
    PcmShape Feed(int info_rate, int info_channels, size_t samples, const AdtsHeader& h);
    void Reset() { *this = AacShapeLock(); }

    bool locked() const { return locked_; }
    int changes() const { return changes_; }      // locked shape replaced mid-stream
    bool ambiguous() const { return ambiguous_; }  // stereo header, 2048 values, decoder silent

private:
    PcmShape Candidate(int info_rate, int info_channels, size_t samples, const AdtsHeader& h);

    PcmShape current_;
    PcmShape pending_;
    PcmShape reported_;
    bool have_reported_ = false;
    int pending_count_ = 0;
    bool have_ = false;
    bool locked_ = false;
    bool ambiguous_ = false;
    int changes_ = 0;
};

// PR #63: Wi-Fi OFF destroys the station netif (esp_netif_destroy_default_wifi).
// A socket that still holds received Wi-Fi buffers then frees one through the
// destroyed netif's NULL free hook (InstrFetchProhibited, PC 0, net_audio on
// core 0). So the board stops every HTTP / stream / MQTT socket first and only
// stops the station once none is open: wait while busy, poll every
// kNetOffPollMs, and give up waiting after kNetOffWaitMs (an audio read times
// out after 10 s, so a socket can't stay open longer than that).
enum class NetOffStep { kStopNow, kWait, kForce };
constexpr int kNetOffPollMs = 50;
constexpr int kNetOffWaitMs = 12000;
inline NetOffStep NetOffStepOf(bool sockets_open, int64_t waited_ms) {
    if (!sockets_open) return NetOffStep::kStopNow;
    return waited_ms < kNetOffWaitMs ? NetOffStep::kWait : NetOffStep::kForce;
}

// PR #62: keeps a bad stream from freezing the deck. The decoder task runs on
// core 1 at priority 6, above LVGL (3): a stream it decodes slower than real
// time (HE-AAC on the board) or that never yields audio never fills the PCM
// ring, so the task never blocks and the UI starves. Times are esp_timer us.
// - ShouldYield: 50 ms of decoding without a wait -> the caller sleeps 1 tick.
// - OnPump: kTooSlow after kSlowWindows windows in a row in which decoding kept
//   the task >= 70 % busy yet produced < 90 % real-time audio; kNoAudio after
//   kNoAudioUs and kNoAudioPumps decode calls with no PCM at all. Network
//   stalls are waits (no decode calls), so they never count.
// - OpenExpired: no audio body kOpenCapUs after the stream was opened.
class DecodeGuard {
public:
    static constexpr int64_t kYieldAfterUs = 50000;
    static constexpr int64_t kWindowUs = 4000000;
    static constexpr int kSlowWindows = 2;
    static constexpr int64_t kNoAudioUs = 8000000;
    static constexpr int kNoAudioPumps = 200;
    static constexpr int64_t kOpenCapUs = 20000000;
    enum class Fault { kNone, kTooSlow, kNoAudio };

    void Reset(int64_t now);
    void OnBlocked(int64_t now) { last_block_ = now; }
    bool ShouldYield(int64_t now) const { return now - last_block_ >= kYieldAfterUs; }
    // One decode call that took busy_us and produced audio_us of PCM.
    Fault OnPump(int64_t now, int64_t busy_us, int64_t audio_us);
    bool OpenExpired(int64_t now) const { return now - open_ >= kOpenCapUs; }
    int yields() const { return yields_; }
    void CountYield() { yields_++; }

private:
    int64_t open_ = 0, last_block_ = 0, window_start_ = 0, last_audio_ = 0;
    int64_t busy_ = 0, audio_ = 0;
    int slow_ = 0, pumps_since_audio_ = 0, yields_ = 0;
};
const char* DecodeFaultText(DecodeGuard::Fault f);

}  // namespace stream_util

#endif  // CYBERDECK_STREAM_UTIL_H

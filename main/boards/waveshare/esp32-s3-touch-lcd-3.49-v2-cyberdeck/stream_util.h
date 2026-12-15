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

// ------------------------------------------------------------ DJ host mode
enum class DjCue : uint8_t { kStart = 0, kNext, kRadio };
// Short text the device sends as a wake-word invocation, e.g.
// "[DJ_NEXT] Up next: Title - Artist | 23:41 | battery 78% | 4210 steps".
std::string DjPrompt(DjCue cue, const std::string& title, const std::string& artist,
                     const std::string& hhmm, int battery_percent, int steps);

}  // namespace stream_util

#endif  // CYBERDECK_STREAM_UTIL_H

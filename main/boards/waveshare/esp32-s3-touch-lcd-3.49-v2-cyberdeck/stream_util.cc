#include "stream_util.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace stream_util {

namespace {

bool StartsWith(const std::string& s, const char* prefix) {
    return s.compare(0, strlen(prefix), prefix) == 0;
}

// Lower-case ASCII letters and digits only, other bytes (UTF-8 too) kept.
std::string Key(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c >= 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (isalnum(c)) {
            out.push_back(static_cast<char>(tolower(c)));
        }
    }
    return out;
}

std::string PathOf(const std::string& url) {
    size_t scheme = url.find("://");
    size_t start = scheme == std::string::npos ? 0 : url.find('/', scheme + 3);
    if (start == std::string::npos) {
        return "/";
    }
    size_t end = url.find_first_of("?#", start);
    return url.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

bool EndsWith(const std::string& s, const char* suffix) {
    size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

std::string Join(const std::string& base, const std::string& path) {
    std::string b = base;
    while (!b.empty() && b.back() == '/') {
        b.pop_back();
    }
    return b + path;
}

std::string WithQuery(const std::string& base, const std::string& query) {
    return base + (base.find('?') == std::string::npos ? "?" : "&") + query;
}

}  // namespace

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}

std::string Trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isspace(static_cast<unsigned char>(s[b]))) b++;
    while (e > b && isspace(static_cast<unsigned char>(s[e - 1]))) e--;
    return s.substr(b, e - b);
}

std::string UrlEncode(const std::string& s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

std::string HostOf(const std::string& url) {
    size_t scheme = url.find("://");
    size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t end = url.find_first_of("/?#", start);
    std::string host = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (size_t at = host.rfind('@'); at != std::string::npos) {
        host = host.substr(at + 1);
    }
    return host;
}

std::string ResolveUrl(const std::string& base, const std::string& ref) {
    if (ref.empty()) {
        return base;
    }
    if (StartsWith(ref, "http://") || StartsWith(ref, "https://")) {
        return ref;
    }
    size_t scheme_end = base.find("://");
    std::string scheme = scheme_end == std::string::npos ? "http" : base.substr(0, scheme_end);
    if (StartsWith(ref, "//")) {
        return scheme + ":" + ref;
    }
    std::string origin = scheme + "://" + HostOf(base);
    if (ref[0] == '/') {
        return origin + ref;
    }
    std::string path = PathOf(base);
    size_t slash = path.rfind('/');
    std::string dir = slash == std::string::npos ? "/" : path.substr(0, slash + 1);
    return origin + dir + ref;
}

std::string DecodeXmlText(const std::string& in) {
    std::string s = Trim(in);
    // CDATA sections: keep their content verbatim.
    std::string plain;
    size_t pos = 0;
    while (pos < s.size()) {
        size_t cd = s.find("<![CDATA[", pos);
        if (cd == std::string::npos) {
            plain += s.substr(pos);
            break;
        }
        plain += s.substr(pos, cd - pos);
        size_t end = s.find("]]>", cd + 9);
        if (end == std::string::npos) {
            plain += s.substr(cd + 9);
            break;
        }
        // Mark CDATA so the entity pass below leaves it alone.
        plain += '\x01';
        plain += s.substr(cd + 9, end - cd - 9);
        plain += '\x02';
        pos = end + 3;
    }
    std::string out;
    out.reserve(plain.size());
    bool raw = false;
    for (size_t i = 0; i < plain.size(); i++) {
        char c = plain[i];
        if (c == '\x01' || c == '\x02') {
            raw = c == '\x01';
            continue;
        }
        if (raw || c != '&') {
            out.push_back(c);
            continue;
        }
        size_t semi = plain.find(';', i);
        if (semi == std::string::npos || semi - i > 10) {
            out.push_back(c);
            continue;
        }
        std::string ent = plain.substr(i + 1, semi - i - 1);
        uint32_t cp = 0;
        if (ent == "amp") cp = '&';
        else if (ent == "lt") cp = '<';
        else if (ent == "gt") cp = '>';
        else if (ent == "quot") cp = '"';
        else if (ent == "apos") cp = '\'';
        else if (!ent.empty() && ent[0] == '#') {
            cp = (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X'))
                     ? static_cast<uint32_t>(strtoul(ent.c_str() + 2, nullptr, 16))
                     : static_cast<uint32_t>(strtoul(ent.c_str() + 1, nullptr, 10));
        }
        if (cp == 0 || cp > 0x10FFFF) {
            out.push_back(c);
            continue;
        }
        // UTF-8 encode
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        i = semi;
    }
    return Trim(out);
}

// ============================================================== formats

const char* FormatName(Format f) {
    switch (f) {
        case Format::kMp3: return "mp3";
        case Format::kAac: return "aac";
        case Format::kPlaylist: return "playlist";
        case Format::kHls: return "hls";
        case Format::kUnsupported: return "unsupported";
        default: return "unknown";
    }
}

Format FormatFromContentType(const std::string& content_type) {
    std::string ct = Lower(Trim(content_type));
    if (size_t semi = ct.find(';'); semi != std::string::npos) {
        ct = Trim(ct.substr(0, semi));
    }
    if (ct.empty() || ct == "application/octet-stream" || ct == "binary/octet-stream") {
        return Format::kUnknown;
    }
    if (ct == "audio/mpeg" || ct == "audio/mp3" || ct == "audio/mpeg3" || ct == "audio/x-mpeg" ||
        ct == "audio/mpg" || ct == "audio/x-mp3") {
        return Format::kMp3;
    }
    if (ct == "audio/aac" || ct == "audio/aacp" || ct == "audio/x-aac" || ct == "audio/aac-adts" ||
        ct == "audio/x-hx-aac-adts") {
        return Format::kAac;
    }
    if (ct == "application/vnd.apple.mpegurl" || ct == "application/x-mpegurl") {
        return Format::kHls;  // HLS servers use these; plain .m3u uses audio/x-mpegurl
    }
    if (ct == "audio/x-mpegurl" || ct == "audio/mpegurl" || ct == "audio/x-scpls" ||
        ct == "application/pls+xml" || ct == "audio/scpls") {
        return Format::kPlaylist;
    }
    if (StartsWith(ct, "text/") || ct == "application/json" || StartsWith(ct, "video/") ||
        ct == "audio/mp4" || ct == "audio/x-m4a" || ct == "audio/ogg" || ct == "application/ogg" ||
        ct == "audio/flac" || ct == "audio/wav" || ct == "audio/x-wav" || ct == "audio/webm") {
        return Format::kUnsupported;
    }
    return Format::kUnknown;
}

Format FormatFromUrl(const std::string& url) {
    std::string path = Lower(PathOf(url));
    if (EndsWith(path, ".mp3")) return Format::kMp3;
    if (EndsWith(path, ".aac") || EndsWith(path, ".aacp")) return Format::kAac;
    if (EndsWith(path, ".m3u8")) return Format::kHls;
    if (EndsWith(path, ".m3u") || EndsWith(path, ".pls")) return Format::kPlaylist;
    if (EndsWith(path, ".m4a") || EndsWith(path, ".mp4") || EndsWith(path, ".ogg") ||
        EndsWith(path, ".opus") || EndsWith(path, ".flac")) {
        return Format::kUnsupported;
    }
    return Format::kUnknown;
}

size_t Id3v2Size(const uint8_t* d, size_t len) {
    if (len < 10 || d[0] != 'I' || d[1] != 'D' || d[2] != '3' || d[3] == 0xFF || d[4] == 0xFF ||
        ((d[6] | d[7] | d[8] | d[9]) & 0x80) != 0) {
        return 0;
    }
    size_t body = (static_cast<size_t>(d[6]) << 21) | (static_cast<size_t>(d[7]) << 14) |
                  (static_cast<size_t>(d[8]) << 7) | d[9];
    return 10 + body + ((d[5] & 0x10) ? 10 : 0);
}

Format SniffFormat(const uint8_t* d, size_t len) {
    if (len < 4) {
        return Format::kUnknown;
    }
    if (d[0] == 'I' && d[1] == 'D' && d[2] == '3') {
        return Format::kMp3;  // ID3 is (almost always) followed by MPEG audio
    }
    // Skip a few leading blanks for the text formats.
    size_t i = 0;
    while (i < len && i < 8 && (d[i] == ' ' || d[i] == '\r' || d[i] == '\n' || d[i] == '\t' ||
                                d[i] == 0xEF || d[i] == 0xBB || d[i] == 0xBF)) {
        i++;
    }
    std::string head(reinterpret_cast<const char*>(d + i), std::min<size_t>(len - i, 16));
    std::string lhead = Lower(head);
    if (StartsWith(head, "#EXTM3U")) {
        std::string all(reinterpret_cast<const char*>(d), len);
        return IsHlsPlaylist(all) ? Format::kHls : Format::kPlaylist;
    }
    if (StartsWith(lhead, "[playlist]") || StartsWith(lhead, "http://") || StartsWith(lhead, "https://")) {
        return Format::kPlaylist;
    }
    if (!head.empty() && (head[0] == '<' || head[0] == '{' || head[0] == '[')) {
        return Format::kUnsupported;  // HTML / XML / JSON: not audio
    }
    if (StartsWith(head, "OggS") || StartsWith(head, "fLaC") || StartsWith(head, "RIFF") ||
        (len >= 8 && memcmp(d + 4, "ftyp", 4) == 0)) {
        return Format::kUnsupported;
    }
    // Frame sync: the first sync wins. ADTS has layer bits 00, MPEG audio not.
    for (size_t k = 0; k + 1 < len && k < 4096; k++) {
        if (d[k] == 0xFF && (d[k + 1] & 0xF0) == 0xF0) {
            return (d[k + 1] & 0x06) == 0 ? Format::kAac : Format::kMp3;
        }
        if (d[k] == 0xFF && (d[k + 1] & 0xE0) == 0xE0 && (d[k + 1] & 0x06) != 0) {
            return Format::kMp3;  // MPEG 2.5
        }
    }
    return Format::kUnknown;
}

bool IsHlsPlaylist(const std::string& body) {
    return body.find("#EXT-X-") != std::string::npos;
}

std::string FirstPlaylistUrl(const std::string& body) {
    if (IsHlsPlaylist(body)) {
        return "";
    }
    size_t pos = 0;
    while (pos < body.size()) {
        size_t end = body.find_first_of("\r\n", pos);
        std::string line =
            Trim(body.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
        pos = end == std::string::npos ? body.size() : end + 1;
        if (line.empty() || line[0] == '#' || line[0] == '[') {
            continue;
        }
        // .pls: FileN=http://...
        std::string lower = Lower(line);
        if (StartsWith(lower, "file")) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) {
                continue;
            }
            line = Trim(line.substr(eq + 1));
            lower = Lower(line);
        }
        if (StartsWith(lower, "http://") || StartsWith(lower, "https://")) {
            return line;
        }
    }
    return "";
}

// ============================================================== ICY

void IcyDemux::Reset(uint32_t metaint) {
    metaint_ = metaint;
    audio_left_ = metaint;
    meta_left_ = -1;
    meta_.clear();
}

size_t IcyDemux::Process(uint8_t* buf, size_t len) {
    if (metaint_ == 0) {
        return len;
    }
    size_t in = 0, out = 0;
    while (in < len) {
        if (audio_left_ > 0) {
            size_t n = std::min<size_t>(audio_left_, len - in);
            if (out != in) {
                memmove(buf + out, buf + in, n);
            }
            out += n;
            in += n;
            audio_left_ -= static_cast<uint32_t>(n);
            continue;
        }
        if (meta_left_ < 0) {
            meta_left_ = buf[in++] * 16;
            meta_.clear();
            if (meta_left_ == 0) {
                meta_left_ = -1;
                audio_left_ = metaint_;
            }
            continue;
        }
        size_t n = std::min<size_t>(static_cast<size_t>(meta_left_), len - in);
        meta_.append(reinterpret_cast<const char*>(buf + in), n);
        in += n;
        meta_left_ -= static_cast<int>(n);
        if (meta_left_ == 0) {
            std::string t = ParseStreamTitle(meta_);
            if (t != title_) {
                title_ = t;
                version_++;
            }
            meta_left_ = -1;
            audio_left_ = metaint_;
        }
    }
    return out;
}

std::string ParseStreamTitle(const std::string& meta) {
    size_t p = meta.find("StreamTitle='");
    if (p == std::string::npos) {
        return "";
    }
    p += 13;
    // The value ends at "';" (titles may contain apostrophes).
    size_t e = meta.find("';", p);
    if (e == std::string::npos) {
        e = meta.rfind('\'');
        if (e == std::string::npos || e < p) {
            e = meta.size();
        }
    }
    std::string t = meta.substr(p, e - p);
    t.erase(std::find(t.begin(), t.end(), '\0'), t.end());
    return Trim(t);
}

bool SplitArtistTitle(const std::string& text, std::string& artist, std::string& title) {
    static const char* const kSeps[] = {" - ", " \xE2\x80\x93 ", " \xE2\x80\x94 ", " / "};
    for (const char* sep : kSeps) {
        size_t p = text.find(sep);
        if (p != std::string::npos && p > 0) {
            artist = Trim(text.substr(0, p));
            title = Trim(text.substr(p + strlen(sep)));
            if (!artist.empty() && !title.empty()) {
                return true;
            }
        }
    }
    artist.clear();
    title = Trim(text);
    return false;
}

// ============================================================== RSS

bool IsPlayableEpisode(const Episode& e) {
    if (e.url.empty()) {
        return false;
    }
    std::string type = Lower(e.type);
    if (!type.empty()) {
        return type == "audio/mpeg" || type == "audio/mp3" || type == "audio/mpeg3" ||
               type == "audio/x-mpeg" || type == "audio/x-mp3";
    }
    return FormatFromUrl(e.url) == Format::kMp3;
}

const Episode* RssScanner::Playable(int n) const {
    int seen = 0;
    for (const auto& e : episodes_) {
        if (IsPlayableEpisode(e) && ++seen == n) {
            return &e;
        }
    }
    return nullptr;
}

void RssScanner::Feed(const char* data, size_t len) {
    if (done() || len == 0) {
        return;
    }
    window_.append(data, len);
    Scan();
    // Drop what has been scanned; keep an unfinished tag for the next chunk.
    if (pos_ > 0) {
        window_.erase(0, pos_);
        pos_ = 0;
    }
    // A runaway element (no closing '>') must not grow without bound.
    if (window_.size() > 64 * 1024) {
        window_.erase(0, window_.size() - 1024);
    }
}

namespace {
// Attribute value from a start tag's text (e.g. url="..." or url='...').
std::string Attr(const std::string& tag, const char* name) {
    std::string key = std::string(name) + "=";
    size_t p = 0;
    while ((p = tag.find(key, p)) != std::string::npos) {
        if (p > 0 && !isspace(static_cast<unsigned char>(tag[p - 1]))) {
            p += key.size();
            continue;
        }
        size_t q = p + key.size();
        if (q >= tag.size()) {
            return "";
        }
        char quote = tag[q];
        if (quote != '"' && quote != '\'') {
            size_t e = tag.find_first_of(" \t\r\n/>", q);
            return tag.substr(q, e == std::string::npos ? std::string::npos : e - q);
        }
        size_t e = tag.find(quote, q + 1);
        return e == std::string::npos ? "" : tag.substr(q + 1, e - q - 1);
    }
    return "";
}
}  // namespace

void RssScanner::Scan() {
    while (!done()) {
        size_t lt = window_.find('<', pos_);
        if (lt == std::string::npos) {
            pos_ = window_.size();
            return;
        }
        // CDATA / comments: skip whole (they can hold '<' from show notes).
        if (window_.compare(lt, 9, "<![CDATA[") == 0) {
            size_t e = window_.find("]]>", lt + 9);
            if (e == std::string::npos) {
                pos_ = lt;
                return;
            }
            pos_ = e + 3;
            continue;
        }
        if (window_.compare(lt, 4, "<!--") == 0) {
            size_t e = window_.find("-->", lt + 4);
            if (e == std::string::npos) {
                pos_ = lt;
                return;
            }
            pos_ = e + 3;
            continue;
        }
        size_t gt = window_.find('>', lt);
        if (gt == std::string::npos) {
            pos_ = lt;  // unfinished tag: wait for more data
            return;
        }
        size_t name_end = window_.find_first_of(" \t\r\n/>", lt + 1);
        if (name_end == lt + 1 && window_[lt + 1] == '/') {
            name_end = window_.find_first_of(" \t\r\n>", lt + 2);
        }
        std::string name = window_.substr(lt + 1, name_end - lt - 1);
        if (name == "item") {
            in_item_ = true;
            cur_ = Episode();
            pos_ = gt + 1;
        } else if (name == "/item") {
            if (in_item_ && !cur_.url.empty()) {
                episodes_.push_back(cur_);
            }
            in_item_ = false;
            pos_ = gt + 1;
        } else if (name == "title") {
            size_t close = window_.find("</title>", gt + 1);
            if (close == std::string::npos) {
                pos_ = lt;  // need the whole title
                return;
            }
            std::string text = DecodeXmlText(window_.substr(gt + 1, close - gt - 1));
            if (in_item_) {
                if (cur_.title.empty()) {
                    cur_.title = text;
                }
            } else if (channel_title_.empty()) {
                channel_title_ = text;
            }
            pos_ = close + 8;
        } else if (name == "enclosure" && in_item_) {
            std::string tag = window_.substr(lt, gt - lt + 1);
            if (cur_.url.empty()) {
                cur_.url = DecodeXmlText(Attr(tag, "url"));
                cur_.type = Attr(tag, "type");
            }
            pos_ = gt + 1;
        } else {
            pos_ = gt + 1;
        }
    }
}

// ============================================================== radio

// Every fixed URL is <= 128 kbit/s: SomaFM and KEXP were checked live, the
// others are Radio Browser entries that passed its last check (Dec 2026) at
// <= 128 kbit/s. Stations without a URL are looked up on
// Radio Browser (capped at kRbMaxKbps first). 320 kbit/s streams (Nightride,
// Chillsynth) and KCRW (192+ only) were dropped: they broke up over Wi-Fi.
const Station kStations[] = {
    // Cyberpunk / synthwave
    {"Darksynth Radio", "Cyberpunk", "darksynth cyberpunk synthwave retrowave", "http://stream.laut.fm/darksynthradio", "Darksynth Radio", ""},
    {"Vaporwaves", "Cyberpunk", "vaporwave synthwave retro chillsynth", "http://ice1.somafm.com/vaporwaves-128-mp3", "SomaFM Vaporwaves", ""},
    {"DEF CON Radio", "Cyberpunk", "hacker electronic", "http://ice1.somafm.com/defcon-128-mp3", "DEF CON Radio", ""},
    {"Space Station Soma", "Cyberpunk", "ambient space electronic", "http://ice1.somafm.com/spacestation-128-mp3", "Space Station Soma", ""},
    {"Synphaera", "Cyberpunk", "ambient electronic chill lofi", "http://ice1.somafm.com/synphaera-128-mp3", "Synphaera", ""},
    {"Groove Salad", "Cyberpunk", "chill downtempo ambient", "http://ice1.somafm.com/groovesalad-128-mp3", "Groove Salad", ""},
    // Calm / sad / soothing (PR #62: plain MP3 replacing the HE-AAC 988 FM, Hitz, Fly FM
    // and ICRT, which stuttered or froze the deck; each checked live: one 200, audio/mpeg, 128 kbit/s
    // 44.1 kHz stereo, 0 decode errors)
    {"Mandopop Love Songs", "Chinese", "chinese mandarin mandopop ballad love sad calm", "https://drive.uber.radio/uber/lrmandopop/icecast.audio", "Love Radio - Mandopop Love Songs", ""},
    {"Cantopop Love Songs", "Chinese", "chinese cantonese cantopop ballad love sad calm", "https://drive.uber.radio/uber/lrcantopop/icecast.audio", "Love Radio -Cantopop Love", ""},
    {"Lush", "Calm", "calm sad mellow soothing love female vocals chill", "http://ice1.somafm.com/lush-128-mp3", "SomaFM Lush", ""},
    {"Folk Forward", "Calm", "acoustic folk soothing calm ballad indie", "http://ice1.somafm.com/folkfwd-128-mp3", "SomaFM Folk Forward", ""},
    // Malaysia
    {"BFM 89.9", "Malaysia", "news business talk", "", "BFM", "MY"},
    // Japan
    {"J-Pop Powerplay", "Japan", "jpop anime", "", "J-Pop Powerplay", ""},
    {"Shonan Beach FM", "Japan", "jazz chill", "", "Shonan Beach", "JP"},
    {"Vocaloid Radio", "Japan", "vocaloid anime jpop", "", "Vocaloid Radio", ""},
    // Singapore (PR #61: Huaiji never connected; UFM is Chinese pop over plain MP3 96 kbit/s;
    // PR #62: the AAC ICRT went to the calm group above)
    {"UFM 100.3", "Singapore", "music mandarin cpop chinese", "https://playerservices.streamtheworld.com/api/livestream-redirect/UFM_1003_SC", "UFM 1003", "SG"},
    // UK
    {"Capital FM", "UK", "pop hits", "http://media-ice.musicradio.com/CapitalMP3", "Capital", "GB"},
    {"Heart UK", "UK", "pop adult", "http://media-ice.musicradio.com/HeartUKMP3", "Heart UK", "GB"},
    {"Absolute Radio", "UK", "rock", "", "Absolute Radio", "GB"},
    // USA
    {"KEXP", "USA", "indie alternative", "https://kexp-mp3-128.streamguys1.com/kexp128.mp3", "KEXP", "US"},
    {"WNYC", "USA", "news talk public", "", "WNYC", "US"},
    {"Radio Paradise", "USA", "eclectic indie rock", "http://stream.radioparadise.com/aac-128", "Radio Paradise", "US"},
};
const int kStationCount = static_cast<int>(sizeof(kStations) / sizeof(kStations[0]));

int FindStation(const std::string& query) {
    const std::string q = Key(query);
    if (q.empty()) {
        return -1;
    }
    // 1. Name.
    for (int i = 0; i < kStationCount; i++) {
        std::string name = Key(kStations[i].name);
        if (name == q || (q.size() >= 3 && name.find(q) != std::string::npos) ||
            (name.size() >= 3 && q.find(name) != std::string::npos)) {
            return i;
        }
    }
    // 2. Genre word (the whole query or a word of it).
    std::string lq = Lower(query);
    for (int i = 0; i < kStationCount; i++) {
        std::string genres = std::string(" ") + kStations[i].genre + " ";
        size_t start = 0;
        while (start < lq.size()) {
            size_t end = lq.find_first_of(" ,/-", start);
            std::string word = lq.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (word.size() >= 3 && word != "radio" && word != "station" && word != "music" &&
                genres.find(" " + word + " ") != std::string::npos) {
                return i;
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }
    // 3. Region (first station of that region).
    for (int i = 0; i < kStationCount; i++) {
        std::string region = Key(kStations[i].region);
        if (q.find(region) != std::string::npos || (q.size() >= 4 && region.find(q) != std::string::npos)) {
            return i;
        }
    }
    std::string cc = CountryCodeFor(query);
    if (!cc.empty()) {
        for (int i = 0; i < kStationCount; i++) {
            if (cc == kStations[i].rb_country) {
                return i;
            }
        }
    }
    return -1;
}

std::string CountryCodeFor(const std::string& query) {
    static const struct {
        const char* word;
        const char* code;
    } kCountries[] = {
        {"malaysia", "MY"}, {"\xE9\xA9\xAC\xE6\x9D\xA5\xE8\xA5\xBF\xE4\xBA\x9A", "MY"},
        {"japan", "JP"}, {"\xE6\x97\xA5\xE6\x9C\xAC", "JP"},
        {"taiwan", "TW"}, {"\xE5\x8F\xB0\xE6\xB9\xBE", "TW"}, {"\xE5\x8F\xB0\xE7\x81\xA3", "TW"},
        {"hongkong", "HK"}, {"\xE9\xA6\x99\xE6\xB8\xAF", "HK"},
        {"china", "CN"}, {"chinese", "CN"}, {"\xE4\xB8\xAD\xE5\x9B\xBD", "CN"},
        {"singapore", "SG"}, {"\xE6\x96\xB0\xE5\x8A\xA0\xE5\x9D\xA1", "SG"},
        {"korea", "KR"}, {"\xE9\x9F\xA9\xE5\x9B\xBD", "KR"},
        {"unitedkingdom", "GB"}, {"britain", "GB"}, {"british", "GB"}, {"england", "GB"},
        {"\xE8\x8B\xB1\xE5\x9B\xBD", "GB"},
        {"unitedstates", "US"}, {"america", "US"}, {"\xE7\xBE\x8E\xE5\x9B\xBD", "US"},
        {"france", "FR"}, {"french", "FR"}, {"germany", "DE"}, {"german", "DE"},
        {"australia", "AU"}, {"canada", "CA"}, {"india", "IN"}, {"indonesia", "ID"},
        {"thailand", "TH"}, {"philippines", "PH"}, {"vietnam", "VN"}, {"italy", "IT"},
        {"spain", "ES"}, {"brazil", "BR"}, {"mexico", "MX"}, {"netherlands", "NL"},
        {"ireland", "IE"}, {"newzealand", "NZ"}, {"sweden", "SE"}, {"norway", "NO"},
    };
    const std::string q = Key(query);
    for (const auto& c : kCountries) {
        if (q.find(c.word) != std::string::npos) {
            return c.code;
        }
    }
    static const struct {
        const char* word;
        const char* code;
    } kExact[] = {{"uk", "GB"}, {"usa", "US"}, {"us", "US"}, {"my", "MY"}, {"jp", "JP"},
                  {"cn", "CN"}, {"tw", "TW"}, {"hk", "HK"}, {"sg", "SG"}, {"kr", "KR"}};
    for (const auto& c : kExact) {
        if (q == c.word || q == std::string(c.word) + "radio") {
            return c.code;
        }
    }
    return "";
}

bool RbPlayable(const RbStation& s) {
    if (s.url.empty() || s.hls || !s.last_check_ok) {
        return false;
    }
    std::string codec = Lower(s.codec);
    if (codec == "mp3" || codec == "aac" || codec == "aac+") {
        return FormatFromUrl(s.url) != Format::kHls && FormatFromUrl(s.url) != Format::kUnsupported;
    }
    return false;
}

int PickRadioBrowser(const std::vector<RbStation>& results) {
    int best = -1;
    long best_score = 0;
    for (size_t i = 0; i < results.size(); i++) {
        const RbStation& s = results[i];
        if (!RbPlayable(s)) {
            continue;
        }
        const long tier = s.bitrate <= 0 ? 1 : s.bitrate <= kRbMaxKbps ? 2 : 0;
        long score = tier * 10000000L + static_cast<long>(std::min(s.votes, 100000)) * 10;
        if (Lower(s.codec) == "mp3") score += 5;
        if (best < 0 || score > best_score) {
            best = static_cast<int>(i);
            best_score = score;
        }
    }
    return best;
}

// ============================================================== music API

const char* MusicApiName(MusicApi t) {
    switch (t) {
        case MusicApi::kNetease: return "netease";
        case MusicApi::kMeting: return "meting";
        case MusicApi::kGd: return "gd";
        case MusicApi::kXiaozhi: return "xiaozhi";
        default: return "auto";
    }
}

bool ParseMusicApi(const std::string& name, MusicApi& out) {
    std::string n = Key(name);
    if (n.empty() || n == "auto") { out = MusicApi::kAuto; return true; }
    if (n == "netease" || n == "neteasecloudmusicapi" || n == "ncm") { out = MusicApi::kNetease; return true; }
    if (n == "meting" || n == "metingapi") { out = MusicApi::kMeting; return true; }
    if (n == "gd" || n == "gdstudio" || n == "musicapi" || n == "apiphp") { out = MusicApi::kGd; return true; }
    if (n == "xiaozhi" || n == "xiaozhimusic" || n == "proxy") { out = MusicApi::kXiaozhi; return true; }
    return false;
}

MusicApi DetectMusicApi(const std::string& base_url) {
    std::string u = Lower(base_url);
    if (u.find("stream_pcm") != std::string::npos || u.find("xiaozhi") != std::string::npos) {
        return MusicApi::kXiaozhi;
    }
    if (u.find("meting") != std::string::npos || u.find("server=") != std::string::npos) {
        return MusicApi::kMeting;
    }
    if (u.find("api.php") != std::string::npos || u.find("types=") != std::string::npos) {
        return MusicApi::kGd;
    }
    return MusicApi::kNetease;
}

std::string NormalizeMusicSource(const std::string& source) {
    std::string s = Key(source);
    if (s == "qq" || s == "qqmusic" || s == "tencent" || s == "qq\xE9\x9F\xB3\xE4\xB9\x90") return "tencent";
    if (s == "kugou" || s == "\xE9\x85\xB7\xE7\x8B\x97") return "kugou";
    if (s == "kuwo" || s == "\xE9\x85\xB7\xE6\x88\x91") return "kuwo";
    if (s == "baidu" || s == "qianqian" || s == "\xE5\x8D\x83\xE5\x8D\x83") return "baidu";
    if (s == "migu") return "migu";
    return "netease";  // NetEase Cloud Music (also "163", "wangyi")
}

std::string MusicSearchUrl(const std::string& base, MusicApi type, const std::string& source,
                           const std::string& query) {
    if (type == MusicApi::kAuto) {
        type = DetectMusicApi(base);
    }
    const std::string q = UrlEncode(query);
    const std::string src = NormalizeMusicSource(source);
    switch (type) {
        case MusicApi::kMeting:
            return WithQuery(base, "server=" + src + "&type=search&id=" + q);
        case MusicApi::kGd:
            return WithQuery(base, "types=search&source=" + src + "&name=" + q + "&count=5&pages=1");
        case MusicApi::kXiaozhi: {
            // "Song by Artist" / "Artist - Song" -> song + artist parameters.
            std::string artist, song;
            if (!SplitArtistTitle(query, artist, song)) {
                std::string lq = Lower(query);
                size_t by = lq.find(" by ");
                if (by != std::string::npos) {
                    song = Trim(query.substr(0, by));
                    artist = Trim(query.substr(by + 4));
                }
            }
            std::string b = base;
            if (Lower(b).find("stream_pcm") == std::string::npos) {
                b = Join(b, "/stream_pcm");
            }
            return WithQuery(b, "song=" + UrlEncode(song) + "&artist=" + UrlEncode(artist));
        }
        default:
            return Join(base, "/cloudsearch?type=1&limit=5&keywords=" + q);
    }
}

std::string MusicSongUrl(const std::string& base, MusicApi type, const std::string& source,
                         const std::string& id) {
    if (type == MusicApi::kAuto) {
        type = DetectMusicApi(base);
    }
    switch (type) {
        case MusicApi::kGd:
            return WithQuery(base, "types=url&source=" + NormalizeMusicSource(source) + "&id=" +
                                       UrlEncode(id) + "&br=128");
        case MusicApi::kNetease:
            return Join(base, "/song/url/v1?level=standard&id=" + UrlEncode(id));
        default:
            return "";  // Meting / XiaoZhi search results carry the stream URL
    }
}

std::string PlainHttpFallback(const std::string& url) {
    if (url.size() <= 8 || Lower(url.substr(0, 8)) != "https://") {
        return "";
    }
    return "http://" + url.substr(8);
}

// ============================================================== AAC shape

bool ParseAdts(const uint8_t* p, size_t n, AdtsHeader& out) {
    static const int kRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000,  7350};
    if (p == nullptr || n < 7 || p[0] != 0xFF || (p[1] & 0xF6) != 0xF0) {
        return false;  // sync 0xFFF, layer 00
    }
    const int sf = (p[2] >> 2) & 0x0F;
    if (sf >= 13) {
        return false;
    }
    const int len = ((p[3] & 0x03) << 11) | (p[4] << 3) | (p[5] >> 5);
    const int header = (p[1] & 0x01) ? 7 : 9;  // protection_absent ? 7 : 9 (CRC)
    if (len < header) {
        return false;
    }
    out.core_rate = kRates[sf];
    out.channels = ((p[2] & 0x01) << 2) | (p[3] >> 6);
    out.frame_len = len;
    out.blocks = (p[6] & 0x03) + 1;
    return true;
}

bool FindAdts(const uint8_t* p, size_t consumed, AdtsHeader& out) {
    for (size_t i = 0; p != nullptr && i + 7 <= consumed; i++) {
        AdtsHeader h;
        if (ParseAdts(p + i, consumed - i, h) && static_cast<size_t>(h.frame_len) <= consumed - i) {
            out = h;
            return true;
        }
    }
    return false;
}

PcmShape AacOutputShape(int info_rate, int info_channels, size_t samples, const AdtsHeader& h) {
    const bool reported = info_rate > 0 && info_channels > 0;
    PcmShape keep;
    keep.rate = info_rate;
    keep.channels = info_channels > 0 ? info_channels : (h.channels == 2 ? 2 : 1);
    const long per_frame = 1024L * (h.blocks < 1 ? 1 : h.blocks);
    if (h.core_rate <= 0 || samples == 0) {
        return keep;
    }
    // The rate this PCM plays at in real time with `ch` channels.
    auto rate_for = [&](int ch) -> long {
        return static_cast<long>(samples / ch) * h.core_rate / per_frame;
    };
    if (reported && samples % keep.channels == 0 && rate_for(keep.channels) == info_rate) {
        return keep;  // consistent: the usual case
    }
    // Plain AAC plays at the core rate, SBR at twice it; nothing else is real.
    auto plausible = [&](int ch) {
        const long r = rate_for(ch);
        return samples % ch == 0 && (r == h.core_rate || r == 2L * h.core_rate);
    };
    // The reported channel count first (the SBR rate fix), else the ADTS one;
    // then the other count (PS stereo from a mono header, or the reverse).
    const int other = keep.channels == 1 ? 2 : 1;
    for (int ch : {keep.channels, other}) {
        if (plausible(ch)) {
            PcmShape s;
            s.rate = static_cast<int>(rate_for(ch));
            s.channels = ch;
            s.corrected = !reported || s.rate != info_rate || ch != info_channels;
            return s;
        }
    }
    // Nothing plausible: still keep the speed right with the first count.
    if (samples % keep.channels != 0) {
        return keep;
    }
    PcmShape s;
    s.rate = static_cast<int>(rate_for(keep.channels));
    s.channels = keep.channels;
    s.corrected = s.rate > 0;
    return s.rate > 0 ? s : keep;
}

PcmShape AacShapeLock::Candidate(int info_rate, int info_channels, size_t samples, const AdtsHeader& h) {
    PcmShape s = AacOutputShape(info_rate, info_channels, samples, h);
    const bool reported_ok = info_rate > 0 && info_channels > 0 && !s.corrected;
    if (reported_ok) {
        reported_ = s;  // the decoder's own word, remembered for the frames it stays silent on
        have_reported_ = true;
        return s;
    }
    if (have_reported_ && (info_rate <= 0 || info_channels <= 0) &&
        !AacOutputShape(reported_.rate, reported_.channels, samples, h).corrected) {
        return reported_;  // silent frame of the same size: keep the decoder's shape
    }
    // Stereo header, 2 values per core sample, decoder silent: stereo at the core
    // rate (SBR not applied) or SBR mono at twice it. AAC decoders output the
    // header's channel count (they never downmix on their own), so stereo:
    // AacOutputShape already tried the header's count first.
    if (h.channels == 2 && h.core_rate > 0 && samples == static_cast<size_t>(2 * 1024L * (h.blocks < 1 ? 1 : h.blocks))) {
        ambiguous_ = true;
    }
    return s;
}

PcmShape AacShapeLock::Feed(int info_rate, int info_channels, size_t samples, const AdtsHeader& h) {
    const PcmShape c = Candidate(info_rate, info_channels, samples, h);
    if (c.rate <= 0) {
        return have_ ? current_ : c;
    }
    const bool same_as_current = have_ && c.rate == current_.rate && c.channels == current_.channels;
    if (!have_) {
        current_ = c;
        have_ = true;
        pending_count_ = 1;
        pending_ = c;
        return current_;
    }
    if (same_as_current) {
        if (!locked_ && ++pending_count_ >= kLockFrames) {
            locked_ = true;
        }
        pending_ = current_;
        current_.corrected = c.corrected;
        return current_;
    }
    // A different shape: before the lock follow it, after the lock only once it
    // has held for kChangeFrames frames in a row.
    if (c.rate == pending_.rate && c.channels == pending_.channels) {
        pending_count_++;
    } else {
        pending_ = c;
        pending_count_ = 1;
    }
    if (!locked_) {
        current_ = c;
        return current_;
    }
    if (pending_count_ >= kChangeFrames) {
        current_ = c;
        changes_++;
        pending_count_ = kLockFrames;  // stays locked on the new shape
    }
    return current_;
}

void DecodeGuard::Reset(int64_t now) {
    *this = DecodeGuard();
    open_ = last_block_ = window_start_ = last_audio_ = now;
}

DecodeGuard::Fault DecodeGuard::OnPump(int64_t now, int64_t busy_us, int64_t audio_us) {
    busy_ += busy_us > 0 ? busy_us : 0;
    if (audio_us > 0) {
        audio_ += audio_us;
        last_audio_ = now;
        pumps_since_audio_ = 0;
    } else if (++pumps_since_audio_ >= kNoAudioPumps && now - last_audio_ >= kNoAudioUs) {
        return Fault::kNoAudio;
    }
    const int64_t elapsed = now - window_start_;
    if (elapsed >= kWindowUs) {
        const bool busy = busy_ * 10 >= elapsed * 7;
        const bool behind = audio_ * 10 < elapsed * 9;
        slow_ = (busy && behind) ? slow_ + 1 : 0;
        window_start_ = now;
        busy_ = audio_ = 0;
        if (slow_ >= kSlowWindows) {
            return Fault::kTooSlow;
        }
    }
    return Fault::kNone;
}

const char* DecodeFaultText(DecodeGuard::Fault f) {
    switch (f) {
        case DecodeGuard::Fault::kTooSlow:
            return "decoder slower than real time: stream stopped";
        case DecodeGuard::Fault::kNoAudio:
            return "no decodable audio: stream stopped";
        default:
            return "";
    }
}

}  // namespace stream_util

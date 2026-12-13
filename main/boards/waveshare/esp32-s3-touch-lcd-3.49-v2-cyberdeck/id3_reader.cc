#include "id3_reader.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr size_t kMaxTextFrame = 512;  // longer titles are truncated

uint32_t SyncSafe(const uint8_t* b) {
    return (static_cast<uint32_t>(b[0] & 0x7F) << 21) | (static_cast<uint32_t>(b[1] & 0x7F) << 14) |
           (static_cast<uint32_t>(b[2] & 0x7F) << 7) | (b[3] & 0x7F);
}

uint32_t Be32(const uint8_t* b) {
    return (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
           (static_cast<uint32_t>(b[2]) << 8) | b[3];
}

uint32_t Le32(const uint8_t* b) {
    return b[0] | (b[1] << 8) | (b[2] << 16) | (static_cast<uint32_t>(b[3]) << 24);
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x110000) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0' || s.back() == '\r' ||
                          s.back() == '\n' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) {
        i++;
    }
    return s.substr(i);
}

bool EqualsNoCase(const std::string& a, const char* b) {
    size_t n = strlen(b);
    if (a.size() != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (tolower(static_cast<unsigned char>(a[i])) != tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string Extension(const std::string& path) {
    size_t dot = path.find_last_of('.');
    size_t slash = path.find_last_of('/');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return "";
    }
    return path.substr(dot + 1);
}

// Length of an encoded, NUL-terminated string (terminator included).
size_t TerminatedLength(uint8_t encoding, const uint8_t* p, size_t len) {
    if (encoding == 1 || encoding == 2) {
        for (size_t i = 0; i + 1 < len; i += 2) {
            if (p[i] == 0 && p[i + 1] == 0) {
                return i + 2;
            }
        }
        return len;
    }
    for (size_t i = 0; i < len; i++) {
        if (p[i] == 0) {
            return i + 1;
        }
    }
    return len;
}

void ReadId3v2(FILE* f, TrackMeta& meta, uint32_t file_size) {
    uint8_t hdr[10];
    if (fseek(f, 0, SEEK_SET) != 0 || fread(hdr, 1, 10, f) != 10 || memcmp(hdr, "ID3", 3) != 0) {
        return;
    }
    const int major = hdr[3];
    const uint8_t flags = hdr[5];
    const uint32_t tag_size = SyncSafe(hdr + 6);
    uint32_t end = 10 + tag_size;
    meta.audio_start = end + ((flags & 0x10) ? 10 : 0);  // v2.4 footer
    if (major < 2 || major > 4 || end > file_size) {
        return;
    }

    uint32_t pos = 10;
    if ((flags & 0x40) && major >= 3) {  // extended header
        uint8_t ext[4];
        if (fread(ext, 1, 4, f) != 4) {
            return;
        }
        pos += major == 4 ? SyncSafe(ext) : Be32(ext) + 4;
    }

    const int header_len = major == 2 ? 6 : 10;
    std::vector<uint8_t> buf;
    while (pos + header_len <= end) {
        uint8_t fh[10];
        if (fseek(f, pos, SEEK_SET) != 0 || fread(fh, 1, header_len, f) != static_cast<size_t>(header_len)) {
            break;
        }
        if (fh[0] == 0) {
            break;  // padding
        }
        uint32_t size;
        std::string id;
        if (major == 2) {
            id.assign(reinterpret_cast<char*>(fh), 3);
            size = (fh[3] << 16) | (fh[4] << 8) | fh[5];
        } else {
            id.assign(reinterpret_cast<char*>(fh), 4);
            size = major == 4 ? SyncSafe(fh + 4) : Be32(fh + 4);
        }
        uint32_t data_pos = pos + header_len;
        if (size == 0 || data_pos + size > end) {
            break;
        }
        pos = data_pos + size;

        std::string* target = nullptr;
        if (id == "TIT2" || id == "TT2") {
            target = &meta.title;
        } else if (id == "TPE1" || id == "TP1") {
            target = &meta.artist;
        } else if (id == "TALB" || id == "TAL") {
            target = &meta.album;
        }
        if (target != nullptr && target->empty()) {
            size_t n = std::min<size_t>(size, kMaxTextFrame);
            buf.resize(n);
            if (fread(buf.data(), 1, n, f) == n && n > 1) {
                *target = id3::DecodeText(buf[0], buf.data() + 1, n - 1);
            }
            continue;
        }

        if ((id == "APIC" || id == "PIC") && meta.cover_length == 0) {
            size_t n = std::min<size_t>(size, 320);
            buf.resize(n);
            if (fread(buf.data(), 1, n, f) != n || n < 4) {
                continue;
            }
            uint8_t enc = buf[0];
            size_t i = 1;
            std::string mime;
            if (major == 2) {  // 3-char image format, e.g. "JPG"
                mime.assign(reinterpret_cast<char*>(&buf[1]), 3);
                i = 4;
                mime = EqualsNoCase(mime, "PNG") ? "image/png" : "image/jpeg";
            } else {
                size_t m = TerminatedLength(0, &buf[i], n - i);
                mime.assign(reinterpret_cast<char*>(&buf[i]), m > 0 ? m - 1 : 0);
                i += m;
                if (EqualsNoCase(mime, "jpg") || EqualsNoCase(mime, "image/jpg")) {
                    mime = "image/jpeg";
                }
            }
            if (i >= n) {
                continue;
            }
            i += 1;  // picture type
            i += TerminatedLength(enc, &buf[i], n - i);
            if (i >= size) {
                continue;
            }
            meta.cover_offset = data_pos + static_cast<uint32_t>(i);
            meta.cover_length = size - static_cast<uint32_t>(i);
            meta.cover_mime = mime;
        }
    }
}

void ReadId3v1(FILE* f, TrackMeta& meta, uint32_t file_size) {
    if (file_size < 128) {
        return;
    }
    uint8_t tag[128];
    if (fseek(f, file_size - 128, SEEK_SET) != 0 || fread(tag, 1, 128, f) != 128 ||
        memcmp(tag, "TAG", 3) != 0) {
        return;
    }
    meta.audio_end = file_size - 128;
    auto field = [&](int offset, std::string& out) {
        if (out.empty()) {
            out = id3::DecodeText(0, tag + offset, 30);
        }
    };
    field(3, meta.title);
    field(33, meta.artist);
    field(63, meta.album);
}

bool ProbeMp3(FILE* f, TrackMeta& meta) {
    // Search the first 64 KB of audio for two consecutive valid frames.
    constexpr size_t kWindow = 65536;
    std::vector<uint8_t> buf(kWindow);
    if (fseek(f, meta.audio_start, SEEK_SET) != 0) {
        return false;
    }
    size_t n = fread(buf.data(), 1, kWindow, f);
    for (size_t i = 0; i + 4 <= n; i++) {
        uint32_t sr, br;
        uint8_t ch;
        int spf;
        int len = id3::ParseFrameHeader(&buf[i], sr, br, ch, spf);
        if (len <= 0) {
            continue;
        }
        if (i + len + 4 <= n) {
            uint32_t sr2, br2;
            uint8_t ch2;
            int spf2;
            if (id3::ParseFrameHeader(&buf[i + len], sr2, br2, ch2, spf2) <= 0 || sr2 != sr) {
                continue;  // false sync
            }
        }
        meta.sample_rate = sr;
        meta.channels = ch;
        meta.bitrate = br;
        const uint32_t audio_bytes = meta.audio_end > meta.audio_start + i
                                         ? meta.audio_end - meta.audio_start - static_cast<uint32_t>(i)
                                         : 0;
        // Xing / Info (VBR) or VBRI frame count.
        const bool mpeg1 = spf == 1152;
        size_t side = mpeg1 ? (ch == 2 ? 32 : 17) : (ch == 2 ? 17 : 9);
        size_t x = i + 4 + side;
        uint32_t frames = 0;
        if (x + 12 <= n && (memcmp(&buf[x], "Xing", 4) == 0 || memcmp(&buf[x], "Info", 4) == 0)) {
            uint32_t flags = Be32(&buf[x + 4]);
            if (flags & 1) {
                frames = Be32(&buf[x + 8]);
            }
        } else if (i + 4 + 32 + 18 <= n && memcmp(&buf[i + 4 + 32], "VBRI", 4) == 0) {
            frames = Be32(&buf[i + 4 + 32 + 14]);
        }
        if (frames > 0 && sr > 0) {
            meta.duration_ms = static_cast<uint32_t>(static_cast<uint64_t>(frames) * spf * 1000 / sr);
            if (meta.duration_ms > 0) {
                meta.bitrate = static_cast<uint32_t>(static_cast<uint64_t>(audio_bytes) * 8000 /
                                                     meta.duration_ms);
            }
        } else if (br > 0) {
            meta.duration_ms = static_cast<uint32_t>(static_cast<uint64_t>(audio_bytes) * 8000 / br);
        }
        meta.audio_start += static_cast<uint32_t>(i);
        return true;
    }
    return false;
}

bool ProbeWav(FILE* f, TrackMeta& meta, uint32_t file_size) {
    uint8_t hdr[12];
    if (fseek(f, 0, SEEK_SET) != 0 || fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) != 0 ||
        memcmp(hdr + 8, "WAVE", 4) != 0) {
        return false;
    }
    bool have_fmt = false;
    uint32_t pos = 12;
    while (pos + 8 <= file_size) {
        uint8_t ch[8];
        if (fseek(f, pos, SEEK_SET) != 0 || fread(ch, 1, 8, f) != 8) {
            return false;
        }
        uint32_t size = Le32(ch + 4);
        if (memcmp(ch, "fmt ", 4) == 0 && size >= 16) {
            uint8_t fmt[16];
            if (fread(fmt, 1, 16, f) != 16) {
                return false;
            }
            uint16_t format = fmt[0] | (fmt[1] << 8);
            meta.channels = static_cast<uint8_t>(fmt[2] | (fmt[3] << 8));
            meta.sample_rate = Le32(fmt + 4);
            meta.wav_block_align = fmt[12] | (fmt[13] << 8);
            meta.wav_bits = fmt[14] | (fmt[15] << 8);
            have_fmt = format == 1 && meta.wav_bits == 16 && meta.channels >= 1 &&
                       meta.channels <= 2 && meta.sample_rate > 0;
        } else if (memcmp(ch, "data", 4) == 0) {
            if (!have_fmt) {
                return false;
            }
            meta.audio_start = pos + 8;
            meta.audio_end = std::min(file_size, pos + 8 + size);
            uint32_t byte_rate = meta.sample_rate * meta.channels * 2;
            meta.bitrate = byte_rate * 8;
            meta.duration_ms = static_cast<uint32_t>(
                static_cast<uint64_t>(meta.audio_end - meta.audio_start) * 1000 / byte_rate);
            meta.is_wav = true;
            return true;
        }
        pos += 8 + size + (size & 1);
    }
    return false;
}

}  // namespace

namespace id3 {

std::string DecodeText(uint8_t encoding, const uint8_t* data, size_t len) {
    std::string out;
    if (data == nullptr || len == 0) {
        return out;
    }
    if (encoding == 1 || encoding == 2) {  // UTF-16 (BOM) / UTF-16BE
        bool big_endian = encoding == 2;
        size_t i = 0;
        if (len >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
            big_endian = false;
            i = 2;
        } else if (len >= 2 && data[0] == 0xFE && data[1] == 0xFF) {
            big_endian = true;
            i = 2;
        }
        for (; i + 1 < len; i += 2) {
            uint32_t u = big_endian ? (data[i] << 8) | data[i + 1] : data[i] | (data[i + 1] << 8);
            if (u == 0) {
                break;
            }
            if (u >= 0xD800 && u < 0xDC00 && i + 3 < len) {
                uint32_t lo = big_endian ? (data[i + 2] << 8) | data[i + 3] : data[i + 2] | (data[i + 3] << 8);
                if (lo >= 0xDC00 && lo < 0xE000) {
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            AppendUtf8(out, u);
        }
    } else if (encoding == 3) {  // UTF-8
        size_t n = 0;
        while (n < len && data[n] != 0) {
            n++;
        }
        out.assign(reinterpret_cast<const char*>(data), n);
    } else {  // ISO-8859-1
        for (size_t i = 0; i < len && data[i] != 0; i++) {
            AppendUtf8(out, data[i]);
        }
    }
    return Trim(out);
}

int ParseFrameHeader(const uint8_t* h, uint32_t& sample_rate, uint32_t& bitrate, uint8_t& channels,
                     int& samples_per_frame) {
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) {
        return 0;
    }
    int version = (h[1] >> 3) & 3;  // 0: 2.5, 2: 2, 3: 1
    int layer = (h[1] >> 1) & 3;    // 1: layer III
    int br_idx = (h[2] >> 4) & 0xF;
    int sr_idx = (h[2] >> 2) & 3;
    int padding = (h[2] >> 1) & 1;
    if (version == 1 || layer != 1 || br_idx == 0 || br_idx == 15 || sr_idx == 3) {
        return 0;  // only Layer III, no free format
    }
    static const uint16_t kBrV1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const uint16_t kBrV2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const uint32_t kSr[3] = {44100, 48000, 32000};
    const bool v1 = version == 3;
    bitrate = static_cast<uint32_t>(v1 ? kBrV1[br_idx] : kBrV2[br_idx]) * 1000;
    sample_rate = kSr[sr_idx] >> (v1 ? 0 : (version == 2 ? 1 : 2));
    channels = ((h[3] >> 6) & 3) == 3 ? 1 : 2;
    samples_per_frame = v1 ? 1152 : 576;
    int coef = v1 ? 144 : 72;
    return static_cast<int>(coef * bitrate / sample_rate) + padding;
}

namespace {

// Leading track numbers: "01 ", "01. ", "01 - ", "1-", "07) ", "(07) ". A bare
// number + space only counts when zero-padded, so "50 Cent - X" survives.
std::string StripTrackNumber(const std::string& name) {
    size_t i = 0;
    bool paren = false;
    if (i < name.size() && name[i] == '(') {
        paren = true;
        i++;
    }
    size_t digits_start = i;
    while (i < name.size() && isdigit(static_cast<unsigned char>(name[i]))) {
        i++;
    }
    size_t digits = i - digits_start;
    if (digits == 0 || digits > 3 || i >= name.size()) {
        return name;
    }
    size_t rest = std::string::npos;
    if (paren) {
        if (name[i] == ')') {
            rest = i + 1;
        }
    } else if (name[i] == '.' || name[i] == ')' || name[i] == '-') {
        rest = i + 1;
    } else if (name[i] == ' ') {
        size_t j = i;
        while (j < name.size() && name[j] == ' ') {
            j++;
        }
        if (j < name.size() && name[j] == '-') {
            rest = j + 1;  // "01 - Artist - Title"
        } else if (name[digits_start] == '0') {
            rest = j;      // "01 Artist - Title"
        }
    }
    if (rest == std::string::npos) {
        return name;
    }
    std::string out = Trim(name.substr(rest));
    return out.empty() ? name : out;
}

}  // namespace

bool SplitArtistTitle(const std::string& text, std::string& artist, std::string& title) {
    // Spaced separators first (ASCII, en dash, em dash, "--", "~", "|"), then
    // unspaced dashes, then a lone hyphen.
    static const char* const kSpaced[] = {" - ", " \xE2\x80\x93 ", " \xE2\x80\x94 ", " -- ",
                                          " ~ ", " | ", " \xE2\x80\x90 "};
    static const char* const kTight[] = {"\xE2\x80\x93", "\xE2\x80\x94", " -", "- "};
    auto try_split = [&](const char* sep) {
        size_t pos = text.find(sep);
        if (pos == std::string::npos) {
            return false;
        }
        std::string a = Trim(text.substr(0, pos));
        std::string t = Trim(text.substr(pos + strlen(sep)));
        if (a.empty() || t.empty()) {
            return false;
        }
        artist = a;
        title = t;
        return true;
    };
    for (const char* sep : kSpaced) {
        if (try_split(sep)) {
            return true;
        }
    }
    for (const char* sep : kTight) {
        if (try_split(sep)) {
            return true;
        }
    }
    // "Artist-Title": only for a single hyphen in a name without spaces, so
    // titles like "Spider-Man Theme" are not split.
    size_t first = text.find('-');
    if (first != std::string::npos && text.find('-', first + 1) == std::string::npos &&
        text.find(' ') == std::string::npos) {
        return try_split("-");
    }
    return false;
}

void ParseFileName(const std::string& path, std::string& artist, std::string& title) {
    size_t slash = path.find_last_of('/');
    std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        name = name.substr(0, dot);
    }
    for (auto& c : name) {
        if (c == '_') {
            c = ' ';
        }
    }
    name = StripTrackNumber(Trim(name));
    artist.clear();
    if (!SplitArtistTitle(name, artist, title)) {
        title = name;
    }
}

std::string CleanTitleForSearch(const std::string& title) {
    // Drop "(Official Video)", "[MV]", "【Lyrics】"-style tails that stop LRCLIB matching.
    static const char* const kJunk[] = {"official", "video", "audio", "lyric", "mv",  "m/v",
                                        "hd",       "hq",    "4k",    "visualizer", "remaster",
                                        "explicit", "clean", "128k",  "320k", "kbps"};
    struct Pair {
        const char* open;
        const char* close;
    };
    static const Pair kPairs[] = {{"(", ")"}, {"[", "]"}, {"\xE3\x80\x90", "\xE3\x80\x91"}};
    std::string out = title;
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto& p : kPairs) {
            size_t open = out.find(p.open);
            while (open != std::string::npos) {
                size_t close = out.find(p.close, open + strlen(p.open));
                if (close == std::string::npos) {
                    break;
                }
                std::string inner = out.substr(open + strlen(p.open), close - open - strlen(p.open));
                std::string lower = inner;
                for (auto& c : lower) {
                    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                }
                bool junk = false;
                for (const char* word : kJunk) {
                    if (lower.find(word) != std::string::npos) {
                        junk = true;
                        break;
                    }
                }
                if (junk) {
                    out.erase(open, close + strlen(p.close) - open);
                    changed = true;
                    break;
                }
                open = out.find(p.open, close);
            }
        }
    }
    out = Trim(out);
    return out.empty() ? title : out;
}

bool ReadTrack(const std::string& path, TrackMeta& meta) {
    meta = TrackMeta{};
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size <= 0) {
        fclose(f);
        return false;
    }
    const uint32_t file_size = static_cast<uint32_t>(size);
    meta.audio_end = file_size;

    bool ok;
    if (EqualsNoCase(Extension(path), "wav")) {
        ok = ProbeWav(f, meta, file_size);
    } else {
        ReadId3v2(f, meta, file_size);
        ReadId3v1(f, meta, file_size);
        if (meta.audio_start >= meta.audio_end) {
            meta.audio_start = 0;
        }
        ok = ProbeMp3(f, meta);
    }
    fclose(f);

    // Fill what the tags left out:
    //  - no artist, but the title tag reads "Artist - Title" -> split it
    //  - otherwise take artist / title from "Artist - Title.mp3"
    std::string file_artist, file_title;
    ParseFileName(path, file_artist, file_title);
    if (meta.artist.empty()) {
        std::string a, t;
        if (!meta.title.empty() && SplitArtistTitle(meta.title, a, t)) {
            meta.artist = a;
            meta.title = t;
        } else {
            meta.artist = file_artist;
        }
    }
    if (meta.title.empty()) {
        meta.title = file_title;
    }
    return ok;
}

}  // namespace id3

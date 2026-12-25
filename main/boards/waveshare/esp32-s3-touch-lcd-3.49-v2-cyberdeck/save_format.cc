#include "save_format.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace save_format {

namespace {

struct Field {
    const char* key;
    int SettingsMirror::*member;
    int lo, hi;
};

constexpr Field kFields[] = {
    {"brightness", &SettingsMirror::brightness, 10, 100},
    {"volume", &SettingsMirror::volume, 0, 100},
    {"timeout_s", &SettingsMirror::timeout_s, 0, 60},
    {"dnd", &SettingsMirror::dnd, 0, 1},
    {"lock_voice", &SettingsMirror::lock_voice, 0, 1},
    {"mp3_repeat", &SettingsMirror::mp3_repeat, 0, 2},
    {"mp3_viz", &SettingsMirror::mp3_viz, 0, 2},
    {"affection", &SettingsMirror::affection, 0, 100},
};

bool ValidTimeout(int v) { return v == 0 || v == 15 || v == 30 || v == 60; }

bool ParseInt(const char* s, size_t n, int& out) {
    if (n == 0 || n > 9) {
        return false;
    }
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') {
        neg = true;
        i = 1;
        if (n == 1) {
            return false;
        }
    }
    long v = 0;
    for (; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    out = static_cast<int>(neg ? -v : v);
    return true;
}

void PutU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

uint32_t GetU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

}  // namespace

bool SettingsMirror::any() const {
    for (const Field& f : kFields) {
        if (this->*f.member >= 0) {
            return true;
        }
    }
    return false;
}

uint32_t Crc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

std::string FormatSettings(const SettingsMirror& s) {
    std::string out = "# Cyberdeck settings mirror (NVS cyberdeck_cfg). Restored when NVS is empty.\n";
    char line[48];
    for (const Field& f : kFields) {
        const int v = s.*f.member;
        if (v < 0) {
            continue;
        }
        snprintf(line, sizeof(line), "%s=%d\n", f.key, v);
        out += line;
    }
    const uint32_t crc = Crc32(reinterpret_cast<const uint8_t*>(out.data()), out.size());
    snprintf(line, sizeof(line), "crc=%08lx\n", static_cast<unsigned long>(crc));
    out += line;
    return out;
}

bool ParseSettings(const char* text, size_t len, SettingsMirror& out) {
    out = SettingsMirror{};
    if (text == nullptr) {
        return false;
    }
    // The crc line covers everything before it.
    size_t pos = 0;
    bool crc_ok = false;
    SettingsMirror tmp;
    while (pos < len) {
        size_t end = pos;
        while (end < len && text[end] != '\n') {
            end++;
        }
        size_t n = end - pos;
        const char* l = text + pos;
        if (n > 0 && l[n - 1] == '\r') {
            n--;
        }
        if (n >= 4 && memcmp(l, "crc=", 4) == 0) {
            if (n != 12) {
                return false;
            }
            char hex[9] = {};
            memcpy(hex, l + 4, 8);
            char* stop = nullptr;
            const unsigned long want = strtoul(hex, &stop, 16);
            if (stop != hex + 8) {
                return false;
            }
            crc_ok = Crc32(reinterpret_cast<const uint8_t*>(text), pos) == static_cast<uint32_t>(want);
            break;
        }
        if (n > 0 && l[0] != '#') {
            const char* eq = static_cast<const char*>(memchr(l, '=', n));
            if (eq != nullptr) {
                const size_t klen = static_cast<size_t>(eq - l);
                int v = 0;
                if (ParseInt(eq + 1, n - klen - 1, v)) {
                    for (const Field& f : kFields) {
                        if (strlen(f.key) == klen && memcmp(f.key, l, klen) == 0 && v >= f.lo && v <= f.hi &&
                            (f.member != &SettingsMirror::timeout_s || ValidTimeout(v))) {
                            tmp.*f.member = v;
                        }
                    }
                }
            }
        }
        pos = end + 1;
    }
    if (!crc_ok || !tmp.any()) {
        return false;
    }
    out = tmp;
    return true;
}

std::vector<uint8_t> FrameBlob(const void* payload, size_t len, uint32_t magic) {
    std::vector<uint8_t> out(kBlobHeader + len);
    PutU32(out.data(), magic);
    PutU32(out.data() + 4, static_cast<uint32_t>(len));
    PutU32(out.data() + 8, Crc32(static_cast<const uint8_t*>(payload), len));
    if (len > 0) {
        memcpy(out.data() + kBlobHeader, payload, len);
    }
    return out;
}

bool UnframeBlob(const uint8_t* data, size_t size, const uint8_t** payload, size_t* len, uint32_t magic) {
    if (data == nullptr || size < kBlobHeader || GetU32(data) != magic) {
        return false;
    }
    const uint32_t n = GetU32(data + 4);
    if (n == 0 || n > kMaxBlob || size != kBlobHeader + n ||
        Crc32(data + kBlobHeader, n) != GetU32(data + 8)) {
        return false;
    }
    *payload = data + kBlobHeader;
    *len = n;
    return true;
}

}  // namespace save_format

#include "save_file_io.h"

#include <cstdio>

#include <unistd.h>

namespace save_io {

namespace {

bool WithSuffix(char* buf, size_t cap, const char* path, const char* suffix) {
    if (path == nullptr || path[0] == 0) {
        return false;
    }
    const int n = snprintf(buf, cap, "%s%s", path, suffix);
    return n > 0 && static_cast<size_t>(n) < cap;
}

bool ReadOne(const char* p, size_t max_bytes, Validator valid, std::vector<uint8_t>& out) {
    FILE* f = fopen(p, "rb");
    if (f == nullptr) {
        return false;
    }
    out.clear();
    uint8_t buf[256];
    size_t n = 0;
    bool too_big = false;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (out.size() + n > max_bytes) {
            too_big = true;
            break;
        }
        out.insert(out.end(), buf, buf + n);
    }
    const bool io_error = ferror(f) != 0;
    fclose(f);
    if (too_big || io_error || out.empty() || (valid != nullptr && !valid(out.data(), out.size()))) {
        out.clear();
        return false;
    }
    return true;
}

bool Exists(const char* p) {
    FILE* f = fopen(p, "rb");
    if (f == nullptr) {
        return false;
    }
    fclose(f);
    return true;
}

}  // namespace

const char* SourceName(Source s) {
    switch (s) {
        case Source::kMain: return "file";
        case Source::kTmp: return ".tmp";
        case Source::kBak: return ".bak";
        default: return "none";
    }
}

bool ReadValid(const char* path, size_t max_bytes, Validator valid, std::vector<uint8_t>& out, Source* from) {
    out.clear();
    if (from != nullptr) {
        *from = Source::kNone;
    }
    char tmp[kPathCap];
    char bak[kPathCap];
    if (!WithSuffix(tmp, sizeof(tmp), path, ".tmp") || !WithSuffix(bak, sizeof(bak), path, ".bak")) {
        return false;
    }
    const char* const paths[3] = {path, tmp, bak};
    const Source sources[3] = {Source::kMain, Source::kTmp, Source::kBak};
    for (int i = 0; i < 3; i++) {
        if (ReadOne(paths[i], max_bytes, valid, out)) {
            if (from != nullptr) {
                *from = sources[i];
            }
            return true;
        }
    }
    return false;
}

WriteResult WriteReplace(const char* path, const void* data, size_t len, bool keep_bak) {
    char tmp[kPathCap];
    char bak[kPathCap];
    if (data == nullptr || len == 0 || !WithSuffix(tmp, sizeof(tmp), path, ".tmp") ||
        !WithSuffix(bak, sizeof(bak), path, ".bak")) {
        return WriteResult::kFailed;
    }
    FILE* f = fopen(tmp, "wb");
    if (f == nullptr) {
        return WriteResult::kFailed;
    }
    const bool ok = fwrite(data, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    if (!ok) {
        unlink(tmp);
        return WriteResult::kFailed;
    }
    bool backed_up = false;
    if (Exists(path)) {
        if (keep_bak) {
            unlink(bak);  // FAT rename() won't replace an existing file
            backed_up = rename(path, bak) == 0;
        }
        if (!backed_up) {
            unlink(path);
        }
    }
    if (rename(tmp, path) != 0) {
        return WriteResult::kFailed;  // the .tmp stays: ReadValid falls back to it
    }
    return backed_up ? WriteResult::kWrittenBak : WriteResult::kWritten;
}

}  // namespace save_io

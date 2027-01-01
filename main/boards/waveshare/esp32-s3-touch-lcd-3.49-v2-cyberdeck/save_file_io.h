#ifndef CYBERDECK_SAVE_FILE_IO_H
#define CYBERDECK_SAVE_FILE_IO_H

// File layer of the microSD save mirror (save_mirror.*): validated reads with a
// .tmp / .bak fallback and replace-with-backup writes. Plain stdio + POSIX
// (fsync / rename / unlink), no ESP-IDF, so it is host-tested
// (test_cyberdeck_save_guard.py) on real files.
//
//   <path>      the save
//   <path>.tmp  a write in progress (the rename after it didn't happen)
//   <path>.bak  the previous save: the file as it was when this boot first
//               replaced it (one generation, refreshed once per boot)

#include <cstddef>
#include <cstdint>
#include <vector>

namespace save_io {

constexpr size_t kPathCap = 64;

enum class Source : uint8_t { kNone = 0, kMain, kTmp, kBak };
const char* SourceName(Source s);

// Accepts a candidate file's bytes (CRC / format check of the caller).
using Validator = bool (*)(const uint8_t* data, size_t len);

// Reads <path>, then <path>.tmp, then <path>.bak, and returns the first one
// that is non-empty, at most `max_bytes` long and passes `valid` (nullptr:
// any). Never allocates more than `max_bytes`; false with `out` empty when
// none qualifies (missing folder / card included).
bool ReadValid(const char* path, size_t max_bytes, Validator valid, std::vector<uint8_t>& out,
               Source* from = nullptr);

enum class WriteResult : uint8_t { kFailed = 0, kWritten, kWrittenBak };

// Writes <path>.tmp, fsyncs it, then replaces <path>. With `keep_bak` and an
// existing <path>, that file becomes <path>.bak first (an older .bak is
// dropped); if that rename fails the old file is deleted as before. A failed
// .tmp write leaves <path> and <path>.bak untouched.
WriteResult WriteReplace(const char* path, const void* data, size_t len, bool keep_bak);

}  // namespace save_io

#endif  // CYBERDECK_SAVE_FILE_IO_H

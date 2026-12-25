#ifndef CYBERDECK_SAVE_FORMAT_H
#define CYBERDECK_SAVE_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// File formats of the microSD save mirror (/sdcard/save/, SaveMirror). Pure
// C++ (no ESP-IDF), host-tested by scripts/tests/test_cyberdeck_save_mirror.py.
//   settings.txt  key=value lines + a final crc=<8 hex> over every byte before
//                 that line; anything malformed / out of range is dropped
//   tama.sav      "TMSV" + u32 length + u32 CRC-32 + the raw PetState blob
//                 (exactly what NVS "tama"/"pet" holds; Engine::Load checks it)
//   rpg.sav       "RPSV" + u32 length + u32 CRC-32 + the rpg::SaveData blob
//                 (NVS "rpg"/"save"; rpg::ParseSave checks it, Phase 4A)
namespace save_format {

struct SettingsMirror {
    // -1: not present / invalid (the NVS value is kept)
    int brightness = -1;  // 10..100
    int volume = -1;      // 0..100
    int timeout_s = -1;   // 15 / 30 / 60 / 0 (never)
    int dnd = -1;         // 0 / 1
    int lock_voice = -1;  // 0 / 1
    int mp3_repeat = -1;  // 0..2
    int mp3_viz = -1;     // 0..2
    int affection = -1;   // 0..100
    bool any() const;
};

uint32_t Crc32(const uint8_t* data, size_t len);

std::string FormatSettings(const SettingsMirror& s);
// false: no valid crc line (torn / foreign file) or no valid key at all.
bool ParseSettings(const char* text, size_t len, SettingsMirror& out);

constexpr uint32_t kBlobMagic = 0x56534D54;  // "TMSV" little-endian
constexpr uint32_t kRpgBlobMagic = 0x56535052;  // "RPSV" little-endian
constexpr size_t kBlobHeader = 12;
constexpr size_t kMaxBlob = 4096;
std::vector<uint8_t> FrameBlob(const void* payload, size_t len, uint32_t magic = kBlobMagic);
// false: wrong magic, length or CRC. On success `payload` points into `data`.
bool UnframeBlob(const uint8_t* data, size_t size, const uint8_t** payload, size_t* len,
                 uint32_t magic = kBlobMagic);

}  // namespace save_format

#endif  // CYBERDECK_SAVE_FORMAT_H

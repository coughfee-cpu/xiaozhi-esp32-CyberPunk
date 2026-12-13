#ifndef CYBERDECK_ID3_READER_H
#define CYBERDECK_ID3_READER_H

#include <cstdint>
#include <string>

// Track metadata for the MP3 tab, read straight from the file (no extra RAM
// for the tag itself: frames are visited one by one with fseek).
//
// - ID3v2.2 / 2.3 / 2.4: TIT2/TT2 title, TPE1/TP1 artist, TALB/TAL album,
//   APIC/PIC cover (offset + length only; the picture is decoded later).
//   Text encodings: ISO-8859-1, UTF-16 (BOM), UTF-16BE, UTF-8 -> UTF-8.
// - ID3v1 (last 128 bytes, "TAG") fills any field ID3v2 did not.
// - Filename fallback: "Artist - Title.mp3", else the bare file name.
// - MP3 stream probe: first frame header (+ Xing/Info/VBRI frame count) for the
//   sample rate and duration; WAV: fmt/data chunks.
struct TrackMeta {
    std::string title;
    std::string artist;
    std::string album;

    // Embedded cover (APIC). cover_mime is "image/jpeg", "image/png" or "".
    uint32_t cover_offset = 0;
    uint32_t cover_length = 0;
    std::string cover_mime;

    // Audio payload [audio_start, audio_end) in the file (ID3 tags excluded).
    uint32_t audio_start = 0;
    uint32_t audio_end = 0;
    uint32_t duration_ms = 0;  // 0 if unknown
    uint32_t sample_rate = 0;
    uint8_t channels = 0;
    uint32_t bitrate = 0;      // bits per second (first frame / average)

    // WAV only
    bool is_wav = false;
    uint16_t wav_bits = 0;
    uint16_t wav_block_align = 0;
};

namespace id3 {

// Reads tags + stream info. Returns false if the file cannot be opened or is
// neither a playable MP3 nor a 16-bit PCM WAV.
bool ReadTrack(const std::string& path, TrackMeta& meta);

// "Artist - Title" (or just "Title") from a path; strips folders, extension,
// underscores and leading track numbers ("01 - ", "01. ", "01 ").
void ParseFileName(const std::string& path, std::string& artist, std::string& title);

// Splits "Artist - Title" on " - ", en/em dashes, " -- ", " ~ ", " | ", or a
// single unspaced hyphen. False (outputs untouched) if no separator is found.
bool SplitArtistTitle(const std::string& text, std::string& artist, std::string& title);

// Title for a lyrics lookup: drops "(Official Video)", "[MV]", "(Lyrics)",
// "(Remastered)"-style brackets.
std::string CleanTitleForSearch(const std::string& title);

// ISO-8859-1 / UTF-16LE/BE (with or without BOM) / UTF-8 -> UTF-8, trimmed.
std::string DecodeText(uint8_t encoding, const uint8_t* data, size_t len);

// Parses a 4-byte MPEG audio frame header. Returns frame length in bytes or 0.
int ParseFrameHeader(const uint8_t* h, uint32_t& sample_rate, uint32_t& bitrate,
                     uint8_t& channels, int& samples_per_frame);

}  // namespace id3

#endif  // CYBERDECK_ID3_READER_H

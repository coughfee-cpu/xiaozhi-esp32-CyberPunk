#ifndef CYBERDECK_LRC_H
#define CYBERDECK_LRC_H

#include <cstdint>
#include <string>
#include <vector>

// Lyrics for the MP3 tab: either time-synced LRC lines or plain text lines.
struct Lyrics {
    struct Line {
        uint32_t ms = 0;
        std::string text;
    };
    std::vector<Line> lines;  // sorted by ms when synced
    bool synced = false;
    bool instrumental = false;

    bool empty() const { return lines.empty() && !instrumental; }

    // Index of the line to highlight at `elapsed_ms` (-1 before the first
    // synced line). Plain lyrics scroll evenly over `duration_ms`.
    int LineAt(uint32_t elapsed_ms, uint32_t duration_ms) const;
};

namespace lrc {

// Parses LRC text. Lines may carry several "[mm:ss.xx]" stamps; "[offset:+/-ms]"
// is applied; ID tags ("[ar:...]", "[ti:...]") are skipped. Text without any
// time stamp becomes plain (unsynced) lyrics.
Lyrics Parse(const std::string& text);

// Plain lyrics: one Line per non-empty text line, unsynced.
Lyrics FromPlain(const std::string& text);

}  // namespace lrc

#endif  // CYBERDECK_LRC_H

#pragma once
// Speaker volume bookkeeping (PR #75, rule 63). Pure C++, host-tested by
// scripts/tests/test_cyberdeck_pr75.py.
//
// The live volume is the codec's (AudioCodec::output_volume_, NVS audio /
// output_volume, what the ES8311 plays at). cyberdeck_cfg/volume is only its
// copy for the microSD settings mirror. Every committed change goes through
// CyberdeckAudioCodec::SetOutputVolume, which records the reason, logs
// "Volume changed: old -> new (reason)" and bumps a generation the display
// polls: the SET slider and the cfg copy follow within one sleep check.
// Nothing on the Wi-Fi / offline path writes the volume.

#include <algorithm>
#include <cstdint>

namespace volumebook {

inline int Clamp(int v) { return std::clamp(v, 0, 100); }

// A committed change. reason == nullptr means the caller named none: the only
// such caller is the voice assistant's self.audio_speaker.set_volume tool.
inline const char* ReasonOr(const char* reason) {
    return reason != nullptr ? reason : "assistant self.audio_speaker.set_volume";
}

struct Book {
    int live = -1;         // the codec's value
    int copy = -1;         // cyberdeck_cfg/volume
    uint32_t gen = 0;      // bumped on every committed change
    uint32_t seen = 0;     // the display's last applied generation

    // A commit; returns true when the value changed (the caller logs it).
    bool Commit(int v) {
        v = Clamp(v);
        const bool changed = v != live;
        live = v;
        gen++;
        return changed;
    }
    // The display's poll: returns true when the SET slider must refresh; the
    // copy follows the live value (single source of truth).
    bool Sync() {
        if (seen == gen && copy == live) {
            return false;
        }
        seen = gen;
        copy = live;
        return true;
    }
};

}  // namespace volumebook

"""Host tests for PR #61 (HE-AAC radio shape lock, Huaiji replaced).

From the PR #60 COM3 log on 988 FM / Hitz FM: "AAC: decoder reports 0 Hz x1,
frame timing says 44100 Hz x1 (core 22050 Hz)". The esp_aac_dec build reports
nothing (0 Hz, 0 channels: the "x1" was the player's own default), so PR #60
took the 2048-value frames as mono at 44.1 kHz. With a stereo ADTS header that
is stereo at 22.05 kHz read as mono (the "ghastly" sound), and a decoder that
fills its info on some frames flipped the shape frame by frame (stutter).

- AacOutputShape treats 0 as "not reported", tries the ADTS channel count and
  accepts only core or 2 x core rates;
- AacShapeLock keeps one shape per stream (decoder report > frame timing;
  a stereo header with 2048 values is stereo at the core rate);
- the player logs the decided shape once per stream and counts underruns;
- Huaiji (never connected) is replaced by a plain MP3 Chinese-pop station.
"""

import re
import unittest
from pathlib import Path

from test_cyberdeck_pr60 import BOARD, board, compile_and_run


LOCK_TEST = r"""
#include <cassert>
#include <cstdio>
#include "stream_util.h"
using namespace stream_util;

int main() {
    // PR #60's case: decoder silent (0 Hz, 0 ch), stereo header, 2048 values.
    // Stereo at the 22.05 kHz core, not mono at 44.1 kHz.
    AdtsHeader st{22050, 2, 180, 1};
    PcmShape s = AacOutputShape(0, 0, 2048, st);
    assert(s.rate == 22050 && s.channels == 2 && s.corrected);
    // Stereo header + 4096 values = SBR stereo at 44.1 kHz.
    s = AacOutputShape(0, 0, 4096, st);
    assert(s.rate == 44100 && s.channels == 2);
    // Mono header + 2048 values = SBR mono at 44.1 kHz.
    AdtsHeader mo{22050, 1, 150, 1};
    s = AacOutputShape(0, 0, 2048, mo);
    assert(s.rate == 44100 && s.channels == 1);
    // Mono header + 4096 values = HE-AAC v2 (PS) stereo at 44.1 kHz.
    s = AacOutputShape(0, 0, 4096, mo);
    assert(s.rate == 44100 && s.channels == 2);
    // Mono header + 1024 values = plain mono at the core rate.
    s = AacOutputShape(0, 0, 1024, mo);
    assert(s.rate == 22050 && s.channels == 1);
    // Every answer plays one frame in exactly 1024 / core seconds.
    for (int core : {22050, 24000, 32000, 44100, 48000}) {
        for (int hch : {1, 2}) {
            for (size_t values : {1024u, 2048u, 4096u}) {
                AdtsHeader x{core, hch, 100, 1};
                PcmShape t = AacOutputShape(0, 0, values, x);
                const double secs = static_cast<double>(values) / t.channels / t.rate;
                assert(secs > 1024.0 / core * 0.999 && secs < 1024.0 / core * 1.001);
                assert(t.rate == core || t.rate == 2 * core);
            }
        }
    }

    // Lock, decoder silent, stereo header: 22.05 kHz x2, locked after 8 frames.
    {
        AacShapeLock lock;
        for (int f = 0; f < 40; f++) {
            PcmShape t = lock.Feed(0, 0, 2048, st);
            assert(t.rate == 22050 && t.channels == 2);
            assert(lock.locked() == (f + 1 >= AacShapeLock::kLockFrames));
        }
        assert(lock.ambiguous() && lock.changes() == 0);
    }
    // A decoder that reports on every other frame: its shape is kept for the
    // silent ones too (PR #60 could flip shape per frame).
    {
        AacShapeLock lock;
        for (int f = 0; f < 30; f++) {
            const bool says = (f % 2) == 1;
            PcmShape t = lock.Feed(says ? 44100 : 0, says ? 1 : 0, 2048, st);
            if (f >= 1) assert(t.rate == 44100 && t.channels == 1);
        }
        assert(lock.locked() && lock.changes() == 0);
    }
    // Frame sizes that wobble (a short first frame, SBR starting late) never
    // move a locked shape; a real change needs kChangeFrames frames in a row.
    {
        AacShapeLock lock;
        for (int f = 0; f < 10; f++) lock.Feed(0, 0, 2048, mo);  // 44.1 kHz mono
        assert(lock.locked());
        for (int f = 0; f < 5; f++) {
            PcmShape t = lock.Feed(0, 0, 1024, mo);  // core-only frames for a moment
            assert(t.rate == 44100 && t.channels == 1);
        }
        PcmShape t;
        for (int f = 0; f < AacShapeLock::kChangeFrames; f++) t = lock.Feed(0, 0, 1024, mo);
        assert(t.rate == 22050 && lock.changes() == 1);
        lock.Reset();
        assert(!lock.locked() && lock.changes() == 0 && !lock.ambiguous());
    }
    // Unusable frames (no core rate) keep the current shape.
    {
        AacShapeLock lock;
        for (int f = 0; f < 10; f++) lock.Feed(0, 0, 2048, mo);
        PcmShape t = lock.Feed(0, 0, 2048, AdtsHeader{});
        assert(t.rate == 44100);
    }
    std::puts("ok");
    return 0;
}
"""


class AacShapeLockTest(unittest.TestCase):
    def test_shape_lock(self):
        self.assertIn("ok", compile_and_run(LOCK_TEST, ["stream_util.cc"]))

    def test_player_wiring(self):
        src = board("music_player.cc")
        h = board("music_player.h")
        self.assertIn("stream_util::AacShapeLock aac_shape_;", h)
        self.assertIn('#include "stream_util.h"', h)
        dec = src[src.index("aac_shape_.Feed("):]
        # Raw decoder values (0 = not reported), never max(ch, 1).
        self.assertIn("aac_shape_.Feed(static_cast<int>(info.sample_rate), info.channel,", src)
        self.assertIn("aac_shape_.locked() && !aac_shape_logged_", dec[:400])
        self.assertIn("SBR %s, PS %s", dec[:1500])
        self.assertIn("frame.decoded_size / (sizeof(int16_t) * ch)", dec[:3000])
        # One shape per stream: reset with the stream, underruns counted and logged.
        self.assertIn("aac_shape_.Reset();", src)
        self.assertIn("stream_underruns_ = 0;", src)
        self.assertIn("stream_underruns_++;", src)
        self.assertIn("underruns %d", src)
        # PR #60's per-frame warning is gone.
        self.assertNotIn("frame timing says", src)

    def test_codec_rate_unchanged(self):
        # Still one 24 kHz mono codec path: the resampler takes src_rate_.
        src = board("music_player.cc")
        self.assertIn("cfg.src_rate = src_rate_;", src)
        self.assertIn("cfg.channel = 1;", src)


class StationTest(unittest.TestCase):
    def test_huaiji_replaced(self):
        util = board("stream_util.cc")
        self.assertNotIn("qingting", util)
        self.assertNotIn('"Huaiji', util)
        self.assertIn(
            '{"UFM 100.3", "Singapore", "music mandarin cpop chinese", '
            '"https://playerservices.streamtheworld.com/api/livestream-redirect/UFM_1003_SC", "UFM 1003", "SG"},',
            util,
        )
        table = util[util.index("const Station kStations[] = {"):util.index("const int kStationCount")]
        self.assertEqual(len(re.findall(r'^\s*\{"', table, re.M)), 21)
        # The PR #60 plain-HTTP retry stays (generic, any live HTTPS station).
        self.assertIn("PlainHttpFallback(url)", board("net_stream.cc"))


if __name__ == "__main__":
    unittest.main()

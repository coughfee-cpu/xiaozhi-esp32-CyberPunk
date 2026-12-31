"""Host tests for PR #62 (calm plain-MP3 stations, stream freeze guard).

From the PR #61 board test: 988 FM / Hitz FM / Fly FM still stuttered and Hitz /
Fly FM froze the deck; UFM 100.3 (plain MP3) played cleanly.

- the HE-AAC presets (988 FM, Hitz, Fly FM, ICRT) are replaced by plain MP3
  calm / sad / soothing stations (Chinese + English), UFM 100.3 kept, 21 rows;
- DecodeGuard: the stream decoder (core 1, prio 6, above LVGL) yields one tick
  per 50 ms of decoding without a wait, and a stream that decodes slower than
  real time, yields no audio, or never delivers a body is stopped cleanly.
"""

import re
import unittest

from test_cyberdeck_pr60 import board, compile_and_run


GUARD_TEST = r"""
#include <cassert>
#include <cstdio>
#include "stream_util.h"
using namespace stream_util;
using F = DecodeGuard::Fault;

int main() {
    const int64_t ms = 1000;
    // Healthy MP3: decodes ~25 ms of audio in ~2 ms, then blocks on a full ring.
    DecodeGuard g;
    g.Reset(0);
    int64_t t = 0;
    for (int i = 0; i < 20000; i++) {
        assert(g.OnPump(t + 2 * ms, 2 * ms, 26 * ms) == F::kNone);
        t += 26 * ms;  // the rest of the time it waits for the writer
        g.OnBlocked(t);
    }
    // A busy streak without waits asks for a yield after 50 ms, not before.
    g.OnBlocked(t);
    assert(!g.ShouldYield(t + 49 * ms));
    assert(g.ShouldYield(t + 50 * ms));

    // Initial fill: busy all the time but far faster than real time -> fine.
    g.Reset(0);
    t = 0;
    for (int i = 0; i < 2000; i++) {
        t += 5 * ms;
        assert(g.OnPump(t, 5 * ms, 26 * ms) == F::kNone);
    }

    // Slower than real time (HE-AAC on the board): busy, 60 % of real time.
    g.Reset(0);
    t = 0;
    F f = F::kNone;
    int64_t when = -1;
    for (int i = 0; i < 1000 && f == F::kNone; i++) {
        t += 40 * ms;
        f = g.OnPump(t, 40 * ms, 24 * ms);
        if (f != F::kNone) when = t;
    }
    assert(f == F::kTooSlow);
    assert(when >= 2 * DecodeGuard::kWindowUs && when < 3 * DecodeGuard::kWindowUs);

    // Network starvation is a wait, not slowness: few pumps, little busy time.
    g.Reset(0);
    t = 0;
    for (int i = 0; i < 100; i++) {
        t += 300 * ms;  // buffering
        assert(g.OnPump(t + ms, ms, i % 3 ? 26 * ms : 0) == F::kNone);
    }

    // Bad frames only: no audio for 8 s of continuous decode attempts.
    g.Reset(0);
    t = 0;
    f = F::kNone;
    when = -1;
    for (int i = 0; i < 100000 && f == F::kNone; i++) {
        t += 10 * ms;
        f = g.OnPump(t, 10 * ms, 0);
        if (f != F::kNone) when = t;
    }
    assert(f == F::kNoAudio || f == F::kTooSlow);
    assert(when <= DecodeGuard::kNoAudioUs + DecodeGuard::kWindowUs);
    // ... but a long pause with a handful of empty pumps never counts.
    g.Reset(0);
    for (int i = 1; i <= 50; i++) {
        assert(g.OnPump(i * 1000 * ms, ms, 0) == F::kNone);
    }

    // Open cap: 20 s without an audio body.
    g.Reset(5 * ms);
    assert(!g.OpenExpired(5 * ms + DecodeGuard::kOpenCapUs - 1));
    assert(g.OpenExpired(5 * ms + DecodeGuard::kOpenCapUs));

    g.CountYield();
    assert(g.yields() == 1);
    g.Reset(0);
    assert(g.yields() == 0);
    assert(DecodeFaultText(F::kNone)[0] == '\0');
    assert(DecodeFaultText(F::kTooSlow)[0] != '\0');
    std::puts("ok");
    return 0;
}
"""


class GuardTest(unittest.TestCase):
    def test_decode_guard(self):
        self.assertIn("ok", compile_and_run(GUARD_TEST, ["stream_util.cc"]))

    def test_player_wiring(self):
        src = board("music_player.cc")
        loop = src[src.index("void MusicPlayer::PlayerTask()"):src.index("bool MusicPlayer::StreamGate()")]
        self.assertIn("decode_guard_.ShouldYield(t0)", loop)
        self.assertIn("vTaskDelay(Ticks(10));", loop)  # >= 1 tick, rule 11
        self.assertIn("decode_guard_.OnPump(t1, t1 - t0, pump_audio_us_)", loop)
        self.assertIn("SetStreamError(stream_util::DecodeFaultText(fault));", loop)
        self.assertIn("draining_ = true;", loop)
        gate = src[src.index("bool MusicPlayer::StreamGate()"):]
        self.assertIn("decode_guard_.OpenExpired(esp_timer_get_time())", gate[:3000])
        self.assertIn("decode_guard_.Reset(esp_timer_get_time());", src)
        self.assertIn("pump_audio_us_ += static_cast<int64_t>(samples) * 1000000 / src_rate_;", src)
        # Only the decoder task yields; the writer's wait contract is untouched.
        writer = src[src.index("void MusicPlayer::WriterTask()"):src.index("void MusicPlayer::WriterTask()") + 6000]
        self.assertNotIn("decode_guard_", writer)
        self.assertIn("portMAX_DELAY", writer)


class StationTest(unittest.TestCase):
    def table(self):
        util = board("stream_util.cc")
        return util[util.index("const Station kStations[] = {"):util.index("const int kStationCount")]

    def test_aac_presets_replaced(self):
        table = self.table()
        for gone in ('"Hitz"', '"988 FM"', '"Fly FM"', '"ICRT"', "revma"):
            self.assertNotIn(gone, table)
        self.assertEqual(len(re.findall(r'^\s*\{"', table, re.M)), 21)
        self.assertIn('"https://playerservices.streamtheworld.com/api/livestream-redirect/UFM_1003_SC"', table)

    def test_new_stations_are_direct_mp3(self):
        table = self.table()
        for url in (
            "https://drive.uber.radio/uber/lrmandopop/icecast.audio",
            "https://drive.uber.radio/uber/lrcantopop/icecast.audio",
            "http://ice1.somafm.com/lush-128-mp3",
            "http://ice1.somafm.com/folkfwd-128-mp3",
        ):
            self.assertIn(f'"{url}"', table)
        self.assertNotIn(".aac", table)
        self.assertNotIn("m3u8", table)


if __name__ == "__main__":
    unittest.main()

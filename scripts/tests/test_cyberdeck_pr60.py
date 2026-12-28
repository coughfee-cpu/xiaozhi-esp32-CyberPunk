"""Host tests for PR #60 (TAMA shots, online music routing, SD music hold,
HE-AAC radio speed, Huaiji FM connect).

- TAMA: every attacker (pet, foe 1, 2v2 ally, foe 2) fires its folder's shot A
  (pack shot / shot.bin / shot1.bin) and B (shot2.bin) from its own cache slot
  in SPAR / wild, ADVENTURE and COLOSSEUM, falling back to the fx icon, then
  the procedural orb;
- online music: self.audio.play_music is registered only with a Music API, so
  online requests reach the voice server's own music service again; no more
  blanket microSD fallback; self.music.play is the microSD library;
- SD music no longer sits on HOLD: VOICE after Anya's reply on the MP3 tab:
  the wake word rests while the reply drains, the idle visualizer steps once
  a second, and an idle drain hold is capped at 6 s;
- HE-AAC radio: the PCM's real rate / channels come from the ADTS frame
  timing (half speed, an octave low, before);
- HTTPS radio that fails to connect retries once over plain HTTP.
"""

import re
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"


def board(name):
    return (BOARD / name).read_text(encoding="utf-8")


def body(text, start):
    i = text.index(start)
    j = text.index("{", i)
    depth = 0
    for k in range(j, len(text)):
        if text[k] == "{":
            depth += 1
        elif text[k] == "}":
            depth -= 1
            if depth == 0:
                return text[j:k + 1]
    raise AssertionError("unbalanced: " + start)


def compile_and_run(source, extra=()):
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        exe = Path(tmp) / "t"
        src.write_text(source, encoding="utf-8")
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src)]
        cmd += [str(BOARD / f) for f in extra] + ["-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


AAC_TEST = r"""
#include <cassert>
#include <cstdio>
#include <vector>
#include "stream_util.h"
using namespace stream_util;

// ADTS header: MPEG-4, no CRC, AAC LC object, `sf` index, `ch`, `len` bytes, `blocks`.
static std::vector<uint8_t> Adts(int sf, int ch, int len, int blocks = 1) {
    std::vector<uint8_t> h(7);
    h[0] = 0xFF;
    h[1] = 0xF1;
    h[2] = static_cast<uint8_t>((1 << 6) | (sf << 2) | ((ch >> 2) & 1));
    h[3] = static_cast<uint8_t>(((ch & 3) << 6) | ((len >> 11) & 3));
    h[4] = static_cast<uint8_t>((len >> 3) & 0xFF);
    h[5] = static_cast<uint8_t>(((len & 7) << 5) | 0x1F);
    h[6] = static_cast<uint8_t>(0xFC | ((blocks - 1) & 3));
    h.resize(len, 0x00);
    return h;
}

int main() {
    // Header parsing.
    AdtsHeader h;
    auto f = Adts(6, 1, 200);                 // 24 kHz core, mono
    assert(ParseAdts(f.data(), f.size(), h));
    assert(h.core_rate == 24000 && h.channels == 1 && h.frame_len == 200 && h.blocks == 1);
    f = Adts(3, 2, 300, 2);                   // 48 kHz, stereo, 2 blocks
    assert(ParseAdts(f.data(), f.size(), h) && h.core_rate == 48000 && h.channels == 2 && h.blocks == 2);
    const uint8_t mp3[] = {0xFF, 0xFB, 0x90, 0x64, 0, 0, 0};
    assert(!ParseAdts(mp3, sizeof(mp3), h));  // layer bits: MP3, not ADTS
    const uint8_t bad_sf[] = {0xFF, 0xF1, 0x7C, 0x80, 0x20, 0x1F, 0xFC};
    assert(!ParseAdts(bad_sf, sizeof(bad_sf), h));

    // FindAdts skips junk in front of the frame the decoder consumed.
    std::vector<uint8_t> buf = {0x00, 0x12, 0xFF};
    auto fr = Adts(4, 2, 180);
    buf.insert(buf.end(), fr.begin(), fr.end());
    assert(FindAdts(buf.data(), buf.size(), h) && h.core_rate == 44100 && h.frame_len == 180);
    assert(!FindAdts(buf.data(), 50, h));     // the frame does not fit in what was consumed

    // Consistent decoder info is kept (AAC-LC 44.1 kHz stereo).
    AdtsHeader lc{44100, 2, 400, 1};
    PcmShape s = AacOutputShape(44100, 2, 2048, lc);
    assert(s.rate == 44100 && s.channels == 2 && !s.corrected);
    // HE-AAC (SBR): decoder reports the 24 kHz core but wrote 2048 samples/ch:
    // really 48 kHz (half speed before).
    AdtsHeader he{24000, 2, 200, 1};
    s = AacOutputShape(24000, 2, 4096, he);
    assert(s.rate == 48000 && s.channels == 2 && s.corrected);
    // HE-AAC v2 (PS): mono header and reported mono, but stereo PCM at 44.1 kHz.
    AdtsHeader ps{22050, 1, 150, 1};
    s = AacOutputShape(44100, 1, 4096, ps);
    assert(s.rate == 44100 && s.channels == 2 && s.corrected);
    // SBR mono: 2048 values over a 24 kHz core frame = 48 kHz mono.
    s = AacOutputShape(24000, 1, 2048, he);
    assert(s.rate == 48000 && s.channels == 1);
    // Every corrected shape plays one frame in exactly 1024 / core seconds.
    for (int core : {22050, 24000, 32000, 44100, 48000}) {
        for (int ch : {1, 2}) {
            for (int mult : {1, 2}) {
                AdtsHeader x{core, ch, 100, 1};
                size_t samples = static_cast<size_t>(1024 * mult * ch);
                PcmShape t = AacOutputShape(core, 1, samples, x);
                const double secs = static_cast<double>(samples) / t.channels / t.rate;
                const double want = 1024.0 / core;
                assert(secs > want * 0.999 && secs < want * 1.001);
            }
        }
    }
    // Nothing to go on: unchanged.
    s = AacOutputShape(48000, 2, 0, he);
    assert(s.rate == 48000 && !s.corrected);
    s = AacOutputShape(48000, 2, 4096, AdtsHeader{});
    assert(s.rate == 48000 && !s.corrected);

    // Plain HTTP fallback (PR #60, Huaiji): https only, same path.
    assert(PlainHttpFallback("https://a.example/live/1/64k.mp3") == "http://a.example/live/1/64k.mp3");
    assert(PlainHttpFallback("HTTPS://a.example/x") == "http://a.example/x");
    assert(PlainHttpFallback("http://a.example/x").empty());
    assert(PlainHttpFallback("https://").empty());
    std::puts("ok");
    return 0;
}
"""

SLOT_TEST = r"""
#include <cassert>
#include "tama_vs_flow.h"
int main() {
    static_assert(tama::vs::ShotSlotOf(tama::vs::kPet) == 0);
    static_assert(tama::vs::ShotSlotOf(tama::vs::kFoe1) == 1);
    static_assert(tama::vs::ShotSlotOf(tama::vs::kAlly) == 2);
    static_assert(tama::vs::ShotSlotOf(tama::vs::kFoe2) == 3);
    return 0;
}
"""


class AacShapeTest(unittest.TestCase):
    def test_adts_shape_and_fallback(self):
        self.assertIn("ok", compile_and_run(AAC_TEST, ["stream_util.cc"]))

    def test_decoder_uses_shape(self):
        src = board("music_player.cc")
        self.assertIn("stream_util::FindAdts(frame_start, raw.consumed, adts)", src)
        self.assertIn("stream_util::AacOutputShape(", src)
        self.assertIn("src_rate_ = static_cast<uint32_t>(rate);", src)
        # The downmix uses the corrected channel count.
        dec = src[src.index("stream_util::AacOutputShape("):]
        self.assertIn("frame.decoded_size / (sizeof(int16_t) * ch)", dec[:2000])

    def test_plain_http_retry(self):
        src = board("net_stream.cc")
        fn = body(src, "bool OpenAudio(")
        self.assertIn("PlainHttpFallback(url)", fn)
        self.assertIn("s.live && !tried_plain", fn)
        self.assertIn("kAudioOpenTimeoutMs", fn)
        self.assertIn("constexpr int kAudioOpenTimeoutMs = 10000;", src)
        # The Huaiji entry keeps its (Radio Browser checked) URL: list unchanged in size.
        util = board("stream_util.cc")
        self.assertIn("https://lhttp.qingting.fm/live/4804/64k.mp3", util)


class TamaShotTest(unittest.TestCase):
    def test_slot_map(self):
        compile_and_run(SLOT_TEST)

    def test_cache_shot_only_slots(self):
        h = board("tama_cache.h")
        self.assertIn("static constexpr int kSpriteSlots = 4;", h)
        self.assertIn("static constexpr int kFrameSlots = 2;", h)
        self.assertIn("sprite_want_[kSpriteSlots] = {-1, -1, -1, -1};", h)
        src = board("tama_cache.cc")
        load = body(src, "void TamaCache::LoadSprites()")
        self.assertIn('{"shot.bin", "shot1.bin"}', load)
        self.assertLess(load.index('"shot.bin"'), load.index('"shot1.bin"'))
        self.assertIn('"/%s/shot2.bin"', load)
        self.assertIn("frames && sprites_[slot] == nullptr", load)  # no frame buffer for slots 2 / 3
        pack = body(src, "bool TamaCache::LoadPack(")
        self.assertIn("fseek(", pack)
        state = body(src, "assets::LoadState TamaCache::sprite_state(")
        self.assertIn("slot >= kFrameSlots", state)

    def test_every_attacker_uses_its_slot(self):
        src = board("tama_page.cc")
        draw = src[src.index("// Projectiles of the volley in flight"):]
        draw = draw[:draw.index("FillCircle(frame_, x, y, v.crit ? 3 : 2, 0xFFFF);")]
        self.assertIn("const int slot = vs::ShotSlotOf(v.from);", draw)
        self.assertIn("TamaCache::GetInstance().shot(slot, who)", draw)
        self.assertIn("TamaCache::GetInstance().shot2(slot, who)", draw)
        self.assertNotIn(": nullptr;\n        // A DOUBLE", draw)  # no orb-only branch for the 2v2 extras
        self.assertIn("vs::UsesShotB(v, k, shot_b != nullptr)", draw)
        self.assertIn("ProjectileFlip(kShotArtFacesLeft, tx - x0)", draw)  # facing unchanged
        self.assertEqual(src.count("WarmTagShots();"), 3)
        warm = body(src, "void TamaPage::WarmTagShots()")
        self.assertIn("kSlotAlly, bally_", warm)
        self.assertIn("kSlotFoe2, bfoe2_", warm)


class MusicRoutingTest(unittest.TestCase):
    def test_play_music_only_with_api(self):
        src = board("cyberdeck_board.cc")
        fn = body(src, "__attribute__((noinline)) void RegisterAudioTools()")
        self.assertIn("play_music_registered_ = OnlineAudio::GetInstance().music_api_configured();", fn)
        block = fn[fn.index("if (play_music_registered_) {"):fn.index('"self.audio.set_music_api"')]
        self.assertIn('"self.audio.play_music"', block)
        self.assertIn("PlayMusic(", block)
        self.assertNotIn("PlaySdMusic", block)  # no blanket microSD fallback
        self.assertIn("ONLINE", block)
        play = src[src.index('"self.music.play"'):]
        play = play[:play.index("mcp.AddTool(")]
        self.assertIn("microSD", play)
        self.assertIn("unless the user asks", play)
        self.assertIn("PlaySdMusic(", play)

    def test_dj_still_gone(self):
        for name in ("cyberdeck_board.cc", "online_audio.cc"):
            self.assertNotIn("start_dj_session", board(name))


class HoldVoiceTest(unittest.TestCase):
    def test_wake_word_rests_while_reply_drains(self):
        src = board("music_player.cc")
        writer = body(src, "void MusicPlayer::WriterTask()")
        self.assertIn("SuppressWakeWord(playing && (!hold || Application::GetInstance().GetDeviceState() == "
                      "kDeviceStateIdle));", writer)
        # Rule 10 / PR #51: the writer still blocks forever when stopped, polls only while held.
        self.assertIn("ulTaskNotifyTake(pdTRUE, hold ? Ticks(kHoldPollMs) : portMAX_DELAY);", writer)

    def test_drain_hold_cap(self):
        src = board("music_player.cc")
        fn = body(src, "bool MusicPlayer::ShouldHold()")
        self.assertIn("kDrainHoldCapUs", fn)
        self.assertIn("drain_since_us_ = 0;", fn)
        self.assertLess(fn.index("SdVoice::GetInstance().IsPlaying()"), fn.index("kDrainHoldCapUs"))
        self.assertIn("kDrainHoldCapUs = 6000000", board("music_player.h"))
        # Voice sessions still hold with no cap.
        self.assertIn("case kDeviceStateSpeaking:", fn)

    def test_idle_visualizer_throttled(self):
        src = board("mp3_page.cc")
        tick = body(src, "void Mp3Page::Tick(uint32_t dt_ms)")
        self.assertIn("idle_viz_ms_ < kIdleVizMs", tick)
        self.assertIn("kIdleVizMs = 1000", board("mp3_page.h"))


if __name__ == "__main__":
    unittest.main()

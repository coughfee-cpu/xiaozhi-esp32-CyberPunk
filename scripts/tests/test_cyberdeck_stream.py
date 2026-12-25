"""Host tests for the Cyberdeck online-audio helpers (stream_util.*): URLs,
stream format sniffing, ICY metadata, playlists, the podcast RSS scanner, radio
station matching, Music API request URLs and the DJ cue text."""

import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

STREAM_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include "stream_util.h"
using namespace stream_util;

static std::vector<uint8_t> IcyStream(uint32_t metaint, const std::string& audio,
                                      const std::vector<std::string>& metas) {
    std::vector<uint8_t> out;
    size_t m = 0;
    for (size_t i = 0; i < audio.size(); i += metaint) {
        size_t n = std::min<size_t>(metaint, audio.size() - i);
        out.insert(out.end(), audio.begin() + i, audio.begin() + i + n);
        if (n < metaint) break;
        std::string meta = m < metas.size() ? metas[m++] : "";
        size_t blocks = (meta.size() + 15) / 16;
        out.push_back(static_cast<uint8_t>(blocks));
        meta.resize(blocks * 16, '\0');
        out.insert(out.end(), meta.begin(), meta.end());
    }
    return out;
}

int main() {
    // URLs
    assert(UrlEncode("a b&c/中") == "a%20b%26c%2F%E4%B8%AD");
    assert(ResolveUrl("http://h.com/a/b.pls", "c.mp3") == "http://h.com/a/c.mp3");
    assert(ResolveUrl("http://h.com/a/b", "/x") == "http://h.com/x");
    assert(ResolveUrl("https://h.com/a", "//cdn.net/s") == "https://cdn.net/s");
    assert(ResolveUrl("https://h.com/a", "http://o/x") == "http://o/x");
    assert(HostOf("https://user@Ex.com:8443/p?q") == "Ex.com:8443");
    assert(DecodeXmlText("a &amp; b &#39;c&#39; &lt;<![CDATA[x&y]]>") == "a & b 'c' <x&y");

    // Formats
    assert(FormatFromContentType("audio/mpeg") == Format::kMp3);
    assert(FormatFromContentType("audio/aacp; charset=x") == Format::kAac);
    assert(FormatFromContentType("audio/x-mpegurl") == Format::kPlaylist ||
           FormatFromContentType("audio/x-mpegurl") == Format::kHls);
    assert(FormatFromUrl("http://h/s.pls?x=1") == Format::kPlaylist);
    assert(FormatFromUrl("http://h/live.m3u8") == Format::kHls);
    const uint8_t id3[] = {'I', 'D', '3', 4, 0, 0, 0, 0, 1, 0, 0xFF, 0xFB};
    assert(Id3v2Size(id3, sizeof(id3)) == 10 + 128);
    assert(SniffFormat(id3, sizeof(id3)) == Format::kMp3);
    const uint8_t mp3[] = {0x00, 0xFF, 0xFB, 0x90, 0x00};
    assert(SniffFormat(mp3, sizeof(mp3)) == Format::kMp3);
    const uint8_t adts[] = {0xFF, 0xF1, 0x50, 0x80, 0x00};
    assert(SniffFormat(adts, sizeof(adts)) == Format::kAac);
    const char* html = "<!DOCTYPE html>";
    assert(SniffFormat(reinterpret_cast<const uint8_t*>(html), strlen(html)) == Format::kUnsupported);
    const char* blanks = "\r\n\r\n\r\n\r\n";
    assert(SniffFormat(reinterpret_cast<const uint8_t*>(blanks), 8) == Format::kUnknown);
    const char* hls = "#EXTM3U\n#EXT-X-VERSION:3\nseg.ts\n";
    assert(SniffFormat(reinterpret_cast<const uint8_t*>(hls), strlen(hls)) == Format::kHls);
    assert(FirstPlaylistUrl("[playlist]\nNumberOfEntries=1\nFile1=http://s.net:8000/live\n") ==
           "http://s.net:8000/live");
    assert(FirstPlaylistUrl("#EXTM3U\n#EXTINF:-1,X\r\nhttps://a/b.mp3\r\n") == "https://a/b.mp3");
    assert(FirstPlaylistUrl(hls).empty());

    // ICY: every chunk split gives the same audio and title.
    std::string audio;
    for (int i = 0; i < 1000; i++) audio.push_back(static_cast<char>('a' + i % 26));
    auto icy = IcyStream(100, audio,
                         {"StreamTitle='Daft Punk - Veridis Quo';", "", "StreamTitle='It''s - Me';StreamUrl='';"});
    for (size_t chunk : {1u, 3u, 7u, 100u, 101u, 117u, 4096u}) {
        IcyDemux d(100);
        std::string got;
        std::vector<uint8_t> buf(icy);
        for (size_t i = 0; i < buf.size(); i += chunk) {
            size_t n = std::min(chunk, buf.size() - i);
            size_t a = d.Process(buf.data() + i, n);
            got.append(reinterpret_cast<char*>(buf.data() + i), a);
            if (got.size() == 200) assert(d.title() == "Daft Punk - Veridis Quo");
        }
        assert(got == audio);
        assert(d.title() == "It''s - Me");
        assert(d.version() == 2);
    }
    std::string ar, ti;
    assert(SplitArtistTitle("Daft Punk - Veridis Quo", ar, ti) && ar == "Daft Punk" && ti == "Veridis Quo");
    assert(!SplitArtistTitle("Just a show", ar, ti) && ar.empty() && ti == "Just a show");
    assert(ParseStreamTitle("StreamTitle='';") == "");

    // RSS: chunked, CDATA titles, non-MP3 skipped by Playable().
    std::string rss =
        "<?xml version='1.0'?><rss><channel><title><![CDATA[Night Show]]></title>"
        "<item><title>Ep 3 &amp; more</title><enclosure url=\"https://c.net/3.m4a\" type=\"audio/x-m4a\"/></item>"
        "<item><title><![CDATA[Ep <2>]]></title><enclosure length='1' type='audio/mpeg' url='https://c.net/2.mp3?a=1&amp;b=2'/></item>"
        "<!-- <item><enclosure url='https://bad'/></item> -->"
        "<item><title>Ep 1</title><enclosure url=\"https://c.net/1.mp3\"/></item>"
        "</channel></rss>";
    for (size_t chunk : {1u, 5u, 64u, 100000u}) {
        RssScanner s(8);
        for (size_t i = 0; i < rss.size(); i += chunk) s.Feed(rss.data() + i, std::min(chunk, rss.size() - i));
        assert(s.channel_title() == "Night Show");
        assert(s.episodes().size() == 3);
        assert(s.episodes()[0].title == "Ep 3 & more");
        const Episode* e = s.Playable(1);
        assert(e && e->title == "Ep <2>" && e->url == "https://c.net/2.mp3?a=1&b=2");
        assert(s.Playable(2) && s.Playable(2)->url == "https://c.net/1.mp3");
        assert(s.Playable(3) == nullptr);
    }
    {
        RssScanner s(1);
        s.Feed(rss.data(), rss.size());
        assert(s.done() && s.episodes().size() == 1);
    }

    // Radio
    int n = FindStation("darksynth");
    assert(n >= 0 && strcmp(kStations[n].name, "Darksynth Radio") == 0);
    n = FindStation("vaporwave");
    assert(n >= 0 && strcmp(kStations[n].name, "Vaporwaves") == 0);
    n = FindStation("synthwave");
    assert(n >= 0);
    n = FindStation("Japan");
    assert(n >= 0 && strcmp(kStations[n].region, "Japan") == 0);
    n = FindStation("马来西亚");
    assert(n >= 0 && strcmp(kStations[n].rb_country, "MY") == 0);
    assert(FindStation("zzzz qqqq") == -1);
    assert(CountryCodeFor("radio from the UK") == "" || CountryCodeFor("radio from the UK") == "GB");
    assert(CountryCodeFor("uk") == "GB");
    assert(CountryCodeFor("Malaysia") == "MY");
    assert(CountryCodeFor("日本") == "JP");
    assert(CountryCodeFor("jazz") == "");
    for (int i = 0; i < kStationCount; i++) {
        assert(kStations[i].name[0] && kStations[i].region[0]);
        assert(kStations[i].url[0] || kStations[i].rb_name[0]);
    }
    std::vector<RbStation> rb(4);
    rb[0] = {"A", "http://a/live.m3u8", "AAC", "JP", 128, 900, true, true};
    rb[1] = {"B", "http://b/s", "MP3", "JP", 128, 50, false, true};
    rb[2] = {"C", "http://c/s", "OGG", "JP", 128, 999, false, true};
    rb[3] = {"D", "http://d/s", "AAC+", "JP", 64, 80, false, true};
    assert(PickRadioBrowser(rb) == 3);
    rb[3].last_check_ok = false;
    assert(PickRadioBrowser(rb) == 1);
    assert(PickRadioBrowser({}) == -1);
    // Bitrate tiers: <= 128 kbit/s beats more votes at 320, unknown beats 192.
    std::vector<RbStation> br(3);
    br[0] = {"Hi", "http://a/s", "MP3", "US", 320, 50000, false, true};
    br[1] = {"Lo", "http://b/s", "MP3", "US", 128, 10, false, true};
    br[2] = {"Unk", "http://c/s", "AAC", "US", 0, 5, false, true};
    assert(PickRadioBrowser(br) == 1);
    br[1].bitrate = 192;
    assert(PickRadioBrowser(br) == 2);
    br[2].bitrate = 256;
    assert(PickRadioBrowser(br) == 0);  // all high: most votes

    // Music API
    MusicApi t;
    assert(ParseMusicApi("NeteaseCloudMusicApi", t) && t == MusicApi::kNetease);
    assert(ParseMusicApi("meting", t) && t == MusicApi::kMeting);
    assert(!ParseMusicApi("spotify", t));
    assert(DetectMusicApi("https://x.com/api.php") == MusicApi::kGd);
    assert(DetectMusicApi("https://x.com/meting/") == MusicApi::kMeting);
    assert(DetectMusicApi("http://192.168.1.2:3000") == MusicApi::kNetease);
    assert(NormalizeMusicSource("QQ") == "tencent");
    assert(NormalizeMusicSource("Kugou") == "kugou");
    assert(NormalizeMusicSource("") == "netease");
    assert(MusicSearchUrl("http://h:3000/", MusicApi::kNetease, "", "周杰伦 晴天") ==
           "http://h:3000/cloudsearch?type=1&limit=5&keywords=%E5%91%A8%E6%9D%B0%E4%BC%A6%20%E6%99%B4%E5%A4%A9");
    assert(MusicSearchUrl("https://m/api", MusicApi::kMeting, "qq", "x") ==
           "https://m/api?server=tencent&type=search&id=x");
    assert(MusicSearchUrl("https://m/api.php?x=1", MusicApi::kGd, "kugou", "y") ==
           "https://m/api.php?x=1&types=search&source=kugou&name=y&count=5&pages=1");
    assert(MusicSearchUrl("http://p:8080", MusicApi::kXiaozhi, "", "Yellow by Coldplay") ==
           "http://p:8080/stream_pcm?song=Yellow&artist=Coldplay");
    assert(MusicSongUrl("http://h:3000", MusicApi::kNetease, "", "123") ==
           "http://h:3000/song/url/v1?level=standard&id=123");
    assert(MusicSongUrl("https://m/api", MusicApi::kMeting, "", "1").empty());

    // DJ
    assert(DjPrompt(DjCue::kNext, "Veridis Quo", "Daft Punk", "23:41", 78, 4210) ==
           "[DJ_NEXT] Up next: Veridis Quo - Daft Punk | 23:41 | battery 78% | 4210 steps");
    assert(DjPrompt(DjCue::kStart, "", "", "", -1, -1) == "[DJ_START] Opening track: a mystery track");
    std::string longcn;
    for (int i = 0; i < 40; i++) longcn += "晴";
    std::string p = DjPrompt(DjCue::kRadio, longcn, "", "", -1, -1);
    // UTF-8 safe clip: the result is valid UTF-8 and shorter than the input.
    assert(p.size() < longcn.size() + 30);
    for (size_t i = 0; i < p.size();) {
        unsigned char c = static_cast<unsigned char>(p[i]);
        size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : 4;
        assert(i + len <= p.size());
        for (size_t k = 1; k < len; k++) assert((static_cast<unsigned char>(p[i + k]) & 0xC0) == 0x80);
        i += len;
    }
    std::puts("ok");
    return 0;
}
"""


class CyberdeckStreamUtilTest(unittest.TestCase):
    def test_stream_util(self):
        compiler = shlex.split(os.environ.get("CXX", "c++"))
        if not compiler or shutil.which(compiler[0]) is None:
            raise unittest.SkipTest("requires a host C++17 compiler")
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "stream_test.cc"
            exe = Path(tmp) / "stream_test"
            src.write_text(STREAM_TEST, encoding="utf-8")
            subprocess.run(
                compiler + ["-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{BOARD}", str(src),
                            str(BOARD / "stream_util.cc"), "-o", str(exe)],
                check=True,
            )
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("ok", result.stdout)

    def test_no_lrclib(self):
        # Lyrics stay removed (PR #14): the online audio code must not call LRCLIB.
        for path in BOARD.glob("*.cc"):
            self.assertNotIn("lrclib", path.read_text(encoding="utf-8").lower(), path.name)

    def test_mp3_tab_buttons(self):
        # PR #26: the DJ button is gone (DJ mode is voice-only) and SD CARD
        # leaves online mode for the microSD playlist. PR #31: RADIO and SD CARD
        # are pixel-icon buttons with an active-source highlight.
        page = (BOARD / "mp3_page.cc").read_text(encoding="utf-8")
        self.assertNotIn("kBtnDj", page)
        self.assertNotIn('"DJ"', page)
        self.assertIn("ui_icons::kSdCard", page)
        self.assertIn("ui_icons::kRadio", page)
        self.assertIn("UpdateSourceButtons", page)
        self.assertIn("ExitToSd()", page)
        online = (BOARD / "online_audio.cc").read_text(encoding="utf-8")
        self.assertNotIn("StartDjFromUi", online)
        # start_dj_session stops a playing stream before the show starts.
        start = online[online.index("std::string OnlineAudio::StartDj("):]
        self.assertLess(start.index("ExitStream()"), start.index("dj_active_ = true"))

    def test_stream_power_and_buffering(self):
        power = (BOARD / "cyberdeck_power.cc").read_text(encoding="utf-8")
        self.assertIn("net_streaming_", power)
        board = (BOARD / "cyberdeck_board.cc").read_text(encoding="utf-8")
        self.assertIn("net_streaming()", board)
        player = (BOARD / "music_player.cc").read_text(encoding="utf-8")
        self.assertIn("kLivePrebuffer = 24 * 1024", player)
        self.assertIn("kStreamPrebuffer = 24 * 1024", player)
        net = (BOARD / "net_stream.cc").read_text(encoding="utf-8")
        self.assertIn("kStreamRingBytes = 128 * 1024", net)
        # No 320 kbit/s presets (they broke up over Wi-Fi).
        util = (BOARD / "stream_util.cc").read_text(encoding="utf-8")
        table = util[util.index("const Station kStations[]"):util.index("const int kStationCount")]
        self.assertNotIn("nightride", table.lower())
        self.assertEqual(sum(1 for line in table.splitlines() if line.strip().startswith('{"')), 21)


if __name__ == "__main__":
    unittest.main()

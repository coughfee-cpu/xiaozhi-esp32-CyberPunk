"""Host tests for PR #63 (Wi-Fi OFF crash while a radio socket is open).

From a PR #61 COM3 log: stop the radio, open SET, Wi-Fi OFF -> Guru Meditation
InstrFetchProhibited at PC 0 on core 0. The backtrace (decoded with the
matching CI ELF) is the net_audio fetch task:
  FetchTask -> RunStream -> esp_http_client_read -> esp_tls_conn_read ->
  mbedtls_ssl_read -> lwip_recv_tcp -> pbuf_free -> esp_pbuf_free -> NULL.
WifiStation::Stop() destroys the station netif (esp_netif_destroy_default_wifi)
while the stream socket still held received Wi-Fi buffers; freeing one later
called the dead netif's free hook.

Fix: before StopStation() the board stops new connections, ends the stream /
lookups after their current read, drops the MQTT client, and stops the station
only once no HTTP connection is open (polled every 50 ms, 12 s cap).
"""

import unittest

from test_cyberdeck_pr60 import BOARD, board, body, compile_and_run

ROOT = BOARD.parents[3]

STEP_TEST = r"""
#include <cassert>
#include <cstdio>
#include "stream_util.h"
using namespace stream_util;

int main() {
    assert(NetOffStepOf(false, 0) == NetOffStep::kStopNow);
    assert(NetOffStepOf(false, 99999) == NetOffStep::kStopNow);
    assert(NetOffStepOf(true, 0) == NetOffStep::kWait);
    assert(NetOffStepOf(true, kNetOffWaitMs - 1) == NetOffStep::kWait);
    assert(NetOffStepOf(true, kNetOffWaitMs) == NetOffStep::kForce);
    // The cap outlasts one stalled audio read (10 s timeout) and polls >= 1 tick.
    static_assert(kNetOffWaitMs > 10000, "cap must outlast the audio read timeout");
    static_assert(kNetOffPollMs >= 10, "never poll faster than one tick (rule 11)");
    std::puts("ok");
    return 0;
}
"""


class NetOffStepTest(unittest.TestCase):
    def test_step(self):
        self.assertIn("ok", compile_and_run(STEP_TEST))


class WifiOffOrderTest(unittest.TestCase):
    def test_sockets_closed_before_station_stop(self):
        src = board("cyberdeck_board.cc")
        apply = body(src, "void ApplyWifi(bool on)")
        off = apply[apply.index("} else if (network_started_)"):]
        self.assertLess(off.index("if (!NetworkSocketsClosed())"), off.index("wifi.StopStation();"))
        self.assertLess(off.index("if (!NetworkSocketsClosed())"), off.index("wifi.StopConfigAp();"))
        on = apply[:apply.index("} else if (network_started_)")]
        self.assertIn("net::EndNetworkOff();", on)
        self.assertIn("net_off_since_us_ = 0;", on)

        wait = body(src, "bool NetworkSocketsClosed()")
        self.assertIn("net::BeginNetworkOff();", wait)
        self.assertIn("Application::GetInstance().PrepareNetworkDown();", wait)
        self.assertIn("stream_util::NetOffStepOf(net::Busy(), waited_ms)", wait)
        self.assertIn("if (StartNetOffTimer()) {", wait)  # no timer = stop now, never stuck
        timer = body(src, "bool StartNetOffTimer()")
        self.assertIn("esp_timer_start_once(net_off_timer_, stream_util::kNetOffPollMs * 1000LL)", timer)
        self.assertIn("Application::GetInstance().Schedule(", timer)  # never blocks the main loop

    def test_mqtt_dropped_while_netif_lives(self):
        app = (ROOT / "main" / "application.h").read_text(encoding="utf-8")
        prep = body(app, "void PrepareNetworkDown()")
        self.assertIn("protocol_->OnNetworkDown();", prep)

    def test_net_stream_tracks_open_connections(self):
        src = board("net_stream.cc")
        conn = body(src, "struct Conn {")
        self.assertIn("g_open_conns.fetch_add(1);", conn)
        self.assertIn("g_open_conns.fetch_sub(1);", conn)
        self.assertIn('if (error) *error = "Wi-Fi off";', conn)  # no new connection while off
        self.assertLess(conn.index("if (g_net_off)"), conn.index("esp_http_client_init(&cfg)"))
        self.assertIn("bool Busy() { return g_open_conns.load() > 0 || g_fetch_busy.load(); }", src)
        run = body(src, "void RunStream(NetStream::Shared& s)")
        self.assertNotIn("!s.stop)", run)  # every loop also ends on Wi-Fi OFF
        self.assertIn("while (!s.halted())", run)
        self.assertIn('s.Fail("Wi-Fi off");', run)
        get = body(src, "bool HttpGet(")
        self.assertIn("if (g_net_off)", get)
        task = body(src, "void FetchTask(void*)")
        self.assertLess(task.index("g_fetch_busy = true;"), task.index("RunStream(*job);"))
        self.assertLess(task.index("RunStream(*job);"), task.index("g_fetch_busy = false;"))


if __name__ == "__main__":
    unittest.main()

"""Host tests for PR #51 (from the PR #50 / #49 COM3 test: light sleep 0.0 % on
every lock, the wake banner and power.last_lock missing, esp-mqtt retrying every
15 s offline, the "hi ..." wake phrases rejected by MultiNet and a late "xiao wen"
opening a session while locked, a silent FEED, a 98 % battery on USB).

- music_out writer: blocks without a timeout while nothing plays (its 20 ms idle
  poll kept FreeRTOS from idling the 30 ms tickless light sleep needs); every
  playback state change wakes it; the 20 ms poll stays only for a voice hold;
- light sleep counter: skipped / too-short sleeps count as attempts;
- battery: USB host frames (usb_serial_jtag_is_connected) or the voltage guess,
  logged as "usb yes (host)" / "usb yes (voltage)";
- wake banner: a status update keeps an active notification; every wake logs
  shown / skipped (reason); get_status logs power.last_lock and names it;
- MQTT: offline the client is destroyed on the main task (no esp-mqtt retries),
  every use is null-safe, OnNetworkUp() recreates it;
- wake word: pinyin-only phrases ("hai"), a late detection while parked is dropped;
- FEED: a successful EAT / SNACK / USE chirps through the existing SFX gate;
- guardrails: cores / priorities, LCD_SLEEP_ON_LOCK 0, save versions, EXIO6.
"""

import json
import re
import unittest
from pathlib import Path

from test_cyberdeck_lock_amp import body, compile_and_run

ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "main" / "boards" / "waveshare" / "esp32-s3-touch-lcd-3.49-v2-cyberdeck"

CPP_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include "lock_power.h"

using namespace lockpwr;

int main() {
    // Every exit-callback call is an attempt; only a real sleep is an entry.
    SleepAccum a;
    a.Add(0);
    a.Add(0);
    a.Add(-1);
    assert(a.attempts == 3 && a.entries == 0 && a.ms == 0);
    a.Add(45000);
    assert(a.attempts == 4 && a.entries == 1 && a.ms == 45);
    char line[160];
    FormatSleep(line, sizeof(line), SleepMark{}, SleepMark{0, 0, 0}, 60000);
    assert(std::strstr(line, "light sleep 0.0 % (attempts 0, slept 0") != nullptr);
    // Worst case fits the dump's 160-byte line.
    FormatSleep(line, sizeof(line), SleepMark{}, SleepMark{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu},
                0x7FFFFFFFFFFFLL);
    assert(std::strlen(line) < sizeof(line) - 1);

    // USB source text.
    static_assert(UsbSourceOf(true, false) == UsbSource::kHost);
    static_assert(UsbSourceOf(true, true) == UsbSource::kHost);
    static_assert(UsbSourceOf(false, true) == UsbSource::kVoltage);
    static_assert(UsbSourceOf(false, false) == UsbSource::kNone);
    BatteryMark lock, wake;
    lock.mv = 4002; wake.mv = 4189;
    wake.charging = true; wake.usb = UsbSource::kHost;
    assert(std::strcmp(UsbTextOf(wake), "yes (host)") == 0);
    BatteryMark legacy; legacy.charging = true;  // charging alone = the guess
    assert(std::strcmp(UsbTextOf(legacy), "yes (voltage)") == 0);
    assert(std::strcmp(UsbTextOf(lock), "no") == 0);
    char bw[256];
    FormatBatteryWake(bw, sizeof(bw), lock, wake, 10, 100);
    assert(std::strstr(bw, "usb yes (host) |") != nullptr);
    FormatBatteryWake(bw, sizeof(bw), wake, lock, 10, 100);  // USB only at lock
    assert(std::strstr(bw, "usb yes (host) |") != nullptr);

    // Wake banner reasons.
    assert(WakeBannerSkip(true, kLockNoticeMinSecs) == nullptr);
    assert(std::strcmp(WakeBannerSkip(true, kLockNoticeMinSecs - 1), "lock under 10 min") == 0);
    assert(std::strcmp(WakeBannerSkip(false, 99999), "no lock mark") == 0);

    // Step-buffer drains are sealed (PR #53 grew the RTC summary to 40 bytes).
    static_assert(sizeof(LockSummary) == 40, "RTC summary size (PR #53: 40 bytes, magic LK53)");
    LockSummary s;
    s.locked_s = 900; s.steps = 412; s.drains = 300;
    SealLockSummary(s);
    assert(LockSummaryValid(s));
    s.drains = 301;
    assert(!LockSummaryValid(s));  // the check covers the drains
    std::puts("light sleep host test OK");
    return 0;
}
"""


def board(name):
    return (BOARD / name).read_text()


def src(rel):
    return (ROOT / rel).read_text()


class LightSleepLogicTest(unittest.TestCase):
    def test_pure_logic(self):
        self.assertIn("light sleep host test OK", compile_and_run(CPP_TEST))

    def test_exit_callback_still_minimal(self):
        power = board("cyberdeck_power.cc")
        cb = body(power, "OnLightSleepExit(")
        self.assertEqual(re.sub(r"\s+", " ", cb), "{ g_sleep.Add(slept_us); return ESP_OK; }")
        add = body(board("lock_power.h"), "inline void Add(int64_t slept_us)")
        for banned in ("ESP_LOG", "printf", "malloc", "new ", "lock", "/ 1000ll", "64_t us"):
            self.assertNotIn(banned, add.lower() if banned == "lock" else add)
        self.assertIn("attempts = attempts + 1;", add)
        self.assertIn("m.attempts = g_sleep.attempts;", power)


class MusicWriterTest(unittest.TestCase):
    def setUp(self):
        self.cc = board("music_player.cc")

    def test_idle_blocks_without_timeout(self):
        writer = body(self.cc, "void MusicPlayer::WriterTask()")
        self.assertIn("ulTaskNotifyTake(pdTRUE, hold ? Ticks(kHoldPollMs) : portMAX_DELAY);", writer)
        self.assertNotIn("ulTaskNotifyTake(pdTRUE, Ticks(20));", writer)
        self.assertIn("static constexpr uint32_t kHoldPollMs = 20;", board("music_player.h"))

    def test_every_state_change_wakes_the_writer(self):
        handle = body(self.cc, "void MusicPlayer::Handle(const Command& c)")
        self.assertTrue(handle.rstrip("}").rstrip().endswith("WakeWriter();"),
                        "Handle() must end by waking the writer (all commands)")
        open_track = body(self.cc, "bool MusicPlayer::OpenTrack(int index)")
        self.assertIn("state_ = State::kPlaying;\n    WakeWriter();", open_track)
        # Every place that starts playback is inside Handle (OpenStream is only
        # called from Handle) or OpenTrack.
        open_stream = body(self.cc, "void MusicPlayer::OpenStream()")
        playing = [m.start() for m in re.finditer(r"state_ = (resume \? )?State::kPlaying|"
                                                    r"state_ = state_ == State::kPlaying", self.cc)]
        spans = []
        for name in ("void MusicPlayer::Handle(const Command& c)", "bool MusicPlayer::OpenTrack(int index)",
                     "void MusicPlayer::OpenStream()"):
            start = self.cc.index(name)
            spans.append((start, start + len(body(self.cc, name)) + len(name) + 4))
        for pos in playing:
            self.assertTrue(any(a <= pos <= b for a, b in spans), "kPlaying set outside Handle / OpenTrack / "
                            "OpenStream at offset %d" % pos)
        self.assertEqual(self.cc.count("OpenStream();"), 1)
        self.assertIn("OpenStream();", handle)
        self.assertIn("xTaskNotifyGive(writer);", body(self.cc, "void MusicPlayer::WakeWriter()"))
        self.assertNotIn("kPlaying", open_stream.replace("state_ = State::kPlaying;", ""))

    def test_writer_core_and_priority_unchanged(self):
        self.assertIn('"music_out", MUSIC_WRITER_TASK_STACK, this,\n'
                      '                                MUSIC_WRITER_PRIORITY, &writer, MUSIC_TASK_CORE)', self.cc)
        self.assertRegex(board("config.h"), r"#define MUSIC_TASK_CORE\s+1")


class SdkconfigTest(unittest.TestCase):
    def test_board_flags(self):
        cfg = json.loads(board("config.json"))
        opts = cfg["builds"][0]["sdkconfig_append"]
        for flag in ("CONFIG_PM_ENABLE=y", "CONFIG_FREERTOS_USE_TICKLESS_IDLE=y",
                     "CONFIG_PM_LIGHT_SLEEP_CALLBACKS=y", "CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION=y",
                     "CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP=n"):
            self.assertIn(flag, opts)
        self.assertFalse(any("WAKE_WORD" in o for o in opts), "wake-word options stay out of config.json")

    def test_ci_checks_flags(self):
        ci = src(".github/workflows/build.yml")
        self.assertIn("'CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION=y'", ci)
        self.assertIn("'# CONFIG_PM_POWER_DOWN_CPU_IN_LIGHT_SLEEP is not set'", ci)


class BatteryUsbTest(unittest.TestCase):
    def test_host_detection(self):
        cc = board("battery_monitor.cc")
        self.assertIn("usb_serial_jtag_is_connected()", cc)
        self.assertIn("const bool charging = host || guess;", cc)
        self.assertIn("voltage_charging_ = guess;", cc)
        self.assertIn("usb_host_ = host;", cc)
        self.assertIn("#if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED", cc)
        self.assertIn("m.usb = lockpwr::UsbSourceOf(r.usb_host, r.charging);", board("cyberdeck_board.cc"))
        self.assertIn("lockpwr::UsbTextOf(mark)", board("cyberdeck_power.cc"))
        cmake = src("main/CMakeLists.txt")
        self.assertIn("esp_driver_usb_serial_jtag", cmake)


class BannerStatusTest(unittest.TestCase):
    def test_status_keeps_active_banner(self):
        disp = board("cyberdeck_display.cc")
        fn = body(disp, "void CyberdeckDisplay::SetStatus(const char* status)")
        self.assertIn("esp_timer_is_active(notification_timer_)", fn)
        # Only idle updates (clock / standby) wait; LISTENING etc. still replace it.
        self.assertIn("GetDeviceState() == kDeviceStateIdle", fn)
        self.assertIn("lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);", fn)

    def test_banner_logged_every_wake(self):
        power = board("cyberdeck_power.cc")
        self.assertIn('"Wake banner: shown (%s)"', power)
        self.assertIn("Wake banner: skipped (", power)
        self.assertIn("lockpwr::WakeBannerSkip(true, secs)", power)
        self.assertIn("lockpwr::WakeBannerSkip(false, 0)", power)
        self.assertIn('"step_buffer_drains", last.drains', power)

    def test_get_status_names_last_lock(self):
        b = board("cyberdeck_board.cc")
        self.assertIn("power.last_lock is the last screen lock", b)
        self.assertIn("LogLastLock(power);", b)
        self.assertIn('"get_status: power.last_lock %s"', b)
        # Still exactly one set_brightness registration in the whole board (rule 1).
        self.assertNotIn("mcp.AddTool(\n            \"self.screen.set_brightness\"", b)


class MqttOfflineTest(unittest.TestCase):
    def setUp(self):
        self.cc = src("main/protocols/mqtt_protocol.cc")

    def test_offline_drops_client(self):
        drop = body(self.cc, "void MqttProtocol::DropClientOffline()")
        self.assertIn("if (mqtt_ == nullptr || NetworkReady())", drop)
        self.assertIn("kDeviceStateIdle", drop)
        self.assertIn("mqtt_.reset();", drop)
        self.assertIn("retry_paused_.store(true);", drop)
        sched = body(self.cc, "void MqttProtocol::ScheduleDropOffline()")
        self.assertIn("Application::GetInstance().Schedule", sched)
        self.assertIn("*alive", sched)

    def test_disconnect_and_timer_offline(self):
        start = body(self.cc, "bool MqttProtocol::StartMqttClient(bool report_error)")
        disc = start[start.index("mqtt_->OnDisconnected"):start.index("mqtt_->OnConnected")]
        self.assertLess(disc.index("if (!NetworkReady())"), disc.index("esp_timer_start_once"))
        self.assertIn("ScheduleDropOffline();", disc)
        ctor = body(self.cc, "MqttProtocol::MqttProtocol()")
        self.assertIn("protocol->ScheduleDropOffline();", ctor)
        # The client is never destroyed from the esp-mqtt / timer task itself.
        # destructor, restart, DropClientOffline, OnNetworkDown (PR #59)
        self.assertEqual(self.cc.count("mqtt_.reset();"), 4)

    def test_null_safe_and_restart(self):
        self.assertIn("if (publish_topic_.empty() || mqtt_ == nullptr)", body(self.cc, "bool MqttProtocol::SendText"))
        self.assertIn("if (mqtt_ == nullptr || !mqtt_->IsConnected())", body(self.cc, "bool MqttProtocol::OpenAudioChannel()"))
        up = body(self.cc, "void MqttProtocol::OnNetworkUp()")
        self.assertIn("mqtt_ == nullptr || !mqtt_->IsConnected()", up)
        self.assertIn("StartMqttClient(false)", up)
        start = body(self.cc, "bool MqttProtocol::StartMqttClient(bool report_error)")
        # TALK offline: one immediate error, no DNS (the gate runs before anything).
        self.assertLess(start.index("if (!NetworkReady())"), start.index("CreateMqtt"))
        self.assertIn("SetError(Lang::Strings::SERVER_NOT_CONNECTED);", start[:start.index("CreateMqtt")])
        # Every other mqtt_-> use is after a null check or a fresh CreateMqtt.
        uses = [m.start() for m in re.finditer(r"mqtt_->", self.cc)]
        for pos in uses:
            line = self.cc[self.cc.rfind("\n", 0, pos):self.cc.find("\n", pos)]
            fn_start = self.cc.rfind("\n}", 0, pos)
            ctx = self.cc[fn_start:pos]
            self.assertTrue("mqtt_ == nullptr" in ctx or "CreateMqtt(0)" in ctx, "unguarded: " + line)


class WakeWordTest(unittest.TestCase):
    PINYIN = {"hai", "xiao", "wen", "a", "ni", "ya"}

    def test_phrases_are_pinyin(self):
        for rel in (".github/workflows/build.yml", "scripts/build.py", "scripts/tests/test_build.py",
                    "CLAUDE.md", "main/boards/waveshare/esp32-s3-touch-lcd-3.49-v2-cyberdeck/README.md"):
            text = src(rel)
            # The old phrase list (history notes may still name the rejected spelling).
            self.assertIsNone(re.search(r"(?<![a-z])hi xiao wen,xiao wen,hi a ni ya", text), rel)
        ci = src(".github/workflows/build.yml")
        phrases = re.findall(r'--custom-wake-word "([^"]+)"', ci)
        self.assertTrue(phrases)
        for p in phrases:
            self.assertEqual(p, "hai xiao wen,xiao wen,hai a ni ya,a ni ya")
            for alias in p.split(","):
                for syl in alias.split():
                    self.assertIn(syl, self.PINYIN)

    def test_late_detection_dropped_while_parked(self):
        self.assertIn("virtual bool ShouldIgnoreWakeWord() { return false; }", src("main/boards/common/board.h"))
        app = src("main/application.cc")
        fn = body(app, "void Application::HandleWakeWordDetectedEvent()")
        ignore = fn.index("Board::GetInstance().ShouldIgnoreWakeWord()")
        self.assertLess(ignore, fn.index("BeginWakeWordInvoke"))
        self.assertIn("state == kDeviceStateIdle && Board::GetInstance().ShouldIgnoreWakeWord()", fn)
        b = board("cyberdeck_board.cc")
        override = body(b, "bool ShouldIgnoreWakeWord() override")
        self.assertIn("power.mic_parked() && power.park_reasons() != 0", override)
        # mic_parked_ is set when the park is decided, before the scheduled stop.
        power = board("cyberdeck_power.cc")
        park = power[power.index("case framepolicy::ParkAction::kPark:"):]
        self.assertLess(park.index("mic_parked_ = true;"), park.index("Wake word parked"))


class FeedChirpTest(unittest.TestCase):
    def test_feed_success_chirps(self):
        page = board("tama_page.cc")
        self.assertIn("return ok && (action == kActFeed || action == kActSnack || action == kActUseSupp);", page)
        click = body(page, "void TamaPage::OnRowClicked(lv_event_t* e)")
        self.assertIn("const Result res = TamaGame::GetInstance().Do(", click)
        self.assertIn("if (FeedChirps(action, res.ok)) {\n        self->PlaySfx(Sfx::kSparkle);", click)
        # The owner's gate is unchanged (StateAllowsSfx: idle / starting / pairing only).
        disp = board("cyberdeck_display.cc")
        self.assertIn("StateAllowsSfx", disp)


class GuardrailTest(unittest.TestCase):
    def test_unchanged(self):
        cfg = board("config.h")
        self.assertRegex(cfg, r"#define LCD_SLEEP_ON_LOCK\s+0")
        self.assertRegex(cfg, r"#define LVGL_FLUSH_TASK_PRIORITY\s+6")
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", board("tama_engine.h"))
        self.assertIn("constexpr uint16_t kSaveVersion = 2;", board("rpg_save.h"))
        latch = board("tca9554_latch.cc")
        self.assertNotIn("esp_io_expander_reset", latch)


if __name__ == "__main__":
    unittest.main()

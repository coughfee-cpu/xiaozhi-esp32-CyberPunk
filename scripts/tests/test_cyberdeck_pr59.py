"""Host tests for PR #59 (post-PR #58 board issues + TAMA / Wi-Fi polish).

- tap park: TAMA / RPG taps or one of their sounds rest the wake word (a new
  park reason), so the p4 sfx / opus_codec / audio_output tasks get core 0;
  pinning and priorities unchanged, GAME VOICE WAKE still overrides;
- Wi-Fi OFF -> ON: the MQTT client is dropped when the network goes down and
  rebuilt at once when it comes back (no stale client, no 60 s wait);
- C1: CONNECTED_TO lasts 4 s (board only), every other notification keeps
  its duration; C2: the pairing-mode retry only runs with no phone on the
  hotspot, Wi-Fi ON and a saved network, and ApplyWifi(false) stops it;
- MEDICINE replaces DEEP CLEAN (20 CR only when sick, no HAP bonus, "Not
  sick!" for free, clean_room alias kept);
- names.txt: a UTF-8 BOM is skipped, a missing file is logged once;
- return to egg: 20 counted care mistakes (plus sick episodes, injuries,
  defeats) or 12 awake hours of untreated sickness; farewell, then the egg
  picker; account progress kept; tama.sav stays v8 (formerly reserved bytes),
  and a pet from before the update gets its care mistakes as the base.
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
MAIN = ROOT / "main"
PURE = ["tama_engine.cc", "tama_season.cc", "tama_shop.cc", "tama_battle.cc", "tama_art.cc",
        "tama_evo_rules.cc", "tama_tables.cc", "tama_vs_flow.cc", "save_format.cc"]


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


def code_only(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def compile_and_run(source, extra=()):
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        raise unittest.SkipTest("no C++ compiler")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "t.cc"
        exe = Path(tmp) / "t"
        src.write_text(source, encoding="utf-8")
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-invalid-offsetof", f"-I{BOARD}",
               f"-I{MAIN}", str(src)]
        cmd += [str(BOARD / f) for f in extra] + ["-o", str(exe)]
        build = subprocess.run(cmd, capture_output=True, text=True)
        if build.returncode != 0:
            raise AssertionError("compile failed:\n" + " ".join(shlex.quote(c) for c in cmd) + "\n" + build.stderr)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        if run.returncode != 0:
            raise AssertionError("test program failed:\n" + run.stdout + run.stderr)
        return run.stdout


POLICY_TEST = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include "frame_policy.h"
#include "screen_policy.h"
#include "tama_names.h"

using namespace framepolicy;

int main() {
    // Tap park: only a game tab, a recent touch or a sound counts.
    assert(TapInteraction(true, 0, false));
    assert(TapInteraction(true, kTapParkMs - 1, false));
    assert(!TapInteraction(true, kTapParkMs, false));
    assert(TapInteraction(true, 60000, true));     // a sound still playing
    assert(!TapInteraction(false, 0, true));       // ANYA / MP3 / SET: never
    WakeInputs in;
    assert(ParkReasons(in) == kParkNone);
    in.tapping = true;
    assert(ParkReasons(in) == kParkTap);
    in.game_voice = true;                          // GAME VOICE WAKE keeps it listening
    assert(ParkReasons(in) == kParkNone);
    in.game_voice = false;
    in.screen_awake = false;                       // locked: the lock reason, never tap
    assert((ParkReasons(in) & kParkTap) == 0);
    // Parking still only happens in idle.
    assert(DecidePark(kParkTap, false, false, false) == ParkAction::kNone);
    assert(DecidePark(kParkTap, false, true, false) == ParkAction::kPark);
    assert(DecidePark(kParkNone, true, true, false) == ParkAction::kRestore);
    char buf[32];
    assert(std::strcmp(ParkText(kParkTap, buf, sizeof(buf)), "tap") == 0);
    assert(std::strcmp(ParkText(kParkGame, buf, sizeof(buf)), "game") == 0);
    assert(std::strcmp(ParkText(kParkOffline | kParkTap, buf, sizeof(buf)), "offline tap") == 0);
    assert(std::strcmp(ParkText(kParkLocked | kParkOffline | kParkGame | kParkTap, buf, sizeof(buf)),
                       "locked offline game tap") == 0);
    static_assert(kSfxActiveMs >= 1100, "covers the longest OGG (success ~1 s)");

    // C1: only CONNECTED_TO is shortened.
    const char* prefix = "Connected to ";
    assert(cyberdeck::NotificationMs("Connected to HomeNet", prefix, 30000) == cyberdeck::kConnectedNoticeMs);
    assert(cyberdeck::NotificationMs("Connected to x", prefix, 2000) == 2000);
    assert(cyberdeck::NotificationMs("Locked 2h45m: -9%", prefix, 5000) == 5000);   // wake banner
    assert(cyberdeck::NotificationMs("Connect to HomeNet...", prefix, 30000) == 30000);
    assert(cyberdeck::NotificationMs(nullptr, prefix, 3000) == 3000);
    assert(cyberdeck::kConnectedNoticeMs == 4000);

    // C2: never with a phone on the hotspot, Wi-Fi off or nothing saved.
    assert(cyberdeck::PairingRetryDue(true, true, true, 0));
    assert(!cyberdeck::PairingRetryDue(true, true, true, 1));
    assert(!cyberdeck::PairingRetryDue(true, false, true, 0));
    assert(!cyberdeck::PairingRetryDue(true, true, false, 0));
    assert(!cyberdeck::PairingRetryDue(false, true, true, 0));

    // names.txt: a UTF-8 BOM no longer breaks the first line.
    tama::SpeciesNames names;
    const char bom[] = "\xEF\xBB\xBF" "egg1_01=CustomName\n";
    tama::NamesReport rep = names.Parse(bom, sizeof(bom) - 1);
    assert(rep.names == 1 && rep.bad_lines == 0 && rep.had_bom);
    assert(names.Get(1) != nullptr && std::strcmp(names.Get(1), "CustomName") == 0);
    rep = names.Parse("egg1_01=CustomName\n", 19);
    assert(rep.names == 1 && !rep.had_bom);
    std::puts("pr59 policy ok");
    return 0;
}
"""


ENGINE_TEST = r"""
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include "tama_engine.h"

using namespace tama;

static void Settle(Engine& e) {
    Result ev;
    while (e.TakeEvent(ev)) {}
}
static Engine Load(const PetState& s) {
    Engine e;
    assert(e.Load(&s, sizeof(s)));
    return e;
}
// A hatched, awake, well fed Stage III pet with money (clock unknown: no bedtime).
static Engine Pet() {
    Engine e;
    e.ChooseEgg(0);
    e.SetDaycare(true);
    while (e.stage() != Stage::kTeen) e.TickMinute();
    e.SetDaycare(false);
    Settle(e);
    PetState s = e.state();
    s.credits = 5000;
    s.sleep = 0;
    s.lights_off = 0;
    s.sick = 0;
    return Load(s);
}

static void LifeRules() {
    using life::Cause;
    assert(life::PassCause(19, 0, 0, 0, 0) == Cause::kNone);
    assert(life::PassCause(20, 0, 0, 0, 0) == Cause::kNeglect);           // 20 care mistakes alone
    assert(life::PassCause(16, 4, 4, 9, 0) == Cause::kNeglect);           // 16 + 2 + 2 + 0
    assert(life::PassCause(11, 6, 6, 40, 0) == Cause::kNeglect);          // 11 + 3 + min(3 + 4, 6)
    assert(life::PassCause(10, 6, 6, 40, 0) == Cause::kNone);             // 19
    assert(life::PassCause(7, 255, 255, 60000, 0) == Cause::kNone);       // 7 + 6 + 6: battles never kill alone
    assert(life::PassCause(8, 255, 255, 60000, 0) == Cause::kNeglect);
    assert(life::NeglectScore(0, 0, 0, -5) == 0);
    assert(life::PassCause(0, 0, 0, 0, life::kSickPassMinutes - 1) == Cause::kNone);
    assert(life::PassCause(0, 0, 0, 0, life::kSickPassMinutes) == Cause::kSickness);
    assert(life::kSickPassMinutes == 720 && life::kPassScore == 20);
}

static void SaveLayout() {
    // tama.sav stays v8: same size, the new counters sit in formerly reserved bytes.
    static_assert(kSaveVersion == 8, "no save version bump");
    static_assert(sizeof(PetStateV7::step_ms_paid) == 1 && sizeof(PetState::injuries) == 1, "bytes");
    static_assert(offsetof(PetState, injuries) == offsetof(PetState, step_ms_paid) + 1, "old reserved10[0]");
    static_assert(offsetof(PetState, passed) == offsetof(PetState, step_ms_paid) + 2, "old reserved10[1]");
    static_assert(offsetof(PetState, life_flags) == offsetof(PetState, step_ms_paid) + 3, "old reserved10[2]");
    static_assert(offsetof(PetState, sick_awake_min) == offsetof(PetState, trophy_bits) + 2, "old reserved7");
    static_assert(offsetof(PetState, sick_episodes) == offsetof(PetState, bg_auto) + 1, "old reserved8");
    static_assert(offsetof(PetState, cm_base) == offsetof(PetState, lights_late_min) + 2, "old v3 reserved");
    // Every writer used to zero these: a fresh save (Reset + egg) has them 0.
    Engine e;
    e.ChooseEgg(2);
    const PetState& s = e.state();
    assert(s.sick_awake_min == 0 && s.sick_episodes == 0 && s.injuries == 0 && s.passed == 0 && s.cm_base == 0);
    assert(s.life_flags == life::kLifeArmed);
    // A v8 save written before PR #59 (all four bytes 0) with many care
    // mistakes: loading it arms the rules with today's count as the base.
    PetState old = Pet().state();
    old.total_cm = 25;
    old.life_flags = 0;
    old.cm_base = 0;
    Engine up = Load(old);
    assert(up.state().cm_base == 25 && up.counted_cm() == 0 && (up.state().life_flags & life::kLifeArmed));
    for (int i = 0; i < 30; i++) up.TickMinute();
    assert(up.passed_cause() == life::Cause::kNone && !up.state().choosing_egg);  // the update never kills it
    // An inconsistent farewell (pet still alive) is cleared on load.
    PetState bad = Pet().state();
    bad.passed = 1;
    assert(Load(bad).state().passed == 0);
    bad.passed = 9;
    bad.choosing_egg = 1;
    assert(Load(bad).state().passed == 0);
}

static void Medicine() {
    Engine e = Pet();
    const uint32_t c0 = e.state().credits;
    const uint8_t h0 = e.state().happy;
    Result r = e.Medicine();
    assert(!r.ok && std::strcmp(r.msg, "Not sick!") == 0 && e.state().credits == c0);  // free when healthy
    PetState s = e.state();
    s.sick = 1;
    s.poop = 2;
    s.happy = 2;
    e = Load(s);
    const uint32_t c1 = e.state().credits;
    r = e.CleanRoom();  // the old name (MCP clean_room) is MEDICINE
    assert(r.ok && !e.state().sick && e.state().poop == 2 && e.state().happy == 2 && r.flush == 0);
    assert(static_cast<int>(e.state().credits) - static_cast<int>(c1) ==
           -static_cast<int>(kMedicinePrice) + earn::kCurePay);
    assert(kMedicinePrice == 20 && h0 > 0);
    s = e.state();
    s.sick = 1;
    s.credits = 5;
    e = Load(s);
    r = e.Medicine();
    assert(!r.ok && e.state().sick && e.state().credits == 5);
}

static void ReturnToEgg() {
    // Neglect: care mistakes pile up, then the farewell + egg picker.
    Engine e = Pet();
    PetState s = e.state();
    const uint32_t credits = s.credits;
    s.trophy_bits = 0x5;
    s.supp_inv[0] = 3;
    s.areas_cleared = 0x3;
    s.total_cm = 19;
    s.cm_base = 0;
    s.hunger = 0;   // starving: neglect care mistakes keep coming
    s.happy = 0;
    e = Load(s);
    int minutes = 0;
    while (!e.state().choosing_egg && minutes < 24 * 60) {
        e.TickMinute();
        minutes++;
    }
    assert(e.state().choosing_egg && e.passed_cause() == life::Cause::kNeglect);
    Result ev;
    bool told = false;
    while (e.TakeEvent(ev)) told = told || std::strstr(ev.msg, "passed away") != nullptr;
    assert(told);
    const PetState& d = e.state();
    assert(d.credits == credits && d.trophy_bits == 0x5 && d.supp_inv[0] == 3 && d.areas_cleared == 0x3);
    assert(d.total_cm >= 20 && d.age_min > 0);       // still there for the farewell summary
    const uint32_t age = d.age_min;
    for (int i = 0; i < 60; i++) e.TickMinute();     // no simulation while the farewell waits
    assert(e.state().age_min == age);
    assert(!e.Feed(0).ok);
    assert(e.ChooseEgg(1).ok && e.passed_cause() == life::Cause::kNone);  // select_egg skips the goodbye
    // Saved and reloaded mid-farewell: it stays.
    e = Pet();
    s = e.state();
    s.total_cm = 20;
    s.cm_base = 0;
    e = Load(s);
    e.TickMinute();
    assert(e.passed_cause() == life::Cause::kNeglect);
    Engine re = Load(e.state());
    assert(re.passed_cause() == life::Cause::kNeglect && re.state().choosing_egg);
    Result r = re.Farewell();
    assert(r.ok && re.passed_cause() == life::Cause::kNone && re.state().choosing_egg);
    assert(!re.Farewell().ok);
    r = re.ChooseEgg(3);
    assert(r.ok && re.state().total_cm == 0 && re.state().sick_episodes == 0 && re.state().injuries == 0 &&
           re.state().sick_awake_min == 0 && re.state().cm_base == 0 && re.state().battles_total == 0);

    // Untreated sickness: 12 awake hours (topped up so neglect can't win first).
    e = Pet();
    int sick_min = 0;
    while (!e.state().choosing_egg && sick_min < 800) {
        s = e.state();
        s.sick = 1;
        s.hunger = s.happy = kMaxStat;
        s.poop = 0;
        s.sleep = 0;
        e = Load(s);
        e.TickMinute();
        sick_min++;
    }
    assert(e.passed_cause() == life::Cause::kSickness && sick_min == life::kSickPassMinutes);
    // A cure resets the clock.
    e = Pet();
    s = e.state();
    s.sick = 1;
    s.sick_awake_min = 700;
    e = Load(s);
    assert(e.Medicine().ok && e.state().sick_awake_min == 0);
    // Resting (lights off at night / a nap) never counts or kills.
    s = Pet().state();
    s.sick = 1;
    s.sick_awake_min = 719;
    s.sleep = static_cast<uint8_t>(Sleep::kNap);
    s.nap_left = 30;
    e = Load(s);
    e.TickMinute();
    assert(!e.state().choosing_egg && e.state().sick_awake_min == 719);
    // Away exploring: never passes on the road.
    s = Pet().state();
    s.total_cm = 40;
    s.cm_base = 0;
    s.outing = static_cast<uint8_t>(outing::State::kAway);
    s.explore_cd = 15;
    e = Load(s);
    e.TickMinute();
    assert(!e.state().choosing_egg);
    // Sick episodes and injuries are counted.
    s = Pet().state();
    s.poop = 3;
    s.dirty_min = 0;
    e = Load(s);
    for (int i = 0; i < 200 && !e.state().sick; i++) e.TickMinute();
    assert(e.state().sick && e.state().sick_episodes == 1);
}

int main() {
    LifeRules();
    SaveLayout();
    Medicine();
    ReturnToEgg();
    std::puts("pr59 engine ok");
    return 0;
}
"""


class Pr59HostTest(unittest.TestCase):
    def test_policies(self):
        self.assertIn("pr59 policy ok", compile_and_run(POLICY_TEST))

    def test_engine(self):
        self.assertIn("pr59 engine ok", compile_and_run(ENGINE_TEST, PURE))


class Pr59WiringTest(unittest.TestCase):
    def test_tap_park_wiring(self):
        disp = board("cyberdeck_display.cc")
        game = body(disp, "void CyberdeckDisplay::UpdateGameRealtime()")
        self.assertIn("SetTapping(framepolicy::TapInteraction(", game)
        self.assertIn("kTabTama", game)
        self.assertIn("kTabRpg", game)
        self.assertIn("SfxPlayer::GetInstance().active(", game)
        tick = body(disp, "void CyberdeckDisplay::OnUiTick()")
        self.assertIn("UpdateGameRealtime();", tick)
        power = board("cyberdeck_power.cc")
        self.assertIn("in.tapping = tapping_.load();", power)
        self.assertIn("Update();", body(power, "void CyberdeckPower::SetTapping(bool on)"))
        sfx = board("sfx_player.cc")
        self.assertIn("active_until_us_.store(", body(sfx, "bool SfxPlayer::Post(Sound sound)"))
        self.assertIn("active_until_us_.store(", body(sfx, "void SfxPlayer::Task()"))

    def test_pinning_and_priorities_unchanged(self):
        fp = board("frame_policy.h")
        for name, value in (("kLvglPriority", 3), ("kFlushPriority", 6), ("kAfePriority", 5), ("kOpusPriority", 4),
                            ("kSfxPriority", 4), ("kAudioInputPriority", 8)):
            self.assertRegex(fp, rf"constexpr uint32_t {name} = {value};")
        # No task is created unpinned (the existing tskNO_AFFINITY uses only read a task's core).
        for name in ("sfx_player.cc", "cyberdeck_power.cc", "cyberdeck_display.cc", "cyberdeck_board.cc"):
            self.assertNotRegex(code_only(board(name)), r"xTaskCreate\w*\([^;]*tskNO_AFFINITY", name)
        self.assertIn("framepolicy::kAudioCore);", board("sfx_player.cc"))

    def test_mqtt_network_down_up(self):
        mqtt = (MAIN / "protocols" / "mqtt_protocol.cc").read_text(encoding="utf-8")
        down = body(mqtt, "void MqttProtocol::OnNetworkDown()")
        self.assertIn("mqtt_.reset();", down)
        self.assertIn("retry_paused_.store(true)", down)
        self.assertNotIn("NetworkReady()", code_only(down))  # the STA may still report its IP here
        up = body(mqtt, "void MqttProtocol::OnNetworkUp()")
        self.assertIn("mqtt_->IsConnected()", up)
        self.assertIn("StartMqttClient(false)", up)
        self.assertIn("virtual void OnNetworkDown() {}",
                      (MAIN / "protocols" / "protocol.h").read_text(encoding="utf-8"))
        app = (MAIN / "application.cc").read_text(encoding="utf-8")
        self.assertIn("protocol_->OnNetworkDown();", body(app, "void Application::HandleNetworkDisconnectedEvent()"))
        self.assertIn("protocol_->OnNetworkUp();", body(app, "void Application::HandleNetworkConnectedEvent()"))
        # Offline TALK still fails fast (PR #49).
        self.assertIn("SetError(Lang::Strings::SERVER_NOT_CONNECTED)", body(mqtt, "bool MqttProtocol::StartMqttClient("))

    def test_connected_notice_and_wake_banner(self):
        disp = board("cyberdeck_display.cc")
        show = body(disp, "void CyberdeckDisplay::ShowNotification(")
        self.assertIn("cyberdeck::NotificationMs(notification, Lang::Strings::CONNECTED_TO, duration_ms)", show)
        # The PR #51 banner rule in SetStatus is unchanged.
        self.assertIn("esp_timer_is_active(notification_timer_)", body(disp, "void CyberdeckDisplay::SetStatus("))

    def test_pairing_retry(self):
        b = board("cyberdeck_board.cc")
        tick = body(b, "void PairingRetryTick()")
        self.assertIn("esp_wifi_ap_get_sta_list", tick)
        self.assertIn("cyberdeck::PairingRetryDue(", tick)
        self.assertIn("in_config_mode_", tick)
        self.assertIn("wifi_enabled", tick)
        self.assertIn("quiet_config_reentry_ = true;", tick)
        self.assertIn("wifi.StopConfigAp();", tick)
        apply = body(b, "void ApplyWifi(bool on)")
        self.assertIn("esp_timer_stop(pairing_retry_timer_)", apply)
        self.assertIn("skip_unhandled_events = true", body(b, "void StartPairingRetry()"))
        wb = (MAIN / "boards" / "common" / "wifi_board.cc").read_text(encoding="utf-8")
        self.assertIn("quiet_config_reentry_", body(wb, "void WifiBoard::StartWifiConfigMode()"))
        self.assertIn("quiet_config_reentry_ = false;", body(wb, "void WifiBoard::OnNetworkEvent("))

    def test_medicine_ui_and_voice(self):
        page = board("tama_page.cc")
        self.assertIn('"MEDICINE\\t%s%u"', page)
        self.assertNotIn("DEEP CLEAN\\t", page)
        self.assertIn("CLEAN POOP\\tFREE", page)
        self.assertIn("case kActFarewell: return eng.Farewell();", page)
        self.assertIn("BuildFarewell();", body(page, "void TamaPage::RebuildPanel()"))
        game = board("tama_game.cc")
        self.assertIn('action == "medicine" || action == "clean_room"', game)
        self.assertIn('action == "farewell"', game)
        tool = board("cyberdeck_board.cc")
        self.assertIn('"clean_room", "medicine"', tool)
        self.assertIn('"farewell"', tool)

    def test_names_missing_log(self):
        cache = board("tama_cache.cc")
        self.assertIn("using the built-in names", body(cache, "void TamaCache::LoadNames()"))
        # Nocturnal still reads the built-in name (rule 41).
        self.assertIn("kSpecies", board("tama_engine.cc"))

    def test_saves_unchanged(self):
        self.assertIn("constexpr uint16_t kSaveVersion = 8;", board("tama_engine.h"))
        self.assertIn("constexpr uint16_t kSaveVersion = 2;", board("rpg_save.h"))

    def test_life_header_is_pure(self):
        text = board("tama_life.h")
        for banned in ("esp_", "lvgl", "freertos"):
            self.assertNotIn(banned, text.lower().replace("esp32", ""))


if __name__ == "__main__":
    unittest.main()

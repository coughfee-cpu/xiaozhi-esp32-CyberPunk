// PR #49: UI frame budget, wake-word parking, offline MQTT gate.
//
// From the PR #48 device log (A/B, Wi-Fi on vs off): the UI rendered at
// 8.0-11.8 fps with 130-319 ms worst UI-tick gaps WITH OR WITHOUT Wi-Fi, the
// MultiNet wake word kept running offline (nothing can answer it there), and
// the MQTT client kept resolving api.tenclass.net with the radio off (two 7 s
// DNS timeouts per retry on the main task, then an error alert). The causes and
// fixes are in CLAUDE.md rule 38; everything that decides something lives here,
// pure C++ (no ESP-IDF / LVGL), host-tested by test_cyberdeck_frame_policy.py.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace framepolicy {

// ------------------------------------------------------------ cores / prios
// The LVGL task renders on core 1. Before PR #49 the AFE + MultiNet task
// ("audio_afe", boosted to 5 by PR #48), the Opus codec task (4), the audio
// output task (4) and the SFX task (4) had NO core affinity: whenever core 0
// was busy they ran on core 1 above LVGL (3) and took its frames. They are now
// created on core 0 (kAudioCore), next to audio_input (8). The flush task on
// core 0 rises to 6 so frame N's rotate + send never waits behind MultiNet.
constexpr int kLvglCore = 1;
constexpr int kAudioCore = 0;
constexpr uint32_t kLvglPriority = 3;
constexpr uint32_t kFlushPriority = 6;
constexpr uint32_t kAfePriority = 5;
constexpr uint32_t kOpusPriority = 4;
constexpr uint32_t kAudioOutputPriority = 4;
constexpr uint32_t kSfxPriority = 4;
constexpr uint32_t kAudioInputPriority = 8;

struct TaskPlan {
    const char* name;
    int core;  // -1 = any core
    uint32_t priority;
};
constexpr TaskPlan kTaskPlan[] = {
    {"taskLVGL", kLvglCore, kLvglPriority},
    {"lcd_flush", kAudioCore, kFlushPriority},
    {"audio_input", kAudioCore, kAudioInputPriority},
    {"audio_afe", kAudioCore, kAfePriority},
    {"opus_codec", kAudioCore, kOpusPriority},
    {"audio_output", kAudioCore, kAudioOutputPriority},
    {"sfx", kAudioCore, kSfxPriority},
};

// Nothing above LVGL's priority may be able to run on LVGL's core, except the
// music decoder / writer (6 / 7), which only run while a song plays.
constexpr bool CanStarveLvgl(const TaskPlan& t) {
    return t.priority > kLvglPriority && (t.core < 0 || t.core == kLvglCore);
}
constexpr bool PlanKeepsLvglFree() {
    for (const auto& t : kTaskPlan) {
        if (t.core == kLvglCore && t.priority == kLvglPriority) continue;  // LVGL itself
        if (CanStarveLvgl(t)) return false;
    }
    return true;
}
static_assert(PlanKeepsLvglFree(), "no audio task above LVGL may run on LVGL's core");
static_assert(kFlushPriority > kAfePriority, "frame sends never wait behind the AFE / MultiNet");
static_assert(kFlushPriority < kAudioInputPriority, "the mic reader stays the highest audio task");
static_assert(kAfePriority > kOpusPriority, "the wake word outranks decoding");
static_assert(kLvglCore != kAudioCore, "UI and audio on different cores");

// ------------------------------------------------------- wake-word parking
// The wake word (AFE + MultiNet) is parked = EnableWakeWordDetection(false):
// no inference, no AFE feed. The codec is NOT touched: the speaker stays open
// while the screen is awake (rule 37 / PR #49), so SFX stay instant.
enum ParkReason : uint8_t {
    kParkNone = 0,
    kParkLocked = 1u << 0,   // locked, LOCK VOICE WAKE off (rule 17)
    kParkOffline = 1u << 1,  // Wi-Fi off in [ SET ] or no IP: nothing can answer
    kParkGame = 1u << 2,     // a real-time TAMA fight / RPG combat (GAME VOICE WAKE off)
    kParkTap = 1u << 3,      // PR #59: TAMA / RPG taps or one of their sounds (GAME VOICE WAKE off)
};

// PR #59: with Wi-Fi + the wake word, audio_input (AEC, p8) + audio_afe
// (MultiNet, p5) kept core 0 at 100 %: the p4 sfx / opus_codec / audio_output
// tasks got no CPU, so TAMA / RPG sounds never played outside fights (which
// park the wake word), and lcd_flush / shared-cache pressure made taps lag.
// Pinning and priorities stay; the wake word rests while the player is
// tapping a game tab or one of its sounds plays, and comes back kTapParkMs
// after the last touch / sound.
constexpr uint32_t kTapParkMs = 3000;
constexpr uint32_t kSfxActiveMs = 1500;  // a posted sound counts this long (longest OGG ~1 s)

constexpr bool TapInteraction(bool game_tab, uint32_t inactive_ms, bool sfx_active) {
    return game_tab && (inactive_ms < kTapParkMs || sfx_active);
}

struct WakeInputs {
    bool screen_awake = true;
    bool lock_voice = false;   // LOCK VOICE WAKE (cyberdeck_cfg "lock_voice")
    bool wifi_on = true;       // [ SET ] WI-FI
    bool net_up = true;        // station has an IP
    bool game_realtime = false;
    bool game_voice = false;   // GAME VOICE WAKE (cyberdeck_cfg "game_voice")
    bool tapping = false;      // PR #59: TapInteraction()
};

constexpr uint8_t ParkReasons(const WakeInputs& in) {
    uint8_t r = kParkNone;
    if (!in.screen_awake && !in.lock_voice) r |= kParkLocked;
    if (!in.wifi_on || !in.net_up) r |= kParkOffline;
    if (in.screen_awake && in.game_realtime && !in.game_voice) r |= kParkGame;
    if (in.screen_awake && in.tapping && !in.game_voice) r |= kParkTap;
    return r;
}

// Parking / restoring only ever happens in idle: a connecting / listening /
// speaking session is never interrupted (and the app owns the wake word then).
// Music keeps its own pause (MusicPlayer), so a restore waits for it to stop.
enum class ParkAction : uint8_t { kNone, kPark, kRestore };
constexpr ParkAction DecidePark(uint8_t reasons, bool parked, bool idle, bool music_audible) {
    if (!idle) return ParkAction::kNone;
    if (reasons != kParkNone) return parked ? ParkAction::kNone : ParkAction::kPark;
    if (parked && !music_audible) return ParkAction::kRestore;
    return ParkAction::kNone;
}

inline const char* ParkText(uint8_t reasons, char* buf, size_t n) {
    if (n == 0) return buf;
    const int len = snprintf(buf, n, "%s%s%s%s%s", reasons == 0 ? "none" : "",
                             (reasons & kParkLocked) ? "locked " : "", (reasons & kParkOffline) ? "offline " : "",
                             (reasons & kParkGame) ? "game " : "", (reasons & kParkTap) ? "tap" : "");
    size_t i = len < 0 ? 0 : (static_cast<size_t>(len) < n ? static_cast<size_t>(len) : n - 1);
    for (; i > 0 && buf[i - 1] == ' '; --i) buf[i - 1] = '\0';  // "game " -> "game"
    return buf;
}

// The TAMA shot meter / volleys on the VS screen, or RPG combat on the lane.
constexpr bool GameRealtime(bool tama_tab, bool tama_fight_shown, bool rpg_tab, bool rpg_engaged) {
    return (tama_tab && tama_fight_shown) || (rpg_tab && rpg_engaged);
}

// ------------------------------------------------------- idle redraw (PR #54)
// With Wi-Fi + the wake word live, core 0 runs audio_input (AEC) + the AFE /
// MultiNet; every full-frame redraw adds lcd_flush work and shared-cache
// traffic there (rule 42). While nothing moves on its own and the screen has
// not been touched for kTouchHoldMs, the idle TAMA habitat / RPG lane redraw at
// ~2 fps. Parked wake word (offline, locked, fights, combat, music) = today's
// rates; a touch or an animation brings the full rate back at once.
constexpr uint32_t kIdleRedrawMs = 500;      // TAMA timer period while idle-throttled
constexpr uint32_t kTouchHoldMs = 5000;      // full rate this long after the last touch
constexpr int kRpgIdleComposeEvery = 12;     // RPG: compose every 12th 40 ms tick (~2 fps)

// True when the idle throttle applies: the wake word really listens (running
// and not parked by the board), no touch for kTouchHoldMs, nothing animating.
constexpr bool IdleRedraw(bool wake_word_running, bool mic_parked, uint32_t inactive_ms, bool busy) {
    return wake_word_running && !mic_parked && inactive_ms >= kTouchHoldMs && !busy;
}

// TAMA page timer period: fights 40 ms (unchanged), idle-throttled 500 ms,
// otherwise the 125 ms habitat rate.
constexpr uint32_t TamaPeriodMs(bool fight_shown, bool idle_redraw, uint32_t tick_ms, uint32_t battle_ms) {
    return fight_shown ? battle_ms : idle_redraw ? kIdleRedrawMs : tick_ms;
}

// RPG lane: the engine keeps its 40 ms steps; only compose + invalidate are
// thinned while idle. Leaving idle composes on the very next tick.
struct ComposeThrottle {
    int count = 0;
    bool Due(bool idle) {
        if (!idle) {
            count = 0;
            return true;
        }
        if (++count >= kRpgIdleComposeEvery) {
            count = 0;
            return true;
        }
        return false;
    }
    // PR #55: compose on the next tick (e.g. the RPG drawer just closed).
    void Kick() { count = kRpgIdleComposeEvery - 1; }
};

// PR #55: why the idle throttle is off right now (printed in `UI frame`).
// Order: a fight / combat, the wake word parked (or not running), a menu /
// drawer covering the scene, a scene touch in the last kTouchHoldMs, then
// something animating on its own.
enum class IdleBlock : uint8_t { kNone, kFight, kParked, kMenu, kTouch, kAnim };
constexpr IdleBlock IdleBlockOf(bool wake_word_running, bool mic_parked, uint32_t since_scene_touch_ms, bool fight,
                                bool anim, bool menu = false) {
    return fight                                 ? IdleBlock::kFight
           : !wake_word_running || mic_parked    ? IdleBlock::kParked
           : menu                                ? IdleBlock::kMenu
           : since_scene_touch_ms < kTouchHoldMs ? IdleBlock::kTouch
           : anim                                ? IdleBlock::kAnim
                                                 : IdleBlock::kNone;
}
constexpr const char* IdleBlockText(IdleBlock b) {
    switch (b) {
        case IdleBlock::kNone: return "";
        case IdleBlock::kFight: return "fight";
        case IdleBlock::kParked: return "parked";
        case IdleBlock::kMenu: return "menu";
        case IdleBlock::kTouch: return "touch";
        case IdleBlock::kAnim: return "anim";
    }
    return "";
}
// PR #55: calm = the wake word listens and the scene (habitat / lane) was
// not touched for kTouchHoldMs. Menu rows, icons and the RPG drawer are not
// scene touches: they refresh the page once instead of 5 s at full rate.
// While calm, the TAMA wall patrol (a cosmetic idle loop) doesn't start.
constexpr bool Calm(bool wake_word_running, bool mic_parked, uint32_t since_scene_touch_ms) {
    return wake_word_running && !mic_parked && since_scene_touch_ms >= kTouchHoldMs;
}

// A time-based blink (on / off every half period), independent of the page
// tick rate: the TAMA "!" keeps its 1 s rhythm at 8 or 2 fps.
constexpr bool BlinkOn(uint32_t now_ms, uint32_t period_ms = 1000) {
    return period_ms != 0 && (now_ms % period_ms) >= period_ms / 2;
}

// ------------------------------------------------------------ MQTT gate
// MqttProtocol's reconnect timer and Start() asked lwIP for api.tenclass.net
// with the radio off: getaddrinfo() 202, "Failed to resolve MQTT host" after
// 7 s, "DNS resolution failed" after 7 more, then SetError -> an alert. Now a
// Wi-Fi board retries only with an IP; without one the retry pauses (logged
// once) and the Wi-Fi "connected" event resumes it at once.
enum class RetryAction : uint8_t { kConnect, kPause, kSkip };
struct MqttRetryGate {
    bool paused = false;
    uint32_t paused_count = 0;  // retries skipped while offline (diagnostics)

    // A reconnect timer fired / Start() was asked. `wifi_board`: other boards
    // (cellular) keep the stock behaviour.
    RetryAction OnRetry(bool wifi_board, bool net_up) {
        if (!wifi_board || net_up) {
            paused = false;
            return RetryAction::kConnect;
        }
        paused_count++;
        if (paused) return RetryAction::kSkip;  // already logged
        paused = true;
        return RetryAction::kPause;
    }
    // The network came up: reconnect now if a retry was paused (or the client
    // never connected). Returns true when the caller should start the client.
    bool OnNetworkUp(bool client_connected) {
        const bool resume = paused || !client_connected;
        paused = false;
        return resume;
    }
};
// An explicit user open (TALK / wake word) offline fails fast without DNS.
constexpr bool ShouldResolve(bool wifi_board, bool net_up) { return !wifi_board || net_up; }

// ----------------------------------------------------------- UI tick gaps
// The 100 ms UI tick's worst interval per diag window. The timer is paused
// while locked, so the first tick after a wake measured the whole lock
// (PR #48 log: "tick gap 19810 ms" after a 19773 ms lock). Reset() on wake
// and on lock; gaps are only measured between two awake ticks.
constexpr uint32_t kUiTickMs = 100;
constexpr uint32_t kSpikeGapMs = 150;       // >= 50 ms late: one spike line
constexpr uint32_t kSpikeMinSpacingMs = 2000;
struct TickGapTracker {
    int64_t last_ms = -1;
    uint32_t max_gap_ms = 0;
    void Reset() { last_ms = -1; }
    // Returns this tick's gap (0 for the first tick after a reset).
    uint32_t OnTick(int64_t now_ms) {
        uint32_t gap = 0;
        if (last_ms >= 0 && now_ms >= last_ms) {
            gap = static_cast<uint32_t>(now_ms - last_ms);
            if (gap > max_gap_ms) max_gap_ms = gap;
        }
        last_ms = now_ms;
        return gap;
    }
    uint32_t TakeMax() {
        const uint32_t m = max_gap_ms;
        max_gap_ms = 0;
        return m;
    }
};
struct SpikeLimiter {
    int64_t last_ms = -1;
    bool Allow(uint32_t gap_ms, int64_t now_ms) {
        if (gap_ms < kSpikeGapMs) return false;
        if (last_ms >= 0 && now_ms - last_ms < static_cast<int64_t>(kSpikeMinSpacingMs)) return false;
        last_ms = now_ms;
        return true;
    }
};

// ------------------------------------------------------------ frame stats
// Per diag window: LVGL render (REFR_START -> RENDER_READY, incl. layout),
// panel flush (rotate + QSPI on the flush task), flush wait (LVGL blocked on
// the previous frame), touch read interval, and the slowest LVGL timer
// callback (which one). Times in microseconds, printed in ms.
struct Span {
    uint32_t count = 0;
    uint64_t sum_us = 0;
    uint32_t max_us = 0;
    void Add(uint32_t us) {
        count++;
        sum_us += us;
        if (us > max_us) max_us = us;
    }
    uint32_t avg_ms_x10() const { return count == 0 ? 0 : static_cast<uint32_t>(sum_us / count / 100); }
    uint32_t max_ms() const { return (max_us + 500) / 1000; }
};

enum class TimerId : uint8_t { kNone, kUi, kSleep, kTama, kRpg, kMp3, kCount };
inline const char* TimerName(TimerId t) {
    switch (t) {
        case TimerId::kUi: return "ui";
        case TimerId::kSleep: return "sleep";
        case TimerId::kTama: return "tama";
        case TimerId::kRpg: return "rpg";
        case TimerId::kMp3: return "mp3";
        default: return "-";
    }
}

struct FrameWindow {
    Span render;
    Span flush;
    Span wait;
    uint32_t touch_gap_max_ms = 0;
    uint32_t slowest_cb_us = 0;
    TimerId slowest_cb = TimerId::kNone;
    void AddTimer(TimerId id, uint32_t us) {
        if (us > slowest_cb_us) {
            slowest_cb_us = us;
            slowest_cb = id;
        }
    }
    void AddTouchGap(uint32_t ms) {
        if (ms > touch_gap_max_ms) touch_gap_max_ms = ms;
    }
    void Clear() { *this = FrameWindow{}; }
};

// "render 31.4/58 ms flush 12.1/15 wait 0.4/3 touch 12 ms cb tama 41 ms"
inline int FormatFrameWindow(char* out, size_t n, const FrameWindow& w) {
    const uint32_t r = w.render.avg_ms_x10(), f = w.flush.avg_ms_x10(), q = w.wait.avg_ms_x10();
    return snprintf(out, n,
                    "render %lu.%lu/%lu ms, flush %lu.%lu/%lu, wait %lu.%lu/%lu, touch gap %lu ms, slowest cb %s %lu ms",
                    static_cast<unsigned long>(r / 10), static_cast<unsigned long>(r % 10),
                    static_cast<unsigned long>(w.render.max_ms()), static_cast<unsigned long>(f / 10),
                    static_cast<unsigned long>(f % 10), static_cast<unsigned long>(w.flush.max_ms()),
                    static_cast<unsigned long>(q / 10), static_cast<unsigned long>(q % 10),
                    static_cast<unsigned long>(w.wait.max_ms()), static_cast<unsigned long>(w.touch_gap_max_ms),
                    TimerName(w.slowest_cb), static_cast<unsigned long>((w.slowest_cb_us + 500) / 1000));
}

// ------------------------------------------------------- fixed-step clock
// TAMA fights (shot meter, volleys, flashes, the 4 s timeout, result / banner)
// advanced one 40 ms step per page-timer call: at 8 fps the meter swept, and
// the fight ran, at a third of real time. Now the page converts elapsed time
// into whole steps (fixed timestep with catch-up, capped so a stall or a
// paused tab never fast-forwards). Rendering happens once after the steps.
struct FixedStepClock {
    uint32_t step_ms = 40;
    uint32_t max_catch_up_ms = 250;
    uint32_t acc_ms = 0;
    int64_t last_ms = -1;
    void Reset() {
        last_ms = -1;
        acc_ms = 0;
    }
    // Whole steps to run now. The first call after a Reset() runs one step.
    int Advance(int64_t now_ms) {
        if (last_ms < 0 || now_ms < last_ms) {
            last_ms = now_ms;
            acc_ms = 0;
            return 1;
        }
        uint32_t gap = static_cast<uint32_t>(now_ms - last_ms);
        last_ms = now_ms;
        if (gap > max_catch_up_ms) gap = max_catch_up_ms;
        acc_ms += gap;
        const int steps = static_cast<int>(acc_ms / step_ms);
        acc_ms %= step_ms;
        return steps;
    }
};

// ------------------------------------------------------ idle silence path
// The speaker stays open while the screen is awake; the I2S driver clears TX
// to zeros on its own (auto_clear). A buffer of pure silence written while the
// high-pass / limiter are at rest skips both filters.
inline bool AllZero(const int16_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0) return false;
    }
    return true;
}

// ------------------------------------------------------------ render spike (PR #76)
// One line for a single LVGL render >= kRenderSpikeUs (at most one per
// kRenderSpikeSpacingMs): what was dirty for that frame and which flash / SD
// write ran around it. An NVS commit pauses the flash cache on both cores,
// so LVGL's render (core 1) stalls for its duration.
constexpr uint32_t kRenderSpikeUs = 50000;
constexpr int64_t kRenderSpikeSpacingMs = 2000;
struct RenderSpikeGate {
    int64_t last_ms = -1;
    bool Allow(uint32_t render_us, int64_t now_ms) {
        if (render_us < kRenderSpikeUs) return false;
        if (last_ms >= 0 && now_ms - last_ms < kRenderSpikeSpacingMs) return false;
        last_ms = now_ms;
        return true;
    }
};
// Union of invalidated areas (LVGL landscape coordinates, inclusive).
struct DirtyUnion {
    int count = 0;
    int32_t x1 = 0, y1 = 0, x2 = -1, y2 = -1;
    void Add(int32_t ax1, int32_t ay1, int32_t ax2, int32_t ay2) {
        if (ax2 < ax1 || ay2 < ay1) return;
        if (count == 0) {
            x1 = ax1; y1 = ay1; x2 = ax2; y2 = ay2;
        } else {
            if (ax1 < x1) x1 = ax1;
            if (ay1 < y1) y1 = ay1;
            if (ax2 > x2) x2 = ax2;
            if (ay2 > y2) y2 = ay2;
        }
        count++;
    }
    int32_t w() const { return count > 0 ? x2 - x1 + 1 : 0; }
    int32_t h() const { return count > 0 ? y2 - y1 + 1 : 0; }
    void Clear() { *this = DirtyUnion{}; }
    // PR D.1: a FULL-render-mode refresh request (LVGL sends no area then):
    // the whole screen, counted as one request.
    bool full = false;
    void AddFullScreen(int32_t w, int32_t h) {
        Add(0, 0, w - 1, h - 1);
        full = true;
    }
};
// Where a write [ws, we] sits relative to a render [rs, re] (all us):
// "none", "<tag> running (N ms in)", "<tag> during render (took N ms)",
// "<tag> N ms before (took M ms)", "<tag> N ms after".
inline int DescribeWrite(char* out, size_t n, const char* tag, int64_t ws, int64_t we, int64_t rs, int64_t re,
                         bool running) {
    if (tag == nullptr || ws <= 0) return snprintf(out, n, "none");
    if (running) return snprintf(out, n, "%s running (%lld ms in)", tag, static_cast<long long>((re - ws) / 1000));
    const long long took = static_cast<long long>((we - ws) / 1000);
    if (ws <= re && we >= rs) return snprintf(out, n, "%s during render (took %lld ms)", tag, took);
    if (we < rs) {
        return snprintf(out, n, "%s %lld ms before (took %lld ms)", tag, static_cast<long long>((rs - we) / 1000),
                        took);
    }
    return snprintf(out, n, "%s %lld ms after", tag, static_cast<long long>((ws - re) / 1000));
}

}  // namespace framepolicy

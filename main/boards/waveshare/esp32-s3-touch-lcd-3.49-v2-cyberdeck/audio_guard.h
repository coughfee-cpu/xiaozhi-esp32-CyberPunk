#ifndef CYBERDECK_AUDIO_GUARD_H
#define CYBERDECK_AUDIO_GUARD_H

// PR #48: pure (no ESP-IDF / LVGL) pieces of the fix for the "Wi-Fi / Anya
// connected" lag, the IDLE0 task watchdog, the AFE(FEED) ringbuffer overflow
// and the silent / late TAMA + RPG sound effects. Host-tested by
// scripts/tests/test_cyberdeck_audio_guard.py.
//
// Root cause (PR #47 device log):
// - The wake word opens the input first, so esp_codec_dev configures TX (the
//   duplex clock master) from the 4 ch record format. The first sound after
//   that (a TAMA tap) opened the output while TDM RX was streaming, and
//   esp_codec_dev disabled + re-slotted TX under the running RX ("extended slot
//   bits from 32 to 64"). 3.4 s later AFE(FEED) overflowed and IDLE0 starved
//   with audio_input running on core 0.
// - BoxAudioCodec::Read() reports success even when the read failed, so a
//   broken / disabled RX made audio_input (prio 8, core 0) spin and feed the AFE
//   faster than real time.
// - The MultiNet wake word only runs once Wi-Fi is up (offline the app stays in
//   "starting"), and its AFE task (prio 3, like LVGL) plus the Opus decoder
//   (prio 2) lost the CPU to TAMA's 8 FPS full-frame redraws: SFX packets sat
//   undecoded until the static ANYA tab freed the CPU, then burst out late.

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace audioguard {

// ------------------------------------------------------------- duplex order
// TX is configured before RX, always. Each open is a list of steps the codec
// runs in order under its power mutex:
// - kEnsureTx / kEnsureRx: enable a channel PR #47 forced off (or esp_codec_dev
//   left off) before esp_codec_dev's open disables it again, so no
//   "i2s_channel_disable: the channel has not been enabled yet" errors.
// - kOpenOutput before kOpenInput: esp_codec_dev then extends TX's slots with
//   RX still disabled (its "peer extend" path) instead of re-slotting TX under
//   a running TDM RX.
// - An output opened while the input already runs (rare: LOCK VOICE WAKE
//   locked, then a sound) closes the input, opens the output, and reopens the
//   input.
enum class Step : uint8_t {
    kEnsureTx,
    kEnsureRx,
    kOpenOutput,
    kOpenInput,
    kCloseInput,   // raw close (no PR #47 force-off in the middle of a plan)
    kCloseOutput,
    kDeferClose,   // keep the output open (screen awake)
    kForceOff,     // both devices closed: PR #47 ForceI2sOffIfIdleLocked
};

struct DuplexState {
    bool in_open = false;
    bool out_open = false;
    // Screen awake: the output stays open (PR #48: while the input runs; PR #49:
    // always), so a sound never reconfigures TX mid-stream and SFX start
    // without the codec open.
    bool keep_output = false;
};

constexpr int kMaxSteps = 8;

struct Plan {
    Step steps[kMaxSteps] = {};
    int count = 0;
    constexpr void Add(Step s) {
        if (count < kMaxSteps) steps[count++] = s;
    }
};

constexpr Plan PlanOpenInput(const DuplexState& s) {
    Plan p;
    if (s.in_open) return p;
    if (s.keep_output && !s.out_open) {
        p.Add(Step::kEnsureTx);
        p.Add(Step::kOpenOutput);
    }
    p.Add(Step::kEnsureRx);
    p.Add(Step::kEnsureTx);
    p.Add(Step::kOpenInput);
    return p;
}

constexpr Plan PlanOpenOutput(const DuplexState& s) {
    Plan p;
    if (s.out_open) return p;
    if (s.in_open) {
        p.Add(Step::kCloseInput);
        p.Add(Step::kEnsureTx);
        p.Add(Step::kOpenOutput);
        p.Add(Step::kEnsureRx);
        p.Add(Step::kEnsureTx);
        p.Add(Step::kOpenInput);
        return p;
    }
    p.Add(Step::kEnsureTx);
    p.Add(Step::kOpenOutput);
    return p;
}

constexpr Plan PlanCloseOutput(const DuplexState& s) {
    Plan p;
    if (!s.out_open) return p;
    // PR #49: deferred whenever the screen is awake, input open or not, so a
    // parked wake word (input closed by the 15 s power timer) never makes the
    // next sound reopen the codec. Locked: keep is off and it closes.
    if (s.keep_output) {
        p.Add(Step::kDeferClose);
        return p;
    }
    p.Add(Step::kCloseOutput);
    if (!s.in_open) p.Add(Step::kForceOff);
    return p;
}

constexpr Plan PlanCloseInput(const DuplexState& s) {
    Plan p;
    if (!s.in_open) return p;
    p.Add(Step::kCloseInput);
    if (!s.out_open) p.Add(Step::kForceOff);
    return p;
}

inline const char* StepName(Step s) {
    switch (s) {
        case Step::kEnsureTx: return "ensure-tx";
        case Step::kEnsureRx: return "ensure-rx";
        case Step::kOpenOutput: return "open-out";
        case Step::kOpenInput: return "open-in";
        case Step::kCloseInput: return "close-in";
        case Step::kCloseOutput: return "close-out";
        case Step::kDeferClose: return "defer-close";
        case Step::kForceOff: return "force-off";
    }
    return "?";
}

// ---------------------------------------------------------------- input pacer
// audio_input (prio 8, core 0) must block on the I2S DMA. CyberdeckAudioCodec
// ::Read() runs every read through this: a failed read always sleeps
// (kErrorSleepMs), and reads that run ahead of the wall clock by more than
// kSlackUs (the DMA ring plus scheduling jitter) sleep until they are back on
// time. Falling far behind (a stall) resyncs instead of letting a later burst
// count as "ahead".
class InputPacer {
public:
    static constexpr int64_t kSlackUs = 120000;
    static constexpr int64_t kResyncBehindUs = 1000000;
    static constexpr int kErrorSleepMs = 10;
    static constexpr int kMaxSleepMs = 50;

    void Reset(int64_t now_us) {
        start_us_ = now_us;
        audio_us_ = 0;
        started_ = true;
    }

    // A read of `frames` frames at `rate_hz` returned at now_us. Returns the
    // milliseconds to sleep (0 = on time).
    int OnRead(int64_t now_us, uint32_t frames, uint32_t rate_hz) {
        if (!started_) Reset(now_us);
        if (rate_hz == 0) return kErrorSleepMs;
        audio_us_ += static_cast<int64_t>(frames) * 1000000 / rate_hz;
        const int64_t elapsed = now_us - start_us_;
        const int64_t ahead = audio_us_ - elapsed;
        if (ahead < -kResyncBehindUs) {
            start_us_ = now_us - audio_us_;  // stalled: start over from here
            resyncs_++;
            return 0;
        }
        if (ahead <= kSlackUs) return 0;
        throttled_++;
        int64_t ms = (ahead - kSlackUs) / 1000 + kErrorSleepMs;
        return static_cast<int>(ms > kMaxSleepMs ? kMaxSleepMs : ms);
    }

    int OnError() {
        errors_++;
        return kErrorSleepMs;
    }

    uint32_t throttled() const { return throttled_; }
    uint32_t errors() const { return errors_; }
    uint32_t resyncs() const { return resyncs_; }

private:
    int64_t start_us_ = 0;
    int64_t audio_us_ = 0;
    bool started_ = false;
    uint32_t throttled_ = 0;
    uint32_t errors_ = 0;
    uint32_t resyncs_ = 0;
};

// FreeRTOS ticks for a sleep: at least one (rule 11: pdMS_TO_TICKS(5) is 0 at
// 100 Hz and vTaskDelay(0) never lets lower priorities run).
constexpr uint32_t SleepTicks(int ms, uint32_t tick_rate_hz) {
    const uint32_t t = ms <= 0 ? 0 : static_cast<uint32_t>(ms) * tick_rate_hz / 1000;
    return t == 0 ? 1 : t;
}

// ------------------------------------------------------------------ SFX queue
// TAMA / RPG sounds are queued from LVGL callbacks (never blocking) and played
// by the cyberdeck "sfx" task. An entry older than kSfxTtlUs is dropped, never
// played late; the same sound pending twice is one entry; a full queue drops
// its oldest entry (the newest tap wins).
//
// PR #58: kSfxTtlUs only covers the time before the sfx task first handles a
// sound. Once it has seen it and the sound waits behind the previous sound
// (SfxBlock::kBusy: our own popup.ogg is 480 ms, success.ogg 1020 ms), it may
// wait up to kSfxWaitCapUs from its post: a chirp after a click used to expire
// at 400 ms while the click was still playing.
constexpr int64_t kSfxTtlUs = 400000;
constexpr int64_t kSfxWaitCapUs = 1200000;
constexpr int kSfxQueueLen = 4;

struct SfxItem {
    uint8_t sound = 0;
    int64_t at_us = 0;
    bool waiting = false;  // PR #58: the task saw it and it waits behind a sound
};

constexpr int64_t SfxTtlOf(const SfxItem& it) { return it.waiting ? kSfxWaitCapUs : kSfxTtlUs; }
constexpr bool SfxStale(const SfxItem& it, int64_t now_us) { return now_us - it.at_us > SfxTtlOf(it); }

class SfxQueue {
public:
    // Returns false when an older entry had to be dropped to make room.
    bool Push(uint8_t sound, int64_t now_us) {
        for (int i = 0; i < count_; i++) {
            if (items_[i].sound == sound) {
                items_[i].at_us = now_us;  // coalesce: one entry per sound
                return true;
            }
        }
        bool room = true;
        if (count_ == kSfxQueueLen) {
            RemoveAt(0);
            dropped_++;
            room = false;
        }
        items_[count_++] = SfxItem{sound, now_us};
        return room;
    }

    // The oldest entry still within the TTL; stale ones are dropped.
    bool Pop(int64_t now_us, SfxItem* out) {
        while (count_ > 0) {
            SfxItem it = items_[0];
            RemoveAt(0);
            if (SfxStale(it, now_us)) {
                expired_++;
                continue;
            }
            *out = it;
            return true;
        }
        return false;
    }

    // Peek without removing (the task waits for the speaker to be free).
    bool Front(SfxItem* out) const {
        if (count_ == 0) return false;
        *out = items_[0];
        return true;
    }

    void ExpireOlderThan(int64_t now_us) {
        while (count_ > 0 && SfxStale(items_[0], now_us)) {
            RemoveAt(0);
            expired_++;
        }
    }

    // PR #53: drops every stale entry, wherever it sits (a coalesced entry
    // can be fresher than the one after it). Post() and the diag call it, so
    // `queued` can't look frozen while the sfx task is starved: stale sounds
    // count as dropped at once instead of when the task next runs.
    void ExpireAll(int64_t now_us) {
        for (int i = 0; i < count_;) {
            if (SfxStale(items_[i], now_us)) {
                RemoveAt(i);
                expired_++;
            } else {
                i++;
            }
        }
    }

    // PR #58: the task found the speaker busy: every queued sound has now been
    // handled once and may wait up to kSfxWaitCapUs (still never played late
    // beyond that).
    void MarkWaiting() {
        for (int i = 0; i < count_; i++) items_[i].waiting = true;
    }

    void Clear() { count_ = 0; }
    int size() const { return count_; }
    uint32_t dropped() const { return dropped_; }
    uint32_t expired() const { return expired_; }

private:
    void RemoveAt(int i) {
        for (int j = i; j + 1 < count_; j++) items_[j] = items_[j + 1];
        count_--;
    }
    SfxItem items_[kSfxQueueLen];
    int count_ = 0;
    uint32_t dropped_ = 0;
    uint32_t expired_ = 0;
};

// Why a sound effect may not play right now (checked again at play time).
enum class SfxBlock : uint8_t {
    kNone,
    kState,     // a voice session / activation / error owns the speaker
    kMusic,     // music audible
    kClip,      // an SD voice clip plays
    kDnd,       // Do Not Disturb
    kBusy,      // the previous sound is still being decoded / played
};

constexpr SfxBlock SfxGate(bool state_allows, bool music_audible, bool clip_playing, bool dnd,
                           bool playback_idle) {
    return !state_allows    ? SfxBlock::kState
           : music_audible  ? SfxBlock::kMusic
           : clip_playing   ? SfxBlock::kClip
           : dnd            ? SfxBlock::kDnd
           : !playback_idle ? SfxBlock::kBusy
                            : SfxBlock::kNone;
}

// kBusy waits (until the TTL); every other block drops the sound.
constexpr bool SfxShouldWait(SfxBlock b) { return b == SfxBlock::kBusy; }

// ------------------------------------------------------------ task priorities
// Real-time audio outranks UI rendering (LVGL 3) but stays below audio_input
// (8). PR #49: these tasks are created on core 0 (audio_task_cores.h), so the
// boosts no longer preempt LVGL on core 1; lcd_flush (core 0) rose to 6, above
// them (frame_policy.h kTaskPlan).
struct PrioBoost {
    const char* task;
    uint32_t priority;
};
constexpr uint32_t kLvglPriority = 3;
constexpr uint32_t kFlushPriority = 6;
constexpr uint32_t kAudioInputPriority = 8;
constexpr PrioBoost kPrioBoosts[] = {
    {"audio_afe", 5},   // AFE fetch + MultiNet wake word (stock 3)
    {"opus_codec", 4},  // decodes TTS and every SFX (stock 2)
};
constexpr bool BoostsValid() {
    for (const auto& b : kPrioBoosts) {
        if (b.priority <= kLvglPriority || b.priority >= kAudioInputPriority) return false;
    }
    return true;
}
static_assert(BoostsValid(), "audio boosts must sit between LVGL and audio_input");

// ------------------------------------------------------------- redraw gating
// FULL render mode redraws the whole 640 x 172 frame for any invalidation, so
// a habitat frame identical to the last one is not invalidated at all.
inline uint32_t HashFrame(const uint16_t* px, size_t count) {
    uint32_t h = 2166136261u;
    size_t i = 0;
    for (; i + 1 < count; i += 2) {
        const uint32_t w = static_cast<uint32_t>(px[i]) | (static_cast<uint32_t>(px[i + 1]) << 16);
        h = (h ^ w) * 16777619u;
    }
    if (i < count) h = (h ^ px[i]) * 16777619u;
    return h;
}

class RedrawGate {
public:
    // True when the frame must be invalidated.
    bool Changed(uint32_t hash, bool force) {
        if (force || !have_ || hash != last_) {
            last_ = hash;
            have_ = true;
            drawn_++;
            return true;
        }
        skipped_++;
        return false;
    }
    void Reset() { have_ = false; }
    uint32_t drawn() const { return drawn_; }
    uint32_t skipped() const { return skipped_; }

private:
    uint32_t last_ = 0;
    bool have_ = false;
    uint32_t drawn_ = 0;
    uint32_t skipped_ = 0;
};

// The ANYA portrait / HUD only update while the ANYA tab is shown and the
// screen is awake; showing the tab again forces one fresh update.
constexpr bool AnyaWorkDue(bool anya_shown, bool asleep) { return anya_shown && !asleep; }

// -------------------------------------------------------------- diagnostics
struct UiDiag {
    const char* tab = "?";
    const char* reason = "?";      // "tab", "periodic"
    uint32_t fps_x10 = 0;          // frames flushed per second x 10
    uint32_t max_tick_gap_ms = 0;  // the UI tick's worst late interval
    uint32_t free_sram = 0;
    uint32_t min_sram = 0;
    uint32_t free_psram = 0;
    uint32_t largest_psram = 0;  // PR C: largest free PSRAM block (fragmentation for the RPG cache)
    const char* device_state = "?";
    bool i2s_out_open = false;
    bool i2s_in_open = false;
    int sfx_queued = 0;
    uint32_t sfx_played = 0;
    uint32_t sfx_dropped = 0;  // full + expired + blocked
    // PR #58: the dropped split + the worst post-to-play delay in the window.
    uint32_t sfx_expired = 0;
    uint32_t sfx_full = 0;
    uint32_t sfx_blocked = 0;
    uint32_t sfx_worst_delay_ms = 0;
    uint32_t input_throttled = 0;
    uint32_t input_errors = 0;
    uint32_t habitat_skipped = 0;
    uint32_t afe_behind = 0;  // PR #53: seconds the AFE fetched under 90 % of real time
};

inline int FormatUiDiag(char* buf, size_t n, const UiDiag& d) {
    return snprintf(buf, n,
                    "UI diag (%s): tab %s, %u.%u fps, tick gap %u ms, sram %u free / %u min, psram %u KB (largest %u KB), "
                    "state %s, i2s in %s out %s, sfx %d queued %u played %u dropped (expired %u full %u "
                    "blocked %u) worst %u ms, input throttled %u errors %u, habitat skipped %u, afe_behind %u",
                    d.reason, d.tab, static_cast<unsigned>(d.fps_x10 / 10), static_cast<unsigned>(d.fps_x10 % 10),
                    static_cast<unsigned>(d.max_tick_gap_ms), static_cast<unsigned>(d.free_sram),
                    static_cast<unsigned>(d.min_sram), static_cast<unsigned>(d.free_psram / 1024),
                    static_cast<unsigned>(d.largest_psram / 1024), d.device_state,
                    d.i2s_in_open ? "open" : "closed", d.i2s_out_open ? "open" : "closed", d.sfx_queued,
                    static_cast<unsigned>(d.sfx_played), static_cast<unsigned>(d.sfx_dropped),
                    static_cast<unsigned>(d.sfx_expired), static_cast<unsigned>(d.sfx_full),
                    static_cast<unsigned>(d.sfx_blocked), static_cast<unsigned>(d.sfx_worst_delay_ms),
                    static_cast<unsigned>(d.input_throttled), static_cast<unsigned>(d.input_errors),
                    static_cast<unsigned>(d.habitat_skipped), static_cast<unsigned>(d.afe_behind));
}

// fps x 10 from a frame count over an interval.
constexpr uint32_t FpsX10(uint32_t frames, uint32_t interval_ms) {
    return interval_ms == 0 ? 0 : static_cast<uint32_t>(static_cast<uint64_t>(frames) * 10000 / interval_ms);
}

// --------------------------------------------------------- optional SD clips
// /sdcard/voice is listed once at mount. An event has a clip when
// "<event>_master.wav", "<event>_coughfee.wav" or "<event>.wav" is in the
// listing (case-insensitive: FAT short names may be upper case). Missing
// optional clips (e.g. "henshin") are logged once, never per press, and never
// probed with a file open on the caller's task (an LVGL callback for the
// portrait long press).
inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

inline bool EqualsNoCase(const char* a, const char* b) {
    for (; *a && *b; a++, b++) {
        if (Lower(*a) != Lower(*b)) return false;
    }
    return *a == *b;
}

// True when `file` is a clip for `event`.
inline bool ClipMatches(const char* file, const char* event) {
    static const char* const kSuffixes[] = {"_master.wav", "_coughfee.wav", ".wav"};
    size_t el = 0;
    while (event[el]) el++;
    for (size_t i = 0; i < el; i++) {
        if (file[i] == '\0' || Lower(file[i]) != Lower(event[i])) return false;
    }
    for (const char* suffix : kSuffixes) {
        if (EqualsNoCase(file + el, suffix)) return true;
    }
    return false;
}


// ------------------------------------------------------------- speaker amp
// PR #50: TCA9554 EXIO7 is the speaker amplifier's control pin (Waveshare's V2
// demo calls it NS_MODE and drives it high; AUDIO_CODEC_PA_PIN is NC). It used
// to stay high forever, so the class-D amp idled through every screen lock.
// Now it follows the codec output, and only a real close turns it off:
// - kOpenOutput: codec open -> EXIO7 high (if it was low) -> a short settle
//   -> the 60 ms DMA silence -> audio. The DAC is biased before the amp
//   wakes, so there is no pop, and the first word is not clipped.
// - kCloseOutput: EXIO7 low -> codec close. That step only runs while
//   keep_output is off (screen locked, PlanCloseOutput); awake, the output
//   close is deferred and the amp stays on, so TAMA / UI sounds stay instant.
// - Boot: high (Tca9554Latch), on = true.
// - A test override (MCP self.cyberdeck.speaker_amp_test) holds the pin low for
//   a few seconds without changing `on`, to prove on the device that low really
//   silences the amp.
// Settle after raising EXIO7, before the priming silence (only on the first
// sound after a lock; the pin is already high while the screen is awake).
constexpr int kAmpSettleMs = 20;

struct AmpGate {
    bool on = true;         // what the codec output wants (EXIO7 high)
    bool test_low = false;  // speaker_amp_test: pin forced low
    // Called right after the codec output opened. True = raise the pin now
    // (and settle before the priming silence).
    bool OnOutputOpened() {
        if (on) return false;
        on = true;
        return !test_low;
    }
    // Called right before the codec output closes. True = drop the pin first.
    // Never while keep_output (awake): that close is deferred anyway.
    bool OnOutputClosing(bool keep_output) {
        if (!on || keep_output) return false;
        on = false;
        return !test_low;
    }
    // The level the pin should have now.
    bool pin_high() const { return on && !test_low; }
};

}  // namespace audioguard

#endif  // CYBERDECK_AUDIO_GUARD_H

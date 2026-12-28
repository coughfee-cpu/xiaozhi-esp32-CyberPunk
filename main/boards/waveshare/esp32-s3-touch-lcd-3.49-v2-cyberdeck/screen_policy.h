#pragma once
// Which device states hold the screen awake (reset the auto-lock timer).
// Pure C++, host-tested (scripts/tests/test_cyberdeck_ui_policy.py).
//
// Only an active voice session does: connecting / listening / speaking.
// Starting, Wi-Fi configuring (pairing portal), activating, notifying and
// errors must NOT hold it, or the screen never auto-locks before Wi-Fi is set
// up (the PR #30 device test). An SD clip playing is handled by the caller.

#include "device_state.h"

namespace cyberdeck {

constexpr bool StateHoldsScreenAwake(DeviceState state) {
    return state == kDeviceStateConnecting || state == kDeviceStateListening ||
           state == kDeviceStateSpeaking || state == kDeviceStateUpgrading;
}

// TAMA sound effects (pet taps, buttons, alerts, battle hits) need only a
// free speaker, not a server: they play while idle AND while the app is still
// starting or pairing (PR #32: they were idle-only, so a deck that hadn't
// joined Wi-Fi yet was silent). PR #58: also while activating: with Wi-Fi on
// the app sits there (server check / activation) and TAMA was silent the whole
// time; the SFX task still waits for a busy speaker (IsPlaybackIdle), so a
// code read-out isn't cut. A voice session, a notification, an update or an
// error keeps the speaker.
constexpr bool StateAllowsSfx(DeviceState state) {
    return state == kDeviceStateIdle || state == kDeviceStateStarting ||
           state == kDeviceStateWifiConfiguring || state == kDeviceStateActivating;
}

// PR #59 (C1): the app shows "CONNECTED_TO <network>" for 30 s, and while
// idle the PR #51 banner rule keeps it over the status text, so after a Wi-Fi
// OFF -> ON the deck looked busy long after it was ready. Board-only: that one
// notice ends after kConnectedNoticeMs; the 5 s wake banner and every other
// notification keep the duration they were given.
constexpr int kConnectedNoticeMs = 4000;

constexpr bool StartsWith(const char* text, const char* prefix) {
    if (text == nullptr || prefix == nullptr || *prefix == '\0') return false;
    for (; *prefix != '\0'; ++text, ++prefix) {
        if (*text != *prefix) return false;
    }
    return true;
}

constexpr int NotificationMs(const char* text, const char* connected_prefix, int duration_ms) {
    if (StartsWith(text, connected_prefix) && (duration_ms <= 0 || duration_ms > kConnectedNoticeMs)) {
        return kConnectedNoticeMs;
    }
    return duration_ms;
}

// PR #59 (C2): the 60 s connect timeout drops a deck with a saved network
// into pairing (配网模式) for good, e.g. after the hotspot was briefly off.
// Every kPairingRetryS the board retries the saved network, but only while
// pairing, Wi-Fi is ON in [ SET ], a network is saved and no phone is on the
// pairing hotspot (never kick someone off mid-setup). A failed try returns to
// pairing quietly (no second WIFICONFIG alert / sound).
constexpr int kPairingRetryS = 180;

constexpr bool PairingRetryDue(bool in_config_mode, bool wifi_on, bool have_saved, int ap_clients) {
    return in_config_mode && wifi_on && have_saved && ap_clients == 0;
}

}  // namespace cyberdeck

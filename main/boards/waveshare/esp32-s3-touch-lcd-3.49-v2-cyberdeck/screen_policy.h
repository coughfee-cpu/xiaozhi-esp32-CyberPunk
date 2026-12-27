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

}  // namespace cyberdeck

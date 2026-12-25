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

}  // namespace cyberdeck

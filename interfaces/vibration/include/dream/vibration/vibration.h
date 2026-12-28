#pragma once

#include <cstdint>
#include <string_view>

namespace dream::vibration {

// Shakes the device the game runs on, such as a phone in the player's hands (ADR 0155). A gamepad
// is shaken with input_device::InputDevice::rumble instead.
class Vibration {
public:
    static constexpr std::string_view k_module_interface = "vibration";

    virtual ~Vibration() = default;

    // Whether the device can. False with `null`.
    [[nodiscard]] virtual bool available() const = 0;

    // Vibrates for `milliseconds`, replacing any vibration before, and returns at once. `strength`
    // goes from 0, which stops, to 1; phones whose motor has a single strength use it for all but
    // 0. False when the device can't. True doesn't mean the player felt it: the system's settings
    // may have vibration off.
    virtual bool vibrate(float strength, std::uint32_t milliseconds) = 0;
};

} // namespace dream::vibration

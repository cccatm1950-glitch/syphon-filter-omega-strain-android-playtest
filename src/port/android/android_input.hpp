#pragma once
#include "../platform/keyboard_pad.hpp"
#include "../platform/gamepad_reports.hpp"
#include <optional>

namespace omega {
class HostWindow;
void set_android_active_host(HostWindow* host);
void set_android_key_state(int virtual_key, bool down);
void clear_android_key_state();
KeyboardState android_keyboard_state();

// Native Android controller state, translated to the game's DualShock 2 report.
void set_android_gamepad_button(std::uint16_t button, std::size_t pressure_index, bool down);
void set_android_gamepad_axes(std::uint8_t left_x, std::uint8_t left_y,
                              std::uint8_t right_x, std::uint8_t right_y,
                              std::uint8_t left_trigger, std::uint8_t right_trigger,
                              std::uint16_t dpad);
void clear_android_gamepad_state();
struct AndroidGamepadSettings {
    float deadzone = 0.12F;
    float sensitivity = 1.0F;
    bool invert_look_y = false;
    bool swap_sticks = false;
};
void set_android_gamepad_settings(const AndroidGamepadSettings& settings);
std::optional<Ds2Pad> android_gamepad_state();

// Independent virtual controller state. Touch controls publish a complete pad
// snapshot here; it is merged with the physical controller at read time.
void set_android_virtual_gamepad_state(const std::optional<Ds2Pad>& state, bool axes_active = false);
void clear_android_virtual_gamepad_state();
}  // namespace omega

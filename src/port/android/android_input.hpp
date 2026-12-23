#pragma once
#include "../platform/keyboard_pad.hpp"

namespace omega {
void set_android_key_state(int virtual_key, bool down);
KeyboardState android_keyboard_state();
}  // namespace omega

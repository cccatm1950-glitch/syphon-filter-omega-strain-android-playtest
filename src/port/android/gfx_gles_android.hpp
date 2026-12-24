#pragma once

#include "gfx_device.hpp"
#include <cstdint>

namespace omega::gfx::gles {
class AndroidEglContext;
}

namespace omega::gfx {

// Live state shared by Android touch input and the native GLES overlay.
struct TouchOverlayState {
    std::uint16_t pressed_buttons = 0;
    bool left_stick_active = false;
    bool right_stick_active = false;
    float left_x = 0.0F, left_y = 0.0F;
    float right_x = 0.0F, right_y = 0.0F;
};
void set_android_touch_overlay_state(const TouchOverlayState& state);

// Creates a GLES device and swap chain for an already-attached Android EGL window.
// The EGL context must remain alive and current on the thread using this display.
Display create_android_window_display(gles::AndroidEglContext& context);

}  // namespace omega::gfx

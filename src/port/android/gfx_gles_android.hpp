#pragma once

#include "gfx_device.hpp"
#include <cstdint>

namespace omega::gfx::touch_layout {
struct Point { float x; float y; };
inline constexpr Point dpad_up{0.17F, 0.34F};
inline constexpr Point dpad_right{0.22F, 0.43F};
inline constexpr Point dpad_down{0.17F, 0.52F};
inline constexpr Point dpad_left{0.12F, 0.43F};
inline constexpr Point face_triangle{0.84F, 0.29F};
inline constexpr Point face_circle{0.92F, 0.41F};
inline constexpr Point face_cross{0.84F, 0.52F};
inline constexpr Point face_square{0.76F, 0.41F};
inline constexpr Point left_stick{0.20F, 0.79F};
inline constexpr Point right_stick{0.80F, 0.79F};
inline constexpr Point left_stick_click{0.38F, 0.66F};
inline constexpr Point right_stick_click{0.62F, 0.66F};
inline constexpr Point shoulder_l2{0.13F, 0.10F};
inline constexpr Point shoulder_l1{0.37F, 0.10F};
inline constexpr Point shoulder_r1{0.63F, 0.10F};
inline constexpr Point shoulder_r2{0.87F, 0.10F};
inline constexpr Point select{0.44F, 0.22F};
inline constexpr Point start{0.56F, 0.22F};
}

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

#pragma once

#include "gfx_device.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>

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

enum class Control : std::size_t {
    dpad_up, dpad_right, dpad_down, dpad_left,
    face_triangle, face_circle, face_cross, face_square,
    left_stick, right_stick, left_stick_click, right_stick_click,
    shoulder_l2, shoulder_l1, shoulder_r1, shoulder_r2, select, start
};
struct Settings {
    std::array<Point, 18> positions{{
        dpad_up, dpad_right, dpad_down, dpad_left,
        face_triangle, face_circle, face_cross, face_square,
        left_stick, right_stick, left_stick_click, right_stick_click,
        shoulder_l2, shoulder_l1, shoulder_r1, shoulder_r2, select, start
    }};
    float button_scale = 1.0F;  // D-pad and L3/R3
    float face_scale = 1.0F;
    float stick_scale = 1.0F;
    float bumper_scale = 1.35F;
    float menu_scale = 1.0F;
    float opacity = 1.0F;
    float stick_deadzone = 0.08F;
    float stick_sensitivity = 0.80F;
    float stick_response = 1.15F;
};
Settings get_settings();
void set_settings(const Settings& settings);
void set_settings_from_editor(const Settings& settings);
void set_layout_changed_callback(std::function<void(const Settings&)> callback);
inline Point position(const Settings& settings, Control control) {
    return settings.positions[static_cast<std::size_t>(control)];
}
inline constexpr float control_scale_min = 0.65F;
inline constexpr float control_scale_max = 1.50F;
// Radius in units of the shorter screen dimension. The editor and live overlay
// share these dimensions so guides, hit targets, and edge limits stay aligned.
inline float visual_radius_units(const Settings& settings, Control control) {
    switch (control) {
    case Control::left_stick:
    case Control::right_stick:
        return 0.085F * std::clamp(settings.stick_scale, control_scale_min, control_scale_max);
    case Control::shoulder_l2:
    case Control::shoulder_l1:
    case Control::shoulder_r1:
    case Control::shoulder_r2:
        return 0.040F * std::clamp(settings.bumper_scale, control_scale_min, control_scale_max);
    case Control::select:
    case Control::start:
        return 0.050F * std::clamp(settings.menu_scale, control_scale_min, control_scale_max);
    case Control::face_triangle:
    case Control::face_circle:
    case Control::face_cross:
    case Control::face_square:
        return 0.052F * std::clamp(settings.face_scale, control_scale_min, control_scale_max);
    default:
        return 0.052F * std::clamp(settings.button_scale, control_scale_min, control_scale_max);
    }
}
inline float editor_hit_radius_units(const Settings& settings, Control control) {
    return visual_radius_units(settings, control) + 0.018F;
}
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
void set_android_touch_layout_edit_mode(bool enabled);
bool android_touch_layout_edit_mode();

// Creates a GLES device and swap chain for an already-attached Android EGL window.
// The EGL context must remain alive and current on the thread using this display.
Display create_android_window_display(gles::AndroidEglContext& context);

}  // namespace omega::gfx

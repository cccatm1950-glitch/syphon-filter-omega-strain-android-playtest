#include <android/log.h>
#include <cerrno>
#include <cstring>
#include <android/input.h>
#include <android_native_app_glue.h>
#include <android/native_window.h>
#include <sys/stat.h>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cmath>
#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <memory>
#include <utility>
#include <string>
#include <vector>
#include "derived_data.hpp"
#include "disc.hpp"
#include "frontend_app.hpp"
#include "launcher.hpp"
#include "egl_context_android.hpp"
#include "gfx_gles_android.hpp"
#include "host_window.hpp"
#include "android_input.hpp"
#include "windows_hash.hpp"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "OmegaStrain", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "OmegaStrain", __VA_ARGS__)

int omega_play_entry(int argc, wchar_t** argv);

namespace {
namespace fs = std::filesystem;

// Accessed only on android_main's looper thread. Android lifecycle callbacks
// update the active host before the frontend's next frame.
omega::HostWindow* g_android_host = nullptr;
omega::gfx::gles::AndroidEglContext* g_android_egl = nullptr;
bool g_android_app_paused = false;
bool g_android_surface_missing = false;
omega::AndroidGamepadSettings g_android_gamepad_settings{};

std::string get_data_root(android_app* app) {
    if (app && app->activity && app->activity->externalDataPath) {
        return std::string(app->activity->externalDataPath);
    }
    return "/sdcard/omega_strain";
}

void write_startup_diagnostic(const std::string& data_root, const char* message) {
    std::ofstream out(data_root + "/startup.log", std::ios::app);
    if (out) out << message << '\n';
}

int android_key_to_vk(int key) {
    if (key >= AKEYCODE_A && key <= AKEYCODE_Z) return 'A' + key - AKEYCODE_A;
    if (key >= AKEYCODE_0 && key <= AKEYCODE_9) return '0' + key - AKEYCODE_0;
    switch (key) {
    case AKEYCODE_DEL: return 0x08; case AKEYCODE_TAB: return 0x09;
    case AKEYCODE_ENTER: return 0x0d;
    case AKEYCODE_SHIFT_LEFT: case AKEYCODE_SHIFT_RIGHT: return 0x10;
    case AKEYCODE_CTRL_LEFT: case AKEYCODE_CTRL_RIGHT: return 0x11;
    case AKEYCODE_ALT_LEFT: case AKEYCODE_ALT_RIGHT: return 0x12;
    case AKEYCODE_BACK: return 0x08; case AKEYCODE_ESCAPE: return 0x1b; case AKEYCODE_SPACE: return 0x20;
    case AKEYCODE_DPAD_LEFT: return 0x25; case AKEYCODE_DPAD_UP: return 0x26;
    case AKEYCODE_DPAD_RIGHT: return 0x27; case AKEYCODE_DPAD_DOWN: return 0x28;
    case AKEYCODE_INSERT: return 0x2d; case AKEYCODE_FORWARD_DEL: return 0x2e;
    case AKEYCODE_F1: return 0x70; case AKEYCODE_F2: return 0x71;
    case AKEYCODE_F3: return 0x72; case AKEYCODE_F4: return 0x73;
    case AKEYCODE_F5: return 0x74; case AKEYCODE_F6: return 0x75;
    case AKEYCODE_F7: return 0x76; case AKEYCODE_F8: return 0x77;
    case AKEYCODE_F9: return 0x78; case AKEYCODE_F10: return 0x79;
    // Common Android gamepad buttons reuse the port's existing play bindings.
    case AKEYCODE_BUTTON_A: return 0x20; // Cross
    case AKEYCODE_BUTTON_B: return 'K';  // Circle
    case AKEYCODE_BUTTON_X: return 'J';  // Square
    case AKEYCODE_BUTTON_Y: return 'R';  // Triangle
    case AKEYCODE_BUTTON_L1: return 'I';
    case AKEYCODE_BUTTON_R1: return 'U';
    case AKEYCODE_BUTTON_L2: return 'Q';
    case AKEYCODE_BUTTON_R2: return 'E';
    case AKEYCODE_BUTTON_THUMBL: return 'X';
    case AKEYCODE_BUTTON_THUMBR: return 'M';
    case AKEYCODE_BUTTON_SELECT: return 'Z';
    case AKEYCODE_BUTTON_START: return 'P';
    case AKEYCODE_F11: return 0x7a; case AKEYCODE_F12: return 0x7b;
    default: return 0;
    }
}
void release_android_touch();

std::uint16_t android_key_to_ds2(int key, std::size_t& pressure_index) {
    pressure_index = static_cast<std::size_t>(-1);
    switch (key) {
    case AKEYCODE_BUTTON_A: pressure_index = omega::ds2::p_cross; return omega::ds2::cross;
    case AKEYCODE_BUTTON_B: pressure_index = omega::ds2::p_circle; return omega::ds2::circle;
    case AKEYCODE_BUTTON_X: pressure_index = omega::ds2::p_square; return omega::ds2::square;
    case AKEYCODE_BUTTON_Y: pressure_index = omega::ds2::p_triangle; return omega::ds2::triangle;
    case AKEYCODE_BUTTON_L1: pressure_index = omega::ds2::p_l1; return omega::ds2::l1;
    case AKEYCODE_BUTTON_R1: pressure_index = omega::ds2::p_r1; return omega::ds2::r1;
    case AKEYCODE_BUTTON_L2: pressure_index = omega::ds2::p_l2; return omega::ds2::l2;
    case AKEYCODE_BUTTON_R2: pressure_index = omega::ds2::p_r2; return omega::ds2::r2;
    case AKEYCODE_BUTTON_THUMBL: return omega::ds2::l3;
    case AKEYCODE_BUTTON_THUMBR: return omega::ds2::r3;
    case AKEYCODE_BUTTON_SELECT: return omega::ds2::select;
    case AKEYCODE_BUTTON_START: return omega::ds2::start;
    case AKEYCODE_DPAD_UP: return omega::ds2::up;
    case AKEYCODE_DPAD_RIGHT: return omega::ds2::right;
    case AKEYCODE_DPAD_DOWN: return omega::ds2::down;
    case AKEYCODE_DPAD_LEFT: return omega::ds2::left;
    default: return 0;
    }
}

std::uint8_t android_axis_to_ds2(float value, bool invert = false) {
    const float deadzone = std::clamp(g_android_gamepad_settings.deadzone, 0.0F, 0.45F);
    const float magnitude = std::abs(value);
    if (magnitude <= deadzone) value = 0.0F;
    else value = std::copysign((magnitude - deadzone) / (1.0F - deadzone), value);
    if (invert) value = -value;
    value = std::clamp(value * std::clamp(g_android_gamepad_settings.sensitivity, 0.25F, 2.0F), -1.0F, 1.0F);
    return static_cast<std::uint8_t>(std::lround((value + 1.0F) * 127.5F));
}

bool is_android_gamepad_source(int source) {
    return (source & AINPUT_SOURCE_GAMEPAD) == AINPUT_SOURCE_GAMEPAD ||
           (source & AINPUT_SOURCE_DPAD) == AINPUT_SOURCE_DPAD;
}

bool handle_android_joystick_motion(AInputEvent* event) {
    const int source = AInputEvent_getSource(event);
    if ((source & AINPUT_SOURCE_JOYSTICK) != AINPUT_SOURCE_JOYSTICK) return false;
    const float lx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_X, 0);
    const float ly = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Y, 0);
    float rx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RX, 0);
    float ry = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RY, 0);
    const float z = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Z, 0);
    const float rz = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RZ, 0);

    // Some controllers expose the right stick on Z/RZ instead of RX/RY, while
    // others use Z/RZ for centred-at-minus-one trigger axes. Detect the latter
    // as a pair so a right-stick movement is not accidentally interpreted as
    // half-pressed triggers.
    const bool z_rz_are_triggers =
        (z < -0.5F && rz < -0.5F) ||
        (z > 0.1F && rz < -0.5F) ||
        (rz > 0.1F && z < -0.5F);
    if (std::abs(rx) < 0.01F && !z_rz_are_triggers) rx = z;
    if (std::abs(ry) < 0.01F && !z_rz_are_triggers) ry = rz;

    // Prefer dedicated trigger axes, then Android's brake/gas axes. Only use
    // legacy Z/RZ triggers when the pair has the expected trigger resting range.
    const auto trigger_axis = [event, z_rz_are_triggers](int primary, int secondary, int legacy) {
        float value = AMotionEvent_getAxisValue(event, primary, 0);
        if (value > 0.0F) return std::max(0.0F, std::min(1.0F, value));
        value = AMotionEvent_getAxisValue(event, secondary, 0);
        if (value > 0.0F) return std::max(0.0F, std::min(1.0F, value));
        if (!z_rz_are_triggers) return 0.0F;
        value = AMotionEvent_getAxisValue(event, legacy, 0);
        if (value < 0.0F) value = (value + 1.0F) * 0.5F;
        return std::max(0.0F, std::min(1.0F, value));
    };
    const float lt = trigger_axis(AMOTION_EVENT_AXIS_LTRIGGER,
                                  AMOTION_EVENT_AXIS_BRAKE, AMOTION_EVENT_AXIS_Z);
    const float rt = trigger_axis(AMOTION_EVENT_AXIS_RTRIGGER,
                                  AMOTION_EVENT_AXIS_GAS, AMOTION_EVENT_AXIS_RZ);
    const float hat_x = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_X, 0);
    const float hat_y = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HAT_Y, 0);
    std::uint16_t dpad = 0;
    if (hat_y < -0.5F) dpad |= omega::ds2::up;
    if (hat_x > 0.5F) dpad |= omega::ds2::right;
    if (hat_y > 0.5F) dpad |= omega::ds2::down;
    if (hat_x < -0.5F) dpad |= omega::ds2::left;
    const auto trigger = [](float value) {
        value = std::max(0.0F, std::min(1.0F, value));
        return static_cast<std::uint8_t>(std::lround(value * 255.0F));
    };
    const float move_x = g_android_gamepad_settings.swap_sticks ? rx : lx;
    const float move_y = g_android_gamepad_settings.swap_sticks ? ry : ly;
    const float look_x = g_android_gamepad_settings.swap_sticks ? lx : rx;
    const float look_y = g_android_gamepad_settings.swap_sticks ? ly : ry;
    omega::set_android_gamepad_axes(android_axis_to_ds2(move_x), android_axis_to_ds2(move_y),
        android_axis_to_ds2(look_x), android_axis_to_ds2(look_y, g_android_gamepad_settings.invert_look_y),
        trigger(lt), trigger(rt), dpad);
    return true;
}

void handle_android_cmd(android_app* app, int32_t command) {
    if (command == APP_CMD_LOST_FOCUS || command == APP_CMD_PAUSE || command == APP_CMD_TERM_WINDOW) {
        release_android_touch();
        omega::clear_android_key_state();
    }

    switch (command) {
    case APP_CMD_GAINED_FOCUS:
        if (g_android_host) g_android_host->simulate_focus(true);
        break;
    case APP_CMD_LOST_FOCUS:
        if (g_android_host) g_android_host->simulate_focus(false);
        break;
    case APP_CMD_PAUSE:
        g_android_app_paused = true;
        if (g_android_host) g_android_host->set_application_paused(true);
        break;
    case APP_CMD_RESUME:
        g_android_app_paused = false;
        if (g_android_host) g_android_host->set_application_paused(g_android_surface_missing);
        break;
    case APP_CMD_TERM_WINDOW:
        // Keep the game session and EGL context alive. The play loop drains
        // pending render work before its deferred surface-suspension callback.
        g_android_surface_missing = true;
        if (g_android_host) g_android_host->set_application_paused(true);
        break;
    case APP_CMD_INIT_WINDOW:
        // Recreate only the EGL window surface. The existing ES context and all
        // game-owned GPU resources remain alive across ordinary app switching.
        if (g_android_egl && app && app->window) {
            try {
                if (g_android_egl->attach(app->window)) g_android_surface_missing = false;
            } catch (const std::exception& e) {
                g_android_surface_missing = true;
                LOGE("Android EGL surface resume failed: %s", e.what());
            }
        }
        if (g_android_host)
            g_android_host->set_application_paused(g_android_app_paused || g_android_surface_missing);
        break;
    default:
        break;
    }
}
enum class TouchRole : std::uint8_t { none, left_stick, right_stick, left_stick_click, right_stick_click, dpad, face, shoulders, menu, layout_editor };
struct AndroidTouchFinger {
    int id = -1;
    TouchRole role = TouchRole::none;
    float start_x = 0.0F, start_y = 0.0F;
    float x = 0.0F, y = 0.0F, radius = 100.0F;
    std::uint16_t button = 0;
    std::size_t pressure = static_cast<std::size_t>(-1);
    std::size_t layout_control = static_cast<std::size_t>(-1);
    std::int64_t down_time_ns = 0;
};
std::array<AndroidTouchFinger, 10> g_android_touch_fingers{};
// Touch R1 uses hybrid targeting: a short tap latches lock, while a long press
// remains momentary. This latch belongs only to the virtual touch pad.
bool g_touch_r1_latched = false;
bool g_touch_r1_tap_pending = false;
constexpr std::int64_t touch_r1_tap_threshold_ns = 280'000'000LL;

void publish_android_touch_state() {
    omega::Ds2Pad pad{};
    omega::gfx::TouchOverlayState overlay{};
    bool axes_active = false;
    const auto touch_settings = omega::gfx::touch_layout::get_settings();
    const auto axis = [&](float delta, float radius, float response) {
        float v = std::max(-1.0F, std::min(1.0F, delta / radius));
        const float deadzone = std::clamp(touch_settings.stick_deadzone, 0.0F, 0.45F);
        const float magnitude = std::fabs(v);
        if (magnitude <= deadzone) v = 0.0F;
        else {
            const float remapped = (magnitude - deadzone) / (1.0F - deadzone);
            const float shaped = std::pow(remapped, response);
            v = std::copysign(std::min(1.0F, shaped * std::clamp(touch_settings.stick_sensitivity, 0.25F, 2.0F)), v);
        }
        return static_cast<std::uint8_t>(std::lround((v + 1.0F) * 127.5F));
    };
    for (const auto& finger : g_android_touch_fingers) {
        if (finger.id < 0) continue;
        if (finger.button) {
            pad.held |= finger.button;
            overlay.pressed_buttons |= finger.button;
            if (finger.pressure < pad.pressure.size()) pad.pressure[finger.pressure] = 0xff;
        }
        if (finger.role == TouchRole::left_stick || finger.role == TouchRole::right_stick) {
            axes_active = true;
            const float radius = std::max(1.0F, finger.radius);
            const float response = finger.role == TouchRole::right_stick ? 1.55F : 1.12F;
            const auto x = axis(finger.x - finger.start_x, radius, response);
            const auto y = axis(finger.y - finger.start_y, radius, response);
            if (finger.role == TouchRole::left_stick) {
                pad.left_x = x; pad.left_y = y;
                overlay.left_stick_active = true;
                overlay.left_x = std::max(-1.0F,std::min(1.0F,(finger.x-finger.start_x)/radius));
                overlay.left_y = std::max(-1.0F,std::min(1.0F,(finger.y-finger.start_y)/radius));
            } else {
                pad.right_x = x; pad.right_y = y;
                overlay.right_stick_active = true;
                overlay.right_x = std::max(-1.0F,std::min(1.0F,(finger.x-finger.start_x)/radius));
                overlay.right_y = std::max(-1.0F,std::min(1.0F,(finger.y-finger.start_y)/radius));
            }
        }
    }
    pad.touch_r1_tap = g_touch_r1_tap_pending;
    pad.touch_r1_latched = g_touch_r1_latched;
    g_touch_r1_tap_pending = false;
    if (g_touch_r1_latched) {
        pad.held |= omega::ds2::r1;
        pad.pressure[omega::ds2::p_r1] = 0xff;
        overlay.pressed_buttons |= omega::ds2::r1;
    }
    omega::set_android_virtual_gamepad_state(pad, axes_active);
    omega::gfx::set_android_touch_overlay_state(overlay);
}
void release_android_touch() {
    for (auto& finger : g_android_touch_fingers) finger = {};
    g_touch_r1_latched = false;
    omega::clear_android_virtual_gamepad_state();
    omega::gfx::set_android_touch_overlay_state({});
}
void assign_touch_target(AndroidTouchFinger& finger, float x, float y, float width, float height) {
    using namespace omega::gfx::touch_layout;
    const auto layout_settings = get_settings();
    const float unit = std::min(width, height);
    const float px = x;
    const float py = y;
    float best_distance = unit * unit * 0.0030F;
    bool found = false;
    const auto candidate = [&](Point point, TouchRole role, std::uint16_t button,
                               std::size_t pressure, float radius) {
        const float dx = px - point.x * width;
        const float dy = py - point.y * height;
        const float distance = dx * dx + dy * dy;
        if (distance <= radius * radius && distance < best_distance) {
            best_distance = distance;
            finger.role = role;
            finger.button = button;
            finger.pressure = pressure;
            found = true;
        }
    };
    constexpr auto none = static_cast<std::size_t>(-1);
    const float button_radius = unit * 0.052F * std::clamp(layout_settings.button_scale,control_scale_min,control_scale_max);
    const float shoulder_radius = unit * 0.055F * std::clamp(layout_settings.bumper_scale,control_scale_min,control_scale_max);
    const float menu_radius = unit * 0.050F * std::clamp(layout_settings.bumper_scale,control_scale_min,control_scale_max);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::dpad_up), TouchRole::dpad, omega::ds2::up, omega::ds2::p_up, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::dpad_right), TouchRole::dpad, omega::ds2::right, omega::ds2::p_right, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::dpad_down), TouchRole::dpad, omega::ds2::down, omega::ds2::p_down, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::dpad_left), TouchRole::dpad, omega::ds2::left, omega::ds2::p_left, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::face_triangle), TouchRole::face, omega::ds2::triangle, omega::ds2::p_triangle, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::face_circle), TouchRole::face, omega::ds2::circle, omega::ds2::p_circle, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::face_cross), TouchRole::face, omega::ds2::cross, omega::ds2::p_cross, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::face_square), TouchRole::face, omega::ds2::square, omega::ds2::p_square, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::shoulder_l2), TouchRole::shoulders, omega::ds2::l2, omega::ds2::p_l2, shoulder_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::shoulder_l1), TouchRole::shoulders, omega::ds2::l1, omega::ds2::p_l1, shoulder_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::shoulder_r1), TouchRole::shoulders, omega::ds2::r1, omega::ds2::p_r1, shoulder_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::shoulder_r2), TouchRole::shoulders, omega::ds2::r2, omega::ds2::p_r2, shoulder_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::left_stick_click), TouchRole::left_stick_click, omega::ds2::l3, none, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::right_stick_click), TouchRole::right_stick_click, omega::ds2::r3, none, button_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::select), TouchRole::menu, omega::ds2::select, none, menu_radius);
    candidate(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::start), TouchRole::menu, omega::ds2::start, none, menu_radius);
    if (found) return;

    const auto stick = [&](Point center, TouchRole role) {
        const float cx = center.x * width;
        const float cy = center.y * height;
        const float dx = px - cx;
        const float dy = py - cy;
        const float radius = unit * 0.103F * std::clamp(layout_settings.stick_scale,control_scale_min,control_scale_max);
        if (dx * dx + dy * dy <= radius * radius) {
            finger.role = role;
            // Floating-stick neutral point: every new press starts centred under the finger.
            // This prevents an immediate direction jump when the touch lands away from the visual anchor.
            finger.start_x = px;
            finger.start_y = py;
            finger.radius = unit * 0.0357F * std::clamp(layout_settings.stick_scale,control_scale_min,control_scale_max) *
                            (role == TouchRole::left_stick
                                ? std::clamp(layout_settings.move_calibration, 0.65F, 1.50F)
                                : 1.0F);
            found = true;
        }
    };
    stick(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::left_stick), TouchRole::left_stick);
    if (!found) stick(omega::gfx::touch_layout::position(layout_settings, omega::gfx::touch_layout::Control::right_stick), TouchRole::right_stick);
    if (!found) finger.role = TouchRole::none;
}
int handle_android_input(android_app* app, AInputEvent* event) {
    const int type = AInputEvent_getType(event);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        const int key = AKeyEvent_getKeyCode(event);
        const int action = AKeyEvent_getAction(event);
        if (action != AKEY_EVENT_ACTION_DOWN && action != AKEY_EVENT_ACTION_UP) return 0;
        const bool down = action == AKEY_EVENT_ACTION_DOWN;
        if (down && key == AKEYCODE_BACK && omega::gfx::android_touch_layout_edit_mode()) {
            omega::gfx::set_android_touch_layout_edit_mode(false);
            release_android_touch();
            return 1;
        }
        if (is_android_gamepad_source(AInputEvent_getSource(event))) {
            std::size_t pressure_index = static_cast<std::size_t>(-1);
            const std::uint16_t button = android_key_to_ds2(key, pressure_index);
            if (button) { omega::set_android_gamepad_button(button, pressure_index, down); return 1; }
        }
        const int vk = android_key_to_vk(key);
        if (!vk) return 0;
        omega::set_android_key_state(vk, down);
        return 1;
    }
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;
    if (handle_android_joystick_motion(event)) return 1;
    const int source = AInputEvent_getSource(event);
    if ((source & AINPUT_SOURCE_TOUCHSCREEN) != AINPUT_SOURCE_TOUCHSCREEN) return 0;
    const int raw_action = AMotionEvent_getAction(event);
    const int action = raw_action & AMOTION_EVENT_ACTION_MASK;
    const std::size_t action_index = (raw_action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >>
                                     AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    const float width = app && app->window ? float(ANativeWindow_getWidth(app->window)) : 1.0F;
    const float height = app && app->window ? float(ANativeWindow_getHeight(app->window)) : 1.0F;
    const auto find_finger = [](int id) -> AndroidTouchFinger* {
        for (auto& finger : g_android_touch_fingers) if (finger.id == id) return &finger;
        return nullptr;
    };
    if (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        if (action_index >= AMotionEvent_getPointerCount(event)) return 0;
        const int id = AMotionEvent_getPointerId(event, action_index);
        auto* finger = find_finger(id);
        if (!finger) {
            for (auto& slot : g_android_touch_fingers) if (slot.id < 0) { finger = &slot; break; }
        }
        if (!finger) return 1;
        const float x = AMotionEvent_getX(event, action_index);
        const float y = AMotionEvent_getY(event, action_index);
        *finger = {};
        finger->id = id; finger->start_x = finger->x = x; finger->start_y = finger->y = y;
        finger->down_time_ns = AMotionEvent_getEventTime(event);
        if (omega::gfx::android_touch_layout_edit_mode()) {
            const bool another_drag = std::any_of(g_android_touch_fingers.begin(), g_android_touch_fingers.end(),
                [&](const AndroidTouchFinger& active) { return active.id >= 0 && active.id != id && active.role == TouchRole::layout_editor; });
            if (another_drag) { *finger = {}; return 1; }
            for (auto& active : g_android_touch_fingers) if (active.id != id) active = {};
            finger->role = TouchRole::none;
            finger->button = 0;
            finger->pressure = static_cast<std::size_t>(-1);
            omega::clear_android_virtual_gamepad_state();
            omega::gfx::set_android_touch_overlay_state({});
            const float unit = std::min(width, height);
            if (std::hypot(x - width*0.50F, y - height*0.055F) <= unit*0.060F) {
                omega::gfx::set_android_touch_layout_edit_mode(false);
                release_android_touch();
                return 1;
            }
            const auto layout = omega::gfx::touch_layout::get_settings();
            constexpr std::array<omega::gfx::touch_layout::Control, 18> controls{{
                omega::gfx::touch_layout::Control::dpad_up, omega::gfx::touch_layout::Control::dpad_right,
                omega::gfx::touch_layout::Control::dpad_down, omega::gfx::touch_layout::Control::dpad_left,
                omega::gfx::touch_layout::Control::face_triangle, omega::gfx::touch_layout::Control::face_circle,
                omega::gfx::touch_layout::Control::face_cross, omega::gfx::touch_layout::Control::face_square,
                omega::gfx::touch_layout::Control::left_stick, omega::gfx::touch_layout::Control::right_stick,
                omega::gfx::touch_layout::Control::left_stick_click, omega::gfx::touch_layout::Control::right_stick_click,
                omega::gfx::touch_layout::Control::shoulder_l2, omega::gfx::touch_layout::Control::shoulder_l1,
                omega::gfx::touch_layout::Control::shoulder_r1, omega::gfx::touch_layout::Control::shoulder_r2,
                omega::gfx::touch_layout::Control::select, omega::gfx::touch_layout::Control::start
            }};
            float nearest_ratio = 1.0F;
            for (std::size_t n=0; n<controls.size(); ++n) {
                const auto point = omega::gfx::touch_layout::position(layout, controls[n]);
                const float dx=x-point.x*width, dy=y-point.y*height;
                const float d=dx*dx+dy*dy;
                const float hit = unit * omega::gfx::touch_layout::editor_hit_radius_units(layout, controls[n]);
                const float ratio = d / std::max(1.0F, hit * hit);
                if (ratio < nearest_ratio) { nearest_ratio=ratio; finger->layout_control=n; }
            }
            if (finger->layout_control != static_cast<std::size_t>(-1)) finger->role=TouchRole::layout_editor;
            else { *finger={}; }
            return 1;
        }
        assign_touch_target(*finger, x, y, width, height);
        publish_android_touch_state();
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_MOVE) {
        const std::size_t count = AMotionEvent_getPointerCount(event);
        const bool editing = omega::gfx::android_touch_layout_edit_mode();
        auto layout = omega::gfx::touch_layout::get_settings();
        const float unit = static_cast<float>(std::min(width, height));
        bool layout_moved = false;
        for (std::size_t i = 0; i < count; ++i) {
            if (auto* finger = find_finger(AMotionEvent_getPointerId(event, i))) {
                finger->x = AMotionEvent_getX(event, i);
                finger->y = AMotionEvent_getY(event, i);
                if (editing && finger->role == TouchRole::layout_editor &&
                    finger->layout_control < layout.positions.size()) {
                    auto& point = layout.positions[finger->layout_control];
                    const auto control = static_cast<omega::gfx::touch_layout::Control>(finger->layout_control);
                    const float margin = omega::gfx::touch_layout::visual_radius_units(layout, control) + 0.008F;
                    const float x_margin = margin * unit / std::max(1.0F, width);
                    const float y_margin = margin * unit / std::max(1.0F, height);
                    point.x = std::clamp(finger->x/width, x_margin, 1.0F-x_margin);
                    point.y = std::clamp(finger->y/height, y_margin, 1.0F-y_margin);
                    layout_moved = true;
                }
            }
        }
        if (layout_moved) omega::gfx::touch_layout::set_settings(layout);
        else if (!editing) publish_android_touch_state();
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_POINTER_UP) {
        if (action_index < AMotionEvent_getPointerCount(event)) {
            if (auto* finger = find_finger(AMotionEvent_getPointerId(event, action_index))) {
                const bool layout_drag = finger->role == TouchRole::layout_editor;
                if (!layout_drag && finger->button == omega::ds2::r1) {
                    const std::int64_t held_ns = std::max<std::int64_t>(0,
                        AMotionEvent_getEventTime(event) - finger->down_time_ns);
                    if (held_ns < touch_r1_tap_threshold_ns) {
                        g_touch_r1_latched = !g_touch_r1_latched;
                        g_touch_r1_tap_pending = true;
                    }
                }
                *finger = {};
                if (layout_drag) omega::gfx::touch_layout::set_settings_from_editor(omega::gfx::touch_layout::get_settings());
                else if (omega::gfx::android_touch_layout_edit_mode()) {
                    omega::clear_android_virtual_gamepad_state();
                    omega::gfx::set_android_touch_overlay_state({});
                }
            }
        }
        if (!omega::gfx::android_touch_layout_edit_mode()) publish_android_touch_state();
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_CANCEL) { release_android_touch(); return 1; }
    return 0;
}
std::string find_iso(const std::string& data_root) {
    const std::vector<std::string> candidates = {
        data_root + "/omega_strain.iso",
        "/sdcard/omega_strain/omega_strain.iso",
        "/sdcard/Download/omega_strain.iso"
    };
    for (const auto& path : candidates) {
        struct stat st{};
        if (stat(path.c_str(), &st) != 0) {
            if (errno != ENOENT && errno != ENOTDIR) {
                LOGE("Cannot inspect ISO candidate %s: %s", path.c_str(), std::strerror(errno));
            }
            continue;
        }
        if (!S_ISREG(st.st_mode)) {
            LOGE("ISO candidate is not a regular file: %s", path.c_str());
            continue;
        }
        if (st.st_size != static_cast<off_t>(OMEGA_ISO_SIZE)) {
            LOGE("ISO candidate has unexpected size: %s (%lld bytes; expected %llu)",
                 path.c_str(), static_cast<long long>(st.st_size),
                 static_cast<unsigned long long>(OMEGA_ISO_SIZE));
            continue;
        }
        LOGI("Found ISO candidate with expected size: %s", path.c_str());
        return path;
    }
    return {};
}
}  // namespace

namespace omega {
void set_android_active_host(HostWindow* host) { g_android_host = host; }
void set_android_gamepad_settings(const AndroidGamepadSettings& settings) {
    g_android_gamepad_settings.deadzone = std::clamp(settings.deadzone, 0.0F, 0.45F);
    g_android_gamepad_settings.sensitivity = std::clamp(settings.sensitivity, 0.25F, 2.0F);
    g_android_gamepad_settings.invert_look_y = settings.invert_look_y;
    g_android_gamepad_settings.swap_sticks = settings.swap_sticks;
}
}  // namespace omega

extern "C" void android_main(struct android_app* app) {
    app->onInputEvent = handle_android_input;
    app->onAppCmd = handle_android_cmd;
    LOGI("Syphon Filter: The Omega Strain - Android Native Port starting");
    const std::string data_root = get_data_root(app);
    mkdir(data_root.c_str(), 0777);
    std::ofstream(data_root + "/startup.log", std::ios::trunc) << "Android launcher started\n";
    chdir(data_root.c_str());
    write_startup_diagnostic(data_root, "Waiting for Android native window");

    while (!app->window && !app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(10, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
        }
    }
    if (app->destroyRequested) { write_startup_diagnostic(data_root, "Activity destroyed before window became available"); return; }
    write_startup_diagnostic(data_root, "Native window available");

    const std::string iso = find_iso(data_root);
    if (iso.empty()) {
        write_startup_diagnostic(data_root, "ERROR: No correctly sized ISO found in searched locations");
        LOGE("No correctly sized omega_strain.iso found. Place the unmodified ISO in the app files folder: %s/omega_strain.iso", data_root.c_str());
        return;
    }

    try {
        LOGI("Found ISO at %s; verifying supported disc image", iso.c_str());
        write_startup_diagnostic(data_root, "ISO candidate found; beginning size and SHA-256 verification");
        auto stream = omega::open_verified_iso(iso, OMEGA_ISO_SIZE, OMEGA_ISO_SHA256);
        omega::DiscImage disc(stream, OMEGA_ISO_SIZE);
        write_startup_diagnostic(data_root, "ISO verification passed; preparing game data");

        const fs::path derived_folder = fs::path(data_root) / "local" / "derived";
        const omega::derived::DiscFingerprint fingerprint{
            OMEGA_ISO_SHA256, OMEGA_BOOT_EXECUTABLE, OMEGA_EXE_SHA256, OMEGA_EXE_SIZE
        };
        const auto files = omega::derived::derived_files(derived_folder);
        if (omega::derived::derived_data_current(files, fingerprint)) {
            LOGI("Verified ISO; native derived game data is already current");
        } else {
            LOGI("Verified ISO; generating native game data in %s", derived_folder.c_str());
            omega::derived::derive_game_data(disc, fingerprint, derived_folder);
            LOGI("Native game data generation completed");
        }
        LOGI("ISO validation and game-data preparation completed");
        write_startup_diagnostic(data_root, "ISO validation and game-data preparation completed");

        // The play host owns the complete front-end -> level setup -> gameplay ->
        // level teardown -> front-end sequence. Android supplies its EGL display
        // and lifecycle pump, then delegates the selected mission to that host.
        omega::gfx::gles::AndroidEglContext egl;
        g_android_egl = &egl;
        ANativeWindow* attached_window = nullptr;
        while (!app->destroyRequested) {
            int events = 0;
            android_poll_source* source = nullptr;
            const int ident = ALooper_pollOnce(16, nullptr, &events,
                                               reinterpret_cast<void**>(&source));
            if (ident >= 0 && source) source->process(app, source);

            if (app->window != attached_window) {
                g_android_host = nullptr;
                egl.detach();
                attached_window = app->window;
                if (attached_window) {
                    if (egl.attach(attached_window)) {
                        g_android_surface_missing = false;
                        write_startup_diagnostic(data_root, "EGL initialized and native window attached");
                        omega::AndroidWindowDisplay window_display;
                        window_display.display = omega::gfx::create_android_window_display(egl);
                        window_display.width = egl.width();
                        window_display.height = egl.height();
                        window_display.pump_events = [app]() {
                            for (;;) {
                                int pending_events = 0;
                                android_poll_source* pending_source = nullptr;
                                const int pending = ALooper_pollOnce(0, nullptr, &pending_events,
                                    reinterpret_cast<void**>(&pending_source));
                                if (pending_source) {
                                    pending_source->process(app, pending_source);
                                    continue;
                                }
                                if (pending == ALOOPER_POLL_TIMEOUT || pending == ALOOPER_POLL_WAKE || pending < 0) break;
                                break;
                            }
                        };
                        window_display.suspend_surface = [&egl]() {
                            if (g_android_surface_missing) egl.detach();
                        };
                        omega::set_android_window_display(std::move(window_display));

                        // Reuse the same complete, tested argument synthesis as the desktop
                        // launcher. The play host requires graph, tuning, and player-part data
                        // in addition to the ISO; passing only --iso/--frontend exits before
                        // the front end can render. Hidden suppresses --audio-out because the
                        // Android audio backend is not implemented yet.
                        omega::launcher::Options launch_options;
                        launch_options.iso = fs::path(iso);
                        launch_options.hidden = false;
                        launch_options.dialogs = false;
                        const auto play_arguments = omega::launcher::play_arguments(
                            fs::path(iso), files, launch_options);
                        std::vector<std::wstring> arguments{L"omega-strain"};
                        arguments.insert(arguments.end(), play_arguments.begin(), play_arguments.end());
                        std::vector<wchar_t*> argv;
                        argv.reserve(arguments.size());
                        for (auto& argument : arguments) argv.push_back(argument.data());

                        write_startup_diagnostic(data_root, "Starting native front-end and gameplay runtime");
                        LOGI("Android EGL window attached: %ux%u (%s); starting complete play host",
                             egl.width(), egl.height(), egl.description().c_str());
                        // Capture the native host's own diagnostics. Its top-level exception
                        // handler writes the actionable failure to stderr; without this file
                        // Android's startup log only reports the generic non-zero exit code.
                        std::ofstream runtime_log(data_root + "/native-runtime.log", std::ios::trunc);
                        // Persist each diagnostic line immediately. If mission startup stalls or
                        // Android terminates the native activity, buffered stdout must not hide
                        // the last completed initialization step from the device log.
                        runtime_log.setf(std::ios::unitbuf);
                        auto* previous_out = std::cout.rdbuf(runtime_log.rdbuf());
                        auto* previous_err = std::cerr.rdbuf(runtime_log.rdbuf());
                        const auto previous_out_flags = std::cout.flags();
                        std::cout.setf(std::ios::unitbuf);
                        const int result = omega_play_entry(static_cast<int>(argv.size()), argv.data());
                        std::cout.flush();
                        std::cerr.flush();
                        std::cout.rdbuf(previous_out);
                        std::cerr.rdbuf(previous_err);
                        std::cout.flags(previous_out_flags);
                        runtime_log.flush();
                        LOGI("Android play host returned with status %d", result);
                        write_startup_diagnostic(data_root, result == 0
                            ? "Native play host returned" : "ERROR: Native play host returned a failure status; see native-runtime.log");
                        g_android_host = nullptr;
                    } else {
                        LOGE("Android EGL attach failed; will retry when the window is available");
                        attached_window = nullptr;
                    }
                } else {
                    LOGI("Android EGL window detached");
                }
            }
        }
        g_android_host = nullptr;
        egl.detach();
        LOGI("Android native window loop stopped");
    } catch (const std::exception& e) {
        write_startup_diagnostic(data_root, (std::string("FATAL: ") + e.what()).c_str());
        LOGE("Android startup failed: %s", e.what());
    }
}

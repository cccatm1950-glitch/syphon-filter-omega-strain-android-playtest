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
#include <cmath>
#include <algorithm>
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

std::uint8_t android_axis_to_ds2(float value) {
    constexpr float deadzone = 0.12F;
    if (std::abs(value) < deadzone) value = 0.0F;
    value = std::max(-1.0F, std::min(1.0F, value));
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
    const float rx = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RX, 0);
    const float ry = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_RY, 0);
    // Android controllers expose triggers through different axis pairs. Prefer the
    // dedicated trigger axes, then fall back to brake/gas and finally Z/RZ.
    const auto trigger_axis = [event](int primary, int secondary, int legacy) {
        float value = AMotionEvent_getAxisValue(event, primary, 0);
        if (value <= 0.0F) value = AMotionEvent_getAxisValue(event, secondary, 0);
        if (value <= 0.0F) value = AMotionEvent_getAxisValue(event, legacy, 0);
        // Z/RZ are commonly centred at -1 when released and +1 when pressed.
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
    omega::set_android_gamepad_axes(android_axis_to_ds2(lx), android_axis_to_ds2(ly),
        android_axis_to_ds2(rx), android_axis_to_ds2(ry), trigger(lt), trigger(rt), dpad);
    return true;
}

void handle_android_cmd(android_app*, int32_t command) {
    if (command == APP_CMD_LOST_FOCUS || command == APP_CMD_PAUSE || command == APP_CMD_TERM_WINDOW) {
        release_android_touch();
        omega::clear_android_key_state();
    }

    if (!g_android_host) return;
    switch (command) {
    case APP_CMD_GAINED_FOCUS:
        g_android_host->simulate_focus(true);
        break;
    case APP_CMD_LOST_FOCUS:
        g_android_host->simulate_focus(false);
        break;
    case APP_CMD_PAUSE:
        g_android_host->set_application_paused(true);
        break;
    case APP_CMD_RESUME:
        g_android_host->set_application_paused(false);
        break;
    case APP_CMD_TERM_WINDOW:
        // The frontend must leave its render loop before EGL is detached.
        g_android_host->request_close();
        break;
    default:
        break;
    }
}
struct AndroidTouchState {
    bool active = false;
    bool swiping = false;
    float start_x = 0.0F, start_y = 0.0F;
    int direction_key = 0;
};
AndroidTouchState g_android_touch;

void release_android_touch() {
    if (!g_android_touch.active) return;
    if (g_android_touch.swiping) {
        if (g_android_touch.direction_key) omega::set_android_key_state(g_android_touch.direction_key, false);
    } else {
        omega::set_android_key_state(0x0d, false); // Enter / confirm
    }
    g_android_touch = {};
}

int handle_android_input(android_app*, AInputEvent* event) {
    const int type = AInputEvent_getType(event);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        const int key = AKeyEvent_getKeyCode(event);
        const int action = AKeyEvent_getAction(event);
        if (action != AKEY_EVENT_ACTION_DOWN && action != AKEY_EVENT_ACTION_UP) return 0;
        const bool down = action == AKEY_EVENT_ACTION_DOWN;
        if (is_android_gamepad_source(AInputEvent_getSource(event))) {
            std::size_t pressure_index = static_cast<std::size_t>(-1);
            const std::uint16_t button = android_key_to_ds2(key, pressure_index);
            if (button) {
                omega::set_android_gamepad_button(button, pressure_index, down);
                return 1;
            }
        }
        const int vk = android_key_to_vk(key);
        if (!vk) return 0;
        omega::set_android_key_state(vk, down);
        return 1;
    }
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;
    if (handle_android_joystick_motion(event)) return 1;

    const int action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
    if (action == AMOTION_EVENT_ACTION_DOWN) {
        release_android_touch();
        g_android_touch.active = true;
        g_android_touch.start_x = AMotionEvent_getX(event, 0);
        g_android_touch.start_y = AMotionEvent_getY(event, 0);
        omega::set_android_key_state(0x0d, true); // A tap confirms the focused menu item.
        return 1;
    }
    if (!g_android_touch.active) return 0;
    if (action == AMOTION_EVENT_ACTION_MOVE) {
        const float dx = AMotionEvent_getX(event, 0) - g_android_touch.start_x;
        const float dy = AMotionEvent_getY(event, 0) - g_android_touch.start_y;
        if (!g_android_touch.swiping && (dx * dx + dy * dy) >= 48.0F * 48.0F) {
            omega::set_android_key_state(0x0d, false);
            g_android_touch.swiping = true;
            if (std::abs(dx) >= std::abs(dy))
                g_android_touch.direction_key = dx < 0.0F ? 0x25 : 0x27;
            else
                g_android_touch.direction_key = dy < 0.0F ? 0x26 : 0x28;
            omega::set_android_key_state(g_android_touch.direction_key, true);
        }
        return 1;
    }
    if (action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_CANCEL) {
        release_android_touch();
        return 1;
    }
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

        // Keep EGL and the native window on android_main's looper thread. The
        // HostWindow is destroyed before its EGL surface whenever Android
        // removes or replaces the native window.
        omega::gfx::gles::AndroidEglContext egl;
        ANativeWindow* attached_window = nullptr;
        std::unique_ptr<omega::HostWindow> host;
        std::unique_ptr<omega::FrontendApp> frontend;
        bool frontend_finished = false;
        while (!app->destroyRequested) {
            int events = 0;
            android_poll_source* source = nullptr;
            const int ident = ALooper_pollOnce(16, nullptr, &events,
                                               reinterpret_cast<void**>(&source));
            if (ident >= 0 && source) source->process(app, source);

            if (app->window != attached_window) {
                g_android_host = nullptr;
                frontend.reset();
                frontend_finished = false;
                host.reset();
                egl.detach();
                attached_window = app->window;
                if (attached_window) {
                    if (egl.attach(attached_window)) {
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
                        omega::set_android_window_display(std::move(window_display));
                        host = std::make_unique<omega::HostWindow>();
                        g_android_host = host.get();
                        omega::FrontendOptions frontend_options;
                        frontend_options.iso = iso;
                        frontend_options.card_folder = fs::path(data_root) / "cards";
                        frontend_options.port_settings = fs::path(data_root) / "port_settings.ini";
                        frontend_options.host = host.get();
                        frontend_options.audio = false;  // Android audio output is not implemented yet.
                        frontend_options.vsync = true;
                        frontend_options.frame_pacing = true;
                        frontend = std::make_unique<omega::FrontendApp>(disc, frontend_options);
                        write_startup_diagnostic(data_root, "Starting native frontend");
                        LOGI("Android EGL window attached: %ux%u (%s); starting native frontend",
                             egl.width(), egl.height(), egl.description().c_str());
                        const omega::FrontendResult frontend_result = frontend->run();
                        frontend_finished = true;
                        write_startup_diagnostic(data_root, "Native frontend returned from run loop");
                        if (frontend_result.level) {
                            LOGI("Frontend reached level handoff: %s; in-level runtime is not connected yet",
                                 frontend_result.level->c_str());
                        } else if (frontend_result.closed) {
                            LOGI("Frontend closed by the Android host window");
                        } else {
                            LOGI("Frontend ended after %lld frames",
                                 static_cast<long long>(frontend_result.frames));
                        }
                    } else {
                        LOGE("Android EGL attach failed; will retry when the window is available");
                        attached_window = nullptr;
                    }
                } else {
                    LOGI("Android EGL window detached");
                }
            }

            if (host && !frontend_finished) {
                try {
                    host->present();
                } catch (const std::exception& e) {
                    LOGE("Android EGL present failed; waiting for window recreation: %s", e.what());
                    g_android_host = nullptr;
                    frontend.reset();
                    frontend_finished = false;
                    host.reset();
                    egl.detach();
                    attached_window = nullptr;
                }
            }
        }
        g_android_host = nullptr;
        frontend.reset();
        host.reset();
        egl.detach();
        LOGI("Android native window loop stopped");
    } catch (const std::exception& e) {
        write_startup_diagnostic(data_root, (std::string("FATAL: ") + e.what()).c_str());
        LOGE("Android startup failed: %s", e.what());
    }
}

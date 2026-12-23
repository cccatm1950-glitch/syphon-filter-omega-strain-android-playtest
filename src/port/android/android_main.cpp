#include <android/log.h>
#include <android/input.h>
#include <android_native_app_glue.h>
#include <android/native_window.h>
#include <sys/stat.h>
#include <unistd.h>
#include <filesystem>
#include <cmath>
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
        const int vk = android_key_to_vk(AKeyEvent_getKeyCode(event));
        if (!vk) return 0;
        const int action = AKeyEvent_getAction(event);
        if (action == AKEY_EVENT_ACTION_DOWN) omega::set_android_key_state(vk, true);
        else if (action == AKEY_EVENT_ACTION_UP) omega::set_android_key_state(vk, false);
        else return 0;
        return 1;
    }
    if (type != AINPUT_EVENT_TYPE_MOTION) return 0;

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
        if (stat(path.c_str(), &st) == 0 && st.st_size > 0) return path;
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
    chdir(data_root.c_str());

    while (!app->window && !app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(10, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) source->process(app, source);
        }
    }
    if (app->destroyRequested) return;

    const std::string iso = find_iso(data_root);
    if (iso.empty()) {
        LOGE("No omega_strain.iso found in %s or /sdcard/omega_strain/", data_root.c_str());
        return;
    }

    try {
        LOGI("Found ISO at %s; verifying supported disc image", iso.c_str());
        auto stream = omega::open_verified_iso(iso, OMEGA_ISO_SIZE, OMEGA_ISO_SHA256);
        omega::DiscImage disc(stream, OMEGA_ISO_SIZE);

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
                        LOGI("Android EGL window attached: %ux%u (%s); starting native frontend",
                             egl.width(), egl.height(), egl.description().c_str());
                        const omega::FrontendResult frontend_result = frontend->run();
                        frontend_finished = true;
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
        LOGE("Android startup failed: %s", e.what());
    }
}

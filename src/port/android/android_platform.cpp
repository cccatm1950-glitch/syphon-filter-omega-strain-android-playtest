#include "audio_device.hpp"
#include "gamepad_device.hpp"
#include "host_window.hpp"
#include "pacing_probe.hpp"
#include "android_win32.hpp"
#include "android_input.hpp"

#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <cstdio>
#include <mutex>
#include <string>
#include <optional>

namespace omega {
namespace {
std::mutex g_android_keys_mutex;
KeyboardState g_android_keys{};
std::mutex g_android_gamepad_mutex;
std::optional<Ds2Pad> g_android_gamepad;
std::optional<Ds2Pad> g_android_virtual_gamepad;
bool g_android_virtual_axes_active = false;
}
void set_android_key_state(int virtual_key, bool down) {
    if (virtual_key <= 0 || virtual_key >= 256) return;
    std::lock_guard lock(g_android_keys_mutex);
    g_android_keys[static_cast<std::size_t>(virtual_key)] = down;
}
void clear_android_key_state() {
    {
        std::lock_guard lock(g_android_keys_mutex);
        g_android_keys.fill(false);
    }
    clear_android_gamepad_state();
    clear_android_virtual_gamepad_state();
}
KeyboardState android_keyboard_state() {
    std::lock_guard lock(g_android_keys_mutex);
    return g_android_keys;
}
void set_android_gamepad_button(std::uint16_t button, std::size_t pressure_index, bool down) {
    std::lock_guard lock(g_android_gamepad_mutex);
    if (!g_android_gamepad) g_android_gamepad.emplace();
    if (down) g_android_gamepad->held |= button;
    else g_android_gamepad->held &= static_cast<std::uint16_t>(~button);
    if (pressure_index < g_android_gamepad->pressure.size())
        g_android_gamepad->pressure[pressure_index] = down ? 0xff : 0;
}
void set_android_gamepad_axes(std::uint8_t left_x, std::uint8_t left_y,
                              std::uint8_t right_x, std::uint8_t right_y,
                              std::uint8_t left_trigger, std::uint8_t right_trigger,
                              std::uint16_t dpad) {
    std::lock_guard lock(g_android_gamepad_mutex);
    if (!g_android_gamepad) g_android_gamepad.emplace();
    g_android_gamepad->left_x = left_x;
    g_android_gamepad->left_y = left_y;
    g_android_gamepad->right_x = right_x;
    g_android_gamepad->right_y = right_y;
    g_android_gamepad->held &= static_cast<std::uint16_t>(~(ds2::up | ds2::right | ds2::down | ds2::left));
    g_android_gamepad->held |= dpad;
    g_android_gamepad->held &= static_cast<std::uint16_t>(~(ds2::l2 | ds2::r2));
    if (left_trigger > 24) { g_android_gamepad->held |= ds2::l2; g_android_gamepad->pressure[ds2::p_l2] = left_trigger; }
    else g_android_gamepad->pressure[ds2::p_l2] = 0;
    if (right_trigger > 24) { g_android_gamepad->held |= ds2::r2; g_android_gamepad->pressure[ds2::p_r2] = right_trigger; }
    else g_android_gamepad->pressure[ds2::p_r2] = 0;
}
void clear_android_gamepad_state() {
    std::lock_guard lock(g_android_gamepad_mutex);
    g_android_gamepad.reset();
}
void set_android_virtual_gamepad_state(const std::optional<Ds2Pad>& state, bool axes_active) {
    std::lock_guard lock(g_android_gamepad_mutex);
    g_android_virtual_gamepad = state;
    g_android_virtual_axes_active = state.has_value() && axes_active;
}
void clear_android_virtual_gamepad_state() {
    std::lock_guard lock(g_android_gamepad_mutex);
    g_android_virtual_gamepad.reset();
    g_android_virtual_axes_active = false;
}
std::optional<Ds2Pad> android_gamepad_state() {
    std::lock_guard lock(g_android_gamepad_mutex);
    if (!g_android_gamepad && !g_android_virtual_gamepad) return std::nullopt;
    Ds2Pad merged = g_android_gamepad.value_or(Ds2Pad{});
    if (g_android_virtual_gamepad) {
        const auto& touch = *g_android_virtual_gamepad;
        merged.held |= touch.held;
        for (std::size_t i = 0; i < merged.pressure.size(); ++i)
            merged.pressure[i] = std::max(merged.pressure[i], touch.pressure[i]);
        if (g_android_virtual_axes_active) {
            merged.left_x = touch.left_x;
            merged.left_y = touch.left_y;
            merged.right_x = touch.right_x;
            merged.right_y = touch.right_y;
        }
    }
    return merged;
}
std::string process_memory_line() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    char text[128];
    std::snprintf(text, sizeof text, "max resident %ld KB; Android GLES", long(usage.ru_maxrss));
    return std::string(text);
}

// ---- Audio Device ----
namespace audio {
struct Device::Impl {
    Stats stats{};
    bool muted = false;
    double retry_seconds = 1.0;
};

Device::Device(double latency_seconds, bool muted, bool)
    : impl_(std::make_unique<Impl>()), latency_(latency_seconds) {
    impl_->muted = muted;
    impl_->stats.lost = true;
    impl_->stats.started_absent = true;
}
Device::~Device() = default;

void Device::submit(const std::vector<std::int16_t>& samples) {
    std::lock_guard lock(public_mutex_);
    const std::uint64_t frames = samples.size() / 2;
    impl_->stats.submitted_frames += frames;
    impl_->stats.dropped_frames += frames;
    impl_->stats.lost_frames += frames;
}

Device::Stats Device::stats() const { std::lock_guard lock(public_mutex_); return impl_->stats; }
std::vector<std::string> Device::take_log() { return {}; }
void Device::set_background_muted(bool on) { std::lock_guard lock(public_mutex_); impl_->muted = on; impl_->stats.background_muted = on; }
bool Device::background_muted() const { std::lock_guard lock(public_mutex_); return impl_->muted; }
void Device::simulate_loss(bool) {}
void Device::simulate_default_change() {}
void Device::simulate_device_back() {}
void Device::set_retry_seconds(double seconds) { std::lock_guard lock(public_mutex_); impl_->retry_seconds = seconds; }
}  // namespace audio

// ---- Gamepad Device ----
struct GamepadDevice::Impl {};
GamepadDevice::GamepadDevice(GamepadSimulation*) : impl_(std::make_unique<Impl>()) {}
GamepadDevice::~GamepadDevice() = default;
std::optional<GamepadDevice::Reading> GamepadDevice::read() {
    auto pad = android_gamepad_state();
    if (!pad) return std::nullopt;
    return GamepadDevice::Reading{*pad, "Android gamepad"};
}
void GamepadDevice::set_vibration(bool, std::uint8_t) {}

// ---- Pacing Probe ----
int run_pacing_probe(const PacingProbeOptions&) { return 0; }

}  // namespace omega

// ---- Win32 Compatibility Shims ----
// QueryPerformanceFrequency, QueryPerformanceCounter and Sleep are provided
// inline by android_win32.hpp, the Android-native compatibility header.
// Keep only the Android-specific message bridge here.

bool PostMessageW(void* window, unsigned int message, unsigned long w, long) {
    auto* host = static_cast<omega::HostWindow*>(window);
    if (!host) return false;
    if (message == WM_SYSKEYDOWN && w == static_cast<unsigned long>(VK_F4)) host->request_close();
    else if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) host->post_key(int(w));
    else return false;
    return true;
}

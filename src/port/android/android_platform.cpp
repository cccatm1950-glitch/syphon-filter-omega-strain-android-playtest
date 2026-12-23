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

namespace omega {
namespace {
std::mutex g_android_keys_mutex;
KeyboardState g_android_keys{};
}
void set_android_key_state(int virtual_key, bool down) {
    if (virtual_key <= 0 || virtual_key >= 256) return;
    std::lock_guard lock(g_android_keys_mutex);
    g_android_keys[static_cast<std::size_t>(virtual_key)] = down;
}
void clear_android_key_state() {
    std::lock_guard lock(g_android_keys_mutex);
    g_android_keys.fill(false);
}
KeyboardState android_keyboard_state() {
    std::lock_guard lock(g_android_keys_mutex);
    return g_android_keys;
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
std::optional<GamepadDevice::Reading> GamepadDevice::read() { return std::nullopt; }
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

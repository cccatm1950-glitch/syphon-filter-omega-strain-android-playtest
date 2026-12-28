#include "host_window.hpp"
#include "android_input.hpp"
#include "frame_fit.hpp"
#include <iostream>
#include <stdexcept>

namespace omega {
namespace {
std::mutex g_display_mutex;
std::optional<AndroidWindowDisplay> g_display;
}  // namespace

void set_android_window_display(AndroidWindowDisplay display) {
    std::lock_guard lock(g_display_mutex);
    g_display = std::move(display);
}

HostWindow::HostWindow(const HostWindowOptions&) {
    std::lock_guard lock(g_display_mutex);
    if (!g_display || !g_display->display.device || !g_display->display.swap_chain) {
        throw std::runtime_error("HostWindow (Android): no display was handed over");
    }
    gfx_ = g_display->display.device;
    gfx_swap_ = g_display->display.swap_chain;
    backend_ = g_display->display.backend;
    width_ = g_display->width;
    height_ = g_display->height;
    presented_ = g_display->presented;
    pump_events_ = g_display->pump_events;
    suspend_surface_ = g_display->suspend_surface;
    swap_description_ = "Android EGL surface " + std::to_string(width_) + "x" + std::to_string(height_);
    set_android_active_host(this);
}

HostWindow::~HostWindow() {
    set_android_active_host(nullptr);
    if (log_shutdown_) std::cout << "Host window (Android): released after " << presents_ << " presents\n";
}

const gfx::Texture* HostWindow::back_buffer() {
    if (!back_) back_ = gfx_swap_->buffer(true, "back buffer", "back buffer view");
    return back_.get();
}

PresentResult HostWindow::present(unsigned sync_interval) {
    mask_bars_android();
    gfx_swap_->present(sync_interval, "present");
    ++presents_;
    if (presented_) presented_();
    // The frontend pumps Android's looper in its own frame loop. Gameplay uses
    // the same HostWindow but has a separate loop, so pump here as well; without
    // this, Android touch/gamepad events stop being dispatched after hand-off.
    if (pump_events_) pump_events_();
    return PresentResult::ok;
}

void HostWindow::mask_bars_android() {
    if (!frame_masked()) return;
    const auto bars = frame_bars(width_, height_);
    if (bars.count == 0) return;
    gfx::Rect rects[2]{};
    for (unsigned i = 0; i < bars.count; ++i) {
        const auto& r = bars.rects[i];
        rects[i] = {int(r.x), int(r.y), int(r.x + r.width), int(r.y + r.height)};
    }
    const float black[]{0, 0, 0, 1};
    gfx::CommandList list;
    list.clear_rects(back_buffer(), black, rects, bars.count);
    gfx_->submit(list);
}

void HostWindow::recover_device(const std::string& why) {
    throw std::runtime_error("HostWindow (Android): display cannot be re-created (" + why + ")");
}

bool HostWindow::capture(const std::filesystem::path&) { return false; }

std::vector<HostEvent> HostWindow::take_events() {
    std::lock_guard lock(mutex_);
    std::vector<HostEvent> out;
    out.swap(events_);
    return out;
}

void HostWindow::clear_events() {
    std::lock_guard lock(mutex_);
    events_.clear();
}

void HostWindow::post_key(int key) {
    std::lock_guard lock(mutex_);
    if (events_.size() < 256) events_.push_back({HostEvent::Type::key, key});
}

void HostWindow::log_handoff(const std::string& where) const {
    std::cout << "Host window (Android): " << where << ": " << width_ << "x" << height_
              << ", " << presents_ << " presents, " << process_memory_line() << "\n";
}
}  // namespace omega

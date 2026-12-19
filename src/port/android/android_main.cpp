#include <android/log.h>
#include <android_native_app_glue.h>
#include <sys/stat.h>
#include <unistd.h>
#include <filesystem>
#include <string>
#include <vector>
#include "derived_data.hpp"
#include "disc.hpp"
#include "launcher.hpp"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "OmegaStrain", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "OmegaStrain", __VA_ARGS__)

int omega_play_entry(int argc, wchar_t** argv);

namespace {
namespace fs = std::filesystem;

std::string get_data_root(android_app* app) {
    if (app && app->activity && app->activity->externalDataPath) {
        return std::string(app->activity->externalDataPath);
    }
    return "/sdcard/omega_strain";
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
    LOGI("Found ISO at %s", iso.c_str());
}

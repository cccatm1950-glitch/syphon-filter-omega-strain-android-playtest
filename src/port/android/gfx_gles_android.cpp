#include "gfx_device.hpp"
#include <memory>

namespace omega::gfx {
std::shared_ptr<Device> create_offscreen_device(const char*, bool) {
    return nullptr;
}
}  // namespace omega::gfx

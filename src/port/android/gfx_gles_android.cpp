#include "gfx_device.hpp"
#include <memory>

namespace omega::gfx {
std::shared_ptr<Device> create_offscreen_device(const char*) {
    return nullptr;
}
}  // namespace omega::gfx

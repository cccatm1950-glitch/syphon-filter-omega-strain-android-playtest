#pragma once

#include "gfx_device.hpp"

namespace omega::gfx::gles {
class AndroidEglContext;
}

namespace omega::gfx {

// Creates a GLES device and swap chain for an already-attached Android EGL window.
// The EGL context must remain alive and current on the thread using this display.
Display create_android_window_display(gles::AndroidEglContext& context);

}  // namespace omega::gfx

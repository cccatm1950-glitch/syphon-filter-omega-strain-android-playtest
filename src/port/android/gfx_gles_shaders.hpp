#pragma once

#if !defined(OMEGA_ANDROID)
#error "The GLES shader backend is Android-only."
#endif

#include <GLES3/gl3.h>

namespace omega::gfx::gles {

// Compiles and links the first native GLES program. A current EGL/GLES context is required.
// Throws std::runtime_error with the driver log on any compile or link failure.
GLuint create_scene_model_program();

}  // namespace omega::gfx::gles

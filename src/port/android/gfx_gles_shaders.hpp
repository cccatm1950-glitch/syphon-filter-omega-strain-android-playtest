#pragma once

#if !defined(OMEGA_ANDROID)
#error "The GLES shader backend is Android-only."
#endif

#include <GLES3/gl3.h>

namespace omega::gfx::gles {

// Compiles and links the first native GLES program. A current EGL/GLES context is required.
// Throws std::runtime_error with the driver log on any compile or link failure.
enum class SceneAlphaVariant {
    normal,
    no_test,
    man_fail
};

// Each variant is a separate linked program, matching the GXM backend's alpha-test
// specializations. A current EGL/GLES context is required.
GLuint create_scene_model_program(SceneAlphaVariant variant = SceneAlphaVariant::normal);
GLuint create_shadow_buffer_program();
GLuint create_shadow_receiver_program();
GLuint create_particle_sprite_program();
GLuint create_particle_copy_program();
GLuint create_particle_clip_program();
GLuint create_particle_haze_program();
GLuint create_corona_probe_program();
GLuint create_corona_reduce_program();
GLuint create_corona_element_program();

// GUI-only program used by the Android front-end milestone.
GLuint create_gui_program();

}  // namespace omega::gfx::gles

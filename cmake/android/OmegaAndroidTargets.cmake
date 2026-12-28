foreach(host_target IN LISTS OMEGA_ANDROID_HOST_ONLY_TARGETS)
    if(TARGET ${host_target})
        set_target_properties(${host_target} PROPERTIES EXCLUDE_FROM_ALL ON)
    endif()
endforeach()
enable_language(C)

add_library(omega_android_platform STATIC
    "${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c"
    src/port/ps5/frame_pacer_ps5.cpp
    src/port/android/audio_device_android.cpp
    src/port/android/iso_verify_android.cpp
    src/port/android/crash_report_android.cpp
    src/port/android/android_platform.cpp
    src/port/android/host_window_android.cpp
)

target_include_directories(omega_android_platform PUBLIC
    "${ANDROID_NDK}/sources/android/native_app_glue"
    src/port/android
    src/port/ps5
)
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -u ANativeActivity_onCreate")
target_link_libraries(omega_android_platform PUBLIC omega_core log android EGL GLESv3 OpenSLES)

add_library(omega_gfx_gles STATIC
    src/port/android/egl_context_android.cpp
    src/port/android/gfx_gles_android.cpp
    src/port/android/gfx_gles_shaders.cpp
    src/port/gfx/gfx_render_thread.cpp
)
target_compile_definitions(omega_gfx_gles PRIVATE GL_GLEXT_PROTOTYPES=1 EGL_EGLEXT_PROTOTYPES=1 OMEGA_GLES=1 OMEGA_ANDROID=1)
target_link_libraries(omega_gfx_gles PUBLIC omega_core omega_android_platform)

add_library(omega SHARED
    src/port/android/android_main.cpp
    src/port/app/play_main.cpp
    src/port/app/launcher.cpp
    src/port/app/frontend_app.cpp
    src/port/app/frontend_disc.cpp
    src/port/app/movie_audio_stage.cpp
    src/port/app/agent_preview.cpp
    src/port/app/loading_screen_host.cpp
    src/port/render/scene_renderer.cpp
    src/port/render/gui_renderer.cpp
    src/port/render/particle_renderer.cpp
    src/port/render/corona_renderer.cpp
    src/port/render/frame_overlay.cpp
    src/port/platform/crash_report.cpp
    src/port/platform/gamepad_simulation.cpp
    src/port/disc/derived_data.cpp
)

target_link_libraries(omega PUBLIC
    omega_gfx_gles
    omega_android_platform
    omega_core
    omega_online
)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/config/disc_us.json" OMEGA_ANDROID_DISC_PROFILE)
string(JSON OMEGA_ANDROID_ISO_SIZE GET "${OMEGA_ANDROID_DISC_PROFILE}" iso_size)
string(JSON OMEGA_ANDROID_ISO_SHA256 GET "${OMEGA_ANDROID_DISC_PROFILE}" iso_sha256)
string(JSON OMEGA_ANDROID_EXE_SIZE GET "${OMEGA_ANDROID_DISC_PROFILE}" executable_size)
string(JSON OMEGA_ANDROID_EXE_SHA256 GET "${OMEGA_ANDROID_DISC_PROFILE}" executable_sha256)
string(JSON OMEGA_ANDROID_BOOT_EXECUTABLE GET "${OMEGA_ANDROID_DISC_PROFILE}" boot_executable)

target_compile_definitions(omega PRIVATE
    OMEGA_ANDROID=1
    OMEGA_ISO_SIZE=${OMEGA_ANDROID_ISO_SIZE}ULL
    OMEGA_ISO_SHA256="${OMEGA_ANDROID_ISO_SHA256}"
    OMEGA_EXE_SIZE=${OMEGA_ANDROID_EXE_SIZE}ULL
    OMEGA_EXE_SHA256="${OMEGA_ANDROID_EXE_SHA256}"
    OMEGA_BOOT_EXECUTABLE="${OMEGA_ANDROID_BOOT_EXECUTABLE}"
)

set_source_files_properties(src/port/app/play_main.cpp PROPERTIES COMPILE_OPTIONS "-O1")

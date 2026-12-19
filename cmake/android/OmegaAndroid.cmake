set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

add_compile_definitions(OMEGA_ANDROID=1 _DEFAULT_SOURCE _LIBCPP_AVAILABILITY_HAS_FROM_CHARS_FLOATING_POINT=1)
)
add_compile_options(
    -ffp-contract=off
    -fexceptions
    -frtti
    -fPIC
    -Wno-unknown-attributes
    "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/src/port/android/android_compat.hpp\""
)

set(OMEGA_ANDROID_HOST_ONLY_TARGETS omega_collision omega_actor_physics omega_character omega_animation omega_server)

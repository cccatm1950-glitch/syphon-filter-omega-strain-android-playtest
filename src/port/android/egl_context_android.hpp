#pragma once
#if !defined(OMEGA_ANDROID)
#error "Android EGL is Android-only."
#endif
#include <EGL/egl.h>
#include <android/native_window.h>
#include <string>
namespace omega::gfx::gles {
class AndroidEglContext {
public:
 AndroidEglContext();
 ~AndroidEglContext();
 AndroidEglContext(const AndroidEglContext&)=delete;
 AndroidEglContext& operator=(const AndroidEglContext&)=delete;
 bool attach(ANativeWindow* window);
 void detach() noexcept;
 void make_current();
 bool swap_buffers();
 unsigned width() const { return width_; }
 unsigned height() const { return height_; }
 bool attached() const { return surface_ != EGL_NO_SURFACE; }
 const std::string& description() const { return description_; }
private:
 EGLDisplay display_=EGL_NO_DISPLAY;
 EGLConfig config_=nullptr;
 EGLContext context_=EGL_NO_CONTEXT;
 EGLSurface surface_=EGL_NO_SURFACE;
 ANativeWindow* window_=nullptr;
 unsigned width_=0,height_=0;
 std::string description_;
};
}
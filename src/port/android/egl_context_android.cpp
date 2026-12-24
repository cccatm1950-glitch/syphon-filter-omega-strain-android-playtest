#include "egl_context_android.hpp"
#include <android/native_window.h>
#include <EGL/eglext.h>
#include <stdexcept>
#include <string>
namespace omega::gfx::gles {
namespace {
std::string error_text(const char* op,EGLint e) {
 constexpr char d[]="0123456789abcdef"; std::string code(4,'0');
 for(int i=3;i>=0;--i){code[static_cast<std::size_t>(i)]=d[e&15];e>>=4;}
 return std::string("Android EGL: ")+op+" failed (0x"+code+")";
}
void check(EGLBoolean ok,const char* op){if(ok!=EGL_TRUE)throw std::runtime_error(error_text(op,eglGetError()));}
}
AndroidEglContext::AndroidEglContext() {
 display_=eglGetDisplay(EGL_DEFAULT_DISPLAY);
 if(display_==EGL_NO_DISPLAY)throw std::runtime_error(error_text("eglGetDisplay",eglGetError()));
 EGLint major=0,minor=0;
 if(eglInitialize(display_,&major,&minor)!=EGL_TRUE){const auto e=eglGetError();display_=EGL_NO_DISPLAY;throw std::runtime_error(error_text("eglInitialize",e));}
 const EGLint attrs[]={EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,
 EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_STENCIL_SIZE,8,EGL_NONE};
 EGLint count=0;
 if(eglChooseConfig(display_,attrs,&config_,1,&count)!=EGL_TRUE||count!=1){
  const auto e=eglGetError();eglTerminate(display_);display_=EGL_NO_DISPLAY;throw std::runtime_error(error_text("eglChooseConfig",e));
 }
 check(eglBindAPI(EGL_OPENGL_ES_API), "eglBindAPI(OpenGL ES)");
 const EGLint ctx[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
 context_=eglCreateContext(display_,config_,EGL_NO_CONTEXT,ctx);
 if(context_==EGL_NO_CONTEXT){const auto e=eglGetError();eglTerminate(display_);display_=EGL_NO_DISPLAY;throw std::runtime_error(error_text("eglCreateContext",e));}
 description_="OpenGL ES 3 / EGL "+std::to_string(major)+"."+std::to_string(minor);
}
AndroidEglContext::~AndroidEglContext(){
 detach();
 if(display_!=EGL_NO_DISPLAY){if(context_!=EGL_NO_CONTEXT)eglDestroyContext(display_,context_);eglTerminate(display_);}
}
bool AndroidEglContext::attach(ANativeWindow* w){
 detach(); if(!w)return false;
 const int width=ANativeWindow_getWidth(w),height=ANativeWindow_getHeight(w);
 if(width<=0||height<=0)return false;
 EGLint visual=0;
 check(eglGetConfigAttrib(display_,config_,EGL_NATIVE_VISUAL_ID,&visual),"eglGetConfigAttrib(EGL_NATIVE_VISUAL_ID)");
 check(ANativeWindow_setBuffersGeometry(w,width,height,visual)==0?EGL_TRUE:EGL_FALSE,
       "ANativeWindow_setBuffersGeometry");
 ANativeWindow_acquire(w);window_=w;
 surface_=eglCreateWindowSurface(display_,config_,window_,nullptr);
 if(surface_==EGL_NO_SURFACE){const auto e=eglGetError();ANativeWindow_release(window_);window_=nullptr;throw std::runtime_error(error_text("eglCreateWindowSurface",e));}
 width_=static_cast<unsigned>(width);height_=static_cast<unsigned>(height);
 try{make_current();check(eglSwapInterval(display_,1),"eglSwapInterval");}
 catch(...){detach();throw;}
 return true;
}
void AndroidEglContext::detach() noexcept{
 if(display_!=EGL_NO_DISPLAY){eglMakeCurrent(display_,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);if(surface_!=EGL_NO_SURFACE)eglDestroySurface(display_,surface_);}
 surface_=EGL_NO_SURFACE;width_=height_=0;
 if(window_){ANativeWindow_release(window_);window_=nullptr;}
}
void AndroidEglContext::make_current(){
 if(!attached())throw std::runtime_error("Android EGL: no window surface");
 check(eglMakeCurrent(display_,surface_,surface_,context_),"eglMakeCurrent");
}
bool AndroidEglContext::swap_buffers(){
 if(!attached())throw std::runtime_error("Android EGL: swap requested without an attached surface");
 // Android may leave another context current after lifecycle or platform callbacks.
 // Reassert this window's context on the calling (activity) thread before presenting.
 if(eglGetCurrentContext()!=context_ || eglGetCurrentSurface(EGL_DRAW)!=surface_){
  if(eglMakeCurrent(display_,surface_,surface_,context_)!=EGL_TRUE){
   const EGLint e=eglGetError();
   throw std::runtime_error(error_text("eglMakeCurrent before present",e));
  }
 }
 if(eglSwapBuffers(display_,surface_)==EGL_TRUE)return true;
 const EGLint e=eglGetError();
 EGLint surface_width=0,surface_height=0;
 const bool query_ok=eglQuerySurface(display_,surface_,EGL_WIDTH,&surface_width)==EGL_TRUE &&
                     eglQuerySurface(display_,surface_,EGL_HEIGHT,&surface_height)==EGL_TRUE;
 const char* state=e==EGL_BAD_SURFACE?"bad surface":
                   e==EGL_BAD_NATIVE_WINDOW?"bad native window":
                   e==EGL_CONTEXT_LOST?"context lost":"present failed";
 throw std::runtime_error(error_text("eglSwapBuffers",e)+" ("+state+
  ", current_context="+(eglGetCurrentContext()==context_?std::string("yes"):std::string("no"))+
  ", surface_size="+(query_ok?std::to_string(surface_width)+"x"+std::to_string(surface_height):std::string("unavailable"))+")");
}
}
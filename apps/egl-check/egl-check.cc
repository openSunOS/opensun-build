// egl-check: verify that EGL + GLES rendering works (any driver).
// Uses the surfaceless EGL platform, renders a clear into an FBO and reads
// the pixel back. Exit 0 when the GPU path (or llvmpipe) really renders.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <cstdio>
#include <cstring>

int main() {
  auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
      eglGetProcAddress("eglGetPlatformDisplayEXT"));
  if (!getPlatformDisplay) return std::puts("egl-check: no eglGetPlatformDisplayEXT"), 1;
  EGLDisplay dpy = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
  EGLint major = 0, minor = 0;
  if (!eglInitialize(dpy, &major, &minor)) return std::printf("egl-check: eglInitialize failed 0x%x\n", eglGetError()), 1;
  std::printf("EGL %d.%d  vendor: %s\n", major, minor, eglQueryString(dpy, EGL_VENDOR));
  eglBindAPI(EGL_OPENGL_ES_API);
  const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctx_attr);
  if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx))
    return std::printf("egl-check: context failed 0x%x\n", eglGetError()), 1;
  std::printf("GL renderer: %s\nGL version:  %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
  GLuint fbo, tex;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
  glClearColor(1.0f, 0.6f, 0.1f, 1.0f);  // OpenSun orange
  glClear(GL_COLOR_BUFFER_BIT);
  unsigned char px[4] = {};
  glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  bool ok = px[0] == 255 && px[1] > 140 && px[1] < 165 && px[2] > 15 && px[2] < 35;
  std::printf("rendered pixel: %u %u %u %u -> %s\n", px[0], px[1], px[2], px[3], ok ? "OK" : "WRONG");
  eglTerminate(dpy);
  return ok ? 0 : 1;
}

// gbm-check: the compositor render path on a KMS device. GBM device on the
// card fd (Mesa picks kms_swrast), EGL on GBM (llvmpipe), draw frames into a
// GBM surface, scan them out with AddFB2 + SetCrtc/PageFlip, export a buffer
// as a dma-buf (PRIME) and import it back as an EGLImage.
// Usage: gbm-check [/dev/dri/card0] [seconds]
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static int fails = 0;
#define CHECK(c, what) do { if (c) std::printf("  ok   %s\n", what); \
  else { std::printf("  FAIL %s\n", what); fails++; } } while (0)

static void on_flip(int, unsigned, unsigned, unsigned, void *data) { *static_cast<int *>(data) = 1; }

static uint32_t fb_for(int fd, gbm_bo *bo) {
  uint32_t handles[4] = {gbm_bo_get_handle(bo).u32}, pitches[4] = {gbm_bo_get_stride(bo)}, offs[4] = {}, id = 0;
  if (drmModeAddFB2(fd, gbm_bo_get_width(bo), gbm_bo_get_height(bo), DRM_FORMAT_XRGB8888, handles, pitches, offs, &id, 0))
    return 0;
  return id;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
  int secs = argc > 2 ? std::atoi(argv[2]) : 3;
  int fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd < 0) { std::perror(path); return 1; }

  gbm_device *gbm = gbm_create_device(fd);
  CHECK(gbm != nullptr, "gbm_create_device");
  if (!gbm) return 1;
  std::printf("  gbm backend: %s\n", gbm_device_get_backend_name(gbm));

  drmModeRes *res = drmModeGetResources(fd);
  drmModeConnector *con = res ? drmModeGetConnector(fd, res->connectors[0]) : nullptr;
  if (!con || con->count_modes == 0) { std::printf("  FAIL no connector\n"); return 1; }
  drmModeModeInfo mode = con->modes[0];
  uint32_t w = mode.hdisplay, h = mode.vdisplay;

  auto get_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
  EGLDisplay dpy = get_display ? get_display(EGL_PLATFORM_GBM_KHR, gbm, nullptr) : EGL_NO_DISPLAY;
  EGLint maj = 0, min = 0;
  CHECK(dpy != EGL_NO_DISPLAY && eglInitialize(dpy, &maj, &min), "EGL on GBM");
  if (dpy == EGL_NO_DISPLAY) return 1;
  eglBindAPI(EGL_OPENGL_ES_API);
  const EGLint cfg_attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                              EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
  EGLConfig cfgs[64];
  EGLint n = 0;
  eglChooseConfig(dpy, cfg_attrs, cfgs, 64, &n);
  EGLConfig cfg = nullptr;
  for (EGLint i = 0; i < n; i++) {  // GBM surfaces need the config's visual = the format
    EGLint vid = 0;
    eglGetConfigAttrib(dpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &vid);
    if ((uint32_t)vid == GBM_FORMAT_XRGB8888) { cfg = cfgs[i]; break; }
  }
  CHECK(cfg != nullptr, "EGL config for XRGB8888");
  gbm_surface *gs = gbm_surface_create(gbm, w, h, GBM_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
  CHECK(gs != nullptr, "gbm_surface_create (scanout)");
  const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
  EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
  EGLSurface surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)gs, nullptr);
  CHECK(ctx != EGL_NO_CONTEXT && surf != EGL_NO_SURFACE && eglMakeCurrent(dpy, surf, surf, ctx), "EGL context + window surface");
  if (fails) return 1;
  std::printf("  GL_RENDERER: %s\n", glGetString(GL_RENDERER));

  // Frame 1: orange, lit with SetCrtc.
  glClearColor(1.0f, 0.6f, 0.1f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  CHECK(eglSwapBuffers(dpy, surf), "eglSwapBuffers");
  gbm_bo *bo = gbm_surface_lock_front_buffer(gs);
  uint32_t fb = bo ? fb_for(fd, bo) : 0;
  CHECK(fb != 0, "AddFB2 from the GBM buffer");
  uint32_t conid = con->connector_id;
  CHECK(drmModeSetCrtc(fd, res->crtcs[0], fb, 0, 0, &conid, 1, &mode) == 0, "SetCrtc with the rendered frame");
  sleep(secs);

  // Frames 2..31: a moving bar, page-flipped with events.
  int flips = 0;
  for (int f = 0; f < 30; f++) {
    glClearColor(0.05f, 0.1f, 0.25f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor((f * 37) % (w - 100), 0, 100, h);
    glClearColor(1.0f, 0.6f, 0.1f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    eglSwapBuffers(dpy, surf);
    gbm_bo *next = gbm_surface_lock_front_buffer(gs);
    uint32_t nfb = fb_for(fd, next);
    int done = 0;
    if (nfb && drmModePageFlip(fd, res->crtcs[0], nfb, DRM_MODE_PAGE_FLIP_EVENT, &done) == 0) {
      drmEventContext ev{};
      ev.version = 2;
      ev.page_flip_handler = on_flip;
      pollfd p{fd, POLLIN, 0};
      while (!done && poll(&p, 1, 1000) == 1) drmHandleEvent(fd, &ev);
      if (done) flips++;
    }
    drmModeRmFB(fd, fb);
    gbm_surface_release_buffer(gs, bo);
    bo = next;
    fb = nfb;
  }
  std::printf("  %d/30 page flips completed\n", flips);
  CHECK(flips == 30, "30 rendered frames page-flipped");

  // dma-buf export of a GBM buffer, imported back as an EGLImage (what
  // smithay's renderer does with every buffer).
  int dmabuf = gbm_bo_get_fd(bo);
  CHECK(dmabuf >= 0, "gbm_bo_get_fd (PRIME export)");
  if (dmabuf >= 0) {
    EGLint img_attrs[] = {EGL_WIDTH, (EGLint)w, EGL_HEIGHT, (EGLint)h, EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_XRGB8888,
                          EGL_DMA_BUF_PLANE0_FD_EXT, dmabuf, EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                          EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)gbm_bo_get_stride(bo), EGL_NONE};
    auto create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    EGLImageKHR img = create_image ? create_image(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, img_attrs) : EGL_NO_IMAGE_KHR;
    std::printf("  eglCreateImage(dma-buf): %s (0x%x)\n", img != EGL_NO_IMAGE_KHR ? "ok" : "failed", eglGetError());
    CHECK(img != EGL_NO_IMAGE_KHR, "dma-buf imported as EGLImage");
    close(dmabuf);
  }
  sleep(1);
  drmModeRmFB(fd, fb);
  gbm_surface_release_buffer(gs, bo);
  eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  eglTerminate(dpy);
  gbm_device_destroy(gbm);
  close(fd);
  std::printf(fails ? "FAILED (%d)\n" : "PASSED\n", fails);
  return fails != 0;
}

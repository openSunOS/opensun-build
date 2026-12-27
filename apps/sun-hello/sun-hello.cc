// sun-hello: a minimal native Wayland client for OpenSun.
// Opens an xdg-shell toplevel and draws the OpenSun sun into a wl_shm
// buffer, animating the rays. Used to check that libwayland, the compositor
// and the shm path work end to end on illumos.
//
//   sun-hello [seconds]     run for N seconds (default: until closed)
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"

namespace {

struct App {
  wl_display *display = nullptr;
  wl_compositor *compositor = nullptr;
  wl_shm *shm = nullptr;
  xdg_wm_base *wm = nullptr;
  wl_surface *surface = nullptr;
  xdg_surface *xsurface = nullptr;
  xdg_toplevel *toplevel = nullptr;
  int width = 480, height = 360;
  bool configured = false, running = true;
  double t0 = 0;
};

double now() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

uint32_t mix(uint32_t a, uint32_t b, double t) {
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  auto ch = [&](int s) {
    double x = ((a >> s) & 255) * (1 - t) + ((b >> s) & 255) * t;
    return uint32_t(x + 0.5) << s;
  };
  return 0xff000000u | ch(16) | ch(8) | ch(0);
}

// Sky gradient, sun disc with a soft glow, and 12 turning rays.
void paint(uint32_t *px, int w, int h, double t) {
  const double cx = w / 2.0, cy = h / 2.0 - h * 0.04;
  const double r = std::fmin(w, h) * 0.22;
  const double turn = t * 0.35;
  for (int y = 0; y < h; y++) {
    uint32_t sky = mix(0xff1b2a4a, 0xffe8743b, double(y) / h);
    for (int x = 0; x < w; x++) {
      double dx = x - cx, dy = y - cy, d = std::sqrt(dx * dx + dy * dy);
      uint32_t c = sky;
      double a = std::atan2(dy, dx) + turn;
      double ray = std::cos(a * 12);
      if (d > r * 1.25 && d < r * 2.1 && ray > 0.86)
        c = mix(c, 0xffffd34d, (1 - (d - r * 1.25) / (r * 0.85)) * 0.9);
      if (d < r * 1.6) c = mix(c, 0xffffb347, (1 - (d - r) / (r * 0.6)) * 0.55);
      if (d < r) c = mix(0xffffe27a, 0xffff9a1f, d / r);
      px[y * w + x] = c;
    }
  }
  // "OpenSun" baseline bar: a simple horizon so the frame reads at a glance.
  for (int y = int(h * 0.86); y < h; y++)
    for (int x = 0; x < w; x++) px[y * w + x] = mix(0xff2a1a12, 0xff120a06, double(y - h * 0.86) / (h * 0.14));
}

int make_shm_fd(size_t size) {
  char name[64];
  std::snprintf(name, sizeof name, "/sun-hello-%ld-%ld", long(getpid()), long(now() * 1000));
  int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd < 0) return -1;
  shm_unlink(name);
  if (ftruncate(fd, off_t(size)) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

void buffer_release(void *, wl_buffer *b) { wl_buffer_destroy(b); }
const wl_buffer_listener buffer_listener = {buffer_release};

void draw(App &app);

void frame_done(void *data, wl_callback *cb, uint32_t) {
  wl_callback_destroy(cb);
  draw(*static_cast<App *>(data));
}
const wl_callback_listener frame_listener = {frame_done};

void draw(App &app) {
  const int w = app.width, h = app.height, stride = w * 4;
  const size_t size = size_t(stride) * h;
  int fd = make_shm_fd(size);
  if (fd < 0) {
    std::perror("sun-hello: shm");
    app.running = false;
    return;
  }
  void *mem = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (mem == MAP_FAILED) {
    std::perror("sun-hello: mmap");
    close(fd);
    app.running = false;
    return;
  }
  paint(static_cast<uint32_t *>(mem), w, h, now() - app.t0);
  wl_shm_pool *pool = wl_shm_create_pool(app.shm, fd, int32_t(size));
  wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
  wl_shm_pool_destroy(pool);
  munmap(mem, size);
  close(fd);
  wl_buffer_add_listener(buf, &buffer_listener, nullptr);
  wl_surface_attach(app.surface, buf, 0, 0);
  wl_surface_damage_buffer(app.surface, 0, 0, w, h);
  wl_callback_add_listener(wl_surface_frame(app.surface), &frame_listener, &app);
  wl_surface_commit(app.surface);
}

void wm_ping(void *, xdg_wm_base *wm, uint32_t serial) { xdg_wm_base_pong(wm, serial); }
const xdg_wm_base_listener wm_listener = {wm_ping};

void xsurface_configure(void *data, xdg_surface *xs, uint32_t serial) {
  auto &app = *static_cast<App *>(data);
  xdg_surface_ack_configure(xs, serial);
  if (!app.configured) {
    app.configured = true;
    draw(app);
  }
}
const xdg_surface_listener xsurface_listener = {xsurface_configure};

void top_configure(void *data, xdg_toplevel *, int32_t w, int32_t h, wl_array *) {
  auto &app = *static_cast<App *>(data);
  if (w > 0 && h > 0) {
    app.width = w;
    app.height = h;
  }
}
void top_close(void *data, xdg_toplevel *) { static_cast<App *>(data)->running = false; }
void top_bounds(void *, xdg_toplevel *, int32_t, int32_t) {}
void top_caps(void *, xdg_toplevel *, wl_array *) {}
const xdg_toplevel_listener top_listener = {top_configure, top_close, top_bounds, top_caps};

void reg_global(void *data, wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
  auto &app = *static_cast<App *>(data);
  if (!std::strcmp(iface, wl_compositor_interface.name))
    app.compositor = static_cast<wl_compositor *>(wl_registry_bind(reg, name, &wl_compositor_interface, 4));
  else if (!std::strcmp(iface, wl_shm_interface.name))
    app.shm = static_cast<wl_shm *>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
  else if (!std::strcmp(iface, xdg_wm_base_interface.name))
    app.wm = static_cast<xdg_wm_base *>(wl_registry_bind(reg, name, &xdg_wm_base_interface, version < 2 ? version : 2));
}
void reg_remove(void *, wl_registry *, uint32_t) {}
const wl_registry_listener reg_listener = {reg_global, reg_remove};

}  // namespace

int main(int argc, char **argv) {
  App app;
  const double limit = argc > 1 ? std::atof(argv[1]) : 0;
  app.display = wl_display_connect(nullptr);
  if (!app.display) {
    std::fprintf(stderr, "sun-hello: cannot connect to a Wayland compositor (WAYLAND_DISPLAY=%s)\n",
                 std::getenv("WAYLAND_DISPLAY") ? std::getenv("WAYLAND_DISPLAY") : "unset");
    return 1;
  }
  wl_registry *reg = wl_display_get_registry(app.display);
  wl_registry_add_listener(reg, &reg_listener, &app);
  wl_display_roundtrip(app.display);
  if (!app.compositor || !app.shm || !app.wm) {
    std::fprintf(stderr, "sun-hello: compositor lacks wl_compositor, wl_shm or xdg_wm_base\n");
    return 1;
  }
  xdg_wm_base_add_listener(app.wm, &wm_listener, nullptr);
  app.surface = wl_compositor_create_surface(app.compositor);
  app.xsurface = xdg_wm_base_get_xdg_surface(app.wm, app.surface);
  xdg_surface_add_listener(app.xsurface, &xsurface_listener, &app);
  app.toplevel = xdg_surface_get_toplevel(app.xsurface);
  xdg_toplevel_add_listener(app.toplevel, &top_listener, &app);
  xdg_toplevel_set_title(app.toplevel, "Hello from OpenSun");
  xdg_toplevel_set_app_id(app.toplevel, "org.opensun.SunHello");
  wl_surface_commit(app.surface);
  app.t0 = now();
  std::printf("sun-hello: connected, native Wayland on illumos\n");
  std::fflush(stdout);
  while (app.running && wl_display_dispatch(app.display) != -1)
    if (limit > 0 && now() - app.t0 > limit) break;
  wl_display_disconnect(app.display);
  return 0;
}

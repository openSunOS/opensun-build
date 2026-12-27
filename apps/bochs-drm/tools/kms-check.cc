// kms-check: exercise a KMS device through libdrm the way compositors do.
// Lists the connector's modes, draws a test pattern into a dumb buffer, lights
// the CRTC, page-flips with an event, checks PRIME export/import (mmap and
// lseek size), then exits (the driver gives the console back).
// Usage: kms-check [/dev/dri/card0] [seconds]
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>

static int fails = 0;
#define CHECK(c, what) do { if (c) std::printf("  ok   %s\n", what); \
  else { std::printf("  FAIL %s\n", what); fails++; } } while (0)

static void flip_handler(int, unsigned seq, unsigned sec, unsigned usec, void *data) {
  std::printf("  flip done: seq %u t=%u.%06u\n", seq, sec, usec);
  *static_cast<int *>(data) = 1;
}

int main(int argc, char **argv) {
  const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
  int secs = argc > 2 ? std::atoi(argv[2]) : 3;
  int fd = open(path, O_RDWR | O_CLOEXEC);
  if (fd < 0) { std::perror(path); return 1; }
  drmVersionPtr v = drmGetVersion(fd);
  CHECK(v != nullptr, "drmGetVersion");
  if (v) { std::printf("  driver %s: %s\n", v->name, v->desc); drmFreeVersion(v); }
  uint64_t cap = 0;
  CHECK(drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &cap) == 0 && cap == 1, "DUMB_BUFFER cap");
  CHECK(drmGetCap(fd, DRM_CAP_PRIME, &cap) == 0 && cap == 3, "PRIME cap");
  CHECK(drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) == 0, "universal planes");
  CHECK(drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) != 0, "no atomic (legacy KMS)");

  drmModeRes *res = drmModeGetResources(fd);
  CHECK(res && res->count_crtcs == 1 && res->count_connectors == 1, "resources: 1 crtc, 1 connector");
  if (!res) return 1;
  drmModeConnector *con = drmModeGetConnector(fd, res->connectors[0]);
  CHECK(con && con->connection == DRM_MODE_CONNECTED && con->count_modes > 0, "connector connected with modes");
  if (!con) return 1;
  for (int i = 0; i < con->count_modes; i++)
    std::printf("  mode %s %s\n", con->modes[i].name,
                con->modes[i].type & DRM_MODE_TYPE_PREFERRED ? "(preferred)" : "");
  drmModeModeInfo mode = con->modes[0];
  drmModePlaneRes *pr = drmModeGetPlaneResources(fd);
  CHECK(pr && pr->count_planes == 1, "one (primary) plane");
  if (pr) {
    drmModeObjectProperties *props = drmModeObjectGetProperties(fd, pr->planes[0], DRM_MODE_OBJECT_PLANE);
    bool primary = false;
    for (uint32_t i = 0; props && i < props->count_props; i++) {
      drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
      if (p && !std::strcmp(p->name, "type") && props->prop_values[i] == DRM_PLANE_TYPE_PRIMARY) primary = true;
      drmModeFreeProperty(p);
    }
    CHECK(primary, "plane type property = Primary");
    drmModeFreeObjectProperties(props);
  }

  // Two dumb buffers: pattern + inverted, for a flip.
  uint32_t handles[2], pitches[2], fbs[2];
  uint8_t *maps[2];
  uint64_t sizes[2];
  for (int b = 0; b < 2; b++) {
    drm_mode_create_dumb cd{};
    cd.width = mode.hdisplay; cd.height = mode.vdisplay; cd.bpp = 32;
    CHECK(drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) == 0, "CREATE_DUMB");
    handles[b] = cd.handle; pitches[b] = cd.pitch; sizes[b] = cd.size;
    drm_mode_map_dumb md{};
    md.handle = cd.handle;
    CHECK(drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0, "MAP_DUMB");
    maps[b] = static_cast<uint8_t *>(mmap(nullptr, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset));
    CHECK(maps[b] != MAP_FAILED, "mmap dumb buffer");
    if (maps[b] == MAP_FAILED) return 1;
    for (uint32_t y = 0; y < mode.vdisplay; y++) {
      uint32_t *row = reinterpret_cast<uint32_t *>(maps[b] + y * cd.pitch);
      for (uint32_t x = 0; x < mode.hdisplay; x++) {
        uint32_t r = x * 255 / mode.hdisplay, g = y * 255 / mode.vdisplay, bl = 160;
        if ((x / 64 + y / 64) % 2) bl = 60;
        uint32_t px = (r << 16) | (g << 8) | bl;
        row[x] = b ? (~px & 0xffffff) : px;
      }
    }
    uint32_t bo[4] = {cd.handle}, pi[4] = {cd.pitch}, off[4] = {};
    CHECK(drmModeAddFB2(fd, mode.hdisplay, mode.vdisplay, DRM_FORMAT_XRGB8888, bo, pi, off, &fbs[b], 0) == 0, "AddFB2");
  }
  uint32_t conid = con->connector_id;
  CHECK(drmModeSetCrtc(fd, res->crtcs[0], fbs[0], 0, 0, &conid, 1, &mode) == 0, "SetCrtc (display lit)");
  drmModeCrtc *crtc = drmModeGetCrtc(fd, res->crtcs[0]);
  CHECK(crtc && crtc->mode_valid && crtc->buffer_id == fbs[0], "GetCrtc reports the fb");
  drmModeFreeCrtc(crtc);
  sleep(secs);

  int done = 0;
  CHECK(drmModePageFlip(fd, res->crtcs[0], fbs[1], DRM_MODE_PAGE_FLIP_EVENT, &done) == 0, "PageFlip");
  drmEventContext ev{};
  ev.version = 2;
  ev.page_flip_handler = flip_handler;
  pollfd p{fd, POLLIN, 0};
  CHECK(poll(&p, 1, 1000) == 1, "flip event arrives (poll)");
  drmHandleEvent(fd, &ev);
  CHECK(done == 1, "flip handler ran");
  CHECK(drmModePageFlip(fd, res->crtcs[0], fbs[0], 0, nullptr) == 0, "PageFlip without event");
  sleep(secs);

  // PRIME: export, the fd maps the same pixels, lseek gives the size, import
  // returns the same handle.
  int pfd = -1;
  CHECK(drmPrimeHandleToFD(fd, handles[0], DRM_CLOEXEC | DRM_RDWR, &pfd) == 0 && pfd >= 0, "PRIME export");
  if (pfd >= 0) {
    off_t sz = lseek(pfd, 0, SEEK_END);
    std::printf("  dma-buf size %lld (buffer %llu)\n", (long long)sz, (unsigned long long)sizes[0]);
    CHECK(sz == (off_t)sizes[0], "lseek(SEEK_END) = buffer size");
    lseek(pfd, 0, SEEK_SET);
    uint8_t *pm = static_cast<uint8_t *>(mmap(nullptr, sizes[0], PROT_READ, MAP_SHARED, pfd, 0));
    CHECK(pm != MAP_FAILED && std::memcmp(pm, maps[0], 4096) == 0, "dma-buf mmap shows the buffer");
    uint32_t h = 0;
    CHECK(drmPrimeFDToHandle(fd, pfd, &h) == 0 && h == handles[0], "PRIME import = same handle");
    int fd2 = open(path, O_RDWR | O_CLOEXEC);
    uint32_t h2 = 0;
    CHECK(fd2 >= 0 && drmPrimeFDToHandle(fd2, pfd, &h2) == 0 && h2 != 0, "PRIME import in another client");
    if (fd2 >= 0) close(fd2);
    close(pfd);
  }
  for (int b = 0; b < 2; b++) { munmap(maps[b], sizes[b]); drmModeRmFB(fd, fbs[b]); }
  close(fd);
  std::printf(fails ? "FAILED (%d)\n" : "PASSED\n", fails);
  return fails != 0;
}

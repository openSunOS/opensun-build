// evdev-selftest: exercise the illumos evdev driver end to end.
// Creates a uinput device, opens its event node, injects events and checks
// that reads, poll, state ioctls, grab and revoke behave as on Linux; then
// opens the node with libevdev as libinput would.
#include <linux/uinput.h>
#include <libevdev/libevdev.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/epoll.h>
#include <unistd.h>
#include <time.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/wait.h>

static int failures = 0;
#define CHECK(cond, what)                                              \
  do {                                                                 \
    bool ok_ = (cond);                                                 \
    std::printf("%s %s\n", ok_ ? "  ok  " : "  FAIL", what);           \
    if (!ok_) { failures++; std::printf("        errno: %s\n", strerror(errno)); } \
  } while (0)

static bool emit(int fd, int type, int code, int value) {
  input_event ev{};
  ev.type = type;
  ev.code = code;
  ev.value = value;
  return write(fd, &ev, sizeof ev) == (ssize_t)sizeof ev;
}

static bool test_bit(const unsigned char *b, int n) { return b[n / 8] & (1 << (n % 8)); }

int main() {
  int ui = open("/dev/uinput", O_RDWR);
  CHECK(ui >= 0, "open /dev/uinput");
  if (ui < 0) return 1;
  unsigned version = 0;
  CHECK(ioctl(ui, UI_GET_VERSION, &version) == 0 && version == 5, "UI_GET_VERSION == 5");
  CHECK(ioctl(ui, UI_SET_EVBIT, EV_KEY) == 0, "UI_SET_EVBIT EV_KEY");
  CHECK(ioctl(ui, UI_SET_KEYBIT, KEY_A) == 0 && ioctl(ui, UI_SET_KEYBIT, BTN_LEFT) == 0, "UI_SET_KEYBIT");
  CHECK(ioctl(ui, UI_SET_EVBIT, EV_REL) == 0 && ioctl(ui, UI_SET_RELBIT, REL_X) == 0 &&
            ioctl(ui, UI_SET_RELBIT, REL_Y) == 0, "UI_SET_RELBIT");
  uinput_setup setup{};
  setup.id.bustype = BUS_VIRTUAL;
  setup.id.vendor = 0x1234;
  setup.id.product = 0x5678;
  std::snprintf(setup.name, sizeof setup.name, "evdev selftest");
  CHECK(ioctl(ui, UI_DEV_SETUP, &setup) == 0, "UI_DEV_SETUP");
  CHECK(ioctl(ui, UI_DEV_CREATE) == 0, "UI_DEV_CREATE");
  char sys[32] = {};
  CHECK(ioctl(ui, UI_GET_SYSNAME(sizeof sys), sys) > 0, "UI_GET_SYSNAME");
  int n = -1;
  std::sscanf(sys, "input%d", &n);
  std::string node = "/dev/input/event" + std::to_string(n);
  if (access(node.c_str(), F_OK) != 0) node = "/devices/pseudo/evdev@0:event" + std::to_string(n);
  std::printf("        device %s -> %s\n", sys, node.c_str());

  int fd = open(node.c_str(), O_RDWR | O_NONBLOCK);
  CHECK(fd >= 0, "open event node");
  if (fd < 0) return 1;
  int evver = 0;
  CHECK(ioctl(fd, EVIOCGVERSION, &evver) == 0 && evver == EV_VERSION, "EVIOCGVERSION");
  char name[256] = {};
  CHECK(ioctl(fd, EVIOCGNAME(sizeof name), name) > 0 && std::strcmp(name, "evdev selftest") == 0,
        "EVIOCGNAME(256)");
  input_id id{};
  CHECK(ioctl(fd, EVIOCGID, &id) == 0 && id.vendor == 0x1234 && id.product == 0x5678, "EVIOCGID");
  unsigned char evbits[4] = {}, keybits[KEY_MAX / 8 + 1] = {};
  CHECK(ioctl(fd, EVIOCGBIT(0, sizeof evbits), evbits) > 0 && test_bit(evbits, EV_KEY) &&
            test_bit(evbits, EV_REL) && !test_bit(evbits, EV_ABS), "EVIOCGBIT(0)");
  CHECK(ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keybits), keybits) > 0 && test_bit(keybits, KEY_A) &&
            !test_bit(keybits, KEY_B), "EVIOCGBIT(EV_KEY)");
  int clk = CLOCK_MONOTONIC;
  CHECK(ioctl(fd, EVIOCSCLOCKID, &clk) == 0, "EVIOCSCLOCKID(CLOCK_MONOTONIC)");

  input_event ev[8];
  CHECK(read(fd, ev, sizeof ev) < 0 && errno == EAGAIN, "empty nonblocking read -> EAGAIN");
  pollfd p{fd, POLLIN, 0};
  CHECK(poll(&p, 1, 0) == 0, "poll: nothing pending");

  timespec before;
  clock_gettime(CLOCK_MONOTONIC, &before);
  CHECK(emit(ui, EV_KEY, KEY_A, 1) && emit(ui, EV_SYN, SYN_REPORT, 0), "inject KEY_A down");
  CHECK(poll(&p, 1, 1000) == 1 && (p.revents & POLLIN), "poll: POLLIN after SYN_REPORT");
  ssize_t r = read(fd, ev, sizeof ev);
  CHECK(r == 2 * (ssize_t)sizeof(input_event) && ev[0].type == EV_KEY && ev[0].code == KEY_A &&
            ev[0].value == 1 && ev[1].type == EV_SYN, "read KEY_A down + SYN");
  long dt = (long)(ev[0].input_event_sec - before.tv_sec) * 1000000L +
            (long)ev[0].input_event_usec - before.tv_nsec / 1000;
  CHECK(r > 0 && dt >= 0 && dt < 1000000, "timestamp on CLOCK_MONOTONIC");
  unsigned char keys[KEY_MAX / 8 + 1] = {};
  CHECK(ioctl(fd, EVIOCGKEY(sizeof keys), keys) > 0 && test_bit(keys, KEY_A), "EVIOCGKEY: KEY_A down");
  CHECK(emit(ui, EV_KEY, KEY_B, 1) && emit(ui, EV_SYN, SYN_REPORT, 0) &&
            read(fd, ev, sizeof ev) < 0 && errno == EAGAIN,
        "unadvertised KEY_B and empty SYN_REPORT dropped");
  CHECK(emit(ui, EV_REL, REL_X, 5) && emit(ui, EV_REL, REL_Y, -3) && emit(ui, EV_SYN, SYN_REPORT, 0) &&
            read(fd, ev, sizeof ev) == 3 * (ssize_t)sizeof(input_event) && ev[0].value == 5 &&
            ev[1].value == -3, "REL_X/REL_Y motion");

  // epoll (libinput's event loop) goes through /dev/poll caching, not poll(2).
  int ep = epoll_create1(EPOLL_CLOEXEC);
  epoll_event want{};
  want.events = EPOLLIN;
  CHECK(ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, fd, &want) == 0, "epoll_ctl ADD");
  epoll_event got{};
  CHECK(epoll_wait(ep, &got, 1, 0) == 0, "epoll: nothing pending");
  emit(ui, EV_REL, REL_X, 1);
  emit(ui, EV_SYN, SYN_REPORT, 0);
  CHECK(epoll_wait(ep, &got, 1, 1000) == 1 && (got.events & EPOLLIN), "epoll: EPOLLIN after event");
  CHECK(read(fd, ev, sizeof ev) == 2 * (ssize_t)sizeof(input_event), "epoll: read it");
  CHECK(epoll_wait(ep, &got, 1, 0) == 0, "epoll: drained");
  emit(ui, EV_REL, REL_X, 1);
  emit(ui, EV_SYN, SYN_REPORT, 0);
  CHECK(epoll_wait(ep, &got, 1, 1000) == 1, "epoll: second wakeup");
  read(fd, ev, sizeof ev);
  // libinput's layout: a pipe that fires first, then the device; events come
  // from another process (the bridge).
  {
    int ep2 = epoll_create1(EPOLL_CLOEXEC), pp[2];
    pipe(pp);
    epoll_event w{};
    w.events = EPOLLIN;
    w.data.fd = pp[0];
    epoll_ctl(ep2, EPOLL_CTL_ADD, pp[0], &w);
    w.data.fd = fd;
    epoll_ctl(ep2, EPOLL_CTL_ADD, fd, &w);
    write(pp[1], "x", 1);
    epoll_event g[4];
    int k = epoll_wait(ep2, g, 4, 0);
    char c;
    read(pp[0], &c, 1);
    CHECK(k == 1 && g[0].data.fd == pp[0], "libinput layout: pipe fires first");
    pid_t child = fork();
    if (child == 0) {
      usleep(200000);
      emit(ui, EV_REL, REL_X, 7);
      emit(ui, EV_SYN, SYN_REPORT, 0);
      _exit(0);
    }
    pollfd pe2{ep2, POLLIN, 0};
    CHECK(poll(&pe2, 1, 2000) == 1, "libinput layout: poll(epoll fd) wakes for another process's event");
    k = epoll_wait(ep2, g, 4, 0);
    CHECK(k == 1 && g[0].data.fd == fd, "libinput layout: epoll reports the device");
    waitpid(child, nullptr, 0);
    read(fd, ev, sizeof ev);
    close(pp[0]);
    close(pp[1]);
    close(ep2);
  }
  // libinput hands out its epoll fd; callers poll(2) it (nested).
  pollfd pe{ep, POLLIN, 0};
  CHECK(poll(&pe, 1, 0) == 0, "poll(epoll fd): nothing pending");
  emit(ui, EV_REL, REL_X, 1);
  emit(ui, EV_SYN, SYN_REPORT, 0);
  CHECK(poll(&pe, 1, 1000) == 1 && (pe.revents & POLLIN), "poll(epoll fd): POLLIN after event");
  read(fd, ev, sizeof ev);
  close(ep);

  int fd2 = open(node.c_str(), O_RDONLY | O_NONBLOCK);
  CHECK(fd2 >= 0, "second reader");
  CHECK(ioctl(fd, EVIOCGRAB, 1) == 0, "EVIOCGRAB");
  CHECK(ioctl(fd2, EVIOCGRAB, 1) < 0 && errno == EBUSY, "second grab -> EBUSY");
  emit(ui, EV_KEY, KEY_A, 0);
  emit(ui, EV_SYN, SYN_REPORT, 0);
  CHECK(read(fd2, ev, sizeof ev) < 0 && errno == EAGAIN, "grabbed: other reader gets nothing");
  CHECK(read(fd, ev, sizeof ev) == 2 * (ssize_t)sizeof(input_event), "grabbed: grabber gets events");
  CHECK(ioctl(fd, EVIOCGRAB, 0) == 0, "release grab");
  CHECK(ioctl(fd2, EVIOCREVOKE, 0) == 0, "EVIOCREVOKE");
  CHECK(read(fd2, ev, sizeof ev) < 0 && errno == ENODEV, "revoked read -> ENODEV");
  close(fd2);

  libevdev *dev = nullptr;
  int rc = libevdev_new_from_fd(fd, &dev);
  CHECK(rc == 0, "libevdev_new_from_fd");
  if (rc == 0) {
    CHECK(std::strcmp(libevdev_get_name(dev), "evdev selftest") == 0, "libevdev name");
    CHECK(libevdev_has_event_code(dev, EV_KEY, BTN_LEFT) && libevdev_has_event_code(dev, EV_REL, REL_Y),
          "libevdev capabilities");
    emit(ui, EV_KEY, BTN_LEFT, 1);
    emit(ui, EV_SYN, SYN_REPORT, 0);
    input_event e{};
    rc = libevdev_next_event(dev, LIBEVDEV_READ_FLAG_NORMAL, &e);
    CHECK(rc == LIBEVDEV_READ_STATUS_SUCCESS && e.code == BTN_LEFT && e.value == 1, "libevdev_next_event");
    libevdev_free(dev);
  }

  CHECK(ioctl(ui, UI_DEV_DESTROY) == 0, "UI_DEV_DESTROY");
  CHECK(read(fd, ev, sizeof ev) < 0 && errno == ENODEV, "destroyed device: read -> ENODEV");
  close(fd);
  close(ui);
  std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
  return failures ? 1 : 0;
}

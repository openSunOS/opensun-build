// opensun-inputd: feed illumos keyboards and mice into Linux-style evdev
// devices (illumos-evdev driver), for libinput, wlroots, smithay and games.
//
//   /dev/kbd    conskbd: every keyboard (PS/2 via kb8042, USB via usbkbm).
//               Untranslated events carry USB HID usage ids as key numbers
//               (conskbd always runs kbtrans in KB_USB mode).
//   /dev/mouse  consms: every mouse, VUID firm events.
//
// The keyboard is taken from the console (KIOCSDIRECT) only while someone
// reads the evdev keyboard. The driver signals reader changes with POLLPRI
// on the uinput fd; seatd revokes the compositor's fds on VT switch, so the
// text console gets its keyboard back automatically.
//
// SPDX-License-Identifier: MIT
#include <linux/uinput.h>
#include <sys/kbio.h>
#include <sys/vuid_event.h>
#include <sys/vuid_wheel.h>
#include <sys/msio.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <cerrno>
#include <initializer_list>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <syslog.h>

namespace {

// From illumos <sys/kbd.h>, which cannot be included next to Linux's headers
// (both define LED_COMPOSE).
constexpr int IL_KB_USB = 6, IL_TR_ASCII = 1, IL_TR_UNTRANS_EVENT = 3;
constexpr char IL_LED_NUM_LOCK = 0x1, IL_LED_COMPOSE = 0x2, IL_LED_SCROLL_LOCK = 0x4, IL_LED_CAPS_LOCK = 0x8;

// OpenSun uinput extensions (illumos-evdev): readers count, LED bits.
const unsigned UI_OPENSUN_READERS = _LINUX_IOR('U', 200, unsigned);
const unsigned UI_OPENSUN_LEDS = _LINUX_IOR('U', 201, unsigned);

bool verbose = false, foreground = false;
volatile sig_atomic_t quit = 0;

void log(int prio, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  if (foreground) {
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
  } else {
    vsyslog(prio, fmt, ap);
  }
  va_end(ap);
}

// USB HID keyboard usage (page 7) -> Linux key code. Same table as Linux's
// drivers/hid/usbhid/usbkbd.c (usb_kbd_keycode), which mirrors hid-input.
const unsigned char hid_to_linux[256] = {
    0,   0,   0,   0,   30,  48,  46,  32,  18,  33,  34,  35,  23,  36,  37,  38,
    50,  49,  24,  25,  16,  19,  31,  20,  22,  47,  17,  45,  21,  44,  2,   3,
    4,   5,   6,   7,   8,   9,   10,  11,  28,  1,   14,  15,  57,  12,  13,  26,
    27,  43,  43,  39,  40,  41,  51,  52,  53,  58,  59,  60,  61,  62,  63,  64,
    65,  66,  67,  68,  87,  88,  99,  70,  119, 110, 102, 104, 111, 107, 109, 106,
    105, 108, 103, 69,  98,  55,  74,  78,  96,  79,  80,  81,  75,  76,  77,  71,
    72,  73,  82,  83,  86,  127, 116, 117, 183, 184, 185, 186, 187, 188, 189, 190,
    191, 192, 193, 194, 134, 138, 130, 132, 128, 129, 131, 137, 133, 135, 136, 113,
    115, 114, 0,   0,   0,   121, 0,   89,  93,  124, 92,  94,  95,  0,   0,   0,
    122, 123, 90,  91,  85,  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    29,  42,  56,  125, 97,  54,  100, 126, 164, 166, 165, 163, 161, 115, 114, 113,
    150, 158, 159, 128, 136, 177, 178, 176, 142, 152, 173, 140};

bool emit(int fd, int type, int code, int value) {
  input_event ev{};
  ev.type = type;
  ev.code = code;
  ev.value = value;
  return write(fd, &ev, sizeof ev) == (ssize_t)sizeof ev;
}

int uinput_create(const char *name, unsigned product, void (*caps)(int)) {
  int fd = open("/dev/uinput", O_RDWR | O_CLOEXEC);
  if (fd < 0) {
    log(LOG_ERR, "/dev/uinput: %s (is the evdev driver installed?)", std::strerror(errno));
    return -1;
  }
  caps(fd);
  uinput_setup s{};
  s.id.bustype = BUS_VIRTUAL;
  s.id.vendor = 0;  // aggregates of all keyboards / mice: no real vendor
  s.id.product = product;
  s.id.version = 1;
  std::snprintf(s.name, sizeof s.name, "%s", name);
  if (ioctl(fd, UI_DEV_SETUP, &s) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
    log(LOG_ERR, "%s: create: %s", name, std::strerror(errno));
    close(fd);
    return -1;
  }
  char sys[32] = {};
  ioctl(fd, UI_GET_SYSNAME(sizeof sys), sys);
  log(LOG_INFO, "%s: /dev/input/event%s", name, sys + 5);
  return fd;
}

void keyboard_caps(int fd) {
  ioctl(fd, UI_SET_EVBIT, EV_KEY);
  for (int i = 0; i < 256; i++)
    if (hid_to_linux[i]) ioctl(fd, UI_SET_KEYBIT, hid_to_linux[i]);
  ioctl(fd, UI_SET_EVBIT, EV_LED);
  ioctl(fd, UI_SET_LEDBIT, LED_NUML);
  ioctl(fd, UI_SET_LEDBIT, LED_CAPSL);
  ioctl(fd, UI_SET_LEDBIT, LED_SCROLLL);
  ioctl(fd, UI_SET_LEDBIT, LED_COMPOSE);
}

void mouse_caps(int fd) {
  ioctl(fd, UI_SET_EVBIT, EV_KEY);
  for (int b : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA}) ioctl(fd, UI_SET_KEYBIT, b);
  ioctl(fd, UI_SET_EVBIT, EV_REL);
  for (int r : {REL_X, REL_Y, REL_WHEEL, REL_HWHEEL}) ioctl(fd, UI_SET_RELBIT, r);
  ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_POINTER);
}

// ---- keyboard ----

struct Keyboard {
  int kbd = -1, ui = -1;
  bool direct = false;
  int console_trans = IL_TR_ASCII;  // the console's mode, restored on hand-back
  unsigned leds = 0;

  bool open_dev() {
    kbd = open("/dev/kbd", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (kbd < 0) {
      log(LOG_WARNING, "/dev/kbd: %s", std::strerror(errno));
      return false;
    }
    int type = -1, layout = -1;
    ioctl(kbd, KIOCTYPE, &type);
    ioctl(kbd, KIOCLAYOUT, &layout);
    if (verbose) log(LOG_DEBUG, "keyboard type %d (KB_USB=%d), layout %d", type, IL_KB_USB, layout);
    // conskbd has one translation mode for the console and /dev/kbd: switch
    // to raw events only while the keyboard is taken (set_direct).
    if (ioctl(kbd, KIOCGTRANS, &console_trans) < 0 || console_trans == IL_TR_UNTRANS_EVENT)
      console_trans = IL_TR_ASCII;  // left raw by a crashed bridge: the console reads ASCII
    ioctl(kbd, KIOCTRANS, &console_trans);
    ui = uinput_create("OpenSun keyboard", 1, keyboard_caps);
    return ui >= 0;
  }

  void set_direct(bool on) {
    if (on == direct) return;
    int v = on ? 1 : 0, trans = on ? IL_TR_UNTRANS_EVENT : console_trans;
    if (on && ioctl(kbd, KIOCTRANS, &trans) < 0) {
      log(LOG_ERR, "KIOCTRANS: %s", std::strerror(errno));
      return;
    }
    if (ioctl(kbd, KIOCSDIRECT, &v) < 0) {
      log(LOG_ERR, "KIOCSDIRECT %d: %s", v, std::strerror(errno));
      return;
    }
    if (!on) ioctl(kbd, KIOCTRANS, &trans);
    direct = on;
    log(LOG_INFO, "keyboard %s", on ? "taken from the console" : "returned to the console");
  }

  void sync_readers() {
    unsigned n = 0;
    if (ioctl(ui, UI_OPENSUN_READERS, &n) == 0) set_direct(n > 0);
    unsigned l = 0;
    if (ioctl(ui, UI_OPENSUN_LEDS, &l) == 0 && l != leds) {
      leds = l;
      // illumos LED bits (sys/kbd.h) from Linux LED codes.
      char k = 0;
      if (l & (1u << LED_NUML)) k |= IL_LED_NUM_LOCK;
      if (l & (1u << LED_CAPSL)) k |= IL_LED_CAPS_LOCK;
      if (l & (1u << LED_SCROLLL)) k |= IL_LED_SCROLL_LOCK;
      if (l & (1u << LED_COMPOSE)) k |= IL_LED_COMPOSE;
      ioctl(kbd, KIOCSLED, &k);
    }
  }

  void read_events() {
    Firm_event fe[64];
    ssize_t n;
    while ((n = read(kbd, fe, sizeof fe)) > 0) {
      for (ssize_t i = 0; i < n / (ssize_t)sizeof(Firm_event); i++) {
        unsigned key = fe[i].id;
        int code = key < 256 ? hid_to_linux[key] : 0;
        if (verbose) log(LOG_DEBUG, "kbd: station %u value %d -> linux %d", key, fe[i].value, code);
        if (code == 0 || !direct) continue;
        emit(ui, EV_KEY, code, fe[i].value ? 1 : 0);
        emit(ui, EV_SYN, SYN_REPORT, 0);
      }
    }
  }

  void close_dev() {
    if (kbd >= 0) {
      set_direct(false);
      close(kbd);
    }
    if (ui >= 0) close(ui);
  }
};

// ---- mouse ----

struct Mouse {
  int ms = -1, ui = -1;

  bool open_dev() {
    ms = open("/dev/mouse", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (ms < 0) {
      log(LOG_WARNING, "/dev/mouse: %s", std::strerror(errno));
      return false;
    }
    int fmt = VUID_FIRM_EVENT;
    if (ioctl(ms, VUIDSFORMAT, &fmt) < 0) {
      log(LOG_ERR, "/dev/mouse: VUIDSFORMAT: %s", std::strerror(errno));
      return false;
    }
    ui = uinput_create("OpenSun mouse", 2, mouse_caps);
    return ui >= 0;
  }

  void read_events() {
    Firm_event fe[64];
    ssize_t n;
    while ((n = read(ms, fe, sizeof fe)) > 0) {
      bool any = false;
      for (ssize_t i = 0; i < n / (ssize_t)sizeof(Firm_event); i++) {
        const Firm_event &e = fe[i];
        if (verbose) log(LOG_DEBUG, "mouse: id %u value %d", e.id, e.value);
        switch (e.id) {
          case LOC_X_DELTA: any |= emit(ui, EV_REL, REL_X, e.value); break;
          case LOC_Y_DELTA: any |= emit(ui, EV_REL, REL_Y, -e.value); break;  // VUID: up is +
          case MS_LEFT: any |= emit(ui, EV_KEY, BTN_LEFT, e.value == 0 ? 0 : 1); break;
          case MS_MIDDLE: any |= emit(ui, EV_KEY, BTN_MIDDLE, e.value == 0 ? 0 : 1); break;
          case MS_RIGHT: any |= emit(ui, EV_KEY, BTN_RIGHT, e.value == 0 ? 0 : 1); break;
          case BUT(4): any |= emit(ui, EV_KEY, BTN_SIDE, e.value == 0 ? 0 : 1); break;
          case BUT(5): any |= emit(ui, EV_KEY, BTN_EXTRA, e.value == 0 ? 0 : 1); break;
          default:
            // Wheels: offset 0 vertical, 1 horizontal; delta in the low byte,
            // positive = up / right as in Linux.
            if (vuid_in_range(VUID_WHEEL, e.id)) {
              int delta = VUID_WHEEL_GETDELTA(e.value);
              any |= emit(ui, EV_REL, vuid_id_offset(e.id) == 0 ? REL_WHEEL : REL_HWHEEL, delta);
            }
            break;
        }
      }
      if (any) emit(ui, EV_SYN, SYN_REPORT, 0);
    }
  }

  void close_dev() {
    if (ms >= 0) close(ms);
    if (ui >= 0) close(ui);
  }
};

}  // namespace

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    if (!std::strcmp(argv[i], "-v")) verbose = foreground = true;
    else if (!std::strcmp(argv[i], "-f")) foreground = true;
    else {
      std::fprintf(stderr, "usage: opensun-inputd [-f] [-v]\n"
                           "  -f  stay in the foreground, log to stderr\n"
                           "  -v  also log every raw event (implies -f)\n");
      return 2;
    }
  }
  if (!foreground) openlog("opensun-inputd", LOG_PID, LOG_DAEMON);
  struct sigaction sa{};
  sa.sa_handler = [](int) { quit = 1; };
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
  signal(SIGPIPE, SIG_IGN);

  Keyboard kb;
  Mouse mouse;
  bool have_kb = kb.open_dev(), have_ms = mouse.open_dev();
  if (!have_kb && !have_ms) return 1;
  if (have_kb) kb.sync_readers();

  // Daemonize only now that the evdev devices exist: the SMF start method
  // returns when the parent exits, so services that depend on
  // opensun/input (greetd) start after the keyboard and mouse are there.
  // A compositor started earlier would find no keyboard.
  if (!foreground) {
    pid_t pid = fork();
    if (pid < 0) {
      log(LOG_ERR, "fork: %s", std::strerror(errno));
      return 1;
    }
    if (pid > 0) _exit(0);
    setsid();
    if (chdir("/") != 0) log(LOG_WARNING, "chdir /: %s", std::strerror(errno));
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
      dup2(null, 0);
      dup2(null, 1);
      dup2(null, 2);
      if (null > 2) close(null);
    }
  }

  while (!quit) {
    pollfd p[3];
    int n = 0, ikbd = -1, iui = -1, ims = -1;
    if (have_kb) {
      ikbd = n;
      p[n++] = {kb.kbd, POLLIN, 0};
      iui = n;
      p[n++] = {kb.ui, POLLPRI, 0};
    }
    if (have_ms) {
      ims = n;
      p[n++] = {mouse.ms, POLLIN, 0};
    }
    if (poll(p, n, -1) < 0) {
      if (errno == EINTR) continue;
      log(LOG_ERR, "poll: %s", std::strerror(errno));
      break;
    }
    if (iui >= 0 && (p[iui].revents & POLLPRI)) kb.sync_readers();
    if (ikbd >= 0 && (p[ikbd].revents & POLLIN)) kb.read_events();
    if (ims >= 0 && (p[ims].revents & POLLIN)) mouse.read_events();
  }
  kb.close_dev();
  mouse.close_dev();
  return 0;
}

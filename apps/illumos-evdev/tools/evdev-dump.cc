// evdev-dump: print the events of a /dev/input/eventN device (like evtest).
//   evdev-dump /dev/input/event0 [seconds]
#include <linux/input.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <time.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static const char *type_name(int t) {
  switch (t) {
    case EV_SYN: return "SYN";
    case EV_KEY: return "KEY";
    case EV_REL: return "REL";
    case EV_ABS: return "ABS";
    case EV_MSC: return "MSC";
    case EV_LED: return "LED";
    default: return "?";
  }
}

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: evdev-dump /dev/input/eventN [seconds]\n");
    return 2;
  }
  int fd = open(argv[1], O_RDONLY | O_NONBLOCK);
  if (fd < 0) {
    std::perror(argv[1]);
    return 1;
  }
  char name[256] = "?";
  ioctl(fd, EVIOCGNAME(sizeof name), name);
  int clk = CLOCK_MONOTONIC;
  ioctl(fd, EVIOCSCLOCKID, &clk);
  std::printf("%s: \"%s\"\n", argv[1], name);
  std::fflush(stdout);
  int secs = argc > 2 ? std::atoi(argv[2]) : -1;
  time_t end = time(nullptr) + secs;
  for (;;) {
    int left = secs < 0 ? -1 : (int)(end - time(nullptr)) * 1000;
    if (secs >= 0 && left <= 0) break;
    pollfd p{fd, POLLIN, 0};
    if (poll(&p, 1, left) <= 0) continue;
    if (p.revents & (POLLHUP | POLLERR)) {
      std::printf("device gone\n");
      break;
    }
    input_event ev[64];
    ssize_t n = read(fd, ev, sizeof ev);
    for (ssize_t i = 0; i < n / (ssize_t)sizeof(input_event); i++) {
      if (ev[i].type == EV_SYN)
        std::printf("%ld.%06ld -------- SYN_REPORT\n", (long)ev[i].input_event_sec, (long)ev[i].input_event_usec);
      else
        std::printf("%ld.%06ld %s code %d value %d\n", (long)ev[i].input_event_sec,
                    (long)ev[i].input_event_usec, type_name(ev[i].type), ev[i].code, ev[i].value);
    }
    std::fflush(stdout);
  }
  return 0;
}

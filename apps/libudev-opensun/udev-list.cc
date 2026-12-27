// udev-list: print the devices libudev-opensun reports (a quick check tool).
#include <cstdio>
#include "libudev.h"

int main() {
  udev *u = udev_new();
  udev_enumerate *e = udev_enumerate_new(u);
  udev_enumerate_scan_devices(e);
  int n = 0;
  udev_list_entry *it;
  udev_list_entry_foreach(it, udev_enumerate_get_list_entry(e)) {
    udev_device *d = udev_device_new_from_syspath(u, udev_list_entry_get_name(it));
    if (!d) continue;
    std::printf("%-8s %-10s %s%s\n", udev_device_get_subsystem(d), udev_device_get_sysname(d),
                udev_device_get_devnode(d), udev_device_has_tag(d, "master-of-seat") ? "  [master-of-seat]" : "");
    udev_device_unref(d);
    n++;
  }
  udev_monitor *m = udev_monitor_new_from_netlink(u, "udev");
  std::printf("%d device(s); monitor fd %d\n", n, udev_monitor_get_fd(m));
  udev_monitor_unref(m);
  udev_enumerate_unref(e);
  udev_unref(u);
  return udev_monitor_get_fd(nullptr) == -1 ? 0 : 1;
}

// udev-list: show what libudev-opensun reports. Usage: udev-list [subsystem]
#include <cstdio>
#include "libudev.h"

int main(int argc, char **argv) {
  udev *u = udev_new();
  udev_enumerate *e = udev_enumerate_new(u);
  if (argc > 1) udev_enumerate_add_match_subsystem(e, argv[1]);
  udev_enumerate_scan_devices(e);
  int n = 0;
  udev_list_entry *it;
  udev_list_entry_foreach(it, udev_enumerate_get_list_entry(e)) {
    udev_device *d = udev_device_new_from_syspath(u, udev_list_entry_get_name(it));
    if (!d) {
      std::printf("lookup failed: %s\n", udev_list_entry_get_name(it));
      return 1;
    }
    const char *node = udev_device_get_devnode(d), *type = udev_device_get_devtype(d);
    udev_device *p = udev_device_get_parent(d);
    std::printf("%-6s %-14s %-10s %-26s%s%s\n", udev_device_get_subsystem(d), udev_device_get_sysname(d),
                type ? type : "-", node ? node : "-", p ? " parent=" : "", p ? udev_device_get_sysname(p) : "");
    udev_device_unref(d);
    n++;
  }
  udev_monitor *m = udev_monitor_new_from_netlink(u, "udev");
  std::printf("%d device(s); monitor fd %d\n", n, udev_monitor_get_fd(m));
  udev_monitor_unref(m);
  udev_enumerate_unref(e);
  udev_unref(u);
  return 0;
}

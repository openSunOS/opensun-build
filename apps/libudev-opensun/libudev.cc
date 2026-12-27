// libudev-opensun: the libudev C API on illumos.
//
// illumos has no udev. This library gives libudev users (libinput, wlroots,
// Smithay/cosmic-comp, Mesa) a device view built from illumos device nodes:
//   drm     /dev/dri/card*, /dev/dri/renderD*   (seat tags, PCI parent, boot_vga)
//   input   /dev/input/event*                   (once OpenSun has an evdev-style driver)
// Hotplug is not reported yet: monitors return a valid fd that never fires.
// SPDX-License-Identifier: MIT
#include "libudev.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <map>
#include <memory>
#include <string>
#include <sys/mkdev.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#define UDEV_EXPORT extern "C" __attribute__((visibility("default")))

struct udev_list_entry {
  std::string name, value;
  udev_list_entry *next = nullptr;
};

namespace {

// A linked list owned by its creator; rebuilt whenever its content is asked for.
struct List {
  std::deque<udev_list_entry> nodes;
  udev_list_entry *build(const std::vector<std::pair<std::string, std::string>> &items) {
    nodes.clear();
    for (auto &[k, v] : items) nodes.push_back({k, v, nullptr});
    for (size_t i = 0; i + 1 < nodes.size(); i++) nodes[i].next = &nodes[i + 1];
    return nodes.empty() ? nullptr : &nodes.front();
  }
};

struct DeviceInfo {
  std::string syspath, sysname, subsystem, devtype, devnode, driver;
  dev_t devnum = 0;
  std::map<std::string, std::string> props, sysattrs;
  std::vector<std::string> tags;
  std::shared_ptr<DeviceInfo> parent;
};

std::string sysnum_of(const std::string &name) {
  size_t i = name.size();
  while (i > 0 && name[i - 1] >= '0' && name[i - 1] <= '9') i--;
  return name.substr(i);
}

std::shared_ptr<DeviceInfo> make_node(const std::string &dir, const std::string &name,
                                      const std::string &subsystem, int index) {
  std::string node = dir + "/" + name;
  struct stat st;
  if (stat(node.c_str(), &st) != 0 || !S_ISCHR(st.st_mode)) return nullptr;
  auto d = std::make_shared<DeviceInfo>();
  d->sysname = name;
  d->subsystem = subsystem;
  d->devnode = node;
  d->devnum = st.st_rdev;
  d->props["DEVNAME"] = node;
  d->props["SUBSYSTEM"] = subsystem;
  d->props["MAJOR"] = std::to_string(major(st.st_rdev));
  d->props["MINOR"] = std::to_string(minor(st.st_rdev));
  d->props["ID_SEAT"] = "seat0";
  d->tags = {"seat", "uaccess"};
  if (subsystem == "drm") {
    d->devtype = "drm_minor";
    d->syspath = "/sys/devices/opensun/drm" + std::to_string(index) + "/drm/" + name;
    if (name.rfind("card", 0) == 0) d->tags.push_back("master-of-seat");
    auto pci = std::make_shared<DeviceInfo>();
    pci->subsystem = "pci";
    pci->sysname = "opensun-gpu" + std::to_string(index);
    pci->syspath = "/sys/devices/opensun/drm" + std::to_string(index);
    pci->props["SUBSYSTEM"] = "pci";
    pci->sysattrs["boot_vga"] = index == 0 ? "1" : "0";
    d->parent = pci;
  } else {
    d->syspath = "/sys/devices/opensun/input/" + name;
    d->props["ID_INPUT"] = "1";
  }
  d->props["DEVPATH"] = d->syspath.substr(4);
  if (!d->devtype.empty()) d->props["DEVTYPE"] = d->devtype;
  return d;
}

std::vector<std::shared_ptr<DeviceInfo>> scan_all() {
  std::vector<std::shared_ptr<DeviceInfo>> out;
  struct Src { const char *dir, *prefix, *subsystem; };
  const Src srcs[] = {{"/dev/dri", "card", "drm"}, {"/dev/dri", "renderD", "drm"},
                      {"/dev/input", "event", "input"}};
  for (auto &s : srcs) {
    DIR *dp = opendir(s.dir);
    if (!dp) continue;
    std::vector<std::string> names;
    while (dirent *e = readdir(dp))
      if (std::strncmp(e->d_name, s.prefix, std::strlen(s.prefix)) == 0) names.push_back(e->d_name);
    closedir(dp);
    std::sort(names.begin(), names.end());
    for (auto &n : names) {
      int index = std::atoi(sysnum_of(n).c_str());
      if (std::string(s.prefix) == "renderD") index -= 128;
      if (auto d = make_node(s.dir, n, s.subsystem, index)) out.push_back(d);
    }
  }
  return out;
}

}  // namespace

struct udev {
  int refs = 1;
  void *userdata = nullptr;
  int priority = 3;
};

struct udev_device {
  int refs = 1;
  udev *ctx;
  std::shared_ptr<DeviceInfo> info;
  udev_device *parent = nullptr;  // owned, created on demand
  List props, tags, links, attrs;
};

struct udev_enumerate {
  int refs = 1;
  udev *ctx;
  std::vector<std::string> subsystems, nosubsystems, sysnames, tags;
  std::map<std::string, std::string> props;
  std::vector<std::string> results;
  List list;
};

struct udev_monitor {
  int refs = 1;
  udev *ctx;
  int fds[2] = {-1, -1};
};

struct udev_queue {
  int refs = 1;
  udev *ctx;
};

struct udev_hwdb {
  int refs = 1;
};

namespace {
udev_device *wrap(udev *ctx, std::shared_ptr<DeviceInfo> info) {
  if (!info) {
    errno = ENODEV;
    return nullptr;
  }
  auto *d = new udev_device;
  d->ctx = ctx;
  d->info = std::move(info);
  return d;
}
}  // namespace

// --- context ---
UDEV_EXPORT udev *udev_new(void) { return new udev; }
UDEV_EXPORT udev *udev_ref(udev *u) {
  if (u) u->refs++;
  return u;
}
UDEV_EXPORT udev *udev_unref(udev *u) {
  if (u && --u->refs == 0) delete u;
  return nullptr;
}
UDEV_EXPORT void udev_set_log_fn(udev *, void (*)(udev *, int, const char *, int, const char *, const char *,
                                                  va_list)) {}
UDEV_EXPORT int udev_get_log_priority(udev *u) { return u ? u->priority : 0; }
UDEV_EXPORT void udev_set_log_priority(udev *u, int p) {
  if (u) u->priority = p;
}
UDEV_EXPORT void *udev_get_userdata(udev *u) { return u ? u->userdata : nullptr; }
UDEV_EXPORT void udev_set_userdata(udev *u, void *d) {
  if (u) u->userdata = d;
}

// --- list ---
UDEV_EXPORT udev_list_entry *udev_list_entry_get_next(udev_list_entry *e) { return e ? e->next : nullptr; }
UDEV_EXPORT udev_list_entry *udev_list_entry_get_by_name(udev_list_entry *e, const char *name) {
  for (; e && name; e = e->next)
    if (e->name == name) return e;
  return nullptr;
}
UDEV_EXPORT const char *udev_list_entry_get_name(udev_list_entry *e) { return e ? e->name.c_str() : nullptr; }
UDEV_EXPORT const char *udev_list_entry_get_value(udev_list_entry *e) {
  return e && !e->value.empty() ? e->value.c_str() : nullptr;
}

// --- device ---
UDEV_EXPORT udev_device *udev_device_ref(udev_device *d) {
  if (d) d->refs++;
  return d;
}
UDEV_EXPORT udev_device *udev_device_unref(udev_device *d) {
  if (d && --d->refs == 0) {
    if (d->parent) udev_device_unref(d->parent);
    delete d;
  }
  return nullptr;
}
UDEV_EXPORT udev *udev_device_get_udev(udev_device *d) { return d ? d->ctx : nullptr; }

UDEV_EXPORT udev_device *udev_device_new_from_syspath(udev *u, const char *syspath) {
  if (!syspath) return errno = EINVAL, nullptr;
  for (auto &i : scan_all()) {
    if (i->syspath == syspath) return wrap(u, i);
    if (i->parent && i->parent->syspath == syspath) return wrap(u, i->parent);
  }
  return wrap(u, nullptr);
}
UDEV_EXPORT udev_device *udev_device_new_from_devnum(udev *u, char type, dev_t devnum) {
  if (type != 'c') return wrap(u, nullptr);
  for (auto &i : scan_all())
    if (i->devnum == devnum) return wrap(u, i);
  return wrap(u, nullptr);
}
UDEV_EXPORT udev_device *udev_device_new_from_subsystem_sysname(udev *u, const char *subsystem,
                                                                const char *sysname) {
  if (!subsystem || !sysname) return errno = EINVAL, nullptr;
  for (auto &i : scan_all())
    if (i->subsystem == subsystem && i->sysname == sysname) return wrap(u, i);
  return wrap(u, nullptr);
}
UDEV_EXPORT udev_device *udev_device_new_from_device_id(udev *u, const char *id) {
  if (id && id[0] == 'c') {
    unsigned maj = 0, min = 0;
    if (std::sscanf(id + 1, "%u:%u", &maj, &min) == 2) return udev_device_new_from_devnum(u, 'c', makedev(maj, min));
  }
  return wrap(u, nullptr);
}
UDEV_EXPORT udev_device *udev_device_new_from_environment(udev *u) { return wrap(u, nullptr); }

UDEV_EXPORT udev_device *udev_device_get_parent(udev_device *d) {
  if (!d || !d->info->parent) return nullptr;
  if (!d->parent) d->parent = wrap(d->ctx, d->info->parent);
  return d->parent;
}
UDEV_EXPORT udev_device *udev_device_get_parent_with_subsystem_devtype(udev_device *d, const char *subsystem,
                                                                       const char *devtype) {
  for (udev_device *p = udev_device_get_parent(d); p; p = udev_device_get_parent(p))
    if ((!subsystem || p->info->subsystem == subsystem) && (!devtype || p->info->devtype == devtype)) return p;
  return nullptr;
}

#define STR_GETTER(fn, field)                                          \
  UDEV_EXPORT const char *fn(udev_device *d) {                         \
    return d && !d->info->field.empty() ? d->info->field.c_str() : nullptr; \
  }
STR_GETTER(udev_device_get_subsystem, subsystem)
STR_GETTER(udev_device_get_devtype, devtype)
STR_GETTER(udev_device_get_syspath, syspath)
STR_GETTER(udev_device_get_sysname, sysname)
STR_GETTER(udev_device_get_devnode, devnode)
STR_GETTER(udev_device_get_driver, driver)
#undef STR_GETTER

UDEV_EXPORT const char *udev_device_get_devpath(udev_device *d) {
  return d ? d->info->syspath.c_str() + 4 : nullptr;  // strip "/sys"
}
UDEV_EXPORT const char *udev_device_get_sysnum(udev_device *d) {
  if (!d) return nullptr;
  const std::string &n = d->info->sysname;
  size_t i = n.size();
  while (i > 0 && n[i - 1] >= '0' && n[i - 1] <= '9') i--;
  return i < n.size() ? n.c_str() + i : nullptr;
}
UDEV_EXPORT int udev_device_get_is_initialized(udev_device *d) { return d ? 1 : 0; }
UDEV_EXPORT udev_list_entry *udev_device_get_devlinks_list_entry(udev_device *d) {
  return d ? d->links.build({}) : nullptr;
}
UDEV_EXPORT udev_list_entry *udev_device_get_properties_list_entry(udev_device *d) {
  if (!d) return nullptr;
  return d->props.build({d->info->props.begin(), d->info->props.end()});
}
UDEV_EXPORT udev_list_entry *udev_device_get_tags_list_entry(udev_device *d) {
  if (!d) return nullptr;
  std::vector<std::pair<std::string, std::string>> t;
  for (auto &s : d->info->tags) t.push_back({s, ""});
  return d->tags.build(t);
}
UDEV_EXPORT udev_list_entry *udev_device_get_current_tags_list_entry(udev_device *d) {
  return udev_device_get_tags_list_entry(d);
}
UDEV_EXPORT udev_list_entry *udev_device_get_sysattr_list_entry(udev_device *d) {
  if (!d) return nullptr;
  std::vector<std::pair<std::string, std::string>> a;
  for (auto &[k, v] : d->info->sysattrs) a.push_back({k, ""});
  return d->attrs.build(a);
}
UDEV_EXPORT const char *udev_device_get_property_value(udev_device *d, const char *key) {
  if (!d || !key) return nullptr;
  auto it = d->info->props.find(key);
  return it == d->info->props.end() ? nullptr : it->second.c_str();
}
UDEV_EXPORT dev_t udev_device_get_devnum(udev_device *d) { return d ? d->info->devnum : makedev(0, 0); }
UDEV_EXPORT const char *udev_device_get_action(udev_device *) { return nullptr; }
UDEV_EXPORT unsigned long long udev_device_get_seqnum(udev_device *) { return 0; }
UDEV_EXPORT unsigned long long udev_device_get_usec_since_initialized(udev_device *) { return 1000000; }
UDEV_EXPORT const char *udev_device_get_sysattr_value(udev_device *d, const char *attr) {
  if (!d || !attr) return nullptr;
  auto it = d->info->sysattrs.find(attr);
  return it == d->info->sysattrs.end() ? nullptr : it->second.c_str();
}
UDEV_EXPORT int udev_device_set_sysattr_value(udev_device *, const char *, const char *) { return -EPERM; }
UDEV_EXPORT int udev_device_has_tag(udev_device *d, const char *tag) {
  if (!d || !tag) return 0;
  for (auto &t : d->info->tags)
    if (t == tag) return 1;
  return 0;
}
UDEV_EXPORT int udev_device_has_current_tag(udev_device *d, const char *tag) { return udev_device_has_tag(d, tag); }

// --- monitor: a valid, quiet fd until illumos sysevent hotplug is wired in ---
UDEV_EXPORT udev_monitor *udev_monitor_new_from_netlink(udev *u, const char *) {
  auto *m = new udev_monitor;
  m->ctx = u;
  if (pipe(m->fds) != 0) {
    delete m;
    return nullptr;
  }
  for (int fd : m->fds) {
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  }
  return m;
}
UDEV_EXPORT udev_monitor *udev_monitor_ref(udev_monitor *m) {
  if (m) m->refs++;
  return m;
}
UDEV_EXPORT udev_monitor *udev_monitor_unref(udev_monitor *m) {
  if (m && --m->refs == 0) {
    close(m->fds[0]);
    close(m->fds[1]);
    delete m;
  }
  return nullptr;
}
UDEV_EXPORT udev *udev_monitor_get_udev(udev_monitor *m) { return m ? m->ctx : nullptr; }
UDEV_EXPORT int udev_monitor_enable_receiving(udev_monitor *) { return 0; }
UDEV_EXPORT int udev_monitor_set_receive_buffer_size(udev_monitor *, int) { return 0; }
UDEV_EXPORT int udev_monitor_get_fd(udev_monitor *m) { return m ? m->fds[0] : -1; }
UDEV_EXPORT udev_device *udev_monitor_receive_device(udev_monitor *) {
  errno = EAGAIN;
  return nullptr;
}
UDEV_EXPORT int udev_monitor_filter_add_match_subsystem_devtype(udev_monitor *, const char *, const char *) {
  return 0;
}
UDEV_EXPORT int udev_monitor_filter_add_match_tag(udev_monitor *, const char *) { return 0; }
UDEV_EXPORT int udev_monitor_filter_update(udev_monitor *) { return 0; }
UDEV_EXPORT int udev_monitor_filter_remove(udev_monitor *) { return 0; }

// --- enumerate ---
UDEV_EXPORT udev_enumerate *udev_enumerate_new(udev *u) {
  auto *e = new udev_enumerate;
  e->ctx = u;
  return e;
}
UDEV_EXPORT udev_enumerate *udev_enumerate_ref(udev_enumerate *e) {
  if (e) e->refs++;
  return e;
}
UDEV_EXPORT udev_enumerate *udev_enumerate_unref(udev_enumerate *e) {
  if (e && --e->refs == 0) delete e;
  return nullptr;
}
UDEV_EXPORT udev *udev_enumerate_get_udev(udev_enumerate *e) { return e ? e->ctx : nullptr; }
UDEV_EXPORT int udev_enumerate_add_match_subsystem(udev_enumerate *e, const char *s) {
  if (e && s) e->subsystems.push_back(s);
  return 0;
}
UDEV_EXPORT int udev_enumerate_add_nomatch_subsystem(udev_enumerate *e, const char *s) {
  if (e && s) e->nosubsystems.push_back(s);
  return 0;
}
UDEV_EXPORT int udev_enumerate_add_match_sysattr(udev_enumerate *, const char *, const char *) { return 0; }
UDEV_EXPORT int udev_enumerate_add_nomatch_sysattr(udev_enumerate *, const char *, const char *) { return 0; }
UDEV_EXPORT int udev_enumerate_add_match_property(udev_enumerate *e, const char *p, const char *v) {
  if (e && p) e->props[p] = v ? v : "";
  return 0;
}
UDEV_EXPORT int udev_enumerate_add_match_sysname(udev_enumerate *e, const char *s) {
  if (e && s) e->sysnames.push_back(s);
  return 0;
}
UDEV_EXPORT int udev_enumerate_add_match_tag(udev_enumerate *e, const char *t) {
  if (e && t) e->tags.push_back(t);
  return 0;
}
UDEV_EXPORT int udev_enumerate_add_match_parent(udev_enumerate *, udev_device *) { return 0; }
UDEV_EXPORT int udev_enumerate_add_match_is_initialized(udev_enumerate *) { return 0; }
UDEV_EXPORT int udev_enumerate_add_syspath(udev_enumerate *e, const char *p) {
  if (e && p) e->results.push_back(p);
  return 0;
}
UDEV_EXPORT int udev_enumerate_scan_devices(udev_enumerate *e) {
  if (!e) return -EINVAL;
  auto in = [](const std::vector<std::string> &v, const std::string &s) {
    for (auto &x : v)
      if (x == s) return true;
    return false;
  };
  for (auto &i : scan_all()) {
    if (!e->subsystems.empty() && !in(e->subsystems, i->subsystem)) continue;
    if (in(e->nosubsystems, i->subsystem)) continue;
    if (!e->sysnames.empty() && !in(e->sysnames, i->sysname)) continue;
    bool ok = true;
    for (auto &t : e->tags) ok = ok && in(i->tags, t);
    for (auto &[k, v] : e->props) {
      auto it = i->props.find(k);
      ok = ok && it != i->props.end() && (v.empty() || it->second == v);
    }
    if (ok) e->results.push_back(i->syspath);
  }
  return 0;
}
UDEV_EXPORT int udev_enumerate_scan_subsystems(udev_enumerate *e) {
  if (!e) return -EINVAL;
  e->results.push_back("/sys/class/drm");
  e->results.push_back("/sys/class/input");
  return 0;
}
UDEV_EXPORT udev_list_entry *udev_enumerate_get_list_entry(udev_enumerate *e) {
  if (!e) return nullptr;
  std::vector<std::pair<std::string, std::string>> r;
  for (auto &p : e->results) r.push_back({p, ""});
  return e->list.build(r);
}

// --- queue and hwdb: always settled, no hardware database yet ---
UDEV_EXPORT udev_queue *udev_queue_new(udev *u) {
  auto *q = new udev_queue;
  q->ctx = u;
  return q;
}
UDEV_EXPORT udev_queue *udev_queue_ref(udev_queue *q) {
  if (q) q->refs++;
  return q;
}
UDEV_EXPORT udev_queue *udev_queue_unref(udev_queue *q) {
  if (q && --q->refs == 0) delete q;
  return nullptr;
}
UDEV_EXPORT udev *udev_queue_get_udev(udev_queue *q) { return q ? q->ctx : nullptr; }
UDEV_EXPORT int udev_queue_get_udev_is_active(udev_queue *) { return 1; }
UDEV_EXPORT int udev_queue_get_queue_is_empty(udev_queue *) { return 1; }
UDEV_EXPORT int udev_queue_get_fd(udev_queue *) { return -1; }
UDEV_EXPORT int udev_queue_flush(udev_queue *) { return 0; }
UDEV_EXPORT udev_hwdb *udev_hwdb_new(udev *) { return new udev_hwdb; }
UDEV_EXPORT udev_hwdb *udev_hwdb_ref(udev_hwdb *h) {
  if (h) h->refs++;
  return h;
}
UDEV_EXPORT udev_hwdb *udev_hwdb_unref(udev_hwdb *h) {
  if (h && --h->refs == 0) delete h;
  return nullptr;
}
UDEV_EXPORT udev_list_entry *udev_hwdb_get_properties_list_entry(udev_hwdb *, const char *, unsigned) {
  return nullptr;
}

UDEV_EXPORT int udev_util_encode_string(const char *str, char *out, size_t len) {
  if (!str || !out || len == 0) return -EINVAL;
  size_t j = 0;
  for (size_t i = 0; str[i]; i++) {
    unsigned char c = str[i];
    bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 std::strchr("#+-.:=@_", c);
    if (plain) {
      if (j + 1 >= len) return -EINVAL;
      out[j++] = char(c);
    } else {
      if (j + 4 >= len) return -EINVAL;
      std::snprintf(out + j, 5, "\\x%02x", c);
      j += 4;
    }
  }
  out[j] = '\0';
  return 0;
}

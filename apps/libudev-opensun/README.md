# libudev-opensun

The libudev C API for OpenSun (illumos). illumos has no udev; this library
gives any libudev user a device view built from illumos device nodes, so
Linux-first software builds and runs unchanged. It installs as the system
`libudev.so.1` / `libudev.pc` (OpenIndiana ships no libudev).

## Who uses libudev
libinput, wlroots (DRM backend), Smithay/cosmic-comp (`backend_udev`), Mesa
(device lookup), Xwayland/Xorg (`config/udev`), PipeWire/WirePlumber, SDL2/3
(joysticks), GLFW, systemd-free daemons via `udev-rs`/`libudev-sys`.

## Subsystems (providers)
Each provider in `src/providers/` turns one illumos device class into udev
devices; `src/registry.cc` lists them. Add a file there to add a subsystem.

| Subsystem | Source on illumos | Notes |
|---|---|---|
| `drm` | `/dev/dri/card*`, `renderD*` | PCI parent with `boot_vga`; cards tagged `master-of-seat` |
| `input` | `/dev/input/event*` | empty until OpenSun has an evdev-style input driver |
| `sound` | `/dev/sound/N`, `/dev/dsp*`, `/dev/mixer*` | OSS-style; cardN with dsp/mixer children |
| `block` | `/dev/dsk/cXtYdZp0` (+ `sN`, `pN`) | disks and partitions |
| `net` | `/dev/net/*` | GLDv3 datalinks; no device node, `INTERFACE` set |
| `dmi` | SMBIOS (`libsmbios`) | `/sys/devices/virtual/dmi/id`: `MODALIAS` + sysattrs (libinput quirks, fwupd) |

## API coverage
Implemented: context, list entries, devices (lookups by syspath, devnum,
subsystem+sysname, device id; parents; properties, tags, sysattrs),
enumerate (subsystem/sysname/property/tag matching), monitor, queue, hwdb
(empty), `udev_util_encode_string`.

Not yet: hotplug events (monitors return a valid fd that never fires; next
step is illumos `sysevent`), writing sysattrs, hwdb data, parent matching in
enumerate.

`OPENSUN_UDEV_DEBUG=1` prints per-provider device counts to stderr.
`udev-list [subsystem]` shows what the library reports.

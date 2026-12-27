# illumos-evdev

Linux **evdev** and **uinput** compatible input devices for illumos, so that
libinput, libevdev, wlroots, smithay (COSMIC), SDL and games read input the
way they do on Linux.

- `/dev/uinput`: describe a device with the Linux uinput ioctls
  (`UI_SET_*BIT`, `UI_DEV_SETUP`, `UI_ABS_SETUP`), `UI_DEV_CREATE`, then
  `write(2)` `struct input_event` records. Closing the fd removes the device.
- `/dev/input/eventN`: `read(2)` events; `EVIOCGVERSION/ID/NAME/PROP/BIT/KEY/
  LED/SW/ABS`, `EVIOCSABS`, `EVIOCGRAB`, `EVIOCREVOKE` (for seatd/logind),
  `EVIOCSCLOCKID`; `poll(2)`. Each open has its own queue; empty
  `SYN_REPORT`s, unadvertised codes and no-op key changes are dropped, as on
  Linux. 32- and 64-bit `input_event` layouts are both supported.

ioctl numbers use the **Linux encoding**; build Linux software against
OpenSun's `evdev-headers` (`<linux/input.h>`, `<linux/uinput.h>`), which
define them under `_LINUX_IO*` names so illumos's own `_IO*` stay intact.

Real keyboards and mice are fed in from userspace by `opensun-inputd`
(illumos VUID events from `/dev/kbd` and `/dev/mouse`, translated to Linux
key codes).

## Build and install (out of tree)

    gmake && pfexec gmake install
    pfexec add_drv -m '* 0600 root sys' evdev
    # /etc/devlink.tab:
    #   type=ddi_pseudo;name=evdev;minor=uinput<TAB>\M0
    #   type=ddi_pseudo;name=evdev<TAB>input/\M0
    pfexec devfsadm -i evdev

`tools/evdev-selftest.cc` checks the whole interface (38 checks).

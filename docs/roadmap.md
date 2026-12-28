# OpenSun roadmap

Where OpenSun goes after the 2026-12-28 state (COSMIC desktop, graphical
login, lock screen, logind, boot view, text installer ISO). Each phase has a
"done when" test; a phase is finished when it passes, not when the list is
ticked.

The order: a working desktop, then graphics and sound, then the release, then
real hardware. Some work runs in parallel (noted below).

## Phase 1: A working desktop

Goal: someone installs OpenSun and uses it every day (browse, write, edit
files, watch videos) without crashes or dead buttons. Small issues are
acceptable; no big issue we can find is.

### Install
- One package for the whole desktop: `desktop/opensun/desktop` pulls in the
  session, all of COSMIC, the graphics driver, fonts, icons and the cursor
  theme.

### Applications
- Web browser: check OpenIndiana's Firefox (through Xwayland) first; a native
  Wayland build later.
- LibreOffice, the whole suite: Writer, Calc, Impress, Draw, Base, Math. Check
  OpenIndiana's package first; build from source if it does not run well.
  Test opening and saving documents, export to PDF, fonts, and the file
  dialogs.
- Everyday apps: image viewer, PDF viewer, media player, archive manager,
  calculator. Reuse OpenIndiana's where they work, port the rest.
- Modern terminal: Starship prompt, Nushell as an option.

### Software center
- A graphical package manager / software center for IPS, so users never need
  a terminal to install software. (COSMIC Store only knows Flatpak and
  PackageKit; this needs an IPS backend or a front end of our own.)

### Desktop integration
- Complete desktop portals (xdg-desktop-portal-cosmic): file selection,
  screenshots, screen sharing, application integration.
- Clipboard, drag and drop, notifications, keyboard layouts, log out and
  switching users, autostart, standard home folders (xdg-user-dirs).

### Networking
- Ethernet, DHCP, DNS and proxy settings that work from the desktop: a real
  network backend for COSMIC's network applet and Settings page on top of
  illumos (ipadm/dladm/NWAM). No fake toggles.

### Settings with no illumos backend
- Every Settings page and panel menu either works or is hidden: network,
  Bluetooth, power and battery, displays, sound, users.

### Accessibility
- Display scaling, text scaling, high-contrast themes, keyboard navigation
  everywhere (including the power menu, which today needs a mouse).

### Stability
- All crash dumps collected in one place (coreadm) and checked by the tests.
- A 24-hour stress test: a script keeps opening, using and closing apps.
  Every crash it finds is fixed. Keep running it in parallel with Phase 2.

Done when: a fresh install passes the daily-task checklist (including a
document in each LibreOffice app, a web session, installing an app from the
software center and changing network settings without a terminal), with no
crash dumps over 24 hours.

## Phase 2: Graphics and sound (multimedia stack)

| Technology | Purpose |
| --- | --- |
| DRM/KMS | Native graphics infrastructure |
| Mesa | Hardware-accelerated rendering |
| Vulkan | Modern graphics API (lavapipe first, then hardware drivers) |
| OpenGL / OpenGL ES | Application compatibility |
| EGL / GBM | Native Wayland rendering |
| VirtIO GPU | Accelerated virtual machines (virgl / Venus) |
| Intel / AMD drivers | Physical hardware (Mesa: iris/ANV, radeonsi/RADV) |
| VA-API | Hardware video decoding |
| PipeWire | Audio and multimedia |
| WirePlumber (or equivalent) | Audio session and device management |

- Order: Mesa with software Vulkan (lavapipe), then virtio-gpu, then Intel and
  AMD.
- Sound: a PipeWire plugin for the illumos audio framework (audiohd, USB
  audio), WirePlumber, the volume control and the Sound settings page.
- Linux driver compatibility library: its own OpenSun project, a reusable
  system library (like FreeBSD's LinuxKPI), not tied to graphics, so it can
  carry other Linux drivers later. The Intel and AMD drivers sit on top of it.
- Preliminary real-hardware testing starts here: developing physical GPU
  drivers without physical GPUs is needlessly hard.

Done when: the desktop runs accelerated in a VM through virtio-gpu, `vkcube`
runs, video decodes through VA-API where the hardware allows, audio plays and
the volume slider works. Intel/AMD on real hardware is the milestone after.

## Phase 3: Release

- Tag 2026.1: a desktop ISO, or a desktop choice in the text installer.
- Stable and Development package channels.
- Signed packages (IPS signing) and signed release checksums.
- Automated builds and regression tests.
- ZFS snapshot and rollback (boot environment) testing.
- Documented hardware requirements.
- Security reporting policy (SECURITY.md).
- Release notes, the ISO on GitHub Releases, a Download page on the website.

## Phase 4: Real hardware

- USB boot image and a test matrix: boot, network, storage, graphics, sound,
  suspend.
- Full validation on real PCs (preliminary tests already started in
  Phase 2). Each failure becomes a driver fix.

## Deliberately left out

| Feature | Reason |
| --- | --- |
| Graphical installer | The text installer is enough for now |
| Linux binary compatibility | Big enough for its own future roadmap |
| NVIDIA drivers | Intel and AMD first |
| Custom desktop environment | COSMIC is a strong foundation |
| Custom package manager | IPS is already powerful |
| Custom kernel | Keep illumos; contribute improvements upstream |

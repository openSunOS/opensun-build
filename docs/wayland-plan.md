# Wayland and Xwayland on OpenSun

Goal: a native Wayland desktop on OpenSun, using **upstream libwayland** (not Freeway) with
**Xwayland** for X11 applications. It should run directly on the hardware, not inside Xorg, and
eventually become the default session.

Status: **Phases 0 and 1 done (2026-12-27).** Wayland runs on OpenSun: wlroots 0.20.3 (tinywl)
runs a native Wayland client and X11 apps through Xwayland 26.1.0
(`docs/images/wayland-xwayland-tinywl.png`). Next: Phase 2, or COSMIC (see the end).

## Phase 0 and 1 results (2026-12-27)

`scripts/userland build NAME` builds `userland/NAME/recipe` (Shell) with `patches/NAME/*.patch`
into an IPS package in the build VM; `scripts/repo build` republishes them all. Newer copies of
libraries that OI also ships go under `/usr/lib/opensun` so OI's Xorg stack keeps its own.

| Package | Version | illumos work needed |
|---|---|---|
| `library/wayland` | 1.26.0 | patch above; 26/26 tests run in every build |
| `library/wayland-protocols` | 1.50 | none (build after wayland-scanner is installed, for the enum headers) |
| `library/opensun/libdrm` | 2.4.134 | forward-ported illumos gfx-drm device discovery (`sun_devinfo.c`, libdevinfo); core lib only, in `/usr/lib/opensun` |
| `library/opensun/evdev-headers` | Linux 6.18 | `linux/input*.h` with illumos type/ioctl shims (like FreeBSD's evdev-proto) |
| `library/desktop/wlroots` | 0.20.3 | `__EXTENSIONS__`, `-lsocket`, evdev headers, no GNU version script (illumos ld) |
| `x11/server/xwayland` | 26.1.0 | X/Open mode for Xtrans `CMSG_*`, socket libs, **ZFS `posix_fallocate` fallback** |
| `desktop/opensun/sun-hello` | 0.1.0 | OpenSun's own C++ test client (`apps/sun-hello`) |

New illumos findings:
- **ZFS can't `posix_fallocate`** (EINVAL). Xwayland's shm pixmaps failed with "failed to create
  screen resources" until it fell back to `ftruncate`. Other Wayland software that preallocates
  shm files will hit the same thing.
- `msg_control`/`CMSG_*` only exist in X/Open mode (`_XOPEN_SOURCE=600` + `__EXTENSIONS__`, link
  `-lxnet`).
- illumos ld rejects `--version-script`; wlroots builds without symbol versioning.
- `MSG_DONTWAIT` bug (appendix) still unreported.

Limits now: X11 backend only, pixman (software) rendering, no GLX in Xwayland, Xwayland rootful
under tinywl (tinywl has no Xwayland window management; a real compositor gives rootless).


## What we know (measured, 2026-12-27)

**Upstream libwayland 1.26.0 works on illumos.** With `patches/wayland/0001-illumos-support.patch`,
it builds in the OI build VM and **passes all 26 of its own tests**. The patch changes:

| Problem | Fix |
| --- | --- |
| `<sys/signalfd.h>` and `<sys/epoll.h>` need `sigset_t` | include `<signal.h>` first (meson check and `wayland-os.c`) |
| `ppoll()`, `flock()` hidden under strict POSIX | `-D__EXTENSIONS__` on illumos |
| socket functions live in libsocket | link `-lsocket` on illumos |
| no `SO_PEERCRED` | read peer credentials with `getpeerucred(3C)` |
| test helpers: `/dev/fd` lists table slots, not open fds; no `ptrace` | use `/proc/self/fd`; skip the ptrace include |
| **illumos ignores `MSG_DONTWAIT` in `sendmsg()` on AF_UNIX** | set `O_NONBLOCK` on every connection socket |

The last row is an **illumos kernel bug**. A send that should fail with `EAGAIN` blocks instead. A socket pair with nobody reading: `sendmsg(..., MSG_DONTWAIT)` blocks after 21,504 bytes, while
the same loop with `O_NONBLOCK` returns `EAGAIN`. The reproducer (C, for the illumos bug report) is
in the appendix.
Unpatched, any Wayland compositor would freeze when a client stops reading. The libwayland
workaround is enough for us. It should also be reported to illumos and could become an OpenSun
gate patch.

illumos already has the Linux interfaces libwayland expects: epoll, eventfd, timerfd and
signalfd. `memfd_create` is missing, but libwayland falls back to temporary files.

**What OpenIndiana packages today:**

| Have | Notes |
| --- | --- |
| `wayland/freeway` 1.23.0 | Freeway, installed at libwayland's paths (`libwayland-client.so`, `.pc` files). Our libwayland package must **exclude** it. |
| `x11/library/libxkbcommon` 1.13.1 | current enough |
| `x11/library/mesa` 21.3.9 | from 2021; software rendering (llvmpipe) only in practice |
| `x11/library/libdrm` 2.4.109 | from 2021 |
| `x11/server/xserver-common` 1.19.7 | Xorg from 2019; Xwayland is a separate modern release, so this doesn't block us |
| MATE 1.28 | the existing X11 desktop |

| Missing | Needed for |
| --- | --- |
| wayland-protocols | every compositor and toolkit |
| libinput, libevdev | input in wlroots/weston (Linux evdev based) |
| seatd / libseat | device access and VT switching for native compositors |
| wlroots, weston, any compositor | |
| Xwayland | X11 apps under Wayland |
| GTK/Qt built with their Wayland backends | native Wayland apps |

## Plan

### Phase 0: OpenSun userland packaging (done)
OpenSun only publishes gate packages so far. Add a `userland/` build area (Shell recipes plus IPS
manifests, built in the build VM, published to the opensun repo):
- `library/wayland` (upstream libwayland plus our patch; `depend type=exclude` on `wayland/freeway`)
- `library/wayland-protocols`
- later phases add their packages here.

### Phase 1: Wayland inside X11 (done; tinywl + Xvfb, labwc still to do)
Run a real compositor as a window inside the existing Xorg/MATE session. That needs no
display, input or seat work, so it proves the stack quickly:
- Build wlroots with only its X11 backend, plus a small compositor (labwc, or sway). This also
  tests whether wlroots builds without libinput.
- Build current Xwayland. X11 apps then run inside the Wayland session.
- Wayland clients: a terminal (foot), and GTK3/GTK4 rebuilt with the Wayland backend.

Exit: a Wayland window on OpenSun, with an X11 app running through Xwayland inside it.

### Phase 2: Native display
- Check what illumos' drm port supports (i915/radeon ports are old; VMs need a path too).
- KMS dumb buffers where drm works; otherwise an illumos framebuffer backend (pixman, software)
  so every machine, including VMs, gets a picture.

### Phase 3: Native input
illumos has no evdev. Choices:
1. Port libevdev and libinput with an illumos backend (keyboard and mouse STREAMS: `kbd`,
   `consms`, `usbkbm`, `usbms`; virtio input in VMs). Benefits every libinput user, but it's large.
2. Give the compositor an illumos input backend directly. Much smaller, if we control the compositor.

### Phase 4: Seat and session
VT switching (illumos `vtdaemon` / VT ioctls) and device access without root. Port seatd with an
illumos backend so libseat users (wlroots) work, plus a login path (greeter).

### Phase 5: Acceleration
Update Mesa (llvmpipe first), then hardware drivers as illumos drm allows. This is long-term.

### Phase 6: Desktop
Pick the session (compositor, panel, launcher), make it installable from the opensun repo, and
eventually ship it on the ISO.

## The compositor decision (after Phase 1)
- **wlroots-based** (labwc, sway, ...): mature. Natively it needs libinput, libseat and modern
  drm, so Phases 2–4 mean porting Linux-shaped libraries.
- **An OpenSun compositor in Rust on Smithay**: Smithay lets a compositor bring its own display and
  input backends, so the illumos pieces from Phases 2–3 can be written directly. It also fits the
  OpenSun language rule (new code in Rust/Zig/C++).

Phase 1 uses wlroots either way, because it's the quickest way to see Wayland running.

## Next steps
1. Phase 2/3 groundwork that COSMIC also needs (below): libinput, libudev shim, seatd, libei.
2. A real wlroots compositor (labwc) for rootless Xwayland and window management.
3. Report the `MSG_DONTWAIT` bug to illumos with the reproducer; consider a gate fix.
4. Offer the libwayland/wlroots/Xwayland patches upstream (the user's decision).

## COSMIC (System76) on OpenSun

COSMIC's compositor `cosmic-comp` is Rust on Smithay 0.7. Its Cargo features are fixed, not
optional: `backend_drm`, `backend_gbm`, `backend_egl`, `backend_libinput`,
`backend_session_libseat`, `backend_udev`, `backend_libei`, `backend_vulkan`, `backend_x11`,
`renderer_glow`, `renderer_pixman`, `xwayland`. Even nested in X11 it links libinput, libseat,
libudev, libei, GBM and EGL. **FreeBSD already ships COSMIC** (it supplies those through evdev,
libudev-devd, libinput and seatd), so the path is known:

| Need | OpenSun status | Work |
|---|---|---|
| Rust toolchain | OI has rustc 1.101 | none; `x86_64-unknown-illumos` is a tier-2 target |
| libwayland, protocols, Xwayland | done (this plan) | none |
| GBM / EGL / GLES | OI mesa 21.3.9 has them (old) | update Mesa for llvmpipe EGL on GBM (Phase 5, first step) |
| libinput | **builds and runs** (1.33.1, 2026-12-27) | device backend: an evdev-style illumos input driver or provider (Phase 3) |
| libudev | **libudev-opensun** (github.com/openSunOS/libudev-opensun, C++; drm, input, sound, block, net, dmi providers) | hotplug via sysevent |
| libseat | **seatd 0.9.3 runs** (illumos VT ioctls, getpeerucred) | raw keyboard mode; device revoke |
| libei | **builds** (1.6.0) | none |
| Vulkan loader | probably missing | build the loader; runtime use is optional |
| Crates (`rustix`, `nix`, `calloop`, `input`, `udev`, `drm`) | rustix/calloop support illumos | patch Linux-only crates (`input`, `udev`) or point them at the shims |

Order: Mesa update, libudev shim, libinput, seatd, libei, then cosmic-comp nested in X11 (X11
backend, `renderer_pixman` or llvmpipe GLES), then the COSMIC shell and apps (libcosmic/iced can
render with tiny-skia, so apps don't need a GPU).

## Sober (Roblox) on OpenSun

Sober is a Linux binary distributed only as a Flatpak. It needs the Linux ABI, OpenGL ES 3 or
Vulkan, and (as a Flatpak) bubblewrap with Linux user namespaces. On illumos that means:
- **A Linux ABI layer.** illumos has the `lx` brand (Linux syscall emulation in a zone), but it
  lives in the SmartOS/OmniOS forks; **illumos-gate has only `sn1` and `solaris10`**
  (checked 2026-12-27). Bringing `lx` into OpenSun's gate is a large merge, and lx's kernel ABI
  needs to be new enough for a current glibc and the Sober runtime.
- **No Flatpak inside lx** (no user namespaces): run Sober's files from the Flatpak bundle
  directly against a Freedesktop runtime unpacked in the zone.
- **Graphics into the zone:** share the Wayland/X11 socket (works today) and Mesa
  (llvmpipe at first: playable only for simple games).

Alternative, sooner: a bhyve Linux VM with GPU passthrough. It works on capable hardware but
isn't "on OpenSun". Order: COSMIC first (per the user), then decide `lx` vs bhyve for Sober.

## Appendix: MSG_DONTWAIT reproducer

Build with `gcc -o dw dw.c -lsocket`. `./dw` blocks until the alarm (EINTR); `./dw nb` uses
`O_NONBLOCK` and stops with EAGAIN. Both should stop with EAGAIN.

```c
#define __EXTENSIONS__
#include <sys/socket.h>
#include <fcntl.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
static void on_alarm(int s) { (void)s; }
int main(int argc, char **argv) {
	int nb = argc > 1;		/* any argument: use O_NONBLOCK instead of MSG_DONTWAIT */
	int sv[2]; char buf[8] = {0};
	socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
	if (nb) fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL) | O_NONBLOCK);
	struct sigaction sa = { .sa_handler = on_alarm }; sigaction(SIGALRM, &sa, NULL);
	alarm(3);
	long total = 0;
	for (;;) {
		struct iovec iov = { buf, sizeof buf };
		struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1 };
		ssize_t n = sendmsg(sv[0], &m, nb ? MSG_NOSIGNAL : (MSG_NOSIGNAL | MSG_DONTWAIT));
		if (n < 0) { printf("%s: stopped after %ld bytes: errno %d (%s)\n", nb ? "O_NONBLOCK" : "MSG_DONTWAIT", total, errno, strerror(errno)); return 0; }
		total += n;
	}
}
```

Output on OpenIndiana 2026.10 (build VM):
```
MSG_DONTWAIT: stopped after 21504 bytes: errno 4 (Interrupted system call)
O_NONBLOCK: stopped after 21504 bytes: errno 11 (Resource temporarily unavailable)
```

## Try it (any OpenSun install, as root)
```sh
pkg install library/desktop/wlroots x11/server/xwayland desktop/opensun/sun-hello \
    x11/server/xvfb x11/xclock          # Xvfb only if no X session is running
mkdir -p -m 0700 /tmp/xdg && export XDG_RUNTIME_DIR=/tmp/xdg
Xvfb :5 -screen 0 1280x800x24 &         # or use your running X display
DISPLAY=:5 WLR_BACKENDS=x11 WLR_RENDERER=pixman tinywl -s sun-hello &
WAYLAND_DISPLAY=wayland-0 Xwayland :7 -geometry 1024x768 &
DISPLAY=:7 xclock &
```

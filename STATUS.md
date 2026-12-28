# OpenSun native build status

Last updated 2026-12-28 06:25 UTC (Claude). ISO builds, installs, and the installed disk boots on its own with OpenSun identity throughout; installed systems update from GitHub Pages. Build VM and test VM stopped.

| Milestone | Result | Evidence |
| --- | --- | --- |
| GitHub network | Complete | Host `git clone` of illumos-gate and slim_source succeeded. |
| Official installer ISO | Complete | `OI-hipster-text-20261030.iso` SHA-256 verified. Kept for reference only. |
| OpenIndiana build VM | Complete | Now runs at 8 vCPU / 10 GiB (`scripts/vm`), with a host cgroup cap of 11.5 GiB and the guest ZFS ARC capped at 2 GiB in `/etc/system`. |
| Guest dependencies | Complete | `build-essential`, `install/distribution-constructor` and `developer/illumos-closed` are installed (`pkg install` exit 0, 91,737 actions; `vm/deps-guest.log`). The first SSH-attached run stalled at 87% (the SSH stream died); the rerun is detached in the guest and reused the 1.57 GB download cache. |
| Closed binaries | Complete | `/opt/onbld/closed/root_i386{,-nd}` comes from OI's `developer/illumos-closed`. download.joyent.com no longer resolves. |
| Gate source | Complete | Guest `/code/illumos-gate` is at `e9ca1bbb` and clean apart from `opensun.sh`. |
| Gate build | **Complete** | Nightly exit 0 at 05:37 UTC (`vm/nightly/mail_msg`): no build, package, manifest-validation, ABI or ELF-runtime errors. Full compile 18m29s wall (1h33m CPU), then two short incremental passes. Fixes: OI runtimes (Perl 5.42 thread-multi 64-bit only; Python 3.9 + 3.14), and a stale perl 5.10.0 proto tree removed. Kernel `unix` reads `illumos master-0-ge9ca1bbb December 2026`; 28,291 proto files. |
| OpenSun IPS repo | **Complete** | `/export/opensun/repo`: 554 packages under publisher `opensun` at 0.5.11-2026.1.0.0 (the gate's 558, minus 6 tombstones that shadow live OI packages, plus `release/name` and an OpenSun copy of OI's `userland-incorporation` without pins on opensun packages; see `scripts/repo`). Served on guest :10000, exported to `repo/opensun-2026.1.0.0.p5p`. |
| OpenSun ISO | **Complete** | `out/OpenSun_2026.1_x86.iso`, 504 MB, BIOS + UEFI, SHA-256 30610980…ee723865 (2026-12-27 00:11 UTC; motd gate patch, live hostname, BE name, no open-vm-tools, Pages origin). |
| Boot/install test | **Complete** | QEMU/KVM: the loader shows the OpenSun brand and title; text installer (OpenSun-branded) installed to a whole-disk EFI layout; the installed disk boots alone to `opensun console login:`, `/etc/release` is OpenSun 2026.1, the kernel is gate e9ca1bbb, and the installed loader shows the brand via `/boot/conf.d/opensun`. Test logins: root role and user `sun`, both `opensun1`. |

## Build pipeline (Shell; Codex's Python is kept for the SDK)

1. `scripts/vm start|stop|status`: VM lifecycle with a memory-capped QEMU.
2. `scripts/deps start|follow`: guest prerequisites, detached and resumable.
3. `./native-build.sh start [--incremental]|status|follow`: detached nightly. Config lives in `config/opensun-env.sh` and is pushed idempotently into the guest `opensun.sh`.
4. `scripts/repo all`: OpenSun IPS repository, depot and `.p5p` export.
5. `scripts/pkgsite build && scripts/pkgsite publish && scripts/pkgsite check`: publish the repo as static files to GitHub Pages (`openSunOS/pkg-repo`, https://opensunos.github.io/pkg-repo/), the opensun origin of installed systems. Run it after `scripts/repo all` for every release, before the ISO build (DC sets that URL on the installed image).
6. `scripts/iso build|follow|fetch`: Distribution Constructor ISO, copied to `out/` with SHA-256 and logs.

Gate changes are `patches/gate/*.patch`, applied by `native-build.sh` before each nightly.

Community packages: `openSunOS/packages` (local checkout `../OpenSun-packages`) holds TOML entries submitted through an issue form, a bot that checks and commits approved entries, and the website https://opensunos.github.io/packages/ (community list plus the base system read from the pkg-repo catalog).

Notes:
- The gate script is now `usr/src/tools/scripts/nightly`, without `.sh`. `native.py` was updated to match.
- The DC schema check fails on the upstream template too (`live_img_compression`), so it is advisory only.

## Resume checklist
1. `scripts/vm status` (or `scripts/vm start`). The VM keeps the gate build, the repo at `/export/opensun/repo` and the DC catalog cache.
2. Fix the tombstone collisions (see the ISO row), then `scripts/repo all`.
3. `scripts/iso build && scripts/iso follow`: the ISO goes to `out/OpenSun_2026.1_x86.iso` with `.sha256`.
4. `scripts/testvm iso out/OpenSun_2026.1_x86.iso --fresh`, then drive the installer with `waitfor`, `key`, `type` and `shot`. Flow on OI media: keyboard prompt (Enter), language (Enter), menu "1 Install".
5. After install, the VM exits (`-no-reboot`). `scripts/testvm disk` then boots the installed disk without the ISO.

## Boot logo (added 2026-12-26, boot-tested on ISO and installed disk)
`branding/proto/boot/forth/brand-opensun.4th` holds the loader brand, generated by `branding/gen-brand.sh` from `branding/art/opensun-georgia11.txt` (Georgia11 font, chosen by the user; 9x71). The menu moves to `loader_menu_y=11` and the orb is off (`loader_logo=none`), delivered by the opensun `release/name` package. `loader_brand`, `loader_menu_title`, `loader_menu_y` and `loader_logo` live in `/boot/conf.d/opensun` (also in `release/name`), so the ISO and installed systems share them; the `dc/opensun_brand` finalizer only checks the file is present.

## Install test 2 (2026-12-27, all earlier follow-ups fixed)
Live hostname `opensun`; installer defaults to computer name `opensun` and BE `opensun`; motd `OpenSun 2026.1  illumos-e9ca1bbb26`; `uname -v` `illumos-e9ca1bbb26`; `svcs -x` clean; the installed `opensun` publisher is https://opensunos.github.io/pkg-repo/ and `pkg refresh` works, with `release/name` 2026.1.0.0 installed from it.

Known limits:
- `pkg search -r` does not work against the static repo (needs a depot); local search works.
- `root` is a role (OI default): log in as the user and `su -`. The installer gives the user the root role only, no admin profile, so `pfexec` does not grant rights; use `su -`.
- `scripts/testvm waitfor` takes the regex only (no `-i`/`--`).
- pkg-repo is force-pushed as one commit per publish, so its history only holds the current release.

## Since install test 2 (2026-12-27)
- fastfetch shows an OpenSun sun: `/etc/xdg/fastfetch/config.jsonc` + `/usr/share/opensun/fastfetch/sun.txt` in `release/name`. Verified on the installed test disk via `pkg update release/name` from GitHub Pages (existing installs get it the same way).
- Arrow-key history works on the console (`TERM=sun-color`, bash); the user's trouble was the QEMU GTK window.
- Wayland: `docs/wayland-plan.md`. Upstream libwayland 1.26.0 passes all 26 tests on illumos with `patches/wayland/0001-illumos-support.patch`; found an illumos bug (MSG_DONTWAIT ignored by AF_UNIX sendmsg).
- **Wayland phases 0 and 1 done.** `scripts/userland` builds upstream software into opensun packages (`userland/*/recipe`, `patches/*/`). Published: `library/wayland` 1.26.0, `library/wayland-protocols` 1.50, `library/opensun/libdrm` 2.4.134, `library/opensun/evdev-headers`, `library/desktop/wlroots` 0.20.3 (+ `tinywl`), `x11/server/xwayland` 26.1.0, `desktop/opensun/sun-hello`. In the build VM, tinywl (X11 backend, in Xvfb) ran sun-hello and xclock/xeyes/xterm through Xwayland: `docs/images/wayland-xwayland-tinywl.png`. Details, illumos findings, and the COSMIC/Sober roadmap: `docs/wayland-plan.md`.
- To try it on an install: `su -`, `pkg install wlroots xwayland sun-hello`, then from an X session: `tinywl -s sun-hello` (Xwayland: `Xwayland :7 -geometry 1024x768 &` inside it, then `DISPLAY=:7 xclock`).
- New fastfetch sun art from the user (in `release/name`, on Pages).
- packages site: screenshot gallery; install hint now `su -` (not pfexec).
- 2026-12-27: **Wayland phases 0+1 done.** `scripts/userland` builds upstream software into opensun IPS packages (`userland/NAME/recipe`, `patches/NAME/`); `scripts/repo build` republishes them. Published: library/wayland 1.26.0, library/wayland-protocols 1.50, library/opensun/libdrm 2.4.134, library/opensun/evdev-headers, library/desktop/wlroots 0.20.3 (+tinywl), x11/server/xwayland 26.1.0, desktop/opensun/sun-hello. tinywl in Xvfb ran sun-hello (native Wayland) and xclock/xeyes/xterm through Xwayland (`docs/images/`). Details and the COSMIC/Sober roadmap: `docs/wayland-plan.md`.
- New fastfetch sun art from the user (`branding/proto/usr/share/opensun/fastfetch/sun.txt`); in release/name on Pages.
- packages site has a screenshot gallery (`site/img`, OpenSun-packages repo); its install hint now uses `su -`.
- To try Wayland on an install: `su -`, `pkg install wlroots xwayland sun-hello x11/server/xvfb`, then see "Try it" in `docs/wayland-plan.md`.
- 2026-12-27 (later): COSMIC prerequisites. libudev-opensun ([openSunOS/libudev-opensun](https://github.com/openSunOS/libudev-opensun), its own repo for all illumos distributions; reusable libudev for illumos with pluggable providers incl. SMBIOS dmi; system libudev in /usr), libevdev 1.14.0, mtdev 1.1.7, libinput 1.33.1 (runs; quirks load), libei 1.6.0, seatd 0.9.3 (server runs, VT-bound seat0). All published on GitHub Pages.
- 2026-12-27 (evening): **COSMIC desktop runs.** cosmic-session starts cosmic-comp on `/dev/dri/card0` (bochs-drm, GBM kms_swrast + llvmpipe), keyboard/mouse through the evdev driver, libinput and seatd, Xwayland, panel + applets, dock with icons, cosmic-bg with the NASA/SDO wallpaper, App Library, COSMIC Terminal (`docs/images/cosmic-desktop-term.png`, `docs/images/cosmic-app-library.png`). Key fixes: polling uses epoll on illumos (an event port watching an epoll fd loses wakeups; epoll-in-epoll works), gate patches 0002/0003 (devpoll pollhead for poll(2)/ports, wake on fd add), calloop level-trigger re-arm, wgpu GL backend on illumos, `shm_open` names with `/` (softbuffer, smithay), Xwayland LOCALCONN fd transport, PipeWire 1.6.12. The test VM boots a hand-built `poll` module (BE `opensun-devpoll`); **the next ISO must include gate 0003**. Still to do: session start without a manual script (SMF/greeter, cosmic-greeter), xcursor theme, Pop icon theme, audio devices for PipeWire, ISO rebuild, Sober.
- 2026-12-28: **Graphical login works.** Booting the test disk brings up the COSMIC login screen on VT 7 by itself (`docs/images/cosmic-greeter-login.png`); logging in starts the full COSMIC desktop (`docs/images/cosmic-desktop-after-login.png`). Pieces: `system/opensun/greetd` (greetd 0.10.3, patches 0001-0006: illumos PAM values and `pam.conf`, VT ioctl numbers and `/dev/vt/N`, `/var/run`, VT_SETMODE signals, `shutdown(2)` ENOTCONN), `desktop/cosmic/cosmic-greeter` (pam-sys/pam-client crate patches, illumos UID range, Git LFS background), `desktop/opensun/session` 0.2.2 (SMF `opensun/greetd` and `opensun/cosmic-greeter-daemon`, user `cosmic-greeter`, `/etc/greetd/config.toml`, `opensun-greeter`, `session-env` for runtime dir/seatd/TZ, `cosmic.desktop` running `opensun-desktop`, DejaVu fonts), cosmic-session without the lock-screen component on illumos. `patches/crates/libcosmic` (illumos uses custom subsurface/popup views, as Linux does) applies to every COSMIC app at its next rebuild. `scripts/userland` now fetches Git LFS objects of GitHub sources and marks D-Bus system policies with `refresh_fmri` (dbus-daemon has no inotify on illumos).
  Open issues: (1) intermittently, about 20-50 s after login, cosmic-launcher/cosmic-app-library send SIGKILL to the session (cosmic-session, greetd's worker, the panel) and greetd returns to the login screen; a DTrace script (`kill.d`, kill/sigsendsys with user stacks) is ready to catch it. (2) The lock screen cannot authenticate: it runs as the user, and illumos `pam_unix_auth` needs privilege to read `/etc/shadow` (Linux uses the setuid `unix_chkpwd`); on-demand locking also needs a lock command instead of `loginctl lock-session`. (3) Xwayland in the greeter session uses a lot of CPU. (4) Not yet on GitHub Pages: greetd, cosmic-greeter, cosmic-session, desktop/opensun/session 0.2.x. (5) Test VM only: user `sun` was given the "Primary Administrator" profile for automation.
- 2026-12-28 (later): **Open login issues fixed; boot view.**
  - *Session killed after login*: an app's core dump (a panel button panicking in libcosmic's iced-winit when a message arrived after its instance had ended) made the kernel kill greetd's whole SMF contract, i.e. the user session. `opensun/greetd` now sets `startd/ignore_error=core,signal` (tested: an aborted applet no longer ends the session) and has a stop method that falls back to SIGKILL instead of going to maintenance. `patches/crates/libcosmic/0002` makes iced-winit exit instead of panicking; so far only cosmic-greeter is rebuilt with it.
  - *Lock screen*: new `system/opensun/pam-chkpwd` (apps/pam-opensun-chkpwd, Rust): PAM module `pam_opensun_chkpwd.so.1` plus setuid helper `opensun-chkpwd`, the illumos counterpart of Linux's unix_chkpwd (own account only, 2 s delay after a failure, syslog). It also adds `svc:/system/opensun/pam-conf`, which merges `/usr/share/opensun/pam.conf.d` and `/etc/pam.conf.d` fragments into a marked block of `/etc/pam.conf`. Locking (`cosmic-greeter` run as the user) and unlocking work (`docs/images/cosmic-lock-wrong-password.png`). `patches/cosmic-settings-daemon/0001` points the LockScreen shortcut (Super+Escape) at `cosmic-greeter`; not rebuilt yet. The power applet's Lock/Restart/Power off buttons still need logind.
  - *Xwayland at 100% CPU*: Xorg's event-port code passed a timespec of -1 ms to `port_getn()`, which fails with EINVAL, so it never slept (`patches/xwayland/0003`). Now idle at 0% and X11 clients connect. greetd creates `/tmp/.X11-unix` at start.
  - *Boot view*: new `system/opensun/boot` (apps/opensun-boot, Rust, libscf): `svc:/system/opensun/boot-view` draws SMF's progress on the console during boot (services starting, what they wait for, completions with times, failures pinned) and leaves a summary (`docs/images/boot-view.png`, `docs/images/boot-view-summary.png`); `opensun-boot --replay` prints time to login, the critical chain and the slowest services. The test VM reaches the login screen 3.8 s after the kernel starts, so with greetd the view is up only briefly.
  - Test VM: `sun` no longer has the Primary Administrator profile.
  Still open: rebuild the other COSMIC apps (libcosmic 0002) and cosmic-settings-daemon (lock shortcut); a logind-compatible service for the power applet; the greeter compositor redraws the whole screen in software for the blinking caret (about one CPU); publish to GitHub Pages; ISO with gate 0003.
- 2026-12-28 06:17 UTC: **On GitHub Pages**: new fastfetch sun from the user (19x44, release/name), greetd, cosmic-greeter, desktop/opensun/session 0.2.4, pam-chkpwd, opensun-boot, Xwayland with patch 0003. Existing installs get the graphical login with `pkg update`.

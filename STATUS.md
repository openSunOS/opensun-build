# OpenSun native build status

Last updated 2026-12-26 06:00 UTC (Claude). Paused at the user's request; the VM is left running and idle.

| Milestone | Result | Evidence |
| --- | --- | --- |
| GitHub network | Complete | Host `git clone` of illumos-gate and slim_source succeeded. |
| Official installer ISO | Complete | `OI-hipster-text-20261030.iso` SHA-256 verified. Kept for reference only. |
| OpenIndiana build VM | Complete | Now runs at 8 vCPU / 10 GiB (`scripts/vm`), with a host cgroup cap of 11.5 GiB and the guest ZFS ARC capped at 2 GiB in `/etc/system`. |
| Guest dependencies | Complete | `build-essential`, `install/distribution-constructor` and `developer/illumos-closed` are installed (`pkg install` exit 0, 91,737 actions; `vm/deps-guest.log`). The first SSH-attached run stalled at 87% (the SSH stream died); the rerun is detached in the guest and reused the 1.57 GB download cache. |
| Closed binaries | Complete | `/opt/onbld/closed/root_i386{,-nd}` comes from OI's `developer/illumos-closed`. download.joyent.com no longer resolves. |
| Gate source | Complete | Guest `/code/illumos-gate` is at `e9ca1bbb` and clean apart from `opensun.sh`. |
| Gate build | **Complete** | Nightly exit 0 at 05:37 UTC (`vm/nightly/mail_msg`): no build, package, manifest-validation, ABI or ELF-runtime errors. Full compile 18m29s wall (1h33m CPU), then two short incremental passes. Fixes: OI runtimes (Perl 5.42 thread-multi 64-bit only; Python 3.9 + 3.14), and a stale perl 5.10.0 proto tree removed. Kernel `unix` reads `illumos master-0-ge9ca1bbb December 2026`; 28,291 proto files. |
| OpenSun IPS repo | **Complete** | `/export/opensun/repo` holds 559 packages under publisher `opensun` at version 0.5.11-2026.1.0.0: the gate's 558 plus `release/name`. `pkgrepo verify --disable dependency` passes; the 139 dependency references point at OI userland, which DC resolves from the second publisher. Served on guest :10000 and exported to `repo/opensun-2026.1.0.0.p5p` (244 MB, `.sha256` alongside). |
| OpenSun ISO | **Blocked (next step)** | First `distro_const` run failed at im-pop (05:52 UTC, `/var/tmp/opensun-dc.log` in guest). The opensun repo has 57 upstream tombstones (53 obsolete, 4 renamed). The newer ones shadow live OI userland packages of the same name, e.g. `network/ssh` is obsolete in opensun but is OpenSSH in OI, so `server_install` and `userland-incorporation` cannot be solved. Fix: in `scripts/repo build`, drop tombstones whose OI counterpart is live (the guest has the list in `/var/tmp/os.tsv`), then check why `userland-incorporation` is rejected (`pkg -R <dc pkg_image> install -nv consolidation/userland/userland-incorporation`) and rerun `scripts/repo all; scripts/iso build; scripts/iso follow`. |
| Boot/install test | Pending | Requires the ISO. |

## Build pipeline (Shell; Codex's Python is kept for the SDK)

1. `scripts/vm start|stop|status`: VM lifecycle with a memory-capped QEMU.
2. `scripts/deps start|follow`: guest prerequisites, detached and resumable.
3. `./native-build.sh start [--incremental]|status|follow`: detached nightly. Config lives in `config/opensun-env.sh` and is pushed idempotently into the guest `opensun.sh`.
4. `scripts/repo all`: OpenSun IPS repository, depot and `.p5p` export.
5. `scripts/iso build|follow|fetch`: Distribution Constructor ISO, copied to `out/` with SHA-256 and logs.

Notes:
- The gate script is now `usr/src/tools/scripts/nightly`, without `.sh`. `native.py` was updated to match.
- The DC schema check fails on the upstream template too (`live_img_compression`), so it is advisory only.

## Resume checklist
1. `scripts/vm status` (or `scripts/vm start`). The VM keeps the gate build, the repo at `/export/opensun/repo` and the DC catalog cache.
2. Fix the tombstone collisions (see the ISO row), then `scripts/repo all`.
3. `scripts/iso build && scripts/iso follow`: the ISO goes to `out/OpenSun_2026.1_x86.iso` with `.sha256`.
4. `scripts/testvm iso out/OpenSun_2026.1_x86.iso --fresh`, then drive the installer with `waitfor`, `key`, `type` and `shot`. Flow on OI media: keyboard prompt (Enter), language (Enter), menu "1 Install".
5. After install, the VM exits (`-no-reboot`). `scripts/testvm disk` then boots the installed disk without the ISO.

## Boot logo (added 2026-12-26, not yet boot-tested)
`branding/proto/boot/forth/brand-opensun.4th` holds the ASCII "OpenSun" loader brand, delivered by the opensun `release/name` package. The `dc/opensun_brand` finalizer sets `loader_brand="opensun"` and `loader_menu_title` in the ISO's `/boot/loader.conf.local`. The installed system still needs the same `loader_brand` line, which is not done yet. It takes effect on the next `scripts/repo all` + `scripts/iso build`.

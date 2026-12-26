# OpenSun build environment

## Native production workflow

The primary workflow uses an OpenIndiana guest under QEMU. The Linux cross-build code below is experimental. `opensun.py native-*` commands are the host controller. Current official images and checksums are from [OpenIndiana downloads](https://www.openindiana.org/downloads/); the [cloud image instructions](https://dlc.openindiana.org/isos/hipster/20261107/README.txt) specify a serial console and NoCloud seed.

```sh
./opensun.py native-verify-iso downloads/OI-hipster-text-20261030.iso
./opensun.py native-vm-create downloads/OI-hipster-cloudimage-20261107.img.zst --directory vm
./opensun.py native-vm-start --directory vm
./opensun.py native-guest --directory vm -- uname -a
./opensun.py native-setup --directory vm
./opensun.py native-build --directory vm
./opensun.py native-logs --directory vm
./opensun.py native-iso /path/in/guest/opensun.xml --directory vm
```

The cloud image provides the development VM without an interactive installer. The separately verified text ISO remains available to test installation media. The controller places the VM disk, NoCloud seed, SSH key, serial log, and QEMU PID in `vm/`, uses localhost port 2222 for SSH, and keeps its virtual disk isolated from host disks. `native-setup` performs approved privileged package setup inside the guest and then builds as an unprivileged `opensun` user. The native build and ISO commands require an actual configured gate and Distribution Constructor manifest; no result is assumed until their logs and QEMU boot test pass.

## Linux cross-build status

`opensun.py` implements host tool detection, safe installation of an existing illumos sysroot archive, a Clang cross-compiler wrapper, packaging of a **previously staged** illumos BIOS boot tree, and a QEMU boot command. The host Clang was verified to emit x86-64 ELF objects with Solaris OS/ABI. This experimental path has no illumos sysroot or gate build. The native path has an illumos source checkout and a running OpenIndiana VM. The existing `nightly` gate build cannot currently be run on Linux; replacing its native tools and executable generators remains substantial porting work.

The upstream [illumos/sysroot project](https://github.com/illumos/sysroot) provides cross-compilation headers and libraries generated from illumos IPS packages. Obtain an official sysroot release archive and its checksum through a network-enabled environment, verify the checksum, then run:

```sh
./opensun.py install-sysroot illumos-sysroot-*.tar.gz ./sdk/sysroot
./opensun.py doctor --sysroot ./sdk/sysroot
OPENSUN_SYSROOT=$PWD/sdk/sysroot ./opensun.py cc -- -c example.c -o example.o
```

For a complete gate cross-build, the remaining work includes porting the gate's host tools (including CTF, ELF, linker, packaging, and code-generation steps), separating host and target compiler invocations, and replacing assumptions about Solaris utilities and filesystem semantics. An illumos sysroot alone cannot supply executable Linux host tools. The [n-hys architecture port](https://github.com/n-hys/illumos-gate) is a reference for alternate make and cross-build work, but is not integrated here.

`./opensun.py iso STAGED_TREE opensun.iso` requires authentic illumos `boot/cdboot`, `boot/loader`, and `platform/i86pc/kernel/amd64/unix` files. It does not construct an installer or root filesystem; its input must already contain those. `./opensun.py boot opensun.iso` starts QEMU with a 20 GiB test disk. Passing the file checks does not prove the resulting image boots or installs.

The supported build path is an up-to-date **OpenIndiana x86_64 installation** (physical or VM). illumos-gate does not support cross-compilation from Linux. This workspace is a preparation guide; the build environment is not installed on the current CachyOS host.

## Install the guest

Download and verify a current OpenIndiana installation ISO from the official OpenIndiana download page, then install it on a VM or separate machine. Allocate at least 8 GiB RAM and ample disk space for the system, source, package repositories, and image construction. The current host has QEMU, but `/dev/kvm` is absent, so its available acceleration is software emulation.

Inside OpenIndiana, run as a user with `sudo` privileges:

```sh
sudo pkg update
sudo reboot
sudo pkg install build-essential install/distribution-constructor
```

The [illumos build guide](https://illumos.github.io/docs/developers/build/) also lists `runtime/python-35` and `developer/gcc-7`. Those versioned package names may have changed; check `pkg info` or `pkg search` on the installed release and use its current supported equivalents. Do not pin an obsolete runtime without checking the package repository.

## Source, build, and packages

```sh
mkdir -p ~/code
cd ~/code
git clone https://github.com/illumos/illumos-gate.git
cd illumos-gate
cp usr/src/tools/env/illumos.sh .
```

Edit `illumos.sh` for the actual guest versions and paths. The upstream guide documents `PKGVERS_BRANCH`, Perl settings, `BLD_JAVA_8`, and `ON_CLOSED_BINS=/opt/onbld/closed` for OpenIndiana. Check that `PKGVERS_BRANCH` exceeds `pkg info osnet-incorporation`'s branch. Confirm the files in `/opt/onbld/closed` exist before building.

```sh
ksh93 usr/src/tools/scripts/nightly.sh illumos.sh
cat log/latest/mail_msg
```

A complete build must finish with no errors. The IPS repository is under `packages/i386/nightly-nd/repo.redist` for a non-DEBUG build or the corresponding `nightly` directory for DEBUG. See the [upstream build instructions](https://illumos.github.io/docs/developers/build/) for incremental builds and `onu`.

For additional distribution packages, use [oi-userland](https://github.com/OpenIndiana/oi-userland) and its `gmake publish` workflow. OpenIndiana's [distribution build documentation](https://docs.openindiana.org/dev/building-openindiana/) identifies the other repositories used for an independent distribution, including `pkg5` and the installer/Distribution Constructor code. Fork and brand those components as needed for OpenSun.

## Bootable OpenSun image

On the OpenIndiana guest, copy the appropriate Distribution Constructor template from `/usr/share/distro_const/`: desktop `slim_cd/slim_cd_x86.xml`, server `text_install/text_mode_x86.xml`, or minimal `text_install/text_mode_x86_minimal.xml`. Edit the copy for OpenSun's name, package set, publisher and repository, and build-area dataset. Publish OpenSun's packages to an IPS repository and use full package FMRIs in the manifest. Then run:

```sh
sudo distro_const build opensun.xml
```

The generated ISO and USB images appear in the build area's `media` directory; logs appear in `logs`. Boot the resulting ISO in a VM and verify installation, publisher selection, package versions, and OpenSun branding. See the [Distribution Constructor guide](https://docs.openindiana.org/dev/distribution-constructor/).

## Current host verification

Run `./verify-host.sh` from this directory. It reports the prerequisites and blockers without changing the system.

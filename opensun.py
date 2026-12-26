#!/usr/bin/env python3
"""Host-side OpenSun SDK and image staging commands."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import native

TARGET = "x86_64-pc-solaris2.11"


def require_tool(name):
    found = shutil.which(name)
    if not found:
        raise SystemExit(f"missing host tool: {name}")
    return found


def run(argv):
    print("+", " ".join(map(str, argv)), flush=True)
    subprocess.run(argv, check=True)


def sysroot_path(args):
    if not args.sysroot:
        raise SystemExit("set OPENSUN_SYSROOT or pass --sysroot")
    root = Path(args.sysroot).resolve()
    if not (root / "usr/include/sys/types.h").is_file():
        raise SystemExit(f"invalid illumos sysroot: {root}/usr/include/sys/types.h missing")
    libc = root / "usr/lib/amd64/libc.so"
    if not libc.is_file():
        raise SystemExit(f"invalid illumos sysroot: {libc} missing")
    with libc.open("rb") as stream:
        ident = stream.read(16)
        if ident[:4] != b"\x7fELF" or ident[7] != 6:
            raise SystemExit(f"invalid illumos sysroot: {libc} is not Solaris ELF")
    return root


def doctor(args):
    failed = False
    for tool in ("clang", "ld.lld", "readelf", "xorriso", "qemu-system-x86_64"):
        print(f"{tool}: {shutil.which(tool) or 'MISSING'}")
        failed |= shutil.which(tool) is None
    if args.sysroot:
        try:
            print(f"sysroot: {sysroot_path(args)}")
        except SystemExit as error:
            print(error)
            failed = True
    else:
        print("sysroot: not configured")
        failed = True
    return 1 if failed else 0


def cc(args):
    root = sysroot_path(args)
    clang = require_tool("clang")
    if not args.compiler_args:
        raise SystemExit("pass compiler arguments after --")
    extra = args.compiler_args
    if extra[0] == "--":
        extra = extra[1:]
    run([clang, f"--target={TARGET}", f"--sysroot={root}", *extra])
    return 0


def install_sysroot(args):
    archive = Path(args.archive).resolve()
    dest = Path(args.destination).resolve()
    if not archive.is_file():
        raise SystemExit(f"sysroot archive does not exist: {archive}")
    dest.mkdir(parents=True, exist_ok=True)
    with tarfile.open(archive, "r:*") as tar:
        for item in tar.getmembers():
            path = Path(item.name)
            if path.is_absolute() or ".." in path.parts or item.isdev():
                raise SystemExit(f"unsafe sysroot archive member: {item.name}")
            if item.issym() or item.islnk():
                link = Path(item.linkname)
                if link.is_absolute() or ".." in link.parts:
                    raise SystemExit(f"unsafe sysroot link: {item.name}")
        tar.extractall(dest, filter="data")
    args.sysroot = str(dest)
    print(f"installed illumos sysroot: {sysroot_path(args)}")
    return 0


def iso(args):
    xorriso = require_tool("xorriso")
    tree = Path(args.tree).resolve()
    boot = tree / "boot/cdboot"
    if not boot.is_file():
        raise SystemExit(f"missing illumos BIOS boot image: {boot}")
    if not (tree / "boot/loader").is_file():
        raise SystemExit(f"missing illumos loader: {tree}/boot/loader")
    if not (tree / "platform/i86pc/kernel/amd64/unix").is_file():
        raise SystemExit("missing illumos amd64 kernel in staged image")
    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    run([xorriso, "-as", "mkisofs", "-R", "-J", "-V", "OPENSUN",
         "-b", "boot/cdboot", "-no-emul-boot", "-boot-load-size", "4",
         "-boot-info-table", "-o", str(output), str(tree)])
    return 0


def boot(args):
    qemu = require_tool("qemu-system-x86_64")
    image = Path(args.iso).resolve()
    if not image.is_file():
        raise SystemExit(f"ISO does not exist: {image}")
    disk = Path(args.disk).resolve()
    if not disk.is_file():
        run([require_tool("qemu-img"), "create", "-f", "qcow2", str(disk), "20G"])
    run([qemu, "-machine", "pc", "-m", str(args.memory), "-smp", "2",
         "-drive", f"file={disk},format=qcow2,if=ide",
         "-cdrom", str(image), "-boot", "d", "-nic", "user,model=e1000",
         "-serial", "mon:stdio", "-display", "none", "-no-reboot"])
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("doctor", help="check host tools and sysroot")
    p.add_argument("--sysroot", default=os.environ.get("OPENSUN_SYSROOT"))
    p.set_defaults(func=doctor)
    p = sub.add_parser("cc", help="compile for illumos with Clang")
    p.add_argument("--sysroot", default=os.environ.get("OPENSUN_SYSROOT"))
    p.add_argument("compiler_args", nargs=argparse.REMAINDER)
    p.set_defaults(func=cc)
    p = sub.add_parser("install-sysroot", help="unpack a trusted illumos sysroot archive")
    p.add_argument("archive")
    p.add_argument("destination")
    p.set_defaults(func=install_sysroot)
    p = sub.add_parser("iso", help="package a complete staged illumos image")
    p.add_argument("tree")
    p.add_argument("output")
    p.set_defaults(func=iso)
    p = sub.add_parser("boot", help="boot ISO in QEMU with an install disk")
    p.add_argument("iso")
    p.add_argument("--disk", default="opensun-test.qcow2")
    p.add_argument("--memory", type=int, default=8192)
    p.set_defaults(func=boot)
    p = sub.add_parser("native-verify-iso", help="verify official OpenIndiana text ISO checksum")
    p.add_argument("iso")
    p.set_defaults(func=lambda a: native.verify_file(a.iso, native.TEXT_SHA256) or 0)
    p = sub.add_parser("native-vm-create", help="create an isolated OpenIndiana cloud VM")
    p.add_argument("cloud_image")
    p.add_argument("--directory", default="vm")
    p.set_defaults(func=native.vm_create)
    p = sub.add_parser("native-vm-start", help="start OpenIndiana QEMU VM")
    p.add_argument("--directory", default="vm")
    p.set_defaults(func=native.vm_start)
    p = sub.add_parser("native-guest", help="run a command in OpenIndiana over SSH")
    p.add_argument("--directory", default="vm")
    p.add_argument("command", nargs=argparse.REMAINDER)
    p.set_defaults(func=native.guest)
    for name, helper, help_text in (
        ("native-setup", native.guest_setup, "install guest dependencies and clone gate"),
        ("native-build", native.guest_build, "run illumos nightly in guest"),
        ("native-logs", native.guest_logs, "show current native build summary"),
    ):
        p = sub.add_parser(name, help=help_text)
        p.add_argument("--directory", default="vm")
        p.set_defaults(func=helper)
    p = sub.add_parser("native-iso", help="run Distribution Constructor in guest")
    p.add_argument("manifest", help="path to customized XML manifest in guest")
    p.add_argument("--directory", default="vm")
    p.set_defaults(func=native.guest_iso)
    p = sub.add_parser("native-fetch-iso", help="copy completed ISO from guest and inspect boot catalog")
    p.add_argument("guest_iso")
    p.add_argument("output")
    p.add_argument("--directory", default="vm")
    p.set_defaults(func=native.fetch_iso)
    p = sub.add_parser("native-test-iso", help="check ISO bootloader and kernel handoff in QEMU")
    p.add_argument("iso")
    p.add_argument("--log", default="vm/iso-boot.log")
    p.add_argument("--seconds", type=int, default=120)
    p.set_defaults(func=native.test_iso)
    args = parser.parse_args()
    try:
        return args.func(args)
    except subprocess.CalledProcessError as error:
        return error.returncode


if __name__ == "__main__":
    sys.exit(main())

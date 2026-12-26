"""QEMU OpenIndiana build VM management for OpenSun."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import shlex

CLOUD_SHA256 = "cd56ca63763b48ded9563fd029719390321193bf209ef9c9fa2c1821697875bc"
TEXT_SHA256 = "c5cd9572219f49975c333ac8339b18989e5477ab2e81844b0b84c3ae776a6e1a"
MAC = "52:54:00:4f:53:01"


def tool(name):
    result = shutil.which(name)
    if not result:
        raise SystemExit(f"missing tool: {name}")
    return result


def run(*args, cwd=None):
    print("+", " ".join(map(str, args)), flush=True)
    subprocess.run(args, cwd=cwd, check=True)


def verify_file(path, expected):
    path = Path(path)
    if not path.is_file():
        raise SystemExit(f"missing download: {path}")
    digest = hashlib.file_digest(path.open("rb"), "sha256").hexdigest()
    if digest != expected:
        raise SystemExit(f"SHA-256 mismatch: {path}: {digest}")
    print(f"SHA-256 verified: {path}")


def vm_create(args):
    base = Path(args.directory).resolve()
    base.mkdir(parents=True, exist_ok=True)
    verify_file(args.cloud_image, CLOUD_SHA256)
    image = base / "openindiana.qcow2"
    key = base / "id_ed25519"
    if image.exists():
        raise SystemExit(f"VM disk already exists: {image}")
    if not key.exists():
        run(tool("ssh-keygen"), "-q", "-t", "ed25519", "-N", "", "-f", str(key))
    raw = base / "openindiana.raw"
    try:
        with raw.open("wb") as output:
            subprocess.run([tool("zstd"), "-dc", args.cloud_image], stdout=output, check=True)
        run(tool("qemu-img"), "convert", "-f", "raw", "-O", "qcow2", str(raw), str(image))
        run(tool("qemu-img"), "resize", str(image), "60G")
    finally:
        raw.unlink(missing_ok=True)
    seed = base / "seed"
    seed.mkdir(exist_ok=True)
    (seed / "meta-data").write_text("instance-id: opensun-build-1\nhostname: opensun-builder\n")
    public_key = (base / "id_ed25519.pub").read_text().strip()
    (seed / "user-data").write_text("#cloud-config\n\nusers:\n  - name: root\n    ssh_authorized_keys:\n      - " + public_key + "\n")
    (seed / "network-config").write_text(
        'network:\n  version: 1\n  config:\n    - type: physical\n'
        f'      name: net0\n      mac_address: "{MAC}"\n'
        '      subnets:\n        - type: dhcp4\n'
        '    - type: nameserver\n      address: [10.0.2.3]\n      search: []\n'
    )
    run(tool("xorriso"), "-as", "mkisofs", "-quiet", "-V", "cidata",
        "-o", str(base / "cidata.iso"), "meta-data", "user-data", "network-config", cwd=seed)
    print(f"VM created: {image}")
    return 0


def vm_start(args):
    base = Path(args.directory).resolve()
    image = base / "openindiana.qcow2"
    seed = base / "cidata.iso"
    if not image.is_file() or not seed.is_file():
        raise SystemExit("run native-vm-create first")
    accel = "kvm" if Path("/dev/kvm").exists() else "tcg"
    command = [tool("qemu-system-x86_64"), "-machine", "pc,accel=" + accel,
               "-m", "8192", "-smp", "4", "-drive", f"file={image},format=qcow2,if=virtio",
               "-drive", f"file={seed},media=cdrom,readonly=on",
               "-netdev", "user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22",
               "-device", f"virtio-net-pci,netdev=net0,mac={MAC}",
               "-serial", f"file:{base / 'serial.log'}", "-display", "none",
               "-monitor", f"unix:{base / 'monitor.sock'},server,nowait",
               "-daemonize", "-pidfile", str(base / "qemu.pid")]
    run(*command)
    return 0


def guest(args):
    base = Path(args.directory).resolve()
    key = base / "id_ed25519"
    if not key.is_file():
        raise SystemExit("run native-vm-create first")
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        raise SystemExit("provide a guest command after --")
    run(tool("ssh"), "-i", str(key), "-p", "2222", "-o", "ConnectTimeout=10", "-o", "BatchMode=yes",
        "-o", "StrictHostKeyChecking=accept-new",
        "-o", f"UserKnownHostsFile={base / 'known_hosts'}", "root@127.0.0.1", shlex.join(command))
    return 0


def guest_script(args, script):
    args.command = ["/bin/sh", "-c", script]
    return guest(args)


def guest_setup(args):
    return guest_script(args, "set -e; pkg update --no-refresh; pkg install --no-refresh build-essential install/distribution-constructor; "
                        "id opensun >/dev/null 2>&1 || useradd -m -s /bin/bash opensun; "
                        "mkdir -p /code; chown opensun /code; "
                        "if [ ! -d /code/illumos-gate/.git ]; then su - opensun -c 'cd /code && git clone --depth=1 https://github.com/illumos/illumos-gate.git'; fi; "
                        "su - opensun -c 'cd /code/illumos-gate && cp usr/src/tools/env/illumos.sh opensun.sh'; "
                        "printf '\\nexport ON_CLOSED_BINS=/opt/onbld/closed\\nexport PKGVERS_BRANCH=9999.0.0.0\\nunset ENABLE_SMB_PRINTING\\n' >> /code/illumos-gate/opensun.sh; "
                        "chown opensun /code/illumos-gate/opensun.sh; "
                        "uname -a; pkg info build-essential install/distribution-constructor")


def guest_build(args):
    return guest_script(args, "su - opensun -c 'cd /code/illumos-gate && "
                        "ksh93 usr/src/tools/scripts/nightly opensun.sh && "
                        "cat log/latest/mail_msg'")


def guest_logs(args):
    return guest_script(args, "cd /code/illumos-gate && "
                        "if [ -f log/latest/mail_msg ]; then cat log/latest/mail_msg; "
                        "elif [ -f log/nightly.log ]; then tail -100 log/nightly.log; "
                        "else echo 'No illumos build logs found'; fi")


def guest_iso(args):
    manifest = shlex.quote(args.manifest)
    return guest_script(args, f"set -e; test -f {manifest}; "
                        f"distro_const build {manifest}")


def fetch_iso(args):
    base = Path(args.directory).resolve()
    key = base / "id_ed25519"
    if not key.is_file():
        raise SystemExit("run native-vm-create first")
    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    run(tool("scp"), "-i", str(key), "-P", "2222", "-o", "BatchMode=yes",
        "-o", f"UserKnownHostsFile={base / 'known_hosts'}",
        "root@127.0.0.1:" + args.guest_iso, str(output))
    run(tool("xorriso"), "-indev", str(output), "-report_el_torito", "plain")
    print(f"ISO copied and boot catalog inspected: {output}")
    return 0


def test_iso(args):
    image = Path(args.iso).resolve()
    if not image.is_file():
        raise SystemExit(f"ISO does not exist: {image}")
    log = Path(args.log).resolve()
    log.parent.mkdir(parents=True, exist_ok=True)
    accel = "kvm" if Path("/dev/kvm").exists() else "tcg"
    command = [tool("qemu-system-x86_64"), "-machine", "pc,accel=" + accel,
               "-m", "4096", "-smp", "2", "-cdrom", str(image), "-boot", "d",
               "-serial", f"file:{log}", "-display", "none", "-no-reboot"]
    print("+", " ".join(command), flush=True)
    try:
        subprocess.run(command, timeout=args.seconds, check=True)
    except subprocess.TimeoutExpired:
        pass
    data = log.read_bytes() if log.exists() else b""
    if b"Welcome to illumos" not in data or b"Booting..." not in data:
        raise SystemExit(f"ISO boot evidence missing in {log}")
    print(f"Bootloader and kernel handoff observed in {log}; installation not verified")
    return 0

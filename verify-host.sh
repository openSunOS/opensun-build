#!/bin/sh
set -u
printf 'OS: '; uname -s
printf 'Architecture: '; uname -m
printf 'QEMU: '; command -v qemu-system-x86_64 || printf 'missing\n'
printf 'ISO inspection tool: '; command -v xorriso || printf 'missing\n'
printf 'Git: '; command -v git || printf 'missing\n'
printf 'KVM: '; if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then printf 'available\n'; else printf 'unavailable\n'; fi
printf 'Guest IPS pkg: '; command -v pkg || printf 'unavailable (expected on Linux)\n'
printf 'Free space: '; df -h . | tail -n 1
if [ "$(uname -s)" != SunOS ]; then
    printf 'BLOCKED: illumos-gate requires an illumos build host.\n'
    exit 1
fi

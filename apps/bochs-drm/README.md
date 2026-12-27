# bochs-drm (WIP)

illumos KMS driver for QEMU std VGA, Linux DRM ABI: dumb buffers, legacy modeset, page-flip events, PRIME.

KNOWN BUG: mmap() of an exported PRIME fd panics (NULL deref in segdev_create via devmap_umem_setup). The test VM's dump is in /var/crash/opensun. Do not ship until fixed.

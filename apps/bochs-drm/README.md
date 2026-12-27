# bochs-drm

illumos KMS driver for QEMU's standard VGA (bochs dispi, PCI 1234:1111), using the
Linux DRM ioctl ABI so libdrm, Mesa kms_swrast, smithay/cosmic-comp and wlroots work.

- Pseudo device beside vgatext: the console stays vgatext's. Lighting the CRTC puts
  the console in KD_GRAPHICS through /dev/fb. When the scanout's owner goes away, the
  boot VBE mode is restored (framebuffer console) or text mode is re-flagged (VGA text),
  and KD_TEXT redraws the console.
- One CRTC/connector (Virtual-1)/encoder/primary plane; 9 modes that fit VRAM.
- Dumb buffers in kernel memory, copied to VRAM on SetCrtc/PageFlip/DirtyFB.
  Page-flip events come on a 60 Hz clock. Legacy KMS only, no cursor plane.
- PRIME: exports are clone fds bound to the buffer; mmap, lseek(SEEK_END) size, and
  DMA_BUF_IOCTL_SYNC work; importing returns the per-client handle.

Test: `tools/kms-check` (all checks pass on the test VM, and the console comes back).

Install (test): `add_drv -m '* 0600 root sys' bochsdrm` and the devlink.tab entry
`type=ddi_pseudo;name=bochsdrm;minor=card0<TAB>dri/card0`.

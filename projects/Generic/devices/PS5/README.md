# Generic / PS5 device target

PlayStation 5 (Phat / Slim) support for Hades, built as:

    PROJECT=Generic DEVICE=PS5 ARCH=x86_64 make image

All PS5-specific work lives in this directory; standard Generic x86_64 builds
are unaffected. Linux is pinned to 7.3.4 (`patches/linux-7.3.4/`) with the
Hades kernel patch set forked beside it, and the initramfs is kept external
(`/flash/initrd.img`, zstd) because the PS5 loader copies `bzImage` into a
15 MiB window.

## Layout

- `options`: inherits OpenGLES/Generic defaults, selects `LINUX=ps5`,
  `radeonsi` and the out-of-tree `ps5-mwifiex` driver.
- `linux/linux.x86_64.conf`: PS5 kernel configuration.
- `patches/linux/`: PS5-specific kernel patches (0001-0011), applied by
  `packages/linux/package.mk` `post_unpack`.
- `patches/linux-7.3.4/{default,generic}/`: copies of the Hades Linux patch
  sets adapted to 7.3.4. `generic/` is a fork of
  `projects/Generic/patches/linux/*.patch`; 16 files already differ from that
  series. `projects/Generic/patches/linux/x86/` is not applied.
- `patches/kodi/` and `patches/mesa/`: device patches applied after the
  regular Hades patch series.
- `packages/`: `ps5-vcn-firmware` (patches the upstream VCN firmware at build
  time, no closed blobs in git) and `ps5-mwifiex`.
- `filesystem/`: boot scripts, Bluetooth/DualSense sync and systemd/udev
  overrides; `fs-resize` is a PS5 fork of the busybox script.

## Known limitations / follow-ups

- **`.tar` updates do not refresh `initrd.img`.** The release tarball and
  `projects/Generic/filesystem/usr/share/bootloader/update.sh` only carry and
  mirror `KERNEL`/`SYSTEM` (`ps5_update` copies `KERNEL` to `bzImage`). After
  an online update the external `/flash/initrd.img` remains the one flashed
  with the image. Until `initrd.img` is included in the update path, PS5
  units should be updated by flashing a new image, or by replacing
  `/flash/initrd.img` with the matching build artifact.
- Kernel patch maintenance: changes under `projects/Generic/patches/linux/`
  must be re-synced into `patches/linux-7.3.4/generic/` (and `x86/` patches
  reviewed for applicability). Which `linux/x86` patches are intentionally
  omitted or superseded by `patches/linux/0002/0006/0007` still needs a
  mapping list from the original author.
- Kodi device patches `0003`/`0005` change generic Hades behaviour (VAAPI wait
  and HLG tone-mapped to HDR10 EOTF); consider moving them to the shared
  `x86-fork` patch series.
- Device options inherit Generic `FIRMWARE` and `ADDITIONAL_PACKAGES`
  (including `hades-secureboot`, syslinux/grub/shim), which are unused on
  PS5 and currently only add image size.
- Kernel configuration drops `CONFIG_CRYPTO_XTS` and builds `amdgpu` as a
  module (`CONFIG_DRM_AMDGPU=m`), unlike Generic; revisit if PS5 needs them.

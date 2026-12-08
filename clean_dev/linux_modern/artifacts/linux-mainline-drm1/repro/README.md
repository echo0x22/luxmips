# drm1 candidate: KMS driver for the D3100 graphics layer

Host-built only. **Nothing here has run on the projector.** The kernel, DTB
and modules were compiled, packaged and checked on the build host; no mount,
UART, network or flash operation was performed.

Release `7.4.0-rc2-vf320-drm1`, built in `worktrees/linux-drm` (branch
`hc16xx-drm`, same HEAD `8ca22b6e7376` as audio1-uart1 plus the uncommitted
changes in `applied-kernel.patch`).

## Why a new kernel and not just modules

`CONFIG_DRM` cannot be built against the unchanged audio1-uart1 vmlinux. It
selects options that are `bool` and were off, so their code has to be linked
into the kernel image: `DMA_SHARED_BUFFER`, `SYNC_FILE`, `KCMP`, `HDMI` and
`I2C_BOARDINFO` (from `select I2C`); `NET_DEVMEM` follows `DMA_SHARED_BUFFER`.
The fbdev emulation adds `FB_DEFERRED_IO` and the `FB_SYS*` drawing helpers
to the built-in fbdev core, and selects `FRAMEBUFFER_CONSOLE_DETECT_PRIMARY`.
`config.diff` is the complete delta; the manifest lists every changed symbol
under `drm.config_changes`.

Everything else is the running build: same source HEAD and UART patch, same
DTS (the DTB is byte-identical), same initramfs members, same WiFi, audio and
IR module sources. `I2C_HID` and `NET_VENDOR_MELLANOX`, which `olddefconfig`
would have switched on once I2C exists, are explicitly off.

## What is in the driver

`drivers/gpu/drm/tiny/hc16xx-drm.c`, module `hc16xx-drm` (`hc16xx_drm` in
lsmod), a copy is in this directory.

- One CRTC, one primary plane (XRGB8888, ARGB8888), LVDS encoder and a
  fixed-mode connector: 1280x720@60, timings from the stock firmware's device
  tree (1360x760 total). The display engine is never reprogrammed.
- GEM shmem framebuffers with the shadow-plane helpers. Damaged rectangles are
  copied into the static scanout buffer from the DT (`buffer-phy-static`),
  which always holds ARGB8888; XRGB8888 gets alpha 0xff on the way.
- The picture is stored bottom-up (`flip_y=1`, the default) because the panel
  is mounted upside down. Userspace and fbcon see a normal orientation.
- GMA programming is the same register sequence and the same 640-byte block
  header as `hcfb.c` produces for this DT. `gen_hwcheck.py` extracts the
  functions of both drivers and compares them on a fake register file
  (`hwcheck.log`). The block headers live in the last 4 KiB of the scanout
  region, so the layer can stay enabled when the module is unloaded.
- VBLANK comes from the DRM vblank timer; there is no interrupt.
- fbdev emulation provides `/dev/fb0` and the text console.

It binds to the same `hichip,hc16xx-fb` node as `hc16xx_fb` and has no module
alias, so it is only ever loaded explicitly. Load one of the two.

## Trying it

1. Install `vmlinux.uImage` (the DTB is unchanged) and unpack
   `modules-drm1.tar.gz` into the root filesystem.
2. Boot without loading `hc16xx_fb`, then `modprobe hc16xx-drm`.
3. `hc16xx-drmtest -s` for a still picture, `hc16xx-drmtest` for vblank and
   page-flip rates, `hc16xx-drmtest -d` for the damage path.

On the old audio1-uart1 kernel `hc16xx_fb` must not be removed with rmmod: its
remove callback is empty and leaves a registered framebuffer behind. The
`hc16xx_fb.ko` of this build unregisters it, so here the switch at run time is
`echo 0 > /sys/class/vtconsole/vtcon1/bind; rmmod hc16xx_fb; modprobe hc16xx-drm`.

## What changes for the userland on the device

Read from the sources under `luxmips/`, not tried:

- `/etc/lux.d/50-display.sh` loads `hc16xx_fb` only when `/dev/fb0` is
  missing, so loading `hc16xx-drm` from an earlier script is enough to select
  it.
- `/etc/lux.d/56-console.sh` exits early unless
  `/sys/module/hc16xx_fb/parameters/console_flip_y` exists. With the DRM
  driver the console needs no flip, but the script has to accept
  `/sys/module/hc16xx_drm` as well or tty1 is not set up.
- `luxanim`, the splash painter and `luxcast-rx` write `/dev/fb0` in the old
  driver's row order, bottom-up. The emulated fb0 is top-down, so they come
  out vertically flipped until their assets are regenerated. Loading with
  `flip_y=0` restores the old row order for them, and turns the console and
  every KMS client upside down instead.
- `luxcast-rx` also uses `HCFBIOSET_SCALE`, RGB565 and `HCFBIOSET_MMAP_CACHE`.
  None of that exists here: no scaler, ARGB8888 scanout only. It needs
  `hc16xx_fb`.
- fb0 identifies itself as `hc16xx-drmdrmfb`, reports XRGB8888 (no alpha
  field) and is flushed by deferred I/O, so mmap writers are limited to the
  fbdev helper's flush rate.
- `extra/snd-vf320.ko` is built from the frozen audio1-uart1 source snapshot.
  `audio-port/kernel/vf320_pcm.c` has since gained the `peak` parameter;
  rebuild the current out-of-tree modules against `worktrees/linux-drm`.
- `vf-audio-probe` and the companion daemon only accept the `audio1` and
  `audio1-uart1` release strings and are not part of this package.

## Not verified

See the hand-over report for the full list. In short: everything about the
behaviour on hardware, including orientation, vblank pacing, blending of
ARGB8888 with what is below the layer, and unload/reload.

## Rebuild

`build_drm1.sh` (host only, `-j3` under `nice`), then `package_drm1.py` is run
by it. Both refuse to overwrite an existing artifact directory.

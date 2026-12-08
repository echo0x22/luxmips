# hc16xx / D3100 mainline port kit

Everything needed to forward-port the HiChip **hc16xx / D3100** SoC (VF320
projector) onto a **mainline 7.x** kernel — starting not from the vendor 4.4 but
from the vendor's own **5.12.4** port (a fraction of the work).

> **✅ STATUS 2026-07-04 — the port is real and running.** The mainline
> **linux-next 7.2.0-rc1** kernel (build #49, in `../linux`, branch `hc16xx-port`)
> **boots to a shell on the device** with a **writable f2fs rootfs** and working
> USB reads+writes. The plan below is largely **done**; the forward-port now lives
> as git commits in `../linux`, not as an unwritten series. See **`PROGRESS.md`**
> for the live status. This file describes the kit's layout and original strategy.

## Current build workflow (2026-11-16)

The primary source is `../worktrees/linux-mainline`, branch `hc16xx-mainline`,
port HEAD `8ca22b6e7376`, upstream `23c62304dde2`. Its
`7.4.0-rc2-vf320-g23c62304-console1` trial boot is confirmed; physical tty1
acceptance is pending. The isolated `../artifacts/linux-mainline-audio1-r3/`
adds the first ALSA driver and matching modules; it is host-tested only.
The projector currently runs a temporary quiet3 HCRTOS USB RAM trial.
See [PROGRESS.md](PROGRESS.md) for live state; July and 7.2.9 trees are preserved.

From the project root:

```sh
export KSRC="$PWD/clean_dev/linux_modern/worktrees/linux-mainline"
export WIFI_SRC="$PWD/clean_dev/linux_modern/worktrees/rtl8733bu-mainline"
export OUT="$PWD/clean_dev/linux_modern/artifacts/linux-mainline-new-build"
clean_dev/linux_modern/port-kit/build-mainline.sh --check
# Use a fresh OUT directory for another build; completed artifacts are protected.
clean_dev/linux_modern/port-kit/build-mainline.sh
```

The builder uses the tree's existing `.config`, refreshes Kconfig dependencies,
and builds the kernel, modules and selected DTB. It never resets a branch,
copies the historical overlay over working sources, or seeds a vendor config.
`--check` makes no changes. `WIFI_SRC` adds the RTL8733BU module for exactly this
kernel; omitting it creates a kernel-only bundle. The WiFi source is the vendor
tree with `ports/rtl8733bu/src/` overlaid (see that directory's README).

The output contains `vmlinux.uImage`, `dtb.bin`, `rootfs/lib/modules/`, both
input/final configs, `Module.symvers`, DTS and a SHA-256 manifest. Exact embedded
initramfs CPIO, original spec and source file bytes are archived under
`initramfs-inputs/`; the manifest also records the compiler version. Keep kernel,
modules and DTB together. The current profile retains 4 KiB pages for the
existing f2fs filesystem, 1008 MHz and the current safe `mem=71M` profile.
This script does not install onto USB or flash the projector.

## Historical port-kit layout
| path | what |
|------|------|
| `PORT_PLAN.md` | historical forward-port plan and task estimates. Read `PROGRESS.md` first for the current source, artifacts and live results. |
| `overlay/` | the **copy-as-is SoC source** (mirrors kernel paths): `arch/mips/hc16xx/`, `arch/mips/include/asm/mach-hc16xx/`, `drivers/clk/hc16xx/`, and the whole `drivers/hcdrivers/` tree (fbdev, ge, avp-proxy, musb, kshm, mmz, sdio, nand, pinctrl, rtc…). Drop this into the kernel root, then apply patches. |
| `patches/series` + `MANIFEST.md` | the 23-patch series to WRITE (forward-ported from `../vendor-patches/linux-5.12.4/` + our changes). None are written yet — MANIFEST gives each one's source patch, action (copy/rework/regenerate) and risk. |
| `dts/hc16xx-d3100.dts` | standalone mainline device-tree base with CPU clock, `hichip,generic-intc` irqchip, UART0 console @0x18818300 and `dma-ranges`. Use the selected build DTS for its actual memory/framebuffer reservations. |
| `config/hc16xx_debian_extra.config` | our Debian-on-USB Kconfig fragment (ext4+crc, zram swap, usb-storage). All plain Kconfig now — the 4.4-era source hacks are gone. |
| `build-mainline.sh` | build a prepared source/config tree, matching modules and DTB; see the current workflow above. |
| `initramfs/` | the embedded initramfs: `init`, `initramfs.spec` and the static BusyBox 1.36.1 that `build-busybox.sh` builds reproducibly from the upstream tarball (`busybox-1.36.1.sha256`) and `busybox-1.36.1.config` (since rc1129; `--check` compares). `tests/test_initramfs_init.py --uimage OUT/vmlinux.uImage` runs the `/init` of a built kernel under qemu-mipsel. |

## The one-line strategy
**Rebase from the vendor 5.12.4 patch set, keep it a legacy MIPS board
(`arch/mips/hc16xx`), modernize the irqchip/clk/DMA to DT idioms.** A stock 7.x
tree early-panics right after the earlycon banner (no memblock, no `cpu_clk`);
min-to-shell (arch+irqchip+clk+timer+earlycon) is ~7–12 engineer-days, USB-root
Debian ~12–20, full parity months. See `PORT_PLAN.md §5`.

## Fastest path to proof
Build for an **initramfs `/bin/sh`** first (don't set `root=` until the MUSB/USB
stack, Stage 6, is validated) — that proves the arch/clk/intc/timer/uart port in
isolation. `build-mainline.sh` defaults to the existing `../linux` tree; select
the stable candidate explicitly with `KSRC` as shown above.

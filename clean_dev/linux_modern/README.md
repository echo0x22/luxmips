# clean_dev/linux_modern — modern Linux for the VF320

> **Development baseline 2026-11-15:** `worktrees/linux-mainline`, branch
> `hc16xx-mainline`, builds **7.4.0-rc2-vf320-g23c62304-console1** from Torvalds
> Git `23c62304` plus D3100 port HEAD `8ca22b6e7376`. The canonical builder
> selects the safe 1008 MHz / `mem=71M`, 4 KiB-page profile. Console1 trial boot,
> SSH, active tty1 at 80×22 and real login gettys are confirmed; physical console
> appearance and orientation await hardware acceptance. All 293 modules and 320
> artifact hashes match. Final release:
> `../../images/releases/2026-11-15-mainline-console1-r2/`.
> The previous pair retains the base 7.4 kernel, which passed Wi-Fi/SSH,
> 16 MiB filesystem readback and picture confirmation on the wall before being set to
> `auto`. [Current record](../../docs/linux/MAINLINE_GIT_2026-11-15.md).

The July status below is historical; its source tree is preserved.

> **✅ STATUS 2026-07-05.** Base is now **linux-next 7.2.0-rc1** (`next-20260703`, branch
> `hc16xx-port`), toolchain **bootlin mipsel GCC 14.3** (confirmed). The kernel boots
> Debian from writable f2fs on the device, WiFi/SSH works via `8733bu`, and `/dev/fb0`
> scans 1280×720×32 ARGB8888 to the panel through `hc16xx_fb.ko` + static framebuffer.
> Live status: `port-kit/PROGRESS.md`.

Two things live here: (1) the **mainline 7.x kernel forward-port** for the
HiChip hc16xx/D3100 SoC, and (2) our **Debian userland** work that already runs
on the device today.

## Layout
- `worktrees/linux-mainline/` — primary Torvalds Git source, branch
  `hc16xx-mainline`. `worktrees/linux-7.2.9/` is the retained October fallback.
- `linux/` — preserved July linux-next 7.2 tree, branch `hc16xx-port`; keep its
  existing dirty work intact.
- `port-kit/` — the forward-port kit for this SoC: `PORT_PLAN.md` (honest plan +
  ordered task list), `patches/` (our series, layered on the vendor 5.12 port),
  `dts/` (a mainline device-tree skeleton), `build-mainline.sh` (build scaffold).
  Generated from an analysis of the vendor patch sets + our own 4.4 changes.
- `vendor-patches/` — HiChip's own SoC patch series for **linux-4.4.186** (41)
  and **linux-5.12.4** (21). The 5.12 set is the modern-kernel reference: it
  already carries `0001-add-hichip-hc16xx-arch-support`, `0003-fix-r4k-dma-cache`
  (the upstreamed version of the VIPT-alias fix we fought), musb/mmc/flash glue.
  5.12 → 7.x is the real forward-port; 4.4 → 7.x from scratch would be far worse.
- `debian-userland/` — scripts already deployed to the on-device Debian (sda3):
  `vf320-timesync` (no RTC/NTP → tz from ip-api + clock from an HTTP Date header),
  `vf-apt` + `00vf320-lowmem` + `99-vf320-lowmem.conf` (make apt work on low RAM),
  `vf320-wifi` (bring-up + timesync hook), `vf320-zram` (zram-only normal boot;
  USB swap only by marker), `vf320_boot_select.sh` (Debian-only).
- `build_kernel*.sh` — our vendor-4.4 kernel build scripts (EXT4/JBD2/crc, swap/
  zram enable; reference for what config the userland needs).
- `toolchain` → Codescape `mips-mti-linux-gnu` **gcc 6.3.0**.

## Toolchain caveat
The Codescape toolchain is **gcc 6.3.0** (2018). Linux 7.1 may require a newer
compiler than that; if the build rejects it, use a modern **mipsel** toolchain
(e.g. bootlin `mipsel-linux` glibc stable, or Debian `gcc-mipsel-linux-gnu`).
The SoC is **little-endian o32 soft-float** — match that (`-mabi=32 -EL
-msoft-float`). `port-kit/PORT_PLAN.md` records the exact decision.

## Reality
Mainline 7.4 console1 boots LuxMIPS from USB f2fs with Wi-Fi/SSH, zram and native
fbcon. Its trial remains active while physical console acceptance is pending;
Linux UART input still reports RX=0. Remaining work includes console visual and
input validation, cleaning up display binding/driver shape, UART IRQ,
MTD/SPI NOR, audio/ALSA, and GE/DE acceleration.

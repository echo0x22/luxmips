# Kernel source provenance

The tree is based on `torvalds/linux` at `fe6ff8d5d675c01793b9f051d16055dd4aa75244` (2026-11-29, Linux 7.4.0-rc5).
It contains the port, the release-specific sources below and the VF320 build configurations.

| Source | Files |
|---|---:|
| Upstream Linux, unchanged | 97374 |
| Upstream Linux, edited by the port | 14 |
| HiChip sources with a GPL statement | 13 |
| Paths from the original 73-file audit covered by release sources | 73 |
| Port sources and additional configuration files | 14 |

The private development tree uses the HiChip hclinux SDK, `linux-drivers`, tag `hclinux-2024.02.y.2`. Section 3 accounts for all 73 original paths, including 0 omissions. The notes for each group describe source exposure, supported interfaces and verification.

## 1. Upstream files edited by the port

- `arch/mips/Kbuild.platforms`
- `arch/mips/Kconfig`
- `arch/mips/kernel/cpu-probe.c`
- `arch/mips/kernel/traps.c`
- `drivers/clk/Makefile`
- `drivers/gpu/drm/tiny/Kconfig`
- `drivers/gpu/drm/tiny/Makefile`
- `drivers/tty/serial/8250/8250_of.c`
- `drivers/usb/musb/Kconfig`
- `drivers/usb/musb/Makefile`
- `drivers/usb/musb/musb_host.c`
- `drivers/video/fbdev/Kconfig`
- `drivers/video/fbdev/Makefile`
- `init/main.c`

## 2. HiChip sources with a GPL statement

| File | Vendor statement and comparison to the SDK |
|---|---|
| `arch/mips/hc16xx/cmdline.c` | GPL notice in the file; changed by the port |
| `arch/mips/hc16xx/prom.c` | GPL notice in the file; changed by the port |
| `arch/mips/hc16xx/serial.c` | GPL notice in the file; changed by the port |
| `arch/mips/hc16xx/time.c` | GPL notice in the file; unchanged |
| `arch/mips/include/asm/mach-hc16xx/dma-coherence.h` | GPL notice in the file; unchanged |
| `arch/mips/include/asm/mach-hc16xx/spaces.h` | GPL notice in the file; changed by the port |
| `drivers/usb/musb/hc16xx.c` | SPDX GPL-2.0; changed by the port |
| `drivers/usb/musb/hc16xx_hsdma.c` | SPDX GPL-2.0; unchanged |
| `drivers/video/fbdev/hc16xx-fb/hcfb.c` | SPDX GPL-2.0-or-later; changed by the port |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/input-event-codes.h` | SPDX GPL-2.0-only WITH Linux-syscall-note; unchanged |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/input.h` | SPDX GPL-2.0-only; unchanged |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/kumsgq.h` | GPL notice in the file; unchanged |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/rc-proto.h` | SPDX GPL-2.0 WITH Linux-syscall-note; unchanged |

## 3. Files reviewed for replacement

| Private kernel path | Public tree | Provenance and scope |
|---|---|---|
| `arch/mips/hc16xx/Makefile` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `arch/mips/hc16xx/Platform` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `arch/mips/hc16xx/board.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `arch/mips/hc16xx/init.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `arch/mips/hc16xx/irq.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `arch/mips/hc16xx/prom.h` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `arch/mips/include/asm/mach-hc16xx/kernel-entry-init.h` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/Makefile` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/clk.h` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/clk_base.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/clk_composite.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/clk_divider.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/clk_gate.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/clk/hc16xx/clk_mux.c` | SPDX GPL-2.0-only | [platform](replacements/platform.md) |
| `drivers/video/fbdev/hc16xx-fb/hc16xx_fb_filter.c` | SPDX GPL-2.0-only | [fbfilter](replacements/fbfilter.md) |
| `drivers/video/fbdev/hc16xx-fb/hc16xx_fb_filter.h` | SPDX GPL-2.0-only | [fbfilter](replacements/fbfilter.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/amprpc.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/auddec.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/audsink.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/avevent.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/avsync.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/backlight.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/chipid.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/codec_id.h` | LGPL-2.1-or-later notice in the file | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/common.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/dis.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/dsc.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/dumpstack.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/dvpdevice.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/efuse.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/fb.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/ge.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/glock.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/gpio.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/hdmi_cec.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/hdmi_rx.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/hdmi_tx.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/i2c-master.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/i2c-slave.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/iocbase.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/jpeg_enc.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/kshm.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/lcd.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/lvds.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/mipi.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/mmz.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/ms9601.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/notifier.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/persistentmem-user.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/persistentmem.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pinmux.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pinmux/hc15xx_pinmux.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pinmux/hc16xx_pinmux.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pinpad.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pixfmt.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pq.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/pwm.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/ramdisk.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/sci.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/snd.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/spidev.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/standby.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/sys-blocking-notify.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/sysdata.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/tvdec.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/tvtype.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/usbhid.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/viddec.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/vidmp.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/vidsink.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/vindvp.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/virtuart.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |
| `drivers/video/fbdev/hc16xx-fb/hcuapi/watchdog.h` | SPDX GPL-2.0-only WITH Linux-syscall-note | [uapi](replacements/uapi.md) |

## 4. Written for this port

| File | Licence line |
|---|---|
| `arch/mips/include/asm/mach-hc16xx/kmalloc.h` | SPDX GPL-2.0 |
| `drivers/gpu/drm/tiny/hc16xx-drm.c` | SPDX GPL-2.0-or-later |
| `drivers/video/fbdev/hc16xx-fb/Kconfig` | no licence line |
| `drivers/video/fbdev/hc16xx-fb/Makefile` | no licence line |
| `drivers/video/fbdev/hc16xx-fb/compat/asm/fb.h` | no licence line |
| `drivers/video/fbdev/hc16xx-fb/compat/stdbool.h` | no licence line |
| `drivers/video/fbdev/hc16xx-fb/compat/stddef.h` | no licence line |
| `drivers/video/fbdev/hc16xx-fb/compat/stdint.h` | no licence line |
| `drivers/video/fbdev/hc16xx-fb/compat/string.h` | no licence line |

Added for the published tree only (the working tree keeps them outside the kernel):

- `arch/mips/boot/dts/hichip/vf320-1188-mem87.dts`
- `arch/mips/boot/dts/hichip/vf320-1188.dts`
- `arch/mips/boot/dts/hichip/vf320.dts`
- `arch/mips/configs/vf320_defconfig`
- `arch/mips/configs/vf320_hidps_defconfig`

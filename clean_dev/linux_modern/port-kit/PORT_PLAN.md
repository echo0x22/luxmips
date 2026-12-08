# HC16xx / D3100 (VF320) — Mainline Linux 7.x Forward-Port Plan

This is the historical bring-up plan. Current 7.4 sources, the safe `mem=71M`
profile, audio candidates and live observations are in [PROGRESS.md](PROGRESS.md).
Console address claims below were corrected against live UART0 evidence;
the original task estimates and other historical configuration discussion remain.

> **✅ STATUS UPDATE (2026-07-04).** The min-to-shell milestone this plan scopes is
> **reached**: the mainline **linux-next 7.2.0-rc1** kernel (build #49, branch
> `hc16xx-port`) **boots to a shell on the device** with a **writable f2fs rootfs** (UART0
> RX fixed via MCR=0x03; USB host bulk-OUT write-wedge fixed via forced PIO). The staging
> below is largely done; live status is tracked in **`PROGRESS.md`**.

## 1. Executive summary

The HiChip hc16xx / D3100 is a MIPS 74Kc (MIPS32r2, little-endian, o32 soft-float) projector SoC with an on-die AVP audio/video coprocessor. Vendor Linux is 4.4.186; the vendor has ALSO forward-ported the SoC to 5.12.4 (21 patches, `0001`..`0039`, in `patches/linux-5.12.4/`). This plan takes it the rest of the way to a MAINLINE 7.1/7.2 kernel.

Strategy in one line: **rebase from the vendor 5.12.4 port, not from 4.4.** The 5.12 tree is already 5.x-shaped (dma-direct, common-clk, irqdomain, TIMER_OF), so 5.12 -> 7.x is a fraction of the work of 4.4 -> 7.x.

## 2. Honest verdict — what boots today vs what is needed

**At the original bring-up, stock mainline lacked this SoC's support:** no `arch/mips/hc16xx`, `CONFIG_HICHIP_HC16XX`, or board clock/interrupt/timer providers. The recorded early failures were in `arch_mem_init`/`plat_time_init`: no machine parsed the vendor FDT, and `of_clk_init()` found no `cpu_clk` provider (`unable to get CPU clock`). The old UART1 earlycon example was an incorrect console assignment; use the verified `earlycon=uart8250,mmio,0x18818300,115200n8`.

**Minimum to reach a shell:**
- `arch/mips/hc16xx/` forward-ported (prom/board/init/cmdline/serial/time/irq + Platform + Makefile)
- `arch/mips/include/asm/mach-hc16xx/` headers (spaces.h, kernel-entry-init.h AVP/UHI handoff; dma-coherence.h must be REPLACED by DT `dma-ranges`)
- `drivers/clk/hc16xx/*` (provides `cpu_clk` — without it `plat_time_init` panics)
- irqchip: port `irq.c` -> `drivers/irqchip/irq-hc16xx.c` (`IRQCHIP_DECLARE(hichip,generic-intc)`)
- in-tree `IRQ_MIPS_CPU`, `CSRC_R4K`/`CEVT_R4K`, `SERIAL_8250` + earlycon
- the board DTB (memory, cpu-clk, sys-irq, uart, dma-ranges)
- the c-r4k DMA write-buffer drain quirk (vendor 0003)
- for a REAL root shell: MUSB host + USB mass-storage + EXT4/JBD2 (root is mipsel Debian ext4 on USB)

Until USB/MMC are validated, boot an **initramfs `/bin/sh`** to prove the arch/clk/intc/timer/uart port before touching storage.

## 3. Toolchain reality

Vendor toolchain: `mips-mti-linux-gnu-gcc 6.3.0` (Codescape 2018.09-02), binutils/ld 2.28 (2017), o32/n32/n64 multilib, default BIG-endian hard-float — little-endian soft-float (`mipsel-r2-soft`) is a multilib the kernel selects automatically from `CONFIG_CPU_LITTLE_ENDIAN` (`-EL`). ABI used: **o32, mips32r2, little-endian, soft-float.**

- **Usable for 6.x today**: GCC 6.3.0 + ld 2.28 clear the kernel hard-floor (GCC 5.1 / binutils 2.25) — validate the port on a 6.x LTS with this compiler.
- **Marginal for 7.x — RISK**: a 2016/2017-vintage toolchain; a future 7.x may raise the GCC floor and newer -Werror-clean warnings / r6-reloc handling can trip GCC 6 / ld 2.28. **Recommendation: for the 7.x target build a fresh `mipsel` o32 soft-float GCC 13/14 + binutils 2.4x with the same `-EL -mabi=32 -msoft-float -march=mips32r2`.** Keep GCC 6.3.0 only for the 6.x validation milestone.

## 4. Forward-port strategy — legacy board vs generic-DT

**Decision: keep it a legacy MIPS board (`arch/mips/hc16xx`); do NOT attempt a `generic`/multiplatform port.** Reasons:
- Board-specific `kernel_entry_setup` (kernel-entry-init.h) saves `fw_arg0-3`, enables a clock, **triggers the AVP coprocessor** (jump stub at 0xb8800280 -> AVP_ENTRY 0xa4f34000), and delivers the DTB via UHI (`fw_arg0=-2`, `fw_arg1=*0xb8800004`). Not expressible in the generic platform's fixed entry.
- `prom_soc_init` programs the CPU PLL and applies DT setbit/setreg pinmux before the console.
- The 5.12 port is already a legacy board; preserving that shape minimizes churn.

**Modernize within the legacy board** where mainline moved on:
- **IRQ**: drop the custom `arch_init_irq`; register the SoC intc as a real irqchip (`drivers/irqchip/irq-hc16xx.c`, `IRQCHIP_DECLARE`) so `of_irq_init` auto-probes it. Keep in-tree `IRQ_MIPS_CPU` as root. **Do NOT `select MIPS_GIC`** — it was selected-but-inert in the vendor tree (no gic node in the DT).
- **DMA**: the 4.4 `plat_map_dma_mem()`/`plat_dma_addr_to_phys()` shim (mask 0x1fffffff / +0x80000000 window) was removed upstream at the dma-direct switch. Express bus<->cpu as DT **`dma-ranges`** on the soc bus. For 128MB at phys 0 the mask is an identity no-op, so `dma-ranges = <0 0 0x08000000>`.
- **Timer**: CP0 R4K clocksource/clockevent is fully generic; only `cpu_clk` (or a direct `mips_hpt_frequency`) is needed. The SoC south-bridge-timer (`timer-hc16xx.c`) is entirely `#if 0` in the vendor tree — **leave it out**.

  The 2026-11-20 HDMI incident left the same kernel alive with stalled jiffies. The 32-bit 504 MHz CP0 Count wraps in 8.52 seconds. A trusted wall-time update followed by normal timer interrupts restored scheduler progress. The initiating event and the number of missed wraps remain unknown. [Timer state](../../../scratchpad/hdmi-20261120/clock-full.log) · [Recovery](../../../scratchpad/hdmi-20261120/clock-recovery.log)

  Southbridge **Timer0** provides a candidate independent reference for a future kernel. Factory loader code reads current seconds at physical `0x18818a0c` and milliseconds at `0x18818a0a`. The SDK reads seconds again to detect rollover; the millisecond field is 10 bits and valid values are 0–999. The RTOS enables Timer0 without an interrupt. Verify SYS `0x18800060` bits 28 and 23 are both clear and Timer0 CTRL `0x18818a08` bit 2 is set before sampling. In a future trial compare observed progression with host monotonic time during normal operation, HDMI open/close and a CP0 wrap. Use a bounded sec–ms–sec read. Keep the compare/IRQ registers and the loader's persistent Timer7 flag untouched. A passive board trial confirmed SYS_GATE0 `060c0f8e`, Timer0 CTRL `0004`, and 4.305 seconds of Timer0 advance over 4.296 seconds of host time across seven coherent samples. This establishes progression in the running kernel. Continuity during a stall or suspend remains unverified. The register map exposes no documented current sub-millisecond count in Timer0. [Board samples](../../../scratchpad/hdmi-20261120/timer0-readonly.log) A passive reference can distinguish a stalled clocksource from a stalled clockevent; recovering a missing Compare interrupt requires a working wakeup source. [Factory loader](../../../analysis/golden_reverse/decompiled/boot/functions/826e82dc.c) · [SDK time reads](../../../SDK-rtos/components/kernel/source/freertos/portable/GCC/MIPS32_HC16xx/port_timer.c) · [Clock gates](../../../docs/linux/reverse/PWM_FAN_LED_THERMAL.md)

- **Kconfig select list audit for 7.x**: `ARCH_REQUIRE_GPIOLIB` was removed years ago (use `GPIOLIB`/`GPIO_GENERIC`); re-check `DMA_MAYBE_COHERENT`/`DMA_NONCOHERENT`/`USE_OF`/`LIBFDT`/`COMMON_CLK`/`TIMER_OF`/`CLKSRC_MMIO` plumbing; the choice block context around line ~1069 will not apply cleanly.

## 5. Ordered task list (with effort estimates)

Effort in ideal engineer-days; starting reference is the 5.12 patch set.

**Stage 0 — Baseline (0.5 d)**  Clone stable, checkout the 7.x tag, wire toolchain PATH/CROSS_COMPILE, confirm a stock `malta_defconfig` cross-builds. Establish uImage packaging (readelf-entry + `-a 0x80000000` gzip mkimage).

**Stage 1 — Arch + board bring-up (3-5 d)**  Copy `arch/mips/hc16xx/` + `mach-hc16xx/` headers from SOURCE; regenerate patch 0001 (audited Kconfig stanza, Kbuild.platforms, clk/clocksource Makefile hooks). Replace dma-coherence.h with DT dma-ranges. Compile through `plat_mem_setup`. **Risk: med** (select list + spaces/entry asm).

**Stage 2 — irqchip (1-2 d)**  Move `irq.c` -> `drivers/irqchip/irq-hc16xx.c` with `IRQCHIP_DECLARE`; add irqchip Kconfig/Makefile entry (new patch). Verify IP2/IP3 chaining + the 96-irq domain (`hwirq>>5` bank, mbox bank2). **Risk: low-med.**

**Stage 3 — clocksource / time (0.5-1 d)**  Bring up `drivers/clk/hc16xx` so `cpu_clk` resolves; `plat_time_init` -> `mips_hpt_frequency = rate/2` (900MHz -> 450MHz). CP0 R4K is in-tree. **Risk: low.**

**Stage 4 — earlycon + runtime console (0.5 d)**  In-tree 8250 + `SERIAL_EARLYCON` + `8250_of`. The verified console is UART0 @0x18818300 (`ttyS0`); UART1 @0x18818600 is `ttyS1`, connected to the AC6955F companion. The initial inference from a disabled vendor DT node was wrong. *Milestone: initramfs `/bin/sh`.*

**Stage 5 — cache/DMA quirks (1-2 d)**  Rework vendor 0003 (the `__sync()` + uncached read of 0xa0000000 write-buffer drain) into 7.x `c-r4k.c`/`dma-noncoherent.c`. Re-verify need. DROP the icache-alias blast and the dma-default 74K post-flush (both red herrings per our own notes). **Risk: med** (the DMA hooks live in dma-noncoherent.c now, not the 4.4 r4k_dma_cache_* signatures).

**Stage 6 — USB MUSB (5-8 d, HIGHEST RISK)**  Rework the musb cluster (0008/0010/0013/0017/0022/0025/0034/0036/0038) against heavily-churned 7.x musb. Several are `#if 0`-outs of upstream correctness checks and MUST be re-derived, not copied. Needed for USB mass-storage root. **Risk: high.**

**Stage 7 — MMC/SDIO bcmdhd WiFi (3-5 d)**  Regenerate vendor 0028 (mmc core + sdio.c + dw_mmc + a new `mmc_host_ops` member) — biggest single item after musb; adding an ops member risks tree-wide initializer breakage. Plus 0033 Makefile glue. **Risk: high.** Deferrable — not needed for USB root.

**Stage 8 — NAND / flash IDs (0.5-1 d)**  Reformat vendor 0006/0035/0037 NAND-ID entries to the 7.x `nand_flash_dev` full-ID layout + `NAND_ECC_INFO()`. Data-only but the struct changed. **Risk: med.**

**Stage 9 — pinctrl (1-2 d)**  Rework vendor 0002 (it DELETES upstream pinctrl error-unwind). Push the failure-tolerance into the SoC pinctrl driver instead of deleting core.c/pinmux.c paths. **Risk: high.**

**Stage 10 — 8250 TX-hang (1-2 d)**  Regenerate vendor 0004 against 7.x `8250_port.c`. The x_char / xmit->buf change is arguably a bug — re-derive, do not copy. **Risk: high.**

**Stage 11 — hcdrivers overlay + display (open-ended, weeks)**  The ~30-subdir `drivers/hcdrivers/` overlay (fbdev, ge, mmz, kshm, avp-proxy, i2c, gpio, pwm, rtc, watchdog, ...) is out-of-tree SoC code. Wire it (vendor 0007) and port per-subsystem as needed. Display/AVP is a separate project.

**Rough totals**: min-to-shell (Stages 0-5) ~ **7-12 days**; USB-root Debian (through Stage 6) ~ **12-20 days**; full feature parity (through Stage 11) ~ months.

## 6. Where OUR patches slot in

Our Debian-on-USB work is mostly **config, bootargs, and one dcache nicety** — very little survives as kernel source on 7.x:

- **Config fragment `hc16xx_debian_extra.config`** (Stage 4/6): `EXT4_FS`, `JBD2`, `CRYPTO_CRC32C`, `LIBCRC32C`, `CRC32`/`CRC16` (ext4 metadata_csum), and `SWAP`/`ZRAM`/`ZSMALLOC` + `LZO` (zram swap for the ~68MB usable RAM). All plain Kconfig on 7.x. **`CONFIG_LBDAF` is GONE from mainline — do not carry it**; keep the userspace `mkfs.ext4 -O ^huge_file` image note instead. `EXT4_USE_FOR_EXT23` is cosmetic; drop.
- **Bootargs / DTS chosen**: `mem=76M` is the load-bearing one — the corruption bug we chased was ultimately **the bootloader RAM window, not dcache/DMA**. Encode it in the memory node + reserved-memory and keep `mem=76M` in bootargs.
- **ext4 readpage `flush_dcache_page` (patch 0022, ours)**: on 7.x the ext4 buffered-read path is generic iomap/folio readahead which already does `flush_dcache_folio`. **Likely DROP** — re-verify against the 7.x completion path. It was a correctness nicety, never the decisive fix.
- **DROP outright** (all red herrings per our own memory): the c-r4k **icache-alias blast**, the `cpu_has_ic_aliases` macro (already upstream), and the `dma-default.c` 74K `cpu_needs_post_dma_flush` add (`dma-default.c` was removed; it would live in `dma-noncoherent.c` if ever needed).
- **`traps.c do_ri` (ours)**: truncated in the recovered set — re-examine before porting; treat as unverified.

## 7. Known discrepancies (honesty notes)

1. **uImage load address**: brief says 0x80001000; the SHIPPED vendor uImages use `-a 0x80000000` with the ELF **entry from `readelf` (varies per build**, e.g. 0x804593c0), NOT a fixed 0x80001000. 0x80001000 is `kernel_entry` (`_text+0x1000`), not the mkimage load. **Use 0x80000000 + readelf-entry.**
2. **Console base**: live console is UART0 @0x18818300 (`ttyS0`); UART1 @0x18818600 (`ttyS1`) serves the companion. A vendor DT status property does not override that physical observation.
3. **`mips, cpu-interrupt-controller`**: the vendor DTS has an embedded space; mainline is `mips,cpu-interrupt-controller`. Fix on port.
4. **CPU compatible**: vendor DTS uses `MIPS 74Kc`; mainline idiom is `mti,mips74Kc`.
5. **MIPS_GIC**: selected-but-inert in vendor Kconfig (no gic node). Do not select on 7.x.

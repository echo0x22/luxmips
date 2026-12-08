# HC16xx platform and clocks

These 14 replacements target MIPS32 little-endian Linux. The new platform code uses the released VF320 device trees, the MIPS boot interface and the port's register and boot documentation. The implementer inspected the prior HiChip implementations and the forward-port changes to identify observable behaviour. These are source-inspected reimplementations. No independently licensed exact HiChip implementation was established. The new files carry GPL-2.0-only.

| Kernel paths | Implementation and compatibility |
|---|---|
| arch/mips/hc16xx/{Makefile,Platform,prom.h} | Kbuild.platforms already selects the directory. Retain object and initcall order, the machine include search path, the sign-extended KSEG0 load address and PROM interface. |
| arch/mips/include/asm/mach-hc16xx/kernel-entry-init.h | Stack-free entry. Enable the DDR window, preserve the loader arguments on an existing SCPU acknowledgement, otherwise pass the scratch DT pointer through MIPS UHI. Install the four-word SCPU reset vector and release the SCPU, with one reset/release retry. The wait loops leave the argument registers intact. |
| arch/mips/hc16xx/board.c | Two separate flat-tree passes apply bit updates before whole-register writes. Install the exception-vector page, watchdog restart, halt/power-off hooks, uncached write synchronisation, byte-wide UART pad mux and late UART receiver setup. |
| arch/mips/hc16xx/init.c | Early CPU clock switch. Arm the 50 ms watchdog, optionally program the digital PLL, select the source, set digital PLL routing for index seven, latch the new select, disarm the watchdog. Missing settings preserve the loader state. |
| arch/mips/hc16xx/irq.c | Linux MIPS CPU irqchip and linear OF IRQ domain. Timer IP7 takes precedence over IP2 through IP6, which are selected lowest-first. Drain all enabled pending bits on both parent pins, including the aggregate low-byte mailbox indication on hardware line 66. |
| drivers/clk/hc16xx/{Makefile,clk.h,clk_base.c} | Early CCF providers with a shared register lock, phandle lookup and clkdev name aliases including cpu_clk. Strap parent readback and selection use distinct MMIO resources, the trigger bit, posted-write readback and 200 µs settling. |
| drivers/clk/hc16xx/{clk_gate.c,clk_divider.c} | Reuse Linux CCF gate and table-divider hardware implementations. Active-low gates use dense DT output indices in order of ascending set bits, with per-bit ignore-unused. Divider tables pair val and div entries and have a zero terminator. |
| drivers/clk/hc16xx/{clk_mux.c,clk_composite.c} | Implement the optional DT bindings using the upstream CCF mux and composite. Both compile independently on this kernel. The default Kbuild includes base, divider and gate. The legacy composite has control/name/provider on the container and fields/parents on its child. |

## Sources

The kernel base is torvalds/linux commit `23c62304dde29abe92013d85910d03a77dada35d`. Unmodified GPL kernel components implement generic gates, dividers, muxes, composite clocks and the MIPS CPU interrupt controller. The replacements call their public kernel interfaces. The released R36SX project describes consuming the same HiChip BSP through a Buildroot hook. That distribution chain did not provide an independent licensed implementation for these files. [R36SX build architecture](https://github.com/ozkaoz/r36sx-hclinux/blob/main/docs/ARCHITECTURE.md)

- Linux CCF concepts and interfaces. [Common Clock Framework](https://docs.kernel.org/driver-api/clk.html)
- Linux providers. [clk-provider.h](https://github.com/torvalds/linux/blob/23c62304dde29abe92013d85910d03a77dada35d/include/linux/clk-provider.h)
- The released `arch/mips/boot/dts/hichip/{vf320,vf320-1188}.dts` describes clock parents, gate banks, interrupt resources, CPU select and PLL settings.
- Port hardware records include `docs/soc/system.md` (system registers, clock selection and SCPU reset vector), `docs/soc/software.md` (DT setup tuples), `docs/linux/OVERCLOCK_2026-11-16.md` and the UART port records.

## Verification

GCC 14.3 cross-built the platform objects, the PROM consumers, MIPS kernel entry, and all five clock providers with W=1 under both vf320_defconfig and vf320_hidps_defconfig. The default clock archive contains exactly base, divider and gate. The standard Kbuild load address is 0xffffffff80000000.

A MIPS instruction emulator compared 206 baseline/replacement cases against the same modeled MMIO, DT inputs and Linux callbacks. Coverage includes three SCPU boot paths, fifteen CPU clock/PLL settings, all 64 combinations of the six hardware CPU IRQ pins, five multi-bank cascade cases, mask/unmask on all 96 hardware line indices, eight strap parent selections, board setup and UART register transactions, clock lookup and clock registrations. Both audio gate banks use the actual released DT names and masks. The mux comparison uses the baseline with the removed CLK_IS_BASIC marker defined to zero in the test compile. The replacement compiles directly. Neither board DT uses the optional mux or composite provider.

Malformed inputs and error paths have deliberate differences. For example, the new divider rejects inconsistent tables, the early selector writes only defined source indices 0 through 7, and a pending interrupt with no Linux mapping does not dispatch IRQ zero. No valid board parameter or IRQ event in the recorded comparisons diverged. MMIO timing, physical interrupt delivery and boot with the replacement on VF320 hardware remain unverified.

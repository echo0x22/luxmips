// SPDX-License-Identifier: GPL-2.0-only
/* Early CPU clock selection, before CCF or the watchdog driver is available. */
#include <linux/bitfield.h>
#include <linux/export.h>
#include <linux/io.h>
#include <linux/libfdt.h>
#include <linux/of_fdt.h>
#include <asm/addrspace.h>
#include "prom.h"

static u32 cpu_setting(int node, const char *property)
{
	const fdt32_t *cell;
	int bytes;

	cell = fdt_getprop(initial_boot_params, node, property, &bytes);
	return cell && bytes >= sizeof(*cell) ? fdt32_to_cpu(*cell) : U32_MAX;
}

static void replace_bits(void __iomem *reg, u32 mask, u32 value)
{
	writel((readl(reg) & ~mask) | (mask & value), reg);
}

void hc16xx_set_cpu_clk(void)
{
	void __iomem *sys = (void __iomem *)CKSEG1ADDR(0x18800000);
	void __iomem *watchdog = (void __iomem *)CKSEG1ADDR(0x18818500);
	int cpu = fdt_path_offset(initial_boot_params, "/cpus/cpu@0");
	u32 mhz, source;

	if (cpu < 0)
		return;
	mhz = cpu_setting(cpu, "mcpu-dig-pll-clk");
	source = cpu_setting(cpu, "clock");
	if (mhz == U32_MAX && source == U32_MAX)
		return;

	/* Reset on a stalled clock transition. 24 MHz / 128 for 50 ms. */
	writel(0, watchdog + 4);
	writel(U32_MAX - 9375, watchdog);
	writel(0x26, watchdog + 4);
	if (mhz != U32_MAX) {
		u32 divider = (10 * mhz - 24) / 24;

		replace_bits(sys + 0x380, GENMASK(31, 16),
			     (BIT(15) | divider) << 16);
	}
	if (source <= 7) {
		replace_bits(sys + 0x74, GENMASK(10, 8), source << 8);
		if (source == 7)
			replace_bits(sys + 0x7c, BIT(7), BIT(7));
		replace_bits(sys + 0x74, BIT(22), BIT(22));
	}
	writel(0, watchdog + 4);
}
EXPORT_SYMBOL(hc16xx_set_cpu_clk);

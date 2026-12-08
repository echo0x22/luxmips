// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/io.h>
#include <linux/memblock.h>
#include <linux/of.h>
#include <linux/of_fdt.h>
#include <linux/reboot.h>
#include <linux/serial_reg.h>
#include <asm/addrspace.h>
#include <asm/mipsregs.h>
#include <asm/reboot.h>
#include <asm/sections.h>
#include <asm/setup.h>
#include <asm/traps.h>
#include "prom.h"

enum setup_kind { SET_BIT, SET_WORD };

static void __iomem *uncached(u32 phys)
{
	return (void __iomem *)CKSEG1ADDR(phys);
}

/* The binding uses ROOT address and size cells, including for bit numbers. */
static int __init apply_setup(unsigned long node, const char *name, int depth,
			      void *arg)
{
	enum setup_kind kind = *(enum setup_kind *)arg;
	const char *type = of_get_flat_dt_prop(node, "device_type", NULL);
	const char *status = of_get_flat_dt_prop(node, "status", NULL);
	const char *binding = kind == SET_BIT ? "hichip,platform-setup-setbit" :
					       "hichip,platform-setup-setreg";
	int ac = dt_root_addr_cells, sc = dt_root_size_cells;
	int stride = ac + (kind == SET_BIT ? 2 : 1) * sc;
	const __be32 *cells;
	int bytes;

	if ((status && !strcmp(status, "disabled")) || (!type && depth != 1) ||
	    strcmp(type ? type : name, binding) || ac < 1 || sc < 1)
		return 0;

	cells = of_get_flat_dt_prop(node, kind == SET_BIT ? "reg_bit" : "reg_value",
				    &bytes);
	for (; cells && bytes >= stride * sizeof(*cells);
	     cells += stride, bytes -= stride * sizeof(*cells)) {
		u64 address = of_read_number(cells, ac);
		u64 field = of_read_number(cells + ac, sc);
		void __iomem *reg = uncached(address);

		if (kind == SET_WORD) {
			if (address)
				writel((u32)field, reg);
		} else if (field < 32) {
			u64 state = of_read_number(cells + ac + sc, sc);
			u32 bit = BIT(field);

			if (state == 1)
				writel(readl(reg) | bit, reg);
			else if (!state)
				writel(readl(reg) & ~bit, reg);
		}
	}
	return 0;
}

static void restart_soc(char *command)
{
	void __iomem *wdt = uncached(0x18818500);

	local_irq_disable();
	writel(U32_MAX - 5, wdt);
	writel(0x26, wdt + 4);
}

static void halt_soc(void)
{
	local_irq_disable();
}

static void __init install_vectors(void)
{
	void *page = memblock_alloc_low(SZ_4K, PAGE_SIZE);

	if (!page)
		panic("HC16xx exception vector allocation failed");
	/* memblock_alloc_low returns zeroed memory. */
	ebase = (unsigned long)page;
	write_c0_ebase(ebase);
}

unsigned int cache_patch_read;

unsigned int noinline write_sync(void)
{
	u32 value;

	if (WARN_ON_ONCE(!cache_patch_read))
		return 0;
	asm volatile("sync" ::: "memory");
	value = READ_ONCE(*(u32 *)(unsigned long)cache_patch_read);
	asm volatile("sync" ::: "memory");
	return value;
}

void __init prom_soc_init(void)
{
	enum setup_kind kind = SET_BIT;

	of_scan_flat_dt(apply_setup, &kind);
	kind = SET_WORD;
	of_scan_flat_dt(apply_setup, &kind);
	/* T22 and T23 have distinct byte-wide pad selectors. */
	writeb(4, uncached(0x18800576));
	writeb(4, uncached(0x18800577));
	_machine_restart = restart_soc;
	_machine_halt = halt_soc;
	register_platform_power_off(halt_soc);
	board_ebase_setup = install_vectors;
	cache_patch_read = CKSEG1ADDR(_stext);
	hc16xx_set_cpu_clk();
}

static int __init enable_console_rx(void)
{
	void __iomem *uart = uncached(0x18818300);

	writeb(0x13, uart + UART_LCR);
	writeb(UART_FCR_ENABLE_FIFO | UART_FCR_CLEAR_RCVR | UART_FCR_CLEAR_XMIT |
	       UART_FCR_TRIGGER_14, uart + UART_FCR);
	writeb(UART_MCR_DTR | UART_MCR_RTS, uart + UART_MCR);
	pr_info("hc16xx uart0: RX enabled (MCR=%02x, RTS+FIFO)\n",
		readb(uart + UART_MCR));
	return 0;
}
late_initcall(enable_console_rx);

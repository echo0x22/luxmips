/*************************************************************
* This program is free software; you can redistribute it and/or
* modify it under the terms of the GNU General Public License
* as published by the Free Software Foundation; either version
* 2 of the License, or (at your option) any later version.
*
*************************************************************/
#include <linux/types.h>
#include <linux/init.h>
#include <linux/cpu.h>
#include <linux/clk.h>
#include <linux/version.h>
#include <asm/time.h>
#include <linux/clk-provider.h>
#include <linux/clocksource.h>

void __init plat_time_init(void)
{
	struct clk *clk;

	of_clk_init(NULL);
	clk = clk_get_sys(NULL, "cpu_clk");
	if (IS_ERR(clk))
		panic("unable to get CPU clock, err=%ld", PTR_ERR(clk));
	pr_info("CPU Clock: %ldMHz\n", clk_get_rate(clk) / 1000000);
	mips_hpt_frequency = clk_get_rate(clk) / 2;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4,12,0)
	timer_probe();
#else
	clocksource_probe();
#endif
}

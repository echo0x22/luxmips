/*********************************************************************
* This program is free software; you can redistribute it and/or
* modify it under the terms of the GNU General Public License
* as published by the Free Software Foundation; either version
* 2 of the License, or (at your option) any later version.
**********************************************************************/
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/kernel.h>
#include <asm/addrspace.h>
#include <asm/bootinfo.h>
#include <asm/prom.h>
#include <linux/memblock.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/of_fdt.h>
#include <linux/version.h>
#include "prom.h"

#if LINUX_VERSION_CODE < KERNEL_VERSION(5,11,0)
#ifdef CONFIG_USE_OF
#include <linux/libfdt.h>
#include <linux/of_fdt.h>

extern char __appended_dtb[];

static inline void *get_fdt(void)
{
	if (IS_ENABLED(CONFIG_MIPS_RAW_APPENDED_DTB) ||
	    IS_ENABLED(CONFIG_MIPS_ELF_APPENDED_DTB))
		if (fdt_magic(&__appended_dtb) == FDT_MAGIC)
			return &__appended_dtb;

	if (fw_arg0 == -2) /* UHI interface */
		return (void *)fw_arg1;

	if (IS_ENABLED(CONFIG_BUILTIN_DTB))
		if (&__dtb_start != &__dtb_end)
			return &__dtb_start;

	return NULL;
}
#endif
#endif

const char *get_system_type(void)
{
	return "Hichip HC16xx Board";
}

void __init prom_init(void)
{
	void *dtb;

	dtb = get_fdt();
	if (!dtb) {
		pr_err("hc16xx: no DTB found.\n");
		return;
	}

	initial_boot_params = dtb;

	mips_machtype = 0;
	prom_init_cmdline();
	__dt_setup_arch(dtb);
	prom_soc_init();
}

void __init device_tree_init(void)
{
	if (!initial_boot_params)
		return;

	unflatten_and_copy_device_tree();
}

static int __init hc16xx_plat_of_setup(void)
{
	if (!of_have_populated_dt())
		panic("device tree not present");

	/* 7.x: of_default_bus_match_table is no longer exported — the default
	 * populate helper uses it internally. */
	of_platform_default_populate(NULL, NULL, NULL);

	return 0;
}

void __init plat_mem_setup(void)
{
}

void __init prom_free_prom_memory(void)
{
}

arch_initcall(hc16xx_plat_of_setup);

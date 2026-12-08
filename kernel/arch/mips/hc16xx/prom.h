/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HC16XX_BOOT_H
#define HC16XX_BOOT_H

#include <linux/init.h>

void __init prom_init_cmdline(void);
void __init prom_soc_init(void);
void hc16xx_set_cpu_clk(void);
unsigned int write_sync(void);

#endif

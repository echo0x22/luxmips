/*
 * Carsten Langgaard, carstenl@mips.com
 * Copyright (C) 1999,2000 MIPS Technologies, Inc.	All rights reserved.
 *
 * This program is free software; you can distribute it and/or modify it
 * under the terms of the GNU General Public License (Version 2) as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 59 Temple Place - Suite 330, Boston MA 02111-1307, USA.
 *
 * Kernel command line creation using the prom monitor (YAMON) argc/argv.
 */
#include <linux/init.h>
#include <linux/string.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/kernel.h>
#include <asm/addrspace.h>
#include <asm/bootinfo.h>
#include <linux/memblock.h>
#include "prom.h"

#define prom_argv_cp(index) ((char *)(long)prom_argv[(index)])

void  __init prom_init_cmdline(void)
{
	char *cp;
	int actr;
	int prom_argc;
	char **prom_argv;
	char **prom_envp;

	if (fw_arg0 >= CKSEG0 || fw_arg1 < CKSEG0 ||
		fw_arg3 != 0 || fw_arg2 < CKSEG0) {
		prom_argc = 0;
		prom_argv = prom_envp = NULL;
	} else {
		prom_argc = (int) fw_arg0;
		prom_argv = (char **) fw_arg1;
		prom_envp = (char **) fw_arg2;
	}
	/* init arcs_cmdline */
	arcs_cmdline[0] = 0;

	actr = 1; /* Always ignore argv[0] */
	cp = &(arcs_cmdline[0]);
	while (actr < prom_argc) {
		strcpy(cp, prom_argv_cp(actr));
		cp += strlen(prom_argv_cp(actr));
		*cp++ = ' ';
		actr++;
	}
	if (cp != &(arcs_cmdline[0])) {
		/* get rid of trailing space */
		--cp;
		*cp = '\0';
	}
}



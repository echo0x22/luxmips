/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "../hdmirx_core.h"

struct hdmirx {
	unsigned char *sys;
	u32 ddr_before[2], ddr_applied[2], ddr_after[2];
	unsigned int ddr_uses;
	bool ddr_active, ddr_apply_ok, ddr_restore_ok, ddr_vf320, direct1080;
};

static const u32 before[] = { 0x6b83becf, 0x10ffff10 };
static const u32 factory[] = { 0x4b83b2cf, 0x10ff2010 };
static u32 regs[0x2000 / 4];
static struct hdmirx rx;
static int irq, write_count, ignored_offset;
static unsigned int write_order[8];
static bool ddr1080, smp;
static const char *compatible, *model;

#define READ_ONCE(value) (value)
#define IS_ENABLED(option) (smp)
#define of_root NULL
#define local_irq_save(flags) do { (flags) = irq; assert(!irq); irq = 1; } while (0)
#define local_irq_restore(flags) do { assert(irq); irq = (flags); } while (0)

static int of_property_match_string(void *root, const char *property, const char *value)
{
	assert(root == NULL);
	if (!strcmp(property, "compatible"))
		return strcmp(compatible, value) ? -1 : 0;
	assert(!strcmp(property, "model"));
	return strcmp(model, value) ? -1 : 0;
}

static int reg_offset(void *p)
{
	ptrdiff_t off = (unsigned char *)p - (unsigned char *)regs;
	assert(irq && (off == SYS_DDR_PRI0 || off == SYS_DDR_PRI1));
	return (int)off;
}

static u32 readl(void *p)
{
	reg_offset(p);
	return *(u32 *)p;
}

static void writel(u32 value, void *p)
{
	int off = reg_offset(p);
	u32 mask = off == SYS_DDR_PRI0 ? 0x20000c00u : 0xff00u;

	assert(((*(u32 *)p ^ value) & ~mask) == 0);
	assert(write_count < (int)(sizeof(write_order) / sizeof(write_order[0])));
	write_order[write_count++] = off;
	if (off != ignored_offset)
		*(u32 *)p = value;
}

#include "receiver-ddr.inc"

static void reset_fixture(void)
{
	rx = (struct hdmirx){ .sys = (unsigned char *)regs, .ddr_vf320 = true, .direct1080 = true };
	regs[SYS_DDR_PRI0 / 4] = before[0];
	regs[SYS_DDR_PRI1 / 4] = before[1];
	irq = write_count = 0;
	ignored_offset = -1;
	ddr1080 = true;
}

static void check_scope(void)
{
	struct hrx_vin_cfg vc = { .width = 1920, .height = 1080, .cfmt = 0 };

	compatible = "hichip,hc16xx-d3100";
	model = "Hichip HC16xx D3100 (VF320)";
	assert(supports_board());
	smp = true;
	assert(!supports_board());
	smp = false;
	model = "other model";
	assert(!supports_board());
	model = "Hichip HC16xx D3100 (VF320)";
	compatible = "other SoC";
	assert(!supports_board());

	assert(applies(&rx, true, vc, 148500));
	assert(!applies(&rx, false, vc, 148500));
	assert(!applies(&rx, true, vc, 74250));
	ddr1080 = false;
	assert(!applies(&rx, true, vc, 148500));
	ddr1080 = true;
	rx.direct1080 = false;
	assert(!applies(&rx, true, vc, 148500));
	rx.direct1080 = true;
	rx.ddr_vf320 = false;
	assert(!applies(&rx, true, vc, 148500));
	rx.ddr_vf320 = true;
	for (vc.cfmt = 1; vc.cfmt <= 3; vc.cfmt++)
		assert(!applies(&rx, true, vc, 148500));
	vc.cfmt = 0;
	vc.width = 1280;
	assert(!applies(&rx, true, vc, 148500));
	vc.width = 1920;
	vc.height = 720;
	assert(!applies(&rx, true, vc, 148500));
	assert(write_count == 0);
}

static void check_restore(void)
{
	bool leased = true;

	assert(vin_ddr_scope(&rx, true));
	assert(!irq && rx.ddr_active && rx.ddr_apply_ok && rx.ddr_uses == 1);
	assert(!memcmp(rx.ddr_applied, factory, sizeof(factory)));
	assert(!memcmp(rx.ddr_before, before, sizeof(before)));
	assert(idle_stop(&rx, &leased) == 0 && leased && write_count == 2);
	ddr1080 = false;
	assert(idle_stop(&rx, &leased) == 0 && !leased && write_count == 4);
	assert(!irq && !rx.ddr_active && rx.ddr_restore_ok);
	assert(!memcmp(rx.ddr_after, before, sizeof(before)));
	assert(write_order[0] == SYS_DDR_PRI0 && write_order[1] == SYS_DDR_PRI1);
	assert(write_order[2] == SYS_DDR_PRI1 && write_order[3] == SYS_DDR_PRI0);
	ddr1080 = true;
	assert(idle_stop(&rx, &leased) == 0 && !leased && write_count == 4);

	reset_fixture();
	assert(vin_ddr_scope(&rx, true));
	regs[SYS_DDR_PRI0 / 4] ^= 1u << 18;
	regs[SYS_DDR_PRI1 / 4] ^= 1u << 24;
	assert(vin_ddr_scope(&rx, false));
	assert(rx.ddr_after[0] == (before[0] ^ (1u << 18)));
	assert(rx.ddr_after[1] == (before[1] ^ (1u << 24)));
}

static void check_failed_readback(void)
{
	bool leased = true;

	reset_fixture();
	ignored_offset = SYS_DDR_PRI1;
	assert(!vin_ddr_scope(&rx, true) && !rx.ddr_apply_ok);
	assert(vin_ddr_scope(&rx, false) && rx.ddr_restore_ok);
	assert(!memcmp(rx.ddr_after, before, sizeof(before)));

	reset_fixture();
	assert(vin_ddr_scope(&rx, true));
	ignored_offset = SYS_DDR_PRI0;
	ddr1080 = false;
	assert(idle_stop(&rx, &leased) == -EIO && leased && !rx.ddr_restore_ok);
	assert(rx.ddr_after[1] == before[1]);
	ignored_offset = -1;
	assert(vin_ddr_scope(&rx, false) && rx.ddr_restore_ok);
	assert(!memcmp(rx.ddr_after, before, sizeof(before)));
}

int main(void)
{
	reset_fixture();
	check_scope();
	check_restore();
	check_failed_readback();
	puts("PASS VF320 RGB 1080 DDR admission, masked writes, idle opt-out and rollback");
}

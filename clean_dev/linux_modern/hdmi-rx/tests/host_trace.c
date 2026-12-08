// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host replay of hdmirx_core against the register model used for the vendor emulation
 * (tests/run_vendor.py, tests/emu_hrx.py): source present, TMDS clock, PLL and channel
 * locked, AVI received, fixed mode-detect values. Prints the MMIO trace in the vendor trace
 * format ("W4 18810ff4 00000001") so tests/compare.py can diff the two.
 *   host_trace 720p60|1080p60 > ours.txt
 *   host_trace 720p60 unplug|unlock|mode|stop|busy|frame [refclk=0] [tmds=0|1] > ours.txt
 * The scenarios follow run_vendor.py --scenario: after the connect the VIN runs, then the
 * driver's teardown (hrx_vin_quiesce as hdmirx_main.c calls it, hrx_stop for "stop"), a busy
 * VIN while it is opened, or buffer writes with +5V present and then gone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "../hdmirx_core.h"

#define NREG 0x40000
static u32 mem[NREG];		/* word-indexed model of 0x18800000..0x188fffff */
static unsigned long long now_us;
struct mode { const char *name; u32 ht, hofs, hact, vt, vofs, vact, vic, cnt; };
static const struct mode modes[] = {
	{ "1080p60", 2200, 192, 1920, 1125, 41, 1080, 16, 80 },
	{ "720p60", 1650, 260, 1280, 750, 25, 720, 4, 160 },
};
static const struct mode *m;
/* +5V, TMDS clock, PLL parked on its reference, PHY clock once parked, VIN busy */
static int present = 1, tmds = 1, parked, refclk = 1, busy;

static u32 *slot(u32 pa)
{
	if (pa < 0x18800000u || pa >= 0x18900000u) {
		fprintf(stderr, "bad address %08x\n", pa);
		exit(2);
	}
	return &mem[(pa - 0x18800000u) >> 2];
}

static u32 model(u32 wa, u32 cur)
{
	switch (wa) {
	case 0x18800350: return present ? cur | (1u << 21) : cur & ~(1u << 21);
	case 0x18810030: case 0x18810418: case 0x188100fc: return cur | 1;
	case 0x18814000: return tmds || (parked && refclk) ? cur | 2 : cur & ~2u;
	case 0x188140b4: return cur | (1u << 9) | (1u << 25);
	case 0x188140b8: return cur | (1u << 9);
	case 0x18814054: return (8u << 28) | (cur & 0x0fff0000) | m->cnt;
	case 0x1881014c: return (m->ht << 16) | m->hofs;
	case 0x18810150: return m->hact;
	case 0x18810164: return m->vofs;
	case 0x18810168: return m->vact;
	case 0x18810170: return m->vt;
	case 0x18810180: return 7;
	case 0x18810360: return cur | (1u << 18);
	case 0x18810f80: return cur | (1u << 18);
	case 0x188103a4: return m->vic << 24;
	case 0x188103a0: return 0x000d0002;
	case 0x18862008: return busy ? cur | (1u << 31) : cur;
	}
	return cur;
}

static u32 h_rd(void *c, u32 pa)
{
	u32 v = model(pa & ~3u, *slot(pa & ~3u));

	(void)c;
	printf("R4 %08x %08x\n", pa, v);
	return v;
}

static u16 h_rd16(void *c, u32 pa)
{
	u32 v = model(pa & ~3u, *slot(pa & ~3u));
	u16 r = (u16)(v >> ((pa & 2) * 8));

	(void)c;
	printf("R2 %08x %08x\n", pa, r);
	return r;
}

static void store(u32 pa, u32 v)
{
	printf("W4 %08x %08x\n", pa, v);
	*slot(pa) = v;
	if (pa == 0x18814030)
		parked = v == PHY_PLL30_REFCLK;
}

static void h_wr(void *c, u32 pa, u32 v)
{
	(void)c;
	if (pa == HRX_SYS + 0x080 || pa == HRX_SYS + SYS_RESET) {
		fprintf(stderr, "SYS reset word %08x written outside ops->sys_rmw\n", pa);
		exit(3);
	}
	store(pa, v);
}

static void h_wr8(void *c, u32 pa, u8 v)
{
	u32 *s = slot(pa & ~3u), sh = (pa & 3) * 8;

	(void)c;
	printf("W1 %08x %08x\n", pa, v);
	*s = (*s & ~(0xffu << sh)) | ((u32)v << sh);
}

/* the kernel module takes a spinlock around this; here it only has to read and write once */
static void h_sys_rmw(void *c, u32 pa, u32 clr, u32 set)
{
	store(pa, (h_rd(c, pa) & ~clr) | set);
}

static void h_delay(void *c, unsigned int us) { (void)c; now_us += us; printf("D %u\n", us); }
static int h_cancel(void *c) { (void)c; return 0; }
static void h_log(void *c, const char *msg, u32 a, u32 b)
{
	(void)c;
	printf("# ");
	printf(msg, a, b);
	printf("\n");
}

static const struct hrx_ops ops = { h_rd, h_rd16, h_wr, h_wr8, h_delay, h_cancel, h_log, h_sys_rmw };

#define VIN_Y0	0x05800000u	/* buf_phys of the module */

int main(int argc, char **argv)
{
	const char *scn = argc > 2 ? argv[2] : "none";
	struct hrx h;
	struct hrx_vin_cfg vc;
	u32 plane;
	int r, i, want_tmds = -1;

	m = &modes[argc > 1 && !strcmp(argv[1], "1080p60") ? 0 : 1];
	for (i = 3; i < argc; i++) {
		if (!strncmp(argv[i], "refclk=", 7))
			refclk = atoi(argv[i] + 7);
		else if (!strncmp(argv[i], "tmds=", 5))
			want_tmds = atoi(argv[i] + 5);	/* from the teardown on, as run_vendor.py */
	}
	busy = !strcmp(scn, "busy");
	hrx_init(&h, &ops, NULL);
	printf("# ---- open\n");
	hrx_ctrl_open(&h);
	printf("# ---- start\n");
	hrx_start(&h, 1);
	printf("# ---- acquire\n");
	r = hrx_acquire(&h, 3);
	printf("# acquire -> %d clk %d factor %d eq %d\n", r, h.phy_clk, h.phy_factor, h.eq_profile);
	printf("# ---- measure\n");
	r = hrx_measure(&h);
	printf("# measure -> %d htot %u hsync %u hofs %u hact %u vtot %u vsync %u vofs %u vact %u fps %u.%03u\n",
	       r, h.t.htot, h.t.hsync, h.t.hofs, h.t.hact, h.t.vtot, h.t.vsync, h.t.vofs, h.t.vact,
	       h.t.fps_milli / 1000, h.t.fps_milli % 1000);
	printf("# ---- vin\n");
	vc.width = h.t.hact;
	vc.height = h.t.vact;
	vc.cfmt = 0;
	vc.out420 = 0;
	hrx_vin_setup(&h, &vc);
	plane = hrx_vin_plane_size(vc.width, vc.height);
	if (strcmp(scn, "none") && strcmp(scn, "busy")) {
		printf("# ---- vin start\n");
		if (hrx_vin_set_buffer(&h, VIN_Y0, VIN_Y0 + plane) != HRX_OK)
			return 1;
		hrx_vin_enable(&h, 1);
	}
	hrx_arm(&h);
	if (!strcmp(scn, "none") || !strcmp(scn, "busy")) {
		printf("# total delay %llu us\n", now_us);
		return 0;
	}
	if (!strcmp(scn, "unplug")) {
		present = 0;
		tmds = 0;
	} else if (!strcmp(scn, "unlock")) {
		tmds = 0;
	}
	if (want_tmds >= 0)
		tmds = want_tmds;
	printf("# ---- SCENARIO %s refclk=%d tmds=%d\n", scn, refclk, tmds);
	if (!strcmp(scn, "frame")) {
		printf("# ---- buffer, +5V present\n");
		r = hrx_vin_set_buffer(&h, VIN_Y0 + 0x400000, VIN_Y0 + 0x400000 + plane);
		printf("# set_buffer -> %d\n", r);
		present = 0;
		printf("# ---- buffer, +5V absent\n");
		r = hrx_vin_set_buffer(&h, VIN_Y0, VIN_Y0 + plane);
		printf("# set_buffer -> %d\n", r);
	} else if (!strcmp(scn, "stop")) {
		hrx_stop(&h);
	} else {
		r = hrx_vin_quiesce(&h, 0);	/* capture ended by a loss or mode change */
		printf("# quiesce -> %d\n", r);
	}
	printf("# total delay %llu us\n", now_us);
	return 0;
}

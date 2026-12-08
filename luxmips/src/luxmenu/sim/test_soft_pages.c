/* SPDX-License-Identifier: GPL-2.0-only */
/* soft.c against a display that takes reduced ("fold") pages and has a second CPU, as the
 * projector does and the simulation does not: the tiled plane pages in RAM, written through
 * disp_common.c's real tile layout and, for the drift at rest, by the second CPU's own kernel
 * (clean_dev/linux_modern/vfrt/kernels_menu.c, built for this test as a Linux function).
 * After every page write the bookkeeping is checked: each macroblock a page is not marked as
 * lacking must hold the shown frame plus the light of that page's drift time (a page that
 * still has 320x180 tiles in it while soft.c thinks it complete shows as garbage on the
 * projector). Also: the pace of the drift at rest, fades that are found unfinished after a
 * long pause, and a second CPU that is slow, absent, taken away or never answers. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../soft.c"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../luxcast/vplane.h"

uint32_t *cv;
int gfx_plane = 1, opt_verbose;
static uint64_t T = 5000000; /* us */
uint32_t now_ms(void) { return (uint32_t)(T / 1000); }
uint32_t now_us(void) { return (uint32_t)T; }
uint32_t frame_us(void) { return (uint32_t)T; }
void dirty_add(int a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; }
void dirty_all(void) {}
const uint8_t *gfx_tile_occ(void) { return NULL; }
const rect *dirty_rects(void) { return NULL; }
int dirty_count(void) { return 0; }

#define NST 5
static struct still st[NST];
static uint8_t *sp[NST][3];
static struct patch halo;
static int8_t hdy[64 * 64], hdu[32 * 32], hdv[32 * 32];

const struct still *still_get(const char *name)
{
	for (int i = 0; i < NST; i++)
		if (!strcmp(st[i].name, name)) return &st[i];
	return NULL;
}
int still_planes(const struct still *s, const uint8_t **y, const uint8_t **u, const uint8_t **v)
{
	int i = (int)(s - st);

	*y = sp[i][0]; *u = sp[i][1]; *v = sp[i][2];
	return 0;
}
const struct patch *patch_get(const char *name) { (void)name; return &halo; }

/* physical 0x04B00000.. as the kernel sees it (VFRT_TEST): the plane region and the app area */
uint8_t vfrt_test_area[0x900000] __attribute__((aligned(16)));
uint32_t vfrt_menu_drift(const uint32_t *a);
#define PHYS(p) (vfrt_test_area + ((p) - PLANE_PHYS))

static uint8_t *page[PLANE_PAGES];
static int fmt[PLANE_PAGES], cur = -1, busy, fold_ok = 1, checks, bad, exact = 1, full_writes, small_writes;

/* the second CPU: there or not, how long a page takes it, or no answer at all */
static int sc_there, sc_ms = 20, sc_hang, sc_page = -1, sc_lost, sc_pages, sc_flips, sc_done = -1;
static uint64_t sc_t0;

int disp_scpu_open(uint8_t **base, struct vfrt_menu_light **light)
{
	if (!sc_there || sc_lost) return -1;
	*base = PHYS(VFRT_MENU_BASE);
	*light = (struct vfrt_menu_light *)PHYS(VFRT_MENU_LIGHT);
	return 0;
}
int disp_scpu_start(int k)
{
	if (!sc_there || sc_page >= 0) return -1;
	sc_page = k; sc_t0 = T;
	return 0;
}
int disp_scpu_poll(void)
{
	if (sc_page < 0) return -1;
	if (sc_hang) {
		if (!sc_lost && T - sc_t0 > 250000) { sc_lost = 1; return -1; }
		return sc_lost ? -1 : 0;
	}
	if (T - sc_t0 < (uint64_t)sc_ms * 1000) return 0;
	/* it reads the picture and the tables while it works: run it now, with what is there now */
	for (uint32_t r = 0; r < PH; r += 40) {
		uint32_t a[6] = { VFRT_MENU_BASE, r | 40u << 10, VFRT_MENU_LIGHT, 0, 0, PLANE_PHYS + PLANE_Y(sc_page) };

		if (vfrt_menu_drift(a) != 40) { printf("  the kernel refused a band\n"); bad++; }
	}
	fmt[sc_page] = 0;
	sc_done = sc_page;			/* (shown next, if soft.c still wants it) */
	sc_page = -1; sc_pages++;
	return sc_lost ? -1 : 1;
}

int disp_plane_begin(void)
{
	int n = PLANE_CPU_PAGES + (sc_there != 0);

	if (busy) return -1;
	for (int i = 1; i <= n; i++)
		if ((cur + i) % n != cur && (cur + i) % n != sc_page) return (cur + i) % n;
	return -1;
}
void disp_plane_y(int k, int r, int a, int b, const uint8_t *s) { plane_put_y(page[k], r, a, b, s); }
void disp_plane_c(int k, int r, int a, int b, const uint8_t *u, const uint8_t *v) { plane_put_c(page[k] + PLANE_YSZ, r, a, b, u, v); }
#ifdef TEST_DRIFT_STORE	/* the device's path: the drift light added while each row is stored */
void disp_plane_y_drift(int k, int r, int a, int b, const uint8_t *s, const uint32_t *f, uint32_t d) { plane_put_y_drift(page[k], r, a, b, s, f, d); }
void disp_plane_c_drift(int k, int r, int a, int b, const uint8_t *u, const uint8_t *v, const uint32_t *const f[4], uint32_t d) { plane_put_c_drift(page[k] + PLANE_YSZ, r, a, b, u, v, f, d); }
#endif
int disp_fold_supported(void) { return fold_ok; }

/* the shown frame with the light of drift time dt, by soft.c's own field code (0: no light) */
static uint8_t ry[YS], ru[CS], rv[CS];
static void reference(uint32_t dt)
{
	static uint32_t f[4][PW / 4];
	uint32_t saved = tab_t;

	memcpy(ry, sy, YS); memcpy(ru, su, CS); memcpy(rv, sv, CS);
	if (!dt) return;
	tab_t = 0xffffffffu;
	drift_tables(dt);
	for (int r = 0; r < PH; r++) {
		uint32_t d = dither_word(r), *o = (uint32_t *)(ry + r * PW);

		if (field_y(r / 2, 0, NMB, (uint8_t *)f[0]))
			for (int x = 0; x < PW / 4; x++) o[x] = add_field(o[x], f[0][x], d);
	}
	for (int r = 0; r < PH / 2; r++) {
		uint32_t d = dither_word(r), *a = (uint32_t *)(ru + r * (PW / 2)), *b = (uint32_t *)(rv + r * (PW / 2));

		if (field_c(r / 2, 0, NMB, (uint8_t *)f[0], (uint8_t *)f[1], (uint8_t *)f[2], (uint8_t *)f[3]))
			for (int x = 0; x < PW / 8; x++) {
				a[x] = sub_field(add_field(a[x], f[0][x], d), f[1][x], d);
				b[x] = sub_field(add_field(b[x], f[2][x], d), f[3][x], d);
			}
	}
	tab_t = 0xffffffffu;			/* put soft.c's tables back as they were */
	if (saved != 0xffffffffu) drift_tables(saved);
}

static void check(const char *why)
{
	static uint8_t y[YS], u[CS], v[CS];

	if (!exact) return;
	for (int k = 0; k < PLANE_PAGES; k++) {
		long stale = 0, claimed = 0;

		for (int r = 0; r < PH; r++) claimed += need_y[k][r][1] <= need_y[k][r][0] || need_y[k][r][1] - need_y[k][r][0] < NMB;
		for (int r = 0; r < PH / 2; r++) claimed += need_c[k][r][1] <= need_c[k][r][0] || need_c[k][r][1] - need_c[k][r][0] < NMB;
		if (!claimed || buf_drift[k] == UINT32_MAX) continue;	/* lacks everything, or is rewritten whole when its turn comes */
		reference(buf_drift[k]);
		plane_untile(page[k], page[k] + PLANE_YSZ, y, u, v);
		for (int r = 0; r < PH; r++)
			for (int m = 0; m < NMB; m++) {
				int needed = need_y[k][r][1] > need_y[k][r][0] && m >= need_y[k][r][0] && m < need_y[k][r][1];

				if (!needed && memcmp(y + r * PW + m * 16, ry + r * PW + m * 16, 16)) stale++;
			}
		for (int r = 0; r < PH / 2; r++)
			for (int m = 0; m < NMB; m++) {
				int needed = need_c[k][r][1] > need_c[k][r][0] && m >= need_c[k][r][0] && m < need_c[k][r][1];

				if (!needed && (memcmp(u + r * PW / 2 + m * 8, ru + r * PW / 2 + m * 8, 8) ||
						memcmp(v + r * PW / 2 + m * 8, rv + r * PW / 2 + m * 8, 8))) stale++;
			}
		checks++;
		if (stale && bad++ < 6)
			printf("  STALE: page %d (format %d%s) claims %ld macroblocks it does not hold, after %s\n",
			       k, fmt[k], k == cur ? ", on screen" : "", stale, why);
	}
}

void disp_plane_end(int k)
{
	int its = k == sc_done;

	cur = k; fmt[k] = 0; sc_done = -1;
	if (its) sc_flips++; else full_writes++;
	check(its ? "a page from the second CPU" : "a full-size write");
}

int disp_fold_page(const uint8_t *y, const uint8_t *u, const uint8_t *v, unsigned shift)
{
	const unsigned width = PW >> shift, height = PH >> shift, mb = vp_wmb(width);
	int k = disp_plane_begin();

	if (k < 0) return 0;
	for (unsigned row = 0; row < height; row++)
		vp_put_y_row(page[k], mb, height - 1 - row, y + row * width, 0);
	for (unsigned row = 0; row < height / 2; row++)
		vp_put_c_row(page[k] + PLANE_YSZ, mb, height / 2 - 1 - row, u + row * width / 2, v + row * width / 2, 0);
	cur = k; fmt[k] = (int)shift; small_writes++;
	return 1;
}

static void frame(int ms) { T += (uint64_t)ms * 1000; }

static void setup(void)
{
	static const char *const names[NST] = { "home3", "apps", "set", "ambient", "intro" };
	unsigned seed = 7;

	for (int i = 0; i < NST; i++) {
		snprintf(st[i].name, sizeof(st[i].name), "%s", names[i]);
		sp[i][0] = malloc(YS); sp[i][1] = malloc(CS); sp[i][2] = malloc(CS);
		/* a shared background; each still differs from it in its own region only */
		for (int j = 0; j < YS; j++) sp[i][0][j] = (uint8_t)(16 + (j % PW) / 8 + (j / PW) / 6);
		memset(sp[i][1], 120, CS); memset(sp[i][2], 136, CS);
		for (int y = 40 + 50 * i; y < 120 + 50 * i; y++)
			for (int x = 100 + 60 * i; x < 300 + 60 * i; x++) {
				seed = seed * 1664525u + 1013904223u;
				sp[i][0][y * PW + x] = (uint8_t)(60 + (seed >> 24) % 150);
				sp[i][1][(y / 2) * (PW / 2) + x / 2] = (uint8_t)(90 + i * 9);
				sp[i][2][(y / 2) * (PW / 2) + x / 2] = (uint8_t)(150 - i * 7);
			}
	}
	halo = (struct patch){ 64, 64, 32, 32, hdy, hdu, hdv };
	for (int j = 0; j < 64 * 64; j++) hdy[j] = (int8_t)(j % 23);
	for (int j = 0; j < 32 * 32; j++) { hdu[j] = (int8_t)(j % 5 - 2); hdv[j] = (int8_t)(j % 7 - 3); }
	for (int k = 0; k < PLANE_PAGES; k++) page[k] = PHYS(PLANE_PHYS + PLANE_Y(k));
	soft_init();
}

/* A page change whose compact fade is already over at its first step, then a delayed (span)
 * fade before the idle settle: a late or reversed transition followed by a key. */
static void late_fade(void)
{
	opt_drift = 0;
	soft_set("home3"); soft_commit(0, 0);
	for (int i = 0; i < 3; i++) { frame(16); soft_rewrite(); }
	soft_drift(DRIFT_SETTINGS);		/* Settings once: its plate is written at 320x180 */
	soft_set("set"); soft_commit(0, 0); frame(16); soft_step(); soft_drift_tick();
	for (int i = 0; i < 4; i++) { frame(16); soft_drift_hold(0); soft_step(); soft_drift_tick(); }
	soft_drift(DRIFT_MENU);			/* back on Home, every page complete again */
	soft_set("home3"); soft_commit(0, 0);
	for (int i = 0; i < 3; i++) { frame(16); soft_rewrite(); }
	soft_drift_hold(1);
	soft_set("apps"); soft_commit(8, 0);	/* the page transition's dissolve, 8 ms left of it */
	frame(16); soft_step();			/* ...over at once: finishes on a 320x180 page */
	soft_set("apps"); soft_add_patch("apphalo", 200, 180);
	soft_commit(160, 30);			/* the halo moves before the idle settle */
	for (int i = 0; i < 20; i++) { frame(16); soft_step(); }
	soft_drift_hold(0);
	for (int i = 0; i < 4; i++) { frame(16); soft_step(); soft_drift_tick(); }
	check("the late fade");
}

/* frames stop in the middle of a fade and come back later (no soft_force() in between) */
static void paused_fade(const char *what, int ms, int delay, int steps_before, uint64_t gap_ms)
{
	int frames = 0;

	soft_force(); soft_set("home3"); soft_commit(0, 0);
	for (int i = 0; i < 3; i++) { frame(16); soft_rewrite(); }
	soft_set("apps"); soft_add_patch("apphalo", 100 + ms, 180);
	soft_commit(ms, delay);
	for (int i = 0; i < steps_before; i++) { frame(16); soft_step(); }
	T += gap_ms * 1000;
	while (soft_fading() && frames < 100) { frame(16); soft_step(); frames++; }
	if (frames > 2) {
		printf("  STUCK: %s, %.0f min pause: still fading after %d frames\n", what, gap_ms / 60000.0, frames);
		bad++;
	}
	check(what);
}

/* The ember drift at rest: DRIFT_REST_MS apart whatever the frame rate of the caller, nothing
 * while a transition holds it, and soft_drift_due() never asks for a display-paced frame. */
static void drift_pace(void)
{
	int n0, due_min = 1 << 30;

	opt_drift = 1;
	soft_force(); soft_drift(DRIFT_MENU); soft_drift_hold(0);
	soft_set("home3"); soft_commit(0, 0);
	n0 = full_writes;
	for (int i = 0; i < 625; i++) {		/* 10 s of 16 ms frames */
		int due;

		frame(16); soft_step(); soft_drift_tick();
		due = soft_drift_due();
		if (due < due_min) due_min = due;
	}
	printf("  drift at rest: %d page writes in 10 s of 16 ms frames (period %d ms), shortest wait asked %d ms\n",
	       full_writes - n0, DRIFT_REST_MS, due_min);
	if (abs((full_writes - n0) - 10000 / DRIFT_REST_MS) > 12 || due_min < 17) bad++;
	n0 = full_writes;
	for (int t = 0; t < 10000; ) {		/* the main loop sleeping as long as it is told */
		int due = soft_drift_due();

		frame(due); t += due; soft_step(); soft_drift_tick();
	}
	printf("  the same, sleeping for soft_drift_due(): %d page writes in 10 s\n", full_writes - n0);
	if (abs((full_writes - n0) - 10000 / DRIFT_REST_MS) > 3) bad++;
	n0 = full_writes;
	soft_drift_hold(1);
	for (int i = 0; i < 100; i++) { frame(16); soft_step(); soft_drift_tick(); }
	if (full_writes != n0 || soft_drift_due() >= 0) { printf("  the drift moved while held\n"); bad++; }
	soft_drift_hold(0);
	soft_drift(DRIFT_SETTINGS);
	soft_set("set"); soft_commit(0, 0);
	n0 = small_writes;
	for (int i = 0; i < 625; i++) { frame(16); soft_step(); soft_drift_tick(); }
	printf("  Settings: %d reduced page writes in 10 s\n", small_writes - n0);
	if (abs((small_writes - n0) - 10000 / DRIFT_REST_MS) > 12) bad++;
	soft_drift(DRIFT_MENU);
}

/* One drift update as ui.c makes it at rest. */
static void rest(int ms)
{
	frame(ms);
	sc_done = -1;
	if (!soft_commit(160, 30)) soft_step();
	soft_drift_tick();
}

/* The drift at rest with a second CPU: it writes every page, bit for bit what the 74Kc would
 * (check() compares each page with soft.c's own arithmetic), and the 74Kc takes over at once
 * when it is slow, gone, or never answers. */
static void second_cpu(void)
{
	int n0, f0, p0;

	opt_drift = 1; exact = 1; sc_there = 1; sc_ms = 20; sc_hang = 0; sc_lost = 0;
	soft_force(); soft_drift(DRIFT_MENU); soft_drift_hold(0);
	soft_set("home3"); soft_commit(0, 0);
	n0 = full_writes; f0 = sc_flips; p0 = sc_pages;
	for (int t = 0; t < 10000; ) { int due = soft_drift_due(); rest(due); t += due; }
	printf("  second CPU, 20 ms a page: %d pages written by it, %d shown, %d written here in 10 s\n",
	       sc_pages - p0, sc_flips - f0, full_writes - n0);
	if (abs((sc_flips - f0) - 10000 / DRIFT_REST_MS) > 3 || full_writes != n0) bad++;

	sc_ms = 100;				/* slower than the period: every update still gets a page, later */
	n0 = full_writes; f0 = sc_flips;
	for (int t = 0; t < 10000; ) { int due = soft_drift_due(); rest(due); t += due; }
	printf("  100 ms a page: %d shown, %d written here\n", sc_flips - f0, full_writes - n0);
	if (sc_flips - f0 < 70 || full_writes != n0) bad++;
	sc_ms = 20;

	/* a key while a page is being written: the picture changes, that page is not shown */
	rest(soft_drift_due());
	if (sc_page < 0) { printf("  no page in flight\n"); bad++; }
	f0 = sc_flips;
	soft_set("apps"); soft_add_patch("apphalo", 300, 150);
	soft_commit(160, 30);
	for (int i = 0; i < 30; i++) { frame(16); soft_step(); soft_drift_tick(); }
	for (int t = 0; t < 1000; ) { int due = soft_drift_due(); rest(due); t += due; }
	check("a key during a second-CPU page");

	/* a transition holds the light: the page in flight comes back, nothing new is started */
	rest(soft_drift_due());
	soft_drift_hold(1);
	p0 = sc_pages;
	for (int i = 0; i < 40; i++) { frame(16); soft_step(); soft_drift_tick(); }
	soft_rewrite();				/* (any plane write takes the finished page back) */
	if (sc_page >= 0 || sc_pages - p0 > 1) { printf("  a page was started while the light was held\n"); bad++; }
	soft_drift_hold(0);

	/* Settings keeps its 320x180 plate on the 74Kc */
	soft_drift(DRIFT_SETTINGS); soft_set("set"); soft_commit(0, 0);
	p0 = sc_pages; n0 = small_writes;
	for (int t = 0; t < 2000; ) { int due = soft_drift_due(); rest(due); t += due; }
	if (sc_pages != p0 || small_writes - n0 < 25) { printf("  Settings: %d second-CPU pages, %d reduced\n", sc_pages - p0, small_writes - n0); bad++; }
	soft_drift(DRIFT_MENU); soft_set("home3"); soft_commit(0, 0);
	for (int t = 0; t < 1000; ) { int due = soft_drift_due(); rest(due); t += due; }

	/* it stops answering: after 250 ms the 74Kc writes the pages again, around the page it holds */
	sc_hang = 1;
	n0 = full_writes; f0 = sc_flips;
	for (int t = 0; t < 5000; ) { int due = soft_drift_due(); rest(due); t += due; }
	printf("  no answer from it: %d pages written here in 5 s (%d of its shown), page %d still reserved\n",
	       full_writes - n0, sc_flips - f0, sc_page);
	if (full_writes - n0 < 60 || sc_flips != f0 || sc_page < 0) bad++;
	sc_hang = 0; sc_lost = 0; sc_page = -1;

	/* taken away (an app, another client) and back */
	sc_there = 0;
	n0 = full_writes;
	for (int t = 0; t < 2000; ) { int due = soft_drift_due(); rest(due); t += due; }
	if (full_writes - n0 < 25) { printf("  without it: only %d pages in 2 s\n", full_writes - n0); bad++; }
	sc_there = 1; soft_force(); soft_commit(0, 0);
	f0 = sc_flips;
	for (int t = 0; t < 2000; ) { int due = soft_drift_due(); rest(due); t += due; }
	if (sc_flips - f0 < 25) { printf("  back: only %d of its pages in 2 s\n", sc_flips - f0); bad++; }
	sc_there = 0;
	soft_rewrite();
	check("the second CPU");
}

static unsigned rnd_state;
static unsigned rnd(unsigned n) { rnd_state = rnd_state * 1103515245u + 12345u; return (rnd_state >> 16) % n; }

/* random operations, also with the plane refusing a page now and then (the two-page fallback) */
static void fuzz(unsigned seed, int rounds, int with_drift)
{
	static const char *const names[] = { "home3", "apps", "set", "ambient", "" };
	static const int mss[] = { 0, 8, 120, 160, 300, 400, 600, 1700 };
	static const int delays[] = { 0, 0, 30, 90 };
	struct soft_anchor from = { 368, 352, 66 }, to = { 168, 548, 30 }, intro = { 640, 262, 74 };

	rnd_state = seed;
	opt_drift = with_drift != 0;
	exact = 1;
	for (int i = 0; i < rounds; i++) {
		unsigned op = rnd(100);

		frame(rnd(8) ? 16 : (int)rnd(500));
		busy = rnd(40) == 0;
		if (with_drift > 1 && rnd(50) == 0) {		/* the second CPU comes, goes, is slow, hangs */
			sc_there = rnd(4) != 0; sc_ms = 5 + (int)rnd(120);
			if (sc_page < 0) { sc_hang = rnd(8) == 0; sc_lost = 0; }
			if (!sc_there && sc_page >= 0 && !sc_hang) { sc_page = -1; sc_lost = 0; }	/* (lease given up: no page comes) */
		}
		if (op < 12) {
			soft_set(names[rnd(5)]);
			for (unsigned n = rnd(3); n--; ) soft_add_patch("apphalo", (int)rnd(700) - 30, (int)rnd(420) - 30);
			if (rnd(6) == 0) soft_wipe(-45, PW);
			soft_commit(mss[rnd(8)], delays[rnd(4)]);
		} else if (op < 16) {
			soft_drift((int)rnd(3));
		} else if (op < 19) {
			soft_drift_hold((int)rnd(2));
		} else if (op < 30) {
			int n = 1 + (int)rnd(30), intr = rnd(4) == 0, start = (int)rnd(4097), dir = rnd(2) ? 1 : -1;

			for (int j = 0; j < n; j++) {
				soft_fold("home3", from, intr ? intro : to, 786, start + dir * j * 150);
				frame(16);
			}
			if (rnd(2)) soft_fold("home3", from, intr ? intro : to, 786, dir > 0 ? 4096 : 0);
		} else if (op < 32) {
			soft_force();
		} else {
			sc_done = -1;
			if (!soft_commit(160, 30)) soft_step();
			soft_drift_tick();
		}
	}
	busy = 0; sc_there = 0; sc_hang = 0; sc_lost = 0; sc_page = -1;
	soft_force(); soft_commit(0, 0);
	soft_drift_hold(0);
	for (int i = 0; i < 80; i++) { frame(16); soft_step(); soft_drift_tick(); }
	check("the random operations");
	exact = 1;
}

int main(void)
{
	setup();
	late_fade();
	paused_fade("page dissolve (reduced pages, 300 ms)", 300, 0, 3, 40 * 60000);
	paused_fade("page dissolve (reduced pages, 300 ms)", 300, 0, 3, 70 * 60000);
	paused_fade("halo fade (spans, 160 ms after 30)", 160, 30, 3, 40 * 60000);
	paused_fade("halo fade before its start", 160, 90, 1, 50 * 60000);
	paused_fade("long fade (600 ms)", 600, 0, 3, 150 * 60000);
	drift_pace();
	second_cpu();
	fuzz(1, 5000, 0);
	fuzz(2, 4000, 1);
	fuzz(3, 4000, 2);
	fuzz(4, 4000, 2);
	printf("%s %d page checks: bookkeeping after reduced pages, paused fades, drift pace, the second CPU's pages, random operations\n",
	       bad ? "FAIL" : "PASS", checks);
	return bad != 0;
}

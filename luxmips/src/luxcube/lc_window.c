/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube window backend: ClassiCube's window API on the VF320's Linux framebuffer.
 *
 * The game renders a small picture into a 32-bit buffer. Presenting it converts it to RGB565
 * into a small 16-bit framebuffer mode, always 16:9 (default 384x216), and the graphics layer's
 * hardware scaler stretches that to the 1280x720 panel. Two layouts:
 *   wide (default): the picture fills the frame; the legend is a semi-transparent overlay in the
 *     top corners for a few seconds (start, WALK/LOOK, menus, panel, remote <-> controller) and
 *     while the help key is held (long INPUT, controller touchpad);
 *   classic: a 4:3 picture with legend bars left and right (2/9 of the height each).
 * Resolution = framebuffer height 180/216/243/270/360 (320x180 .. 640x360). Chosen with
 * LUXCUBE_LAYOUT=wide|classic and LUXCUBE_RES=<height>, else options.txt (luxcube-layout,
 * luxcube-res), and switchable in the system panel at run time. Rows are stored bottom-up
 * because the panel is mounted upside down. The mapping is cached (HCFBIOSET_MMAP_CACHE) and
 * written back with one cacheflush() per frame; /dev/tty1 is in KD_GRAPHICS while we run.
 * Everything is restored on any exit or signal. Same tricks as luxdoom and luxcast-rx.
 *
 * The LuxMIPS system panel (hold MENU) is drawn over the game area while the game is frozen:
 * this layer has no double buffering, so the picture under the panel is never repainted and
 * the panel is redrawn only when it changes.
 *
 * Stand-in display (laptop builds, or LUXCUBE_SHOTS=<dir> on the projector/qemu): the same
 * bottom-up RGB565 buffer lives in memory; lc_shot() writes what the panel would show as PNG.
 *
 * Expert overrides: LUXCUBE_FB=WxH (framebuffer mode), LUXCUBE_BAR=n (legend bar width). */
#include "Core.h"
#if CC_WIN_BACKEND == LC_BACKEND
#include "_WindowBase.h"
#include "String_.h"
#include "Funcs.h"
#include "Bitmap.h"
#include "Options.h"
#include "Errors.h"
#include "Utils.h"
#include "Stream.h"
#include "Gui.h"
#include "VirtualKeyboard.h"
#include "luxcube.h"
#include "../luxmenu/gamepad_focus.h"
#include "lc_font.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"	/* only the level constants are used here */
#include "../luxvol/luxvol.h"
#pragma GCC diagnostic pop

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/kd.h>

#include "../luxgame.h"	/* hcfb ioctls; cacheflush() also in laptop builds */

#ifdef __mips__
#define LC_PROJECTOR 1
#else
#define LC_PROJECTOR 0
#endif

int lc_standin;
const char *lc_shot_dir = ".";

static int fb_w = 384, fb_h = 216, bar_w = 0, game_w = 384, game_h = 216;
static int lay_wide = 1, lay_res = 216, lay_custom;	/* custom: LUXCUBE_FB / LUXCUBE_BAR */
static const int res_list[] = { 180, 216, 243, 270, 360 };
#define RES_N	(int)(sizeof(res_list) / sizeof(res_list[0]))
static int fbfd = -1, ttyfd = -1, pitch;	/* pitch in pixels */
static struct fb_var_screeninfo orig;
static int orig_valid, panel_w = 1280, panel_h = 720;
static uint16_t *fb;
static uint16_t *composite, *paint;
static size_t fb_bytes;
static int fb_mapped;
static volatile sig_atomic_t restored;

static char shot_name[64];
static void write_shot(void);
static char status_text[16];
static unsigned legend_key = ~0u;

/* The game measures frame times with clock_gettime(CLOCK_MONOTONIC) (Stopwatch_Measure). The
 * build wraps it (-Wl,--wrap=...) so that this clock stands still while the system panel is
 * open: afterwards the game continues where it stopped instead of simulating the pause. Our
 * own timing uses the real clock. musl on 32-bit MIPS has a 64-bit time_t and its <time.h>
 * redirects clock_gettime to the symbol __clock_gettime64: that one is wrapped there. */
static uint64_t paused_ns, pause_start_ns;
static int clock_paused;

static uint64_t real_ns(void)
{
	struct timespec t;

	lc_real_clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

int lc_wrap_clock_gettime(clockid_t id, struct timespec *t) __asm__("__wrap_" LC_CLOCK_SYMBOL);
int lc_wrap_clock_gettime(clockid_t id, struct timespec *t)
{
	uint64_t ns;

	if (id != CLOCK_MONOTONIC || (!paused_ns && !clock_paused))
		return lc_real_clock_gettime(id, t);
	ns = (clock_paused ? pause_start_ns : real_ns()) - paused_ns;
	t->tv_sec = (time_t)(ns / 1000000000u);
	t->tv_nsec = (long)(ns % 1000000000u);
	return 0;
}

void lc_clock_pause(int paused)
{
	if (paused && !clock_paused) {
		pause_start_ns = real_ns();
		clock_paused = 1;
	} else if (!paused && clock_paused) {
		paused_ns += real_ns() - pause_start_ns;
		clock_paused = 0;
	}
}

uint32_t lc_now_ms(void)
{
	return (uint32_t)(real_ns() / 1000000u);
}

uint64_t lc_now_us(void)
{
	return real_ns() / 1000u;
}

/*########################################################################################################################*
*-----------------------------------------------------Framebuffer---------------------------------------------------------*
*#########################################################################################################################*/
static void *fb_tail;
static uint32_t fb_tail_phys, fb_tail_len;
#define FB_TAIL_OFF	0x80000u	/* beyond the largest frame: 640x360 RGB565 = 450 KiB */

/* The framebuffer memory is allocated once (the boot mode's size, several MiB) and only the
 * front of it is shown; the rest, mapped cached, is memory the second CPU reaches as well. */
void *lc_fb_tail(uint32_t *phys, uint32_t *len)
{
	struct fb_fix_screeninfo fix;

	if (!fb_tail && LC_PROJECTOR && fbfd >= 0 && !ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) &&
	    fix.smem_len >= FB_TAIL_OFF + 0x200000u) {
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
		fb_tail = mmap(NULL, fix.smem_len - FB_TAIL_OFF, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, FB_TAIL_OFF);
		if (fb_tail == MAP_FAILED) {
			fb_tail = NULL;
		} else {
			fb_tail_phys = (uint32_t)fix.smem_start + FB_TAIL_OFF;
			fb_tail_len = fix.smem_len - FB_TAIL_OFF;
		}
	}
	*phys = fb_tail_phys;
	*len = fb_tail_len;
	return fb_tail;
}

void lc_fb_tail_release(void)
{
	if (fb_tail) {				/* nothing of ours left behind in the framebuffer memory */
		memset(fb_tail, 0, fb_tail_len);
		cacheflush(fb_tail, (int)fb_tail_len, DCACHE);
		munmap(fb_tail, fb_tail_len);
		fb_tail = NULL;
	}
}

void lc_display_restore(void)
{
	struct hcfb_scale unity = { (uint16_t)panel_w, (uint16_t)panel_h, (uint16_t)panel_w, (uint16_t)panel_h };

	if (restored)
		return;
	restored = 1;
#ifndef LC_GFX_UPSTREAM			/* the reference build (luxcube-host-softgpu) has no lc_gfx.c */
	lc_gfx_scpu_stop();
#endif

	if (fb && fb_mapped) {
		memset(fb, 0, fb_bytes);
		cacheflush(fb, (int)fb_bytes, DCACHE);
		munmap(fb, fb_bytes);
		fb = NULL;
	}
	if (fbfd >= 0) {
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);	/* device-wide flag: other tools expect uncached */
		ioctl(fbfd, HCFBIOSET_SCALE, &unity);
		if (orig_valid) {
			orig.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
			ioctl(fbfd, FBIOPUT_VSCREENINFO, &orig);	/* fbcon redraws on the mode change */
		}
		close(fbfd);
		fbfd = -1;
	}
	if (ttyfd >= 0) {
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		close(ttyfd);
		ttyfd = -1;
	}
}

static void on_signal(int sig)
{
	lc_input_close();		/* terminal back to cooked mode */
	lc_display_restore();
	signal(sig, SIG_DFL);
	raise(sig);
}

/* framebuffer 16:9 at the chosen height; classic: 4:3 picture + bars of 2/9 of the height */
static void geometry(void)
{
	const char *s;
	int w, h;

	fb_h = lay_res;
	fb_w = (lay_res * 16 / 9) & ~1;
	bar_w = lay_wide ? 0 : lay_res * 2 / 9;
	if ((s = getenv("LUXCUBE_FB")) && sscanf(s, "%dx%d", &w, &h) == 2 && w >= 160 && h >= 120 && w <= 1280 && h <= 720) {
		fb_w = w & ~1;
		fb_h = h;
		lay_custom = 1;
	}
	if ((s = getenv("LUXCUBE_BAR"))) {
		bar_w = atoi(s);
		lay_custom = 1;
	}
	if (bar_w < 0 || fb_w - 2 * bar_w < 160)
		bar_w = 0;
	game_w = fb_w - 2 * bar_w;
	game_h = fb_h;
}

static void settings(void)
{
	const char *s = getenv("LUXCUBE_LAYOUT");
	cc_string str;
	int i, res;

	if (s)
		lay_wide = strcmp(s, "classic") != 0;
	else if (Options_UNSAFE_Get("luxcube-layout", &str))
		lay_wide = !String_CaselessEqualsConst(&str, "classic");
	s = getenv("LUXCUBE_RES");
	res = s ? atoi(s) : Options_GetInt("luxcube-res", 0, 720, 216);
	lay_res = 216;
	for (i = 0; i < RES_N; i++)
		if (res_list[i] == res)
			lay_res = res;
}

/* the projector's framebuffer at fb_w x fb_h RGB565, cached mapping, scaled to the panel */
static int projector_mode(void)
{
	struct fb_var_screeninfo var = orig;
	struct fb_fix_screeninfo fix;
	struct hcfb_scale scale;

	if (fb && fb_mapped) {
		munmap(fb, fb_bytes);
		fb = NULL;
		fb_mapped = 0;
	}
	var.xres = var.xres_virtual = (uint32_t)fb_w;
	var.yres = var.yres_virtual = (uint32_t)fb_h;
	var.xoffset = var.yoffset = 0;
	var.bits_per_pixel = 16;		/* RGB565: exactly what luxdoom and luxcast-rx set */
	var.green.length = 6;
	var.transp.length = 0;
	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	scale = (struct hcfb_scale){ (uint16_t)fb_w, (uint16_t)fb_h, (uint16_t)panel_w, (uint16_t)panel_h };
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &var) || ioctl(fbfd, HCFBIOSET_SCALE, &scale) ||
	    ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) || fix.line_length < (uint32_t)fb_w * 2) {
		fprintf(stderr, LC_NAME ": cannot switch the framebuffer to %dx%d RGB565: %s\n",
			fb_w, fb_h, strerror(errno));
		return -1;
	}
	pitch = (int)fix.line_length / 2;
	fb_bytes = (size_t)fix.line_length * (size_t)fb_h;
	/* Uncached framebuffer writes manage ~45 MB/s here; cached + one write-back per frame is
	 * several times faster. */
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fb = mmap(NULL, fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	if (fb == MAP_FAILED) {
		fb = NULL;
		fprintf(stderr, LC_NAME ": mmap /dev/fb0: %s\n", strerror(errno));
		return -1;
	}
	fb_mapped = 1;
	return 0;
}

static int open_projector(void)
{
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &orig)) {
		fprintf(stderr, LC_NAME ": /dev/fb0: %s\n", strerror(errno));
		return -1;
	}
	orig_valid = 1;
	panel_w = (int)orig.xres;
	panel_h = (int)orig.yres;
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);	/* the text console stops drawing */
	return projector_mode();
}

static void standin_mode(void)
{
	free(fb);
	pitch = fb_w;
	fb_bytes = (size_t)fb_w * fb_h * 2;
	fb = calloc(1, fb_bytes);
	if (!fb)
		Process_Abort("out of memory (stand-in framebuffer)");
}

static int was_composited;

static void prepare_overlay(void)
{
	free(composite);
	composite = bar_w ? NULL : calloc(1, fb_bytes);
	if (!bar_w && !composite)
		Process_Abort("out of memory (control overlay)");
	paint = fb;
	was_composited = 0;
	fprintf(stderr, LC_NAME ": %s layout, %dx%d game%s = %dx%d RGB565 -> %s %dx%d\n",
		bar_w ? "classic" : "wide", game_w, game_h, bar_w ? " + 2 legend bars" : "", fb_w, fb_h,
		lc_standin ? "stand-in (memory/PNG), would scale to" : "hardware scaler ->", panel_w, panel_h);
}

static void display_init(void)
{
	const char *shots = getenv("LUXCUBE_SHOTS");

	settings();
	geometry();
	lc_standin = !LC_PROJECTOR || (shots && *shots);
	if (shots && *shots)
		lc_shot_dir = shots;
	atexit(lc_display_restore);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGQUIT, on_signal);

	if (!lc_standin && open_projector()) {
		lc_display_restore();
		Process_Abort("cannot use the projector framebuffer /dev/fb0");
	}
	if (lc_standin)
		standin_mode();
	memset(fb, 0, fb_bytes);
	cacheflush(fb, (int)fb_bytes, DCACHE);
	prepare_overlay();
}

/* (x, y) in panel orientation, top-left origin; stored bottom-up */
static CC_INLINE void put_px(int x, int y, uint16_t c)
{
	if (x < 0 || y < 0 || x >= fb_w || y >= fb_h)
		return;
	paint[(size_t)(fb_h - 1 - y) * pitch + x] = c;
}

static void fill(int x0, int y0, int w, int h, uint16_t c)
{
	int x, y;

	for (y = y0; y < y0 + h; y++)
		for (x = x0; x < x0 + w; x++)
			put_px(x, y, c);
}

/*########################################################################################################################*
*-------------------------------------------------------Legend------------------------------------------------------------*
*#########################################################################################################################*/
#define RGB565(r, g, b)	(uint16_t)(((r) >> 3) << 11 | ((g) >> 2) << 5 | (b) >> 3)
#define C_KEY	RGB565(255, 196, 0)	/* amber: key names */
#define C_DOES	RGB565(222, 222, 222)	/* grey: what the key does */
#define C_DIM	RGB565(64, 64, 64)
#define C_BAR	RGB565(14, 12, 10)	/* bar background, not quite black */
#define C_INK	RGB565(30, 22, 0)	/* text on an amber box */

static void text(int x, int y, const char *t, uint16_t c)
{
	for (; *t; t++, x += LC_ADVANCE) {
		const uint8_t *g = lc_glyph(*t);
		int r, b;

		if (!g)
			continue;
		for (r = 0; r < LC_GLYPH_H; r++)
			for (b = 0; b < LC_GLYPH_W; b++)
				if (g[r] & (0x10 >> b))
					put_px(x + b, y + r, c);
	}
}

static int text_w(const char *t)
{
	return t[0] ? (int)strlen(t) * LC_ADVANCE - 1 : 0;
}

/* centred in the bar that starts at x0 */
static void label(int x0, int y, const char *t, uint16_t c)
{
	text(x0 + (bar_w - text_w(t)) / 2, y, t, c);
}

/* a label on an amber box (active choice) or dim (inactive) */
static void choice(int x0, int y, const char *t, int active)
{
	int w = text_w(t) + 6, x = x0 + (bar_w - w) / 2;

	if (active)
		fill(x, y - 2, w, LC_GLYPH_H + 4, C_KEY);
	text(x + 3, y, t, active ? C_INK : C_DIM);
}

static void pair(int x0, int y, const char *key, const char *does)
{
	label(x0, y, key, C_KEY);
	label(x0, y + 9, does, C_DOES);
}

/* controller legend (DualSense glyphs \5 cross, \6 circle, \7 square, \10 triangle) */
static void draw_pad_legend(int menu, int inventory)
{
	int r = fb_w - bar_w;

	if (menu == 2) {
		pair(0, 8, "\1\2", "SELECT");
		pair(0, 32, "\3\4", "CHANGE");
		pair(r, 8, "\5", "CHOOSE");
		pair(r, 32, "\6", "CLOSE");
		pair(r, 56, "L1 R1", "VOLUME");
	} else if (menu) {
		pair(0, 8, "\1\2\3\4", "SELECT");
		pair(r, 8, "\5", "CHOOSE");
		pair(r, 32, "\6", "CLOSE");
		if (inventory)
			pair(r, 56, "L1 R1", "HOTBAR");
	} else {
		pair(0, 8, "L STICK", "WALK");
		pair(0, 32, "R STICK", "LOOK");
		pair(0, 56, "\5", "JUMP");
		pair(0, 80, "\10", "BLOCKS");
		pair(0, 104, "\7", "PICK");
		pair(0, 128, "CREATE", "FLY");
		pair(r, 8, "R2", "BREAK");
		pair(r, 32, "L2", "PLACE");
		pair(r, 56, "L1 R1", "HOTBAR");
		pair(r, 80, "\6", "DOWN");
		pair(r, 104, "OPTIONS", "PAUSE");
	}
	if (status_text[0])
		choice(r, fb_h - 40, status_text, 1);
	if (menu != 2) {
		label(0, fb_h - 31, "PS", C_KEY);
		label(0, fb_h - 22, "SYSTEM", C_DOES);
	}
}

static void draw_legend(int menu, int mode, int inventory)
{
	int r = fb_w - bar_w;
	int managed = luxmenu_game_managed();

	fill(0, 0, bar_w, fb_h, C_BAR);
	fill(r, 0, bar_w, fb_h, C_BAR);
	if (lc_input_pad()) {
		draw_pad_legend(menu, inventory);
		return;
	}
	if (menu == 2) {			/* system panel */
		pair(0, 8, "\1\2", "SELECT");
		pair(0, 32, "\3\4", "CHANGE");
		pair(r, 8, "OK", "CHOOSE");
		pair(r, 32, "BACK", "CLOSE");
		pair(r, 56, "VOL-+", "VOLUME");
		pair(r, 80, "MUTE", "MUTE");
	} else if (menu) {			/* a ClassiCube menu or the block picker */
		pair(0, 8, "\1\2\3\4", "SELECT");
		pair(r, 8, "OK", "CHOOSE");
		pair(r, 32, "BACK", "CLOSE");
		pair(r, 56, "MENU", managed ? "SYSTEM" : "CLOSE");
		if (inventory && !managed) {
			pair(r, 80, "VOL-+", "HOTBAR");
			pair(r, 104, "MUTE", "CLOSE");
		}
	} else {
		pair(0, 8, "\1\2", mode == LC_LOOK ? "LOOK" : "WALK");
		pair(0, 32, "\3\4", "TURN");
		if (managed) pair(0, 56, "INPUT", "SOURCE");
		else {
			label(0, 56, "INPUT", C_KEY);
			choice(0, 67, "WALK", mode == LC_WALK);
			choice(0, 79, "LOOK", mode == LC_LOOK);
		}
		pair(0, 98, "PLAY", "JUMP");
		pair(r, 8, "OK", "PLACE");
		pair(r, 32, "BACK", "BREAK");
		pair(r, 56, "VOL-+", managed ? "VOLUME" : "HOTBAR");
		pair(r, 80, "MUTE", managed ? "MUTE" : "BLOCKS");
		if (!managed) pair(r, 104, "MENU", "PAUSE");
	}
	if (status_text[0])
		choice(r, fb_h - 40, status_text, 1);
	if (menu != 2) {
		if (!managed) label(0, fb_h - 40, "HOLD", C_KEY);
		label(0, fb_h - 31, "MENU", C_KEY);
		label(0, fb_h - 22, "SYSTEM", C_DOES);
	}
}

/* ---- wide layout: a semi-transparent overlay in the top corners ---- */
#define LEGEND_MS	4000
static uint32_t legend_until;
struct lline { const char *key, *does; };

/* darken a rectangle of the presented picture to a quarter */
static void dim_box(int x0, int y0, int w, int h)
{
	int x, y;

	for (y = y0; y < y0 + h && y < fb_h; y++) {
		uint16_t *row = paint + (size_t)(fb_h - 1 - y) * pitch;

		for (x = x0 < 0 ? 0 : x0; x < x0 + w && x < fb_w; x++)
			row[x] = (uint16_t)((row[x] >> 2) & 0x39E7);
	}
}

static void overlay_box(int right, const struct lline *l, int n)
{
	int i, w = 0, x0, y0 = 2;

	for (i = 0; i < n; i++) {
		int lw = text_w(l[i].key) + (l[i].does[0] ? LC_ADVANCE + text_w(l[i].does) : 0);

		w = lw > w ? lw : w;
	}
	w += 6;
	x0 = right ? fb_w - w - 2 : 2;
	dim_box(x0, y0, w, n * 9 + 4);
	for (i = 0; i < n; i++) {
		text(x0 + 3, y0 + 3 + i * 9, l[i].key, C_KEY);
		text(x0 + 3 + text_w(l[i].key) + LC_ADVANCE, y0 + 3 + i * 9, l[i].does, C_DOES);
	}
}

static void draw_overlay(int menu, int mode, int inv, int pad)
{
	static const struct lline rem_l[] = { { "\1\2", "WALK" }, { "\3\4", "TURN" }, { "INPUT", "WALK/LOOK" }, { "PLAY", "JUMP" } };
	static const struct lline rem_look_l[] = { { "\1\2", "LOOK" }, { "\3\4", "TURN" }, { "INPUT", "WALK/LOOK" }, { "PLAY", "JUMP" } };
	static const struct lline rem_r[] = { { "OK", "PLACE" }, { "BACK", "BREAK" }, { "VOL-+", "HOTBAR" }, { "MUTE", "BLOCKS" },
					      { "MENU", "PAUSE" }, { "HOLD MENU", "SYSTEM" }, { "HOLD INPUT", "HELP" } };
	static const struct lline rem_menu_r[] = { { "OK", "CHOOSE" }, { "BACK", "CLOSE" }, { "MENU", "CLOSE" }, { "VOL-+", "HOTBAR" }, { "MUTE", "CLOSE" } };
	static const struct lline rem_panel_r[] = { { "OK", "CHOOSE" }, { "BACK", "CLOSE" }, { "VOL-+", "VOLUME" }, { "MUTE", "MUTE" } };
	static const struct lline pad_l[] = { { "L STICK", "WALK" }, { "R STICK", "LOOK" }, { "\5", "JUMP" }, { "\10", "BLOCKS" },
					      { "\7", "PICK" }, { "CREATE", "FLY" } };
	static const struct lline pad_r[] = { { "R2", "BREAK" }, { "L2", "PLACE" }, { "L1 R1", "HOTBAR" }, { "\6", "DOWN" },
					      { "OPTIONS", "PAUSE" }, { "PS", "SYSTEM" }, { "TOUCHPAD", "HELP" } };
	static const struct lline pad_menu_r[] = { { "\5", "CHOOSE" }, { "\6", "CLOSE" }, { "L1 R1", "HOTBAR" } };
	static const struct lline pad_panel_r[] = { { "\5", "CHOOSE" }, { "\6", "CLOSE" }, { "L1 R1", "VOLUME" } };
	static const struct lline sel_l[] = { { "\1\2\3\4", "SELECT" } };
	static const struct lline panel_l[] = { { "\1\2", "SELECT" }, { "\3\4", "CHANGE" } };
	static const struct lline system_r[] = { { "MENU", "SETTINGS" }, { "INPUT", "SOURCE" },
	                                        { "VOL-+", "VOLUME" }, { "MUTE", "MUTE" } };

	if (menu == 2) {
		overlay_box(0, panel_l, 2);
		if (pad)
			overlay_box(1, pad_panel_r, 3);
		else
			overlay_box(1, rem_panel_r, 4);
	} else if (!pad && luxmenu_game_managed()) {
		if (menu) {
			overlay_box(0, sel_l, 1);
		} else {
			const struct lline actions[] = {
				{ "\1\2", mode == LC_LOOK ? "LOOK" : "WALK" }, { "\3\4", "TURN" },
				{ "OK", "PLACE" }, { "BACK", "BREAK" }, { "PLAY", "JUMP" }
			};
			overlay_box(0, actions, 5);
		}
		overlay_box(1, system_r, 4);
	} else if (menu) {
		overlay_box(0, sel_l, 1);
		if (pad)
			overlay_box(1, pad_menu_r, inv ? 3 : 2);
		else
			overlay_box(1, rem_menu_r, inv ? 5 : 3);
	} else if (pad) {
		overlay_box(0, pad_l, 6);
		overlay_box(1, pad_r, 7);
	} else {
		overlay_box(0, mode == LC_LOOK ? rem_look_l : rem_l, 4);
		overlay_box(1, rem_r, 7);
	}
}

/* Classic: redraw the bars when the state changes. Wide: (re)arm the overlay timer on a change;
 * returns whether the overlay is to be drawn over this frame. */
static int update_legend(void)
{
	int menu = lc_input_menu(), mode = lc_input_mode(), pad = lc_input_pad();
	int inv = menu == 1 && Gui_GetScreen(GUI_PRIORITY_INVENTORY) != NULL;
	unsigned key = (unsigned)(menu | mode << 2 | inv << 3 | pad << 4) ^ (unsigned)status_text[0] << 8;

	if (bar_w) {
		if (key != legend_key) {
			legend_key = key;
			draw_legend(menu, mode, inv);
		}
		return 0;
	}
	if (key != legend_key) {
		legend_key = key;
		legend_until = lc_now_ms() + LEGEND_MS;
	}
	return menu == 2 || lc_input_help() || (int32_t)(legend_until - lc_now_ms()) > 0;
}

/* wide layout, after the picture of this frame (or the panel) is in the framebuffer */
static void draw_wide_extras(int show)
{
	int menu = lc_input_menu();

	if (bar_w)
		return;
	if (show)
		draw_overlay(menu, lc_input_mode(), menu == 1 && Gui_GetScreen(GUI_PRIORITY_INVENTORY) != NULL, lc_input_pad());
	else if (!menu && !lc_input_pad() && lc_input_mode() == LC_LOOK) {
		dim_box(2, 2, text_w("LOOK") + 6, LC_GLYPH_H + 4);	/* the mode must stay visible */
		text(5, 4, "LOOK", C_KEY);
	}
	if (status_text[0]) {
		int w = text_w(status_text) + 6, x = (fb_w - w) / 2;

		fill(x, fb_h / 2 - 6, w, LC_GLYPH_H + 4, C_KEY);
		text(x + 3, fb_h / 2 - 4, status_text, C_INK);
	}
}

/* run-time layout/resolution switch (system panel): new framebuffer mode, the game is told
 * the window changed size and re-lays out everything */
int lc_display_wide(void) { return lay_wide; }
int lc_display_res(void) { return lay_res; }

void lc_display_set(int wide, int res)
{
	int old_wide = lay_wide, old_res = lay_res;

	if (lay_custom || (wide == lay_wide && res == lay_res))
		return;
	lay_wide = wide;
	lay_res = res;
	geometry();
	if (lc_standin) {
		standin_mode();
	} else if (projector_mode()) {
		lay_wide = old_wide;		/* the driver refused: back to what worked */
		lay_res = old_res;
		geometry();
		if (projector_mode())
			Process_Abort("cannot restore the framebuffer mode");
	}
	Options_Set("luxcube-layout", wide ? &(cc_string)String_FromConst("wide") : &(cc_string)String_FromConst("classic"));
	Options_SetInt("luxcube-res", lay_res);
	memset(fb, 0, fb_bytes);
	cacheflush(fb, (int)fb_bytes, DCACHE);
	legend_key = ~0u;
	DisplayInfo.Width = Window_Main.Width = game_w;
	DisplayInfo.Height = Window_Main.Height = game_h;
	prepare_overlay();
	Event_RaiseVoid(&WindowEvents.Resized);
}

/*########################################################################################################################*
*-----------------------------------------------------System panel--------------------------------------------------------*
*#########################################################################################################################*/
#define C_PANEL	RGB565(8, 8, 8)
#define C_BOOST	RGB565(255, 70, 0)	/* red-orange: volume above unity */
#define C_HINT	RGB565(128, 128, 128)

/* Drawn over the frozen game picture when something changed (never every frame). */
void lc_panel_draw(int sel, int level, int muted)
{
	static const char *const items[LC_PANEL_ITEMS] = { "VOLUME", "SCREEN", "RESOLUTION", "RESUME", "EXIT GAME" };
	int w = game_w - 16 < 232 ? game_w - 16 : 232, h = 124;
	int x0 = bar_w + (game_w - w) / 2, y0 = (game_h - h) / 2, bx = x0 + (w - LUXVOL_MAX * 6) / 2;
	int i, cell, show = update_legend();
	char num[24];

	fill(x0, y0, w, h, C_PANEL);
	fill(x0, y0, w, 1, C_KEY); fill(x0, y0 + h - 1, w, 1, C_KEY);
	fill(x0, y0, 1, h, C_KEY); fill(x0 + w - 1, y0, 1, h, C_KEY);
	text(x0 + (w - text_w("SYSTEM")) / 2, y0 + 7, "SYSTEM", C_KEY);
	for (i = 0; i < LC_PANEL_ITEMS; i++) {
		int y = y0 + 24 + (i ? 14 + i * 14 : 0);

		if (i == sel)
			text(bx - 10, y, ">", C_KEY);
		text(bx, y, items[i], i == sel ? C_KEY : C_DOES);
		if (i == 1 || i == 2) {
			if (i == 1)
				snprintf(num, sizeof(num), "%s", lay_custom ? "CUSTOM" : lay_wide ? "WIDE" : "CLASSIC");
			else
				snprintf(num, sizeof(num), "%dX%d", game_w, game_h);
			if (i == sel && !lay_custom)
				text(bx + LUXVOL_MAX * 6 - 1 - text_w(num) - 16, y, "\3", C_KEY),
				text(bx + LUXVOL_MAX * 6 - 5, y, "\4", C_KEY);
			text(bx + LUXVOL_MAX * 6 - 1 - text_w(num) - (i == sel && !lay_custom ? 8 : 0), y, num,
			     i == sel ? C_KEY : C_DOES);
		}
	}
	/* 30 cells, a white tick at unity (25), the boost cells 26-30 in red-orange */
	for (cell = 1; cell <= LUXVOL_MAX; cell++) {
		int on = !muted && cell <= level;

		fill(bx + (cell - 1) * 6, y0 + 36, 5, 6, on ? (cell > LUXVOL_UNITY ? C_BOOST : C_KEY) : C_DIM);
	}
	fill(bx + LUXVOL_UNITY * 6 - 1, y0 + 34, 1, 10, RGB565(255, 255, 255));
	if (muted)
		snprintf(num, sizeof(num), "MUTED");
	else
		snprintf(num, sizeof(num), "%d", level);
	text(bx + LUXVOL_MAX * 6 - 1 - text_w(num), y0 + 24, num, sel == 0 ? C_KEY : C_DOES);
	text(x0 + (w - text_w("ALSO: MENU THEN INPUT")) / 2, y0 + h - 12, "ALSO: MENU THEN INPUT", C_HINT);
	draw_wide_extras(show);
}

/* the next game frame repaints the picture; the legend goes back to the game's */
void lc_panel_closed(void)
{
	legend_key = ~0u;
}

void lc_display_flush(void)
{
	cacheflush(fb, (int)fb_bytes, DCACHE);
	if (shot_name[0])
		write_shot();
}

void lc_status(const char *t)
{
	snprintf(status_text, sizeof(status_text), "%s", t ? t : "");
	if (!fb)
		return;
	update_legend();
	if (t)
		draw_wide_extras(0);
	cacheflush(fb, (int)fb_bytes, DCACHE);	/* shown now: the caller is about to be busy */
}

/*########################################################################################################################*
*--------------------------------------------------------Screenshots------------------------------------------------------*
*#########################################################################################################################*/
void lc_shot(const char *name)
{
	snprintf(shot_name, sizeof(shot_name), "%s", name);
}

static BitmapCol shot_row[1280];
static BitmapCol *shot_get_row(struct Bitmap *bmp, int row, void *ctx)
{
	const uint16_t *s = fb + (size_t)(fb_h - 1 - row) * pitch;	/* back to top-down */
	int x;

	(void)bmp; (void)ctx;
	for (x = 0; x < fb_w; x++) {
		unsigned c = s[x], r = c >> 11, g = (c >> 5) & 63, b = c & 31;

		shot_row[x] = BitmapCol_Make(r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2, 255);
	}
	return shot_row;
}

static void write_shot(void)
{
	char path[600];
	cc_string str;
	struct Stream s;
	struct Bitmap bmp;
	cc_result res;

	snprintf(path, sizeof(path), "%s/%s.png", lc_shot_dir, shot_name);
	shot_name[0] = '\0';
	str = String_FromReadonly(path);
	if ((res = Stream_CreateFile(&s, &str))) {
		fprintf(stderr, LC_NAME ": cannot create %s (%d)\n", path, (int)res);
		return;
	}
	Bitmap_Init(bmp, fb_w, fb_h, NULL);
	res = Png_Encode(&bmp, &s, shot_get_row, false, NULL);
	s.Close(&s);
	fprintf(stderr, LC_NAME ": %s %s\n", res ? "FAILED" : "wrote", path);
}

/*########################################################################################################################*
*-------------------------------------------------------Window common-----------------------------------------------------*
*#########################################################################################################################*/
static cc_bool close_pending;

void Window_PreInit(void)
{
	DisplayInfo.CursorVisible = true;
}

void Window_Init(void)
{
	display_init();
	Input.Sources = INPUT_SOURCE_NORMAL;
	DisplayInfo.Width  = game_w;
	DisplayInfo.Height = game_h;
	DisplayInfo.Depth  = 4;
	/* the UI is laid out for twice the size and drawn at half scale, like the 3DS port */
	DisplayInfo.ScaleX = 0.5f;
	DisplayInfo.ScaleY = 0.5f;
	Window_Main.Width   = game_w;
	Window_Main.Height  = game_h;
	Window_Main.Focused = true;
	Window_Main.Exists  = true;
	Window_Main.UIScaleX = DEFAULT_UI_SCALE_X;
	Window_Main.UIScaleY = DEFAULT_UI_SCALE_Y;
	Platform_Flags |= PLAT_FLAG_SINGLE_PROCESS;
	lc_input_init();
	/* no USB keyboard: text fields (level names) get ClassiCube's on-screen keyboard */
	Window_Main.SoftKeyboard = lc_input_keyboard() ? SOFT_KEYBOARD_NONE : SOFT_KEYBOARD_VIRTUAL;
	lc_bench_init();
}

void Window_Free(void)
{
	lc_audio_shutdown();
	lc_input_close();
	lc_display_restore();
}

static void DoCreateWindow(cc_bool is3D)
{
	Window_Main.Exists = true;
	Window_Main.Focused = true;
	Window_Main.Is3D = is3D;
}
void Window_Create2D(int width, int height) { (void)width; (void)height; DoCreateWindow(false); }
void Window_Create3D(int width, int height) { (void)width; (void)height; DoCreateWindow(true); }
void Window_Destroy(void) { }
void Window_SetTitle(const cc_string* title) { (void)title; }
void Clipboard_GetText(cc_string* value) { (void)value; }
void Clipboard_SetText(const cc_string* value) { (void)value; }
int Window_GetWindowState(void) { return WINDOW_STATE_FULLSCREEN; }
cc_result Window_EnterFullscreen(void) { return 0; }
cc_result Window_ExitFullscreen(void) { return 0; }
int Window_IsObscured(void) { return 0; }
void Window_Show(void) { }
void Window_SetSize(int width, int height) { (void)width; (void)height; }
void Window_LockLandscapeOrientation(cc_bool lock) { (void)lock; }

/* "Quit game" in the pause menu and Ctrl+Q end up here: autosave first */
void Window_RequestClose(void)
{
	lc_quit(1);
}

void lc_request_close(void)
{
	close_pending = true;
}

void Window_ProcessEvents(float delta)
{
	lc_mark(LC_MARK_FRAME);
	lc_input_poll(delta);
	lc_bench_tick();
	if (close_pending && Window_Main.Exists) {
		Window_Main.Exists = false;
		Event_RaiseVoid(&WindowEvents.Closing);
	}
}

void Gamepads_PreInit(void) { }
void Gamepads_Init(void) { lc_input_pads(); }
void Gamepads_Process(float delta) { (void)delta; }

static int cursor_x, cursor_y;
void Cursor_SetPosition(int x, int y)
{
	cursor_x = x;
	cursor_y = y;
}
static void Cursor_GetRawPos(int* x, int* y) { *x = cursor_x; *y = cursor_y; }
static void Cursor_DoSetVisible(cc_bool visible) { (void)visible; }

static void ShowDialogCore(const char* title, const char* msg)
{
	fprintf(stderr, LC_NAME ": [%s] %s\n", title, msg);
}

cc_result Window_OpenFileDialog(const struct OpenFileDialogArgs* args) { (void)args; return ERR_NOT_SUPPORTED; }
cc_result Window_SaveFileDialog(const struct SaveFileDialogArgs* args) { (void)args; return ERR_NOT_SUPPORTED; }

/* The camera is driven like a mouse in "raw" mode: lc_input turns remote D-pad holds, a USB
 * mouse and the benchmark into deltas, handed over once per frame. */
void Window_EnableRawMouse(void)  { Input.RawMode = true; DisplayInfo.CursorVisible = false; }
void Window_DisableRawMouse(void) { Input.RawMode = false; DisplayInfo.CursorVisible = true; }
void Window_UpdateRawMouse(void)
{
	float dx, dy;

	lc_input_raw(&dx, &dy);
	if (dx != 0.0f || dy != 0.0f)
		Event_RaiseRawMove(&PointerEvents.RawMoved, dx, dy);
}

void OnscreenKeyboard_Open(struct OpenKeyboardArgs* args) { VirtualKeyboard_Open(args); }
void OnscreenKeyboard_SetText(const cc_string* text) { VirtualKeyboard_SetText(text); }
void OnscreenKeyboard_Close(void) { VirtualKeyboard_Close(); }

/*########################################################################################################################*
*-----------------------------------------------------Presenting frames---------------------------------------------------*
*#########################################################################################################################*/
void Window_AllocFramebuffer(struct Bitmap* bmp, int width, int height)
{
	bmp->scan0  = (BitmapCol*)Mem_Alloc(width * height, BITMAPCOLOR_SIZE, "window pixels");
	bmp->width  = width;
	bmp->height = height;
}

void Window_FreeFramebuffer(struct Bitmap* bmp)
{
	Mem_Free(bmp->scan0);
}

/* 0xAARRGGBB -> RGB565 */
#define TO565(c) (uint16_t)((((c) >> 8) & 0xF800) | (((c) >> 5) & 0x07E0) | (((c) >> 3) & 0x001F))

/* two pixels -> two RGB565 (a in the low half): on MIPS32r2 one ext and five srl + ins, 11
 * instructions where the shifts and masks of TO565 take ~20 */
static inline uint32_t to565x2(uint32_t a, uint32_t b)
{
#if defined __mips__ && __mips_isa_rev >= 2
	uint32_t p, t;

	__asm__("ext	%0, %2, 3, 5\n\t"
		"srl	%1, %2, 10\n\tins	%0, %1, 5, 6\n\t"
		"srl	%1, %2, 19\n\tins	%0, %1, 11, 5\n\t"
		"srl	%1, %3, 3\n\tins	%0, %1, 16, 5\n\t"
		"srl	%1, %3, 10\n\tins	%0, %1, 21, 6\n\t"
		"srl	%1, %3, 19\n\tins	%0, %1, 27, 5"
		: "=&r"(p), "=&r"(t) : "r"(a), "r"(b));
	return p;
#else
	return (uint32_t)TO565(a) | (uint32_t)TO565(b) << 16;
#endif
}

void Window_DrawFramebuffer(Rect2D r, struct Bitmap* bmp)
{
	int x, y;

	PROF_T(t_conv);

	int show = update_legend();
	int stage = !bar_w && (show || status_text[0] ||
		(!lc_input_menu() && !lc_input_pad() && lc_input_mode() == LC_LOOK));

	lc_mark(LC_MARK_PRESENT);
	if (stage || was_composited) {
		/* Start with clean game pixels even when the launcher only invalidates a small rect.
		 * The first frame after the labels disappear must also erase their old bounds. */
		r.x = r.y = 0;
		r.width = game_w;
		r.height = game_h;
	}
	was_composited = stage;
	paint = stage ? composite : fb;
	if (r.x < 0) { r.width += r.x; r.x = 0; }
	if (r.y < 0) { r.height += r.y; r.y = 0; }
	if (r.x + r.width > bmp->width) r.width = bmp->width - r.x;
	if (r.y + r.height > bmp->height) r.height = bmp->height - r.y;
	if (r.width > game_w - r.x) r.width = game_w - r.x;
	if (r.height > game_h - r.y) r.height = game_h - r.y;

	for (y = r.y; y < r.y + r.height; y++) {
		const BitmapCol *s = bmp->scan0 + (size_t)y * bmp->width + r.x;
		uint16_t *d = paint + (size_t)(fb_h - 1 - y) * pitch + bar_w + r.x;	/* bottom-up panel */

		x = 0;
		while (x < r.width && ((uintptr_t)(d + x) & 31))	/* up to a cache line boundary */
			d[x] = TO565(s[x]), x++;
		for (; x + 16 <= r.width; x += 16) {			/* whole 32-byte lines */
			uint32_t *o = (uint32_t *)(d + x);
			const BitmapCol *i = s + x;
			int k;

			LC_PREFETCH(i + 64);		/* the source 256 bytes ahead */
			LC_PREFETCH(i + 72);
			LC_PREPARE_FOR_STORE(o);	/* no DRAM read for a line we overwrite */
			for (k = 0; k < 8; k++)		/* two pixels per store (little endian) */
				o[k] = to565x2(i[2 * k], i[2 * k + 1]);
		}
		for (; x < r.width; x++)
			d[x] = TO565(s[x]);
	}
	draw_wide_extras(show);
	if (stage) {
		memcpy(fb, paint, fb_bytes);
		paint = fb;
	}
	PROF_ADD(LC_P_CONVERT, t_conv);
	{
		PROF_T(t_flush);

		cacheflush(fb, (int)fb_bytes, DCACHE);	/* cached mapping: push the frame out */
		PROF_ADD(LC_P_FLUSH, t_flush);
	}
	if (shot_name[0])
		write_shot();
	lc_mark(LC_MARK_PRESENTED);
}
#endif

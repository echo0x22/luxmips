/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti display: the game picture on the VF320's Linux framebuffer (luxcube's approach).
 *
 * The video driver renders a small picture (default 288x216, 4:3) into a 32-bit buffer.
 * Presenting converts it to RGB565 into a small 16-bit framebuffer mode (default 384x216: the
 * picture centred, 48 px bars left and right that carry the remote legend) and the graphics
 * layer's hardware scaler stretches that to the 1280x720 panel. Rows are stored bottom-up
 * because the panel is mounted upside down. The mapping is cached (HCFBIOSET_MMAP_CACHE) and
 * written back with one cacheflush() per frame; /dev/tty1 is in KD_GRAPHICS while we run.
 * Everything is restored on any exit or signal.
 *
 * The LuxMIPS system panel (hold MENU) is drawn over the game area while the game is frozen:
 * no double buffering, so the picture under the panel stays and the panel is redrawn only when
 * it changes.
 *
 * Stand-in display (laptop/qemu, or LUXANTI_SHOTS=<dir> on the projector): the same bottom-up
 * RGB565 buffer lives in memory; la_shot() writes what the panel would show as PNG.
 *
 * Environment: LUXANTI_FB=WxH (framebuffer mode), LUXANTI_BAR=n (legend bar width). */
#include "luxanti.h"
#include "../luxcube/lc_font.h"
#include "../luxmenu/gamepad_focus.h"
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
#include <unistd.h>
#include <png.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/kd.h>

#include "../luxgame.h"	/* hcfb ioctls; cacheflush() also in laptop builds */

#ifdef __mips__
#define LA_PROJECTOR 1
#else
#define LA_PROJECTOR 0
#endif

int la_standin;
const char *la_shot_dir = ".";

static int fb_w = 384, fb_h = 216, bar_w = 48, game_w, game_h;
static int fbfd = -1, ttyfd = -1, pitch;	/* pitch in pixels */
static struct fb_var_screeninfo orig;
static int orig_valid, panel_w = 1280, panel_h = 720;
static uint16_t *fb;
static size_t fb_bytes;
static int fb_mapped;
static volatile sig_atomic_t restored;

static char shot_name[64];
static void write_shot(void);
static char status_text[16];
static unsigned legend_key = ~0u;

void la_display_restore(void)
{
	struct hcfb_scale unity = { (uint16_t)panel_w, (uint16_t)panel_h, (uint16_t)panel_w, (uint16_t)panel_h };

	if (restored)
		return;
	restored = 1;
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
	la_input_close();		/* terminal back to cooked mode, input devices released */
	la_display_restore();
	signal(sig, SIG_DFL);
	raise(sig);
}

static void parse_geometry(void)
{
	const char *s = getenv("LUXANTI_FB");
	int w, h;

	if (s && sscanf(s, "%dx%d", &w, &h) == 2 && w >= 160 && h >= 120 && w <= 1280 && h <= 720) {
		fb_w = w & ~1;
		fb_h = h;
	}
	if ((s = getenv("LUXANTI_BAR")))
		bar_w = atoi(s);
	if (bar_w < 0 || fb_w - 2 * bar_w < 160)
		bar_w = 0;
	game_w = fb_w - 2 * bar_w;
	game_h = fb_h;
}

static int open_projector(void)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	struct hcfb_scale scale;

	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &orig)) {
		fprintf(stderr, LA_NAME ": /dev/fb0: %s\n", strerror(errno));
		return -1;
	}
	orig_valid = 1;
	panel_w = (int)orig.xres;
	panel_h = (int)orig.yres;
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);	/* the text console stops drawing */

	var = orig;
	var.xres = var.xres_virtual = (uint32_t)fb_w;
	var.yres = var.yres_virtual = (uint32_t)fb_h;
	var.xoffset = var.yoffset = 0;
	var.bits_per_pixel = 16;		/* RGB565, as luxdoom and luxcube */
	var.green.length = 6;
	var.transp.length = 0;
	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	scale = (struct hcfb_scale){ (uint16_t)fb_w, (uint16_t)fb_h, (uint16_t)panel_w, (uint16_t)panel_h };
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &var) || ioctl(fbfd, HCFBIOSET_SCALE, &scale) ||
	    ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) || fix.line_length < (uint32_t)fb_w * 2) {
		fprintf(stderr, LA_NAME ": cannot switch the framebuffer to %dx%d RGB565: %s\n",
			fb_w, fb_h, strerror(errno));
		return -1;
	}
	pitch = (int)fix.line_length / 2;
	fb_bytes = (size_t)fix.line_length * (size_t)fb_h;
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);	/* cached + one write-back per frame: several times faster */
	fb = (uint16_t *)mmap(NULL, fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	if (fb == MAP_FAILED) {
		fb = NULL;
		fprintf(stderr, LA_NAME ": mmap /dev/fb0: %s\n", strerror(errno));
		return -1;
	}
	fb_mapped = 1;
	return 0;
}

/* only the projector's own framebuffer driver is touched (qemu-mipsel on the laptop would
 * otherwise reach the laptop's /dev/fb0 and /dev/tty1) */
static int projector_fb(void)
{
	char name[32] = "";
	FILE *f = fopen("/sys/class/graphics/fb0/name", "r");

	if (f) {
		if (!fgets(name, sizeof(name), f))
			name[0] = '\0';
		fclose(f);
	}
	return LA_PROJECTOR && !strncmp(name, "hcfb", 4);
}

int la_display_init(int *gw, int *gh)
{
	const char *shots = getenv("LUXANTI_SHOTS");

	parse_geometry();
	la_standin = !projector_fb() || (shots && *shots);
	if (shots && *shots)
		la_shot_dir = shots;
	atexit(la_display_restore);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGQUIT, on_signal);
	signal(SIGSEGV, on_signal);
	signal(SIGABRT, on_signal);

	if (!la_standin && open_projector()) {
		la_display_restore();
		return -1;
	}
	if (la_standin) {
		pitch = fb_w;
		fb_bytes = (size_t)fb_w * fb_h * 2;
		fb = (uint16_t *)calloc(1, fb_bytes);
		if (!fb)
			return -1;
	}
	memset(fb, 0, fb_bytes);
	cacheflush(fb, (int)fb_bytes, DCACHE);
	fprintf(stderr, LA_NAME ": %dx%d game + 2x%d legend = %dx%d RGB565 -> %s %dx%d\n",
		game_w, game_h, bar_w, fb_w, fb_h,
		la_standin ? "stand-in (memory/PNG), would scale to" : "hardware scaler ->", panel_w, panel_h);
	*gw = game_w;
	*gh = game_h;
	return 0;
}

/* (x, y) in panel orientation, top-left origin; stored bottom-up */
static inline void put_px(int x, int y, uint16_t c)
{
	if (x < 0 || y < 0 || x >= fb_w || y >= fb_h)
		return;
	fb[(size_t)(fb_h - 1 - y) * pitch + x] = c;
}

static void fill(int x0, int y0, int w, int h, uint16_t c)
{
	for (int y = y0; y < y0 + h; y++)
		for (int x = x0; x < x0 + w; x++)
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

		if (!g)
			continue;
		for (int r = 0; r < LC_GLYPH_H; r++)
			for (int b = 0; b < LC_GLYPH_W; b++)
				if (g[r] & (0x10 >> b))
					put_px(x + b, y + r, c);
	}
}

static int text_w(const char *t)
{
	return t[0] ? (int)strlen(t) * LC_ADVANCE - 1 : 0;
}

static void label(int x0, int y, const char *t, uint16_t c)
{
	text(x0 + (bar_w - text_w(t)) / 2, y, t, c);
}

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
static void draw_pad_legend(int menu)
{
	int r = fb_w - bar_w;

	if (menu == 2) {
		pair(0, 8, "\1\2", "SELECT");
		pair(0, 32, "\3\4", "VOLUME");
		pair(r, 8, "\5", "CHOOSE");
		pair(r, 32, "\6", "CLOSE");
		pair(r, 56, "L1 R1", "VOLUME");
	} else if (menu) {
		pair(0, 8, "L STICK", "POINTER");
		pair(0, 32, "\1\2\3\4", "MOVE");
		pair(r, 8, "\5", "CLICK");
		pair(r, 32, "\7", "R-CLICK");
		pair(r, 56, "\6", "CLOSE");
		pair(r, 80, "L1 R1", "SCROLL");
	} else {
		pair(0, 8, "L STICK", "WALK");
		pair(0, 32, "R STICK", "LOOK");
		pair(0, 56, "\5", "JUMP");
		pair(0, 80, "\10", "INVENT.");
		pair(0, 104, "\6", "SNEAK");
		pair(0, 128, "CREATE", "FLY");
		pair(r, 8, "R2", "DIG");
		pair(r, 32, "L2", "PLACE");
		pair(r, 56, "L1 R1", "HOTBAR");
		pair(r, 80, "\7", "DROP");
		pair(r, 104, "OPTIONS", "PAUSE");
	}
	if (status_text[0])
		choice(r, fb_h - 40, status_text, 1);
	if (menu != 2) {
		label(0, fb_h - 31, "PS", C_KEY);
		label(0, fb_h - 22, "SYSTEM", C_DOES);
	}
}

static void draw_legend(int menu, int mode)
{
	int r = fb_w - bar_w;
	int managed = luxmenu_game_managed();

	fill(0, 0, bar_w, fb_h, C_BAR);
	fill(r, 0, bar_w, fb_h, C_BAR);
	if (la_input_pad()) {
		draw_pad_legend(menu);
		return;
	}
	if (menu == 2) {			/* system panel */
		pair(0, 8, "\1\2", "SELECT");
		pair(0, 32, "\3\4", "VOLUME");
		pair(r, 8, "OK", "CHOOSE");
		pair(r, 32, "BACK", "CLOSE");
		pair(r, 56, "VOL-+", "VOLUME");
		pair(r, 80, "MUTE", "MUTE");
	} else if (menu) {			/* a Luanti menu / formspec: the D-pad moves a pointer */
		pair(0, 8, "\1\2\3\4", "POINTER");
		pair(r, 8, "OK", "CLICK");
		pair(r, 32, "PLAY", "R-CLICK");
		pair(r, 56, "BACK", "CLOSE");
		pair(r, 80, "VOL-+", managed ? "VOLUME" : "SCROLL");
	} else {
		pair(0, 8, "\1\2", mode == LA_LOOK ? "LOOK" : "WALK");
		pair(0, 32, "\3\4", "TURN");
		if (managed) pair(0, 56, "INPUT", "SOURCE");
		else {
			label(0, 56, "INPUT", C_KEY);
			choice(0, 67, "WALK", mode == LA_WALK);
			choice(0, 79, "LOOK", mode == LA_LOOK);
		}
		pair(0, 98, "PLAY", "JUMP");
		pair(r, 8, "OK", "PLACE");
		pair(r, 32, "BACK", "DIG");
		pair(r, 56, "VOL-+", managed ? "VOLUME" : "HOTBAR");
		pair(r, 80, "MUTE", managed ? "MUTE" : "INVENT.");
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

static void update_legend(void)
{
	int menu = la_input_menu(), mode = la_input_mode();
	unsigned key = (unsigned)(menu | mode << 2 | la_input_pad() << 4) ^ (unsigned)status_text[0] << 8;

	if (!bar_w || key == legend_key)
		return;
	legend_key = key;
	draw_legend(menu, mode);
}

void la_legend_dirty(void)
{
	legend_key = ~0u;
}

/*########################################################################################################################*
*-----------------------------------------------------System panel--------------------------------------------------------*
*#########################################################################################################################*/
#define C_PANEL	RGB565(8, 8, 8)
#define C_BOOST	RGB565(255, 70, 0)	/* red-orange: volume above unity */
#define C_HINT	RGB565(128, 128, 128)

void la_panel_draw(int sel, int level, int muted)
{
	static const char *const items[3] = { "VOLUME", "RESUME", "EXIT GAME" };
	int w = game_w - 24 < 232 ? game_w - 24 : 232, h = 104;
	int x0 = bar_w + (game_w - w) / 2, y0 = (game_h - h) / 2, bx = x0 + (w - LUXVOL_MAX * 6) / 2;
	char num[16];

	update_legend();
	fill(x0, y0, w, h, C_PANEL);
	fill(x0, y0, w, 1, C_KEY); fill(x0, y0 + h - 1, w, 1, C_KEY);
	fill(x0, y0, 1, h, C_KEY); fill(x0 + w - 1, y0, 1, h, C_KEY);
	text(x0 + (w - text_w("SYSTEM")) / 2, y0 + 7, "SYSTEM", C_KEY);
	for (int i = 0; i < 3; i++) {
		int y = y0 + 24 + (i ? 14 + i * 16 : 0);

		if (i == sel)
			text(bx - 10, y, ">", C_KEY);
		text(bx, y, items[i], i == sel ? C_KEY : C_DOES);
	}
	/* 30 cells, a white tick at unity (25), the boost cells 26-30 in red-orange */
	for (int cell = 1; cell <= LUXVOL_MAX; cell++) {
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
	la_display_flush();
}

void la_display_flush(void)
{
	if (!fb)
		return;
	cacheflush(fb, (int)fb_bytes, DCACHE);
	if (shot_name[0])
		write_shot();
}

void la_status(const char *t)
{
	snprintf(status_text, sizeof(status_text), "%s", t ? t : "");
	if (!fb)
		return;
	update_legend();
	cacheflush(fb, (int)fb_bytes, DCACHE);	/* shown now: the caller is about to be busy */
}

/*########################################################################################################################*
*--------------------------------------------------------Screenshots------------------------------------------------------*
*#########################################################################################################################*/
void la_shot(const char *name)
{
	snprintf(shot_name, sizeof(shot_name), "%s", name);
}

static void write_shot(void)
{
	char path[600];
	FILE *f;
	png_structp png;
	png_infop info;
	static uint8_t row[1280 * 3];

	snprintf(path, sizeof(path), "%s/%s.png", la_shot_dir, shot_name);
	shot_name[0] = '\0';
	if (!(f = fopen(path, "wb"))) {
		fprintf(stderr, LA_NAME ": cannot create %s\n", path);
		return;
	}
	png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	info = png ? png_create_info_struct(png) : NULL;
	if (!info || setjmp(png_jmpbuf(png))) {
		png_destroy_write_struct(&png, &info);
		fclose(f);
		fprintf(stderr, LA_NAME ": FAILED %s\n", path);
		return;
	}
	png_init_io(png, f);
	png_set_IHDR(png, info, (png_uint_32)fb_w, (png_uint_32)fb_h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
		PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);
	for (int y = 0; y < fb_h; y++) {
		const uint16_t *s = fb + (size_t)(fb_h - 1 - y) * pitch;	/* back to top-down */

		for (int x = 0; x < fb_w; x++) {
			unsigned c = s[x], r = c >> 11, g = (c >> 5) & 63, b = c & 31;

			row[3 * x] = (uint8_t)(r << 3 | r >> 2);
			row[3 * x + 1] = (uint8_t)(g << 2 | g >> 4);
			row[3 * x + 2] = (uint8_t)(b << 3 | b >> 2);
		}
		png_write_row(png, row);
	}
	png_write_end(png, NULL);
	png_destroy_write_struct(&png, &info);
	fclose(f);
	fprintf(stderr, LA_NAME ": wrote %s\n", path);
}

/*########################################################################################################################*
*-----------------------------------------------------Presenting frames---------------------------------------------------*
*#########################################################################################################################*/
/* 0xAARRGGBB -> RGB565 */
#define TO565(c) (uint16_t)((((c) >> 8) & 0xF800) | (((c) >> 5) & 0x07E0) | (((c) >> 3) & 0x001F))

void la_present(const uint32_t *src, int w, int h)
{
	const int stride = w;		/* source row length, also when only game_w pixels fit */

	la_mark(LA_MARK_PRESENT);
	if (w > game_w)
		w = game_w;
	if (h > game_h)
		h = game_h;
	for (int y = 0; y < h; y++) {
		const uint32_t *s = src + (size_t)y * stride;
		uint16_t *d = fb + (size_t)(fb_h - 1 - y) * pitch + bar_w;	/* bottom-up panel */
		int x = 0;

		while (x < w && ((uintptr_t)(d + x) & 31))	/* up to a cache line boundary */
			d[x] = TO565(s[x]), x++;
		for (; x + 16 <= w; x += 16) {			/* whole 32-byte lines */
			uint32_t *o = (uint32_t *)(d + x);
			const uint32_t *i = s + x;

			LA_PREFETCH(i + 64);
			LA_PREFETCH(i + 72);
			LA_PREPARE_FOR_STORE(o);	/* no DRAM read for a line we overwrite */
			for (int k = 0; k < 8; k++)	/* two pixels per store (little endian) */
				o[k] = (uint32_t)TO565(i[2 * k]) | (uint32_t)TO565(i[2 * k + 1]) << 16;
		}
		for (; x < w; x++)
			d[x] = TO565(s[x]);
	}
	update_legend();
	cacheflush(fb, (int)fb_bytes, DCACHE);	/* cached mapping: push the frame out */
	if (shot_name[0])
		write_shot();
	la_mark(LA_MARK_PRESENTED);
}

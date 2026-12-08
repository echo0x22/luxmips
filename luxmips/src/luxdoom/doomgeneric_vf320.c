/* SPDX-License-Identifier: GPL-2.0-only */
/* luxdoom: doomgeneric platform layer for the VF320 projector (LuxMIPS).
 *
 * Doom renders a 432x200 8-bit picture (widescreen: patches/0001-widescreen.patch); we turn
 * the palette into an RGB565 lookup table, write the frame into a 16-bit framebuffer mode of
 * the same size and let the graphics layer's hardware scaler stretch it to the 1280x720 panel
 * (432x200 at Doom's 1.2 pixel aspect is 16:9). Rows are written bottom-up because the panel
 * is mounted upside down. Same tricks as luxcast-rx. The picture is read straight from
 * I_VideoBuffer (patches/0003: no copy into DG_ScreenBuffer).
 *
 * Input: every /dev/input/event* device (the infrared remote, USB keyboards) plus the controlling terminal when started from an SSH session (terminals
 * give no key-release events, so terminal keys are released after a short hold).
 * The screen console is put into KD_GRAPHICS so nothing draws over the game. */
#include "doomkeys.h"
#include "doomgeneric.h"
#include "m_argv.h"
#include "w_wad.h"
#include "z_zone.h"
#include "doomstat.h"
#include "s_sound.h"
#include "sounds.h"
#include "../luxvol/luxvol.h"
#include "d_event.h"

#undef KEY_TAB
#undef KEY_ENTER
#undef KEY_BACKSPACE
#undef KEY_MINUS
#undef KEY_F1
#undef KEY_F2
#undef KEY_F3
#undef KEY_F4
#undef KEY_F5
#undef KEY_F6
#undef KEY_F7
#undef KEY_F8
#undef KEY_F9
#undef KEY_F10
#undef KEY_F11
#undef KEY_F12
#undef KEY_EQUALS
#define DK_TAB		9
#define DK_ENTER	13
#define DK_BACKSPACE	0x7f
#define DK_MINUS	0x2d
#define DK_EQUALS	0x3d
#define DK_F(n)		(0x80 + 0x3a + (n))

#include <dirent.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/cachectl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define LUXMENU_GAME_INPUT
#include "../luxmenu/gamepad_focus.h"
#include "../luxpadmap.h"	/* after the #undefs: it includes linux/input.h */
#include "../luxgame.h"		/* hcfb ioctls */

struct color { uint32_t b:8; uint32_t g:8; uint32_t r:8; uint32_t a:8; };
extern struct color colors[256];
extern boolean palette_changed;
extern byte *I_VideoBuffer;		/* the 8-bit picture Doom draws (i_video.c) */

extern int key_nextweapon, key_prevweapon, joybspeed;

#define FB_W	432			/* widescreen: the whole 16:9 frame is game (patches/) */
#define FB_H	200
#define EDGE_W	56			/* where the legend overlay goes, left and right */

static int fbfd = -1, ttyfd = -1, inputs[16], ninputs;
static struct luxmenu_pad_focus pad_focus;
static int pad_fd = -1;			/* the game controller, if any (code further down) */
static void pad_open(int fd);
static void pad_post(void);
static struct fb_var_screeninfo orig;
static uint8_t *fb = MAP_FAILED;
static uint16_t *paint;			/* = fb; put_px draws here */
static uint16_t lut[256];
/* Ordered dither (4x4 Bayer) of the palette to RGB565: one palette per position in the 4x4 cell,
 * so the present stays one lookup per pixel (8 KB, fits the L1). The dark ramps that RGB565
 * merges into bands come back as fine patterns. LUXDOOM_DITHER=0 turns it off. */
static uint16_t dlut[4][4][256];
static int dither = 1;
static const uint8_t bayer4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
static struct termios term_orig;
static int term_raw;

static uint32_t legend_until;		/* the legend overlay is shown until then (ms) */

/* System panel: hold MENU. Volume (the system's, luxvol), resume, exit. The game pauses while
 * it is open. Short MENU still opens Doom's own menu (sent on release). The remote is grabbed
 * (EVIOCGRAB), so VOL/MUTE are game keys here and the luxvol daemon does not see them. */
#define PANEL_HOLD_MS	700
#define PANEL_SEQ_MS	700		/* MENU tapped, then INPUT within this time: panel */
static uint32_t menu_since;		/* 0 = not held */
static uint32_t menu_tapped;		/* time of the last short MENU, 0 = none */
static uint32_t panel_pending;		/* waiting for Doom's menu to close before pausing */
static int panel_open, panel_sel, we_paused, vol_level, vol_muted;
static int panel_dirty;		/* redraw the panel once; the picture underneath is frozen */
int luxdoom_quiet;			/* read by the sound mixer: no sound while the panel is open */

/* key queue: (pressed << 8) | doom key */
static unsigned short queue[64];
static unsigned qr, qw;
static void push(int pressed, unsigned char key)
{
	if (!key || qw - qr >= 64)
		return;
	queue[qw++ % 64] = (unsigned short)(pressed << 8 | key);
}

/* a key pressed and released at once */
static void tap(unsigned char key)
{
	push(1, key);
	push(0, key);
}

/* terminal keys: no release events; release after HOLD_MS without a repeat */
#define HOLD_MS 140
static struct { unsigned char key; uint32_t until; } held[8];

static void restore(void)
{
	struct hcfb_scale unity = { 1280, 720, 1280, 720 };

	if (fb != MAP_FAILED) {
		memset(fb, 0, FB_W * FB_H * 2);
		cacheflush(fb, FB_W * FB_H * 2, DCACHE);
		munmap(fb, FB_W * FB_H * 2);
		fb = MAP_FAILED;
	}
	if (fbfd >= 0) {
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);
		ioctl(fbfd, HCFBIOSET_SCALE, &unity);
		orig.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		ioctl(fbfd, FBIOPUT_VSCREENINFO, &orig);
		close(fbfd);
		fbfd = -1;
	}
	if (ttyfd >= 0) {
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		close(ttyfd);
		ttyfd = -1;
	}
	if (term_raw)
		tcsetattr(0, TCSANOW, &term_orig);
	term_raw = 0;
}

static void on_signal(int sig)
{
	restore();
	signal(sig, SIG_DFL);
	raise(sig);
}

/* Every input device except a controller's accelerometer. The first game controller goes to
 * the pad code further down; every other device is grabbed so that nothing else sees its keys. */
static void open_inputs(void)
{
	struct dirent *de;
	DIR *dir = opendir("/dev/input");

	while (dir && (de = readdir(dir)) && ninputs < 16) {
		char path[64];
		int fd;

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0 && luxpad_is_motion_sensor(fd)) {
			close(fd);			/* a controller's accelerometer: a flood of events for nobody */
		} else if (fd >= 0) {
			if (pad_fd < 0 && luxpad_is_gamepad(fd)) {
				luxmenu_pad_open(&pad_focus, fd);
				pad_open(fd);
			} else ioctl(fd, EVIOCGRAB, 1);
			inputs[ninputs++] = fd;
		}
	}
	if (dir)
		closedir(dir);
}

/* started from an SSH session: read the terminal's keys one by one, without echo */
static void terminal_raw(void)
{
	if (isatty(0) && !tcgetattr(0, &term_orig)) {
		struct termios t = term_orig;

		cfmakeraw(&t);
		t.c_oflag |= OPOST | ONLCR;		/* keep the log readable */
		tcsetattr(0, TCSANOW, &t);
		fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
		term_raw = 1;
	}
}

void DG_Init(void)
{
	struct fb_var_screeninfo var;
	struct hcfb_scale scale = { FB_W, FB_H, 1280, 720 };

	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &orig)) {
		perror("luxdoom: /dev/fb0");
		exit(1);
	}
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);	/* the text console stops drawing */
	atexit(restore);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);

	var = orig;
	var.xres = var.xres_virtual = FB_W;
	var.yres = var.yres_virtual = FB_H;
	var.xoffset = var.yoffset = 0;
	var.bits_per_pixel = 16;
	var.green.length = 6;
	var.transp.length = 0;
	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &var) || ioctl(fbfd, HCFBIOSET_SCALE, &scale)) {
		perror("luxdoom: framebuffer mode");
		exit(1);
	}
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fb = mmap(NULL, FB_W * FB_H * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	if (fb == MAP_FAILED) {
		perror("luxdoom: mmap");
		exit(1);
	}
	paint = (uint16_t *)fb;
	memset(fb, 0, FB_W * FB_H * 2);
	cacheflush(fb, FB_W * FB_H * 2, DCACHE);

	const char *e = getenv("LUXDOOM_DITHER");
	dither = !e || atoi(e) != 0;

	key_nextweapon = ']';		/* the remote's mute key cycles weapons */
	key_prevweapon = '[';
	joybspeed = 31;			/* >= MAX_JOY_BUTTONS: always run */

	open_inputs();
	terminal_raw();
	fprintf(stderr, "luxdoom: %dx%d -> hardware scaler -> 1280x720, %d input devices%s\n",
		FB_W, FB_H, ninputs, term_raw ? ", terminal keys" : "");
}

/* ---- remote legend over the darkened picture edges, drawn with Doom's own HUD font (STCFNxxx) ---- */
#define AMBER	0xFE20	/* RGB565 of roughly (255,196,0): key names */
#define GREY	0xDEFB	/* (222,222,222): what the key does */
#define DIM	0x4208

/* The legend's label pixels never change, so they are recorded once (put_px in recording mode,
 * in paint order) and stamped row by row in convert_frame, each row right after it is converted
 * and its edges darkened, while it is still in the cache: no second full frame to copy, and the
 * scanout never sees a row without its legend. Row y: stamps[stamp_row[y] .. stamp_row[y + 1]). */
struct stamp { uint16_t x, c; };
static struct stamp *stamps;
static uint16_t stamp_row[FB_H + 1];
static int recording;			/* 1: count the pixels per row, 2: store them */
static int legend_built;

static void put_px(int x, int y, uint16_t c)
{
	if (x < 0 || y < 0 || x >= FB_W || y >= FB_H)
		return;
	if (recording == 1) {
		stamp_row[y + 1]++;
		return;
	}
	if (recording == 2) {
		stamps[stamp_row[y]++] = (struct stamp){ (uint16_t)x, c };	/* advances to the row's end */
		return;
	}
	paint[(size_t)(FB_H - 1 - y) * FB_W + x] = c;	/* bottom-up panel */
}

/* c scaled by brightness 0..255 */
static uint16_t shade(uint16_t c, int br)
{
	int r = (c >> 11) * br / 255, g = ((c >> 5) & 63) * br / 255, b = (c & 31) * br / 255;

	return (uint16_t)(r << 11 | g << 5 | b);
}

/* The font patch for ch (lower case is drawn as upper case); NULL when the font has none,
 * which is drawn as a 4 pixel gap. */
static const uint8_t *font_patch(char ch)
{
	char name[9];

	if (ch >= 'a' && ch <= 'z')
		ch -= 32;
	if (ch < 33 || ch > 95)
		return NULL;
	snprintf(name, sizeof(name), "STCFN%.3d", ch);
	if (W_CheckNumForName(name) < 0)
		return NULL;
	return W_CacheLumpName(name, PU_STATIC);
}

/* Draw one glyph patch in colour c, keeping the font's own shading (brightness of each
 * pixel's colour in the base palette PLAYPAL, normalised to the glyph's brightest pixel). */
static int glyph(int x, int y, char ch, uint16_t c)
{
	static const uint8_t *pal;
	const uint8_t *p = font_patch(ch);
	int w, col;

	if (!p)
		return 4;
	if (!pal)
		pal = W_CacheLumpName("PLAYPAL", PU_STATIC);
	w = p[0] | p[1] << 8;
	for (col = 0; col < w; col++) {
		const uint8_t *post = p + (p[8 + 4 * col] | p[9 + 4 * col] << 8 | p[10 + 4 * col] << 16);

		while (post[0] != 0xff) {
			int top = post[0], len = post[1], i;

			for (i = 0; i < len; i++) {
				const uint8_t *rgb = pal + 3 * post[3 + i];
				int br = rgb[0] > rgb[1] ? rgb[0] : rgb[1];

				br = br > rgb[2] ? br : rgb[2];
				br = br * 255 / 200;		/* the font's red peaks near 200 */
				put_px(x + col, y + top + i, shade(c, br > 255 ? 255 : br));
			}
			post += len + 4;
		}
	}
	return w;
}

static int text_width(const char *t)
{
	int w = 0;

	for (; *t; t++) {
		const uint8_t *p = font_patch(*t);

		w += p ? p[0] : 4;
	}
	return w;
}

/* centred in the edge strip that starts at x0 */
static void label(int x0, int y, const char *t, uint16_t c)
{
	int x = x0 + (EDGE_W - text_width(t)) / 2;

	for (; *t; t++)
		x += glyph(x, y, *t, c);
}

static const struct { const char *key, *does; } legend_l[] = {
	{ "DPAD", "MOVE" }, { "OK", "FIRE" }, { "BACK", "USE" },
}, legend_r[] = {
	{ "VOL", "STRAFE" }, { "MUTE", "WEAPON" }, { "INPUT", "MAP" },
};
static const char *const managed_actions[] = { "VOLUME", "MUTE", "SOURCE" };

/* the strips under the legend: the game picture darkened to a third, two RGB565 pixels per
 * word (the masks keep each pixel's shifted bits out of its neighbour) */
static inline uint32_t darken2(uint32_t c)
{
	return (c >> 2 & 0x39e739e7) + (c >> 3 & 0x18e318e3);
}

static void legend_labels(void)
{
	int i, y;
	const int managed = luxmenu_game_managed();

	for (i = 0, y = 34; i < 3; i++, y += 36) {
		label(0, y, legend_l[i].key, AMBER);
		label(0, y + 11, legend_l[i].does, GREY);
	}
	if (!managed)
		label(0, 142, "HOLD", AMBER);
	label(0, 153, "MENU", AMBER);
	label(0, 164, "SYSTEM", GREY);
	for (i = 0, y = 34; i < 3; i++, y += 36) {
		label(FB_W - EDGE_W, y, legend_r[i].key, AMBER);
		label(FB_W - EDGE_W, y + 11, managed ? managed_actions[i] : legend_r[i].does, GREY);
	}
	label(FB_W - EDGE_W, 142, "PLAY", AMBER);
	label(FB_W - EDGE_W, 153, "YES", GREY);
}

/* Record the legend's pixels once: count them per row, then store them in the same order. */
static void build_legend(void)
{
	uint16_t start[FB_H];
	int y;

	legend_built = 1;
	memset(stamp_row, 0, sizeof(stamp_row));
	recording = 1;
	legend_labels();
	for (y = 0; y < FB_H; y++)
		stamp_row[y + 1] += stamp_row[y];
	stamps = malloc(stamp_row[FB_H] * sizeof(*stamps) + 1);
	if (stamps) {
		memcpy(start, stamp_row, sizeof(start));
		recording = 2;
		legend_labels();		/* each stamp_row[y] ends at the next row's start */
		memcpy(stamp_row, start, sizeof(start));
	} else {
		memset(stamp_row, 0, sizeof(stamp_row));	/* only the darkened edges */
	}
	recording = 0;
}

static void text_at(int x, int y, const char *t, uint16_t c)
{
	for (; *t; t++)
		x += glyph(x, y, *t, c);
}

static void fill(int x0, int y0, int w, int h, uint16_t c)
{
	int x, y;

	for (y = y0; y < y0 + h; y++)
		for (x = x0; x < x0 + w; x++)
			put_px(x, y, c);
}

/* The panel, drawn over the paused picture every frame while open. */
static void draw_panel(void)
{
	static const char *items[3] = { "VOLUME", "RESUME", "EXIT GAME" };
	int w = 240, h = 112, x0 = (FB_W - w) / 2, y0 = 44, i, cell;
	char num[24];

	fill(x0, y0, w, h, 0x0841);			/* near black */
	fill(x0, y0, w, 1, AMBER); fill(x0, y0 + h - 1, w, 1, AMBER);
	fill(x0, y0, 1, h, AMBER); fill(x0 + w - 1, y0, 1, h, AMBER);
	text_at(x0 + (w - text_width("SYSTEM")) / 2, y0 + 8, "SYSTEM", AMBER);
	for (i = 0; i < 3; i++) {
		int y = y0 + 28 + i * 26;

		if (i == panel_sel)
			text_at(x0 + 10, y, ">", AMBER);
		text_at(x0 + 22, y, items[i], i == panel_sel ? AMBER : GREY);
	}
	/* volume: 30 cells, a white tick at unity, the boost cells in red-orange */
	for (cell = 1; cell <= LUXVOL_MAX; cell++) {
		int cx = x0 + 22 + (cell - 1) * 6, on = !vol_muted && cell <= vol_level;
		uint16_t c = on ? (cell > LUXVOL_UNITY ? 0xFA20 : AMBER) : DIM;

		fill(cx, y0 + 40, 5, 6, c);
	}
	fill(x0 + 22 + LUXVOL_UNITY * 6 - 1, y0 + 38, 1, 10, 0xFFFF);
	if (vol_muted)
		snprintf(num, sizeof(num), "MUTED");
	else
		snprintf(num, sizeof(num), "%d", vol_level);
	text_at(x0 + w - 12 - text_width(num), y0 + 28, num, panel_sel == 0 ? AMBER : GREY);
	text_at(x0 + (w - text_width("ALSO: MENU THEN INPUT")) / 2, y0 + h - 14, "ALSO: MENU THEN INPUT", 0x8410);
}

static void panel_toggle(int open)
{
	if (open == panel_open)
		return;
	panel_open = open;
	luxdoom_quiet = open;
	panel_dirty = 1;
	if (open) {
		luxvol_load(&vol_level, &vol_muted);
		panel_sel = 0;
		we_paused = !paused && !menuactive;
	}
	if (we_paused)				/* Doom's own pause key toggles the game */
		tap(KEY_PAUSE);
	if (!open) {
		we_paused = 0;
		legend_until = DG_GetTicksMs() + 4000;	/* a reminder after the panel */
	}
}

/* +1/-1: one volume step, 0: mute on/off (luxgame.h; there is no laptop stand-in build) */
static void vol_change(int step)
{
	luxgame_vol_change(&vol_level, &vol_muted, step, 0, "luxdoom");
}

static void panel_key(unsigned code)
{
	panel_dirty = 1;
	switch (code) {
	case KEY_UP: panel_sel = (panel_sel + 2) % 3; break;
	case KEY_DOWN: panel_sel = (panel_sel + 1) % 3; break;
	case KEY_LEFT: case KEY_VOLUMEDOWN: case KEY_RIGHT: case KEY_VOLUMEUP:
		if (panel_sel == 0 || code == KEY_VOLUMEDOWN || code == KEY_VOLUMEUP)
			vol_change(code == KEY_RIGHT || code == KEY_VOLUMEUP ? 1 : -1);
		break;
	case KEY_MUTE:
		vol_change(0);
		break;
	case KEY_OK:
		if (panel_sel == 1)
			panel_toggle(0);
		else if (panel_sel == 2)
			exit(0);
		else
			vol_change(0);
		break;
	case KEY_EXIT: case KEY_BACK: case KEY_MENU: case KEY_HOME:
		panel_toggle(0);
		break;
	}
}

/* A palette channel v (0-255) at n levels (31 or 63), dithered: at the Bayer threshold t (0-15)
 * the level is (v * n * 32 + (2 * t + 1) * 255) / (255 * 32), which is the returned level for
 * t < *k and one more from t = *k on (16: never). */
static unsigned dither_split(unsigned v, unsigned n, unsigned *k)
{
	unsigned a = v * n * 32, q = a / (255 * 32);

	*k = ((q + 1) * 255 * 32 - a + 254) / 255 / 2;
	return q;
}

static void palette_tables(void)
{
	int i, x, y;

	for (i = 0; i < 256; i++) {
		unsigned r = colors[i].r, g = colors[i].g, b = colors[i].b, kr, kg, kb, base;

		lut[i] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
		if (!dither)
			continue;
		base = dither_split(r, 31, &kr) << 11 | dither_split(g, 63, &kg) << 5 | dither_split(b, 31, &kb);

		for (y = 0; y < 4; y++)
			for (x = 0; x < 4; x++) {
				unsigned t = bayer4[y][x];

				dlut[y][x][i] = (uint16_t)(base + (t >= kr) * 0x800 + (t >= kg) * 0x20 + (t >= kb));
			}
	}
}

/* MIPS PrepareForStore: take a 32-byte cache line that is about to be overwritten completely
 * into the cache without reading it from DRAM first (the D-cache allocates on write, so every
 * frame used to read the old frame back). Only for whole lines that are written right after:
 * fb comes from mmap (page aligned) and a row is 27 whole lines. */
#define LINE_PX	16
_Static_assert(FB_W % LINE_PX == 0, "frame rows must be whole cache lines");
_Static_assert(EDGE_W % 2 == 0 && FB_W % 2 == 0, "the edge strips are darkened two pixels per word");
/* l[i] with the DSP ASE's indexed load: GCC keeps lhu with an offset and a separate add */
static inline uint16_t lut_at(const uint16_t *l, unsigned i)
{
#if defined(__mips__) && defined(__mips_dsp)
	int v;

	__asm__("lhx %0, %1(%2)" : "=r"(v) : "r"(i * 2), "r"(l), "m"(*(const uint16_t (*)[256])l));
	return (uint16_t)v;
#else
	return l[i];
#endif
}

static inline void claim_line(uint16_t *p)
{
#ifdef __mips__
	__asm__ volatile("pref 30, 0(%0)" : : "r"(p) : "memory");
#else
	(void)p;
#endif
}

/* the 8-bit picture into the 16-bit frame dst (the cached fb mapping), rows bottom-up; with
 * the legend, each row's edges are darkened and its label pixels stamped right away */
static void convert_frame(uint16_t *dst, const uint8_t *src, int legend)
{
	int x, x0, y;

	for (y = 0; y < FB_H; y++, src += DOOMGENERIC_RESX) {
		uint16_t *d = dst + (size_t)(FB_H - 1 - y) * FB_W;

		if (dither) {
			const uint16_t (*l)[256] = dlut[y & 3];

			for (x0 = 0; x0 < DOOMGENERIC_RESX; x0 += LINE_PX) {
				claim_line(d + x0);
#pragma GCC unroll 4
				for (x = x0; x < x0 + LINE_PX; x += 4) {
					d[x] = lut_at(l[0], src[x]);
					d[x + 1] = lut_at(l[1], src[x + 1]);
					d[x + 2] = lut_at(l[2], src[x + 2]);
					d[x + 3] = lut_at(l[3], src[x + 3]);
				}
			}
		} else {
			for (x0 = 0; x0 < DOOMGENERIC_RESX; x0 += LINE_PX) {
				claim_line(d + x0);
#pragma GCC unroll 16
				for (x = x0; x < x0 + LINE_PX; x++)
					d[x] = lut_at(lut, src[x]);
			}
		}
		if (legend) {
			const struct stamp *s = stamps + stamp_row[y], *e = stamps + stamp_row[y + 1];
			uint32_t *l2 = (uint32_t *)d, *r2 = (uint32_t *)(d + FB_W - EDGE_W);

			for (x = 0; x < EDGE_W / 2; x++) {
				l2[x] = darken2(l2[x]);
				r2[x] = darken2(r2[x]);
			}
			for (; s < e; s++)
				d[s->x] = s->c;
		}
	}
}

void DG_DrawFrame(void)
{
	/* No double buffering on this layer: repainting the game under the panel every frame let
	 * the scanout catch the panel half-overwritten (visible as flicker). The game is paused
	 * while the panel is open, so freeze the picture and only redraw the panel when it changes. */
	if (panel_open) {
		if (panel_dirty) {
			draw_panel();
			cacheflush(fb, FB_W * FB_H * 2, DCACHE);
			panel_dirty = 0;
		}
		return;
	}

	if (palette_changed) {
		palette_tables();
		palette_changed = false;
	}
	if (!legend_until)
		legend_until = DG_GetTicksMs() + 10000;
	/* the controls as an overlay over the picture's edges: at start, after the panel, and
	 * whenever Doom's menu is open or the game is paused (that is where people look for them) */
	int legend = menuactive || paused || (int32_t)(legend_until - DG_GetTicksMs()) > 0;
	if (legend && !legend_built)
		build_legend();
	convert_frame((uint16_t *)fb, I_VideoBuffer, legend);
	pad_post();
	cacheflush(fb, FB_W * FB_H * 2, DCACHE);
}

void DG_SleepMs(uint32_t ms)
{
	usleep(ms * 1000);
}

uint32_t DG_GetTicksMs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

/* The VF320 remote (rc-vf320 keymap, 13 keys) and USB keyboards. A key may stand for two Doom
 * keys at once, one for play and one for the menus:
 *   D-pad  walk / turn, menu cursor        OK     fire + menu select (Enter)
 *   back   use (doors, switches) + menu back       menu   Doom menu (Esc)
 *   input  automap (Tab)                   play   'y' (answers the menu's yes/no questions)
 *   vol -/+  strafe left / right           mute   next weapon
 * Running is always on (joybspeed beyond the last joystick button). Power is ignored. */
static int remote_keys(unsigned code, unsigned char k[2])
{
	static const char row1[] = "1234567890", rowq[] = "qwertyuiop", rowa[] = "asdfghjkl", rowz[] = "zxcvbnm";

	k[1] = 0;
	switch (code) {
	case KEY_UP: k[0] = KEY_UPARROW; return 1;
	case KEY_DOWN: k[0] = KEY_DOWNARROW; return 1;
	case KEY_LEFT: k[0] = KEY_LEFTARROW; return 1;
	case KEY_RIGHT: k[0] = KEY_RIGHTARROW; return 1;
	case KEY_OK: k[0] = KEY_FIRE; k[1] = DK_ENTER; return 2;
	case KEY_EXIT: case KEY_BACK: k[0] = KEY_USE; k[1] = DK_BACKSPACE; return 2;
	case KEY_MENU: case KEY_ESC: k[0] = KEY_ESCAPE; return 1;
	case KEY_HOME: case KEY_TAB: k[0] = DK_TAB; return 1;
	case KEY_PLAY: case KEY_PLAYPAUSE: k[0] = 'y'; return 1;
	case KEY_VOLUMEDOWN: case KEY_COMMA: k[0] = KEY_STRAFE_L; return 1;
	case KEY_VOLUMEUP: case KEY_DOT: k[0] = KEY_STRAFE_R; return 1;
	case KEY_MUTE: case KEY_RIGHTBRACE: k[0] = ']'; return 1;
	case KEY_LEFTCTRL: case KEY_RIGHTCTRL: k[0] = KEY_FIRE; return 1;
	case KEY_SPACE: case KEY_E: k[0] = KEY_USE; return 1;
	case KEY_ENTER: case KEY_KPENTER: k[0] = DK_ENTER; return 1;
	case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: k[0] = KEY_RSHIFT; return 1;
	case KEY_LEFTALT: case KEY_RIGHTALT: k[0] = KEY_RALT; return 1;
	case KEY_BACKSPACE: k[0] = DK_BACKSPACE; return 1;
	case KEY_MINUS: k[0] = DK_MINUS; return 1;
	case KEY_EQUAL: k[0] = DK_EQUALS; return 1;
	}
	if (code >= KEY_F1 && code <= KEY_F10)
		k[0] = DK_F(code - KEY_F1 + 1);
	else if (code >= KEY_1 && code <= KEY_0)
		k[0] = row1[code - KEY_1];
	else if (code >= KEY_Q && code <= KEY_P)
		k[0] = rowq[code - KEY_Q];
	else if (code >= KEY_A && code <= KEY_L)
		k[0] = rowa[code - KEY_A];
	else if (code >= KEY_Z && code <= KEY_M)
		k[0] = rowz[code - KEY_Z];
	else
		return 0;
	return 1;
}

static void term_key(unsigned char k)
{
	uint32_t now = DG_GetTicksMs();
	int i, free_slot = -1;

	if (!k)
		return;
	for (i = 0; i < 8; i++) {
		if (held[i].key == k) {
			held[i].until = now + HOLD_MS;	/* auto-repeat keeps it held */
			return;
		}
		if (!held[i].key && free_slot < 0)
			free_slot = i;
	}
	push(1, k);
	if (free_slot >= 0) {
		held[free_slot].key = k;
		held[free_slot].until = now + 4 * HOLD_MS;	/* until the terminal's repeat starts */
	} else {
		push(0, k);
	}
}

/* Terminal: arrows, Ctrl = fire is impossible, so: arrows move, f/space fire+use... */
static void poll_terminal(void)
{
	unsigned char b[64];
	ssize_t n = read(0, b, sizeof(b)), i;

	for (i = 0; i < n; i++) {
		if (b[i] == 0x1b && i + 2 < n && b[i + 1] == '[') {
			unsigned char c = b[i + 2];

			term_key(c == 'A' ? KEY_UPARROW : c == 'B' ? KEY_DOWNARROW : c == 'C' ? KEY_RIGHTARROW :
				 c == 'D' ? KEY_LEFTARROW : 0);
			i += 2;
			continue;
		}
		switch (b[i]) {
		case 0x1b: term_key(KEY_ESCAPE); break;
		case '\r': case '\n': term_key(DK_ENTER); break;
		case ' ': term_key(KEY_USE); break;
		case 'f': case 'F': case 'k': term_key(KEY_FIRE); break;
		case ',': term_key(KEY_STRAFE_L); break;
		case '.': term_key(KEY_STRAFE_R); break;
		case '\t': term_key(DK_TAB); break;
		case 0x7f: case 8: term_key(DK_BACKSPACE); break;
		case 3: raise(SIGINT); break;	/* Ctrl-C quits */
		default:
			if (b[i] >= ' ' && b[i] < 0x7f)
				term_key((unsigned char)(b[i] >= 'A' && b[i] <= 'Z' ? b[i] + 32 : b[i]));
		}
	}
}

/* ---- game controller (DualSense and other USB pads) ---------------------------------------
 * Layout: left stick walk/strafe, right stick turns (as mouse movement: proportional), R2/L2 fire,
 * cross = use + menu select, circle = automap + menu back, square = use, triangle/R1 next weapon,
 * L1 previous weapon, options = Doom menu, create = automap, PS or touchpad = system panel,
 * D-pad = arrows. Button and axis codes: ../luxpadmap.h (luxpad's map file when it exists,
 * otherwise the layout of the driver). */
enum { P_CROSS, P_CIRCLE, P_SQUARE, P_TRIANGLE, P_L1, P_R1, P_L2, P_R2, P_OPTIONS, P_CREATE, P_PS, P_TOUCH, P_N };	/* = LUXPAD_* */
static int pad_code[P_N];
static int ax_lx = ABS_X, ax_ly = ABS_Y, ax_rx = ABS_Z, hat_x = ABS_HAT0X, hat_y = ABS_HAT0Y;
static int ax_min[ABS_CNT], ax_max[ABS_CNT], ax_val[ABS_CNT];

static void pad_open(int fd)
{
	struct luxpad_map m;
	int i;

	pad_fd = fd;
	for (i = 0; i < ABS_CNT && i <= ABS_HAT3Y; i++) {
		struct input_absinfo a;

		if (!ioctl(fd, EVIOCGABS(i), &a)) {
			ax_min[i] = a.minimum;
			ax_max[i] = a.maximum;
			ax_val[i] = a.value;
		}
	}
	luxpad_map_load(fd, &m);
	for (i = 0; i < P_N; i++)
		pad_code[i] = m.btn[i];
	ax_lx = m.lx; ax_ly = m.ly; ax_rx = m.rx; hat_x = m.hx; hat_y = m.hy;
	fprintf(stderr, "luxdoom: controller %04x:%04x %s%s\n", m.vendor, m.product, m.driver[0] ? m.driver : "(no driver)",
		m.from_file ? " (luxpad map)" : "");
}

/* -100..100 with a dead zone */
static int pad_axis(int code)
{
	int mid = (ax_max[code] + ax_min[code] + 1) / 2, half = (ax_max[code] - ax_min[code]) / 2, v;

	if (half <= 0)
		return 0;
	v = (ax_val[code] - mid) * 100 / half;
	if (v > -18 && v < 18)
		return 0;
	return v > 100 ? 100 : v < -100 ? -100 : v;
}

static void pad_button(int which, int down)
{
	switch (which) {
	case P_R2: case P_L2: push(down, KEY_FIRE); break;
	case P_CROSS: push(down, KEY_USE); push(down, DK_ENTER); break;
	case P_SQUARE: push(down, KEY_USE); break;
	case P_CIRCLE: push(down, DK_TAB); push(down, DK_BACKSPACE); break;
	case P_CREATE: push(down, DK_TAB); break;
	case P_TRIANGLE: case P_R1: push(down, ']'); break;
	case P_L1: push(down, '['); break;
	case P_OPTIONS: push(down, KEY_ESCAPE); break;
	case P_PS: case P_TOUCH: if (down) panel_toggle(!panel_open); break;
	}
}

static void pad_event(const struct input_event *ev)
{
	int i;

	if (ev->type == EV_KEY && ev->value != 2) {
		for (i = 0; i < P_N && pad_code[i] != ev->code; i++)
			;
		if (i == P_N)
			return;
		if (panel_open) {
			if (!ev->value)
				return;
			panel_key(i == P_CROSS ? KEY_OK : i == P_CIRCLE || i == P_OPTIONS || i == P_PS || i == P_TOUCH ? KEY_EXIT : 0);
			return;
		}
		pad_button(i, ev->value);
	} else if (ev->type == EV_ABS && ev->code < ABS_CNT) {
		int old = ax_val[ev->code];

		ax_val[ev->code] = ev->value;
		if (ev->code == hat_x || ev->code == hat_y) {	/* D-pad -> arrow keys */
			unsigned char neg = ev->code == hat_x ? KEY_LEFTARROW : KEY_UPARROW;
			unsigned char pos = ev->code == hat_x ? KEY_RIGHTARROW : KEY_DOWNARROW;

			if (panel_open) {
				if (ev->value)
					panel_key(ev->code == hat_x ? (ev->value < 0 ? KEY_LEFT : KEY_RIGHT) : (ev->value < 0 ? KEY_UP : KEY_DOWN));
				return;
			}
			if (old < 0) push(0, neg);
			if (old > 0) push(0, pos);
			if (ev->value < 0) push(1, neg);
			if (ev->value > 0) push(1, pos);
		}
	}
}

/* once per frame: sticks -> Doom's joystick (walk/strafe) and mouse (turn) events */
static void pad_post(void)
{
	event_t e = { 0 };
	int lx, ly, rx, turn;

	if (pad_fd < 0 || panel_open)
		return;
	lx = pad_axis(ax_lx);
	ly = pad_axis(ax_ly);
	rx = pad_axis(ax_rx);
	e.type = ev_joystick;
	e.data1 = 0;
	e.data2 = 0;
	e.data3 = ly < -30 ? -1 : ly > 30 ? 1 : 0;	/* Doom's joystick is digital */
	e.data4 = lx < -30 ? -1 : lx > 30 ? 1 : 0;
	D_PostEvent(&e);
	turn = rx * (rx < 0 ? -rx : rx) / 100;		/* squared: fine aim near the centre */
	if (turn) {
		event_t m = { 0 };

		m.type = ev_mouse;
		m.data2 = turn * 13 / 10;		/* full deflection ~130 units: ~200 deg/s */
		D_PostEvent(&m);
	}
}

/* one event of the remote or a keyboard */
static void remote_event(const struct input_event *ev, uint32_t now)
{
	if (ev->type != EV_KEY)
		return;
	if (panel_open) {		/* the panel takes every key */
		if (ev->value == 1 || (ev->value == 2 && ev->code != KEY_OK && ev->code != KEY_EXIT))
			if (ev->code != KEY_MENU || ev->value == 1)
				panel_key(ev->code);
		return;
	}
	if (ev->code == KEY_MENU) {	/* short: Doom menu on release; long: panel */
		if (ev->value == 1)
			menu_since = now ? now : 1;
		else if (!ev->value && menu_since) {
			tap(KEY_ESCAPE);
			menu_since = 0;
			menu_tapped = now ? now : 1;
		}
		return;
	}
	/* MENU then INPUT quickly (the remote cannot send two keys at once): undo the Doom
	 * menu that the tap opened, then open the panel. */
	if (ev->code == KEY_HOME && ev->value == 1 && menu_tapped && now - menu_tapped < PANEL_SEQ_MS) {
		menu_tapped = 0;
		tap(KEY_ESCAPE);
		panel_pending = now ? now : 1;
		return;
	}
	if (ev->code == KEY_HOME && ev->value == 0 && !menu_tapped && panel_pending)
		return;
	if (ev->value != 2) {	/* 2 = autorepeat */
		unsigned char k[2];
		int n = remote_keys(ev->code, k), j;

		for (j = 0; j < n; j++)
			push(ev->value, k[j]);
	}
}

int DG_GetKey(int *pressed, unsigned char *key)
{
	struct input_event ev;
	uint32_t now = DG_GetTicksMs();
	int i;

	for (i = 0; i < ninputs; i++)
		while (luxmenu_pad_read(inputs[i] == pad_fd ? &pad_focus : NULL, inputs[i], &ev) == sizeof(ev)) {
			if (inputs[i] == pad_fd)
				pad_event(&ev);
			else
				remote_event(&ev, now);
		}
	if (panel_pending && (!menuactive || now - panel_pending > 400)) {
		panel_pending = 0;
		panel_toggle(1);
	}
	if (menu_since && now - menu_since >= PANEL_HOLD_MS) {
		menu_since = 0;
		panel_toggle(1);
	}
	if (term_raw) {
		poll_terminal();
		for (i = 0; i < 8; i++)
			if (held[i].key && (int32_t)(now - held[i].until) >= 0) {
				push(0, held[i].key);
				held[i].key = 0;
			}
	}
	if (qr == qw)
		return 0;
	*pressed = queue[qr % 64] >> 8;
	*key = queue[qr % 64] & 0xff;
	qr++;
	return 1;
}

void DG_SetWindowTitle(const char *title)
{
	(void)title;
}

int main(int argc, char **argv)
{
	doomgeneric_Create(argc, argv);
	for (;;)
		doomgeneric_Tick();
	return 0;
}

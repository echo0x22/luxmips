/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: NetSurf's framebuffer frontend driven by the VF320 remote.
 *
 * Remote (vf320 surface key codes):
 *   D-pad      moves a focus ring between links and form controls on the page (spatial: the
 *              nearest target in that direction); with nothing in that direction it scrolls
 *              (up/down by 60 % of a screen; left/right page up/down). UP at the top of the
 *              page goes to the toolbar: LEFT/RIGHT choose a button, OK presses it, DOWN back.
 *   OK         clicks the focused target (a text field gets the caret: type on the phone).
 *   BACK       short: history back (in a text field: leave it). Held 1 s: luxmenu ends the app.
 *   PLAY       the on-screen keyboard docked at the bottom: for the text field with the caret,
 *              else for the address bar (typing replaces the address; BACK or PLAY closes the
 *              keyboard and restores it; its Go key opens what was typed). A Latin layout, a
 *              second one for the menu's language (Russian, Ukrainian, Greek, Thai, Arabic;
 *              Russian for every other language) and symbols. Its texts follow the menu's language
 *              (lang/<code>.lang, luxi18n.h).
 *   phone touchpad / mouse: the pointer appears and clicks as usual; D-pad hides it again.
 *
 * Also here: the control FIFO (LUXSURF_CTL, default /run/luxsurf.ctl: "open URL", "key NAME",
 * "text UTF8", "shot FILE.ppm", "mem", "quit"), page timings (navigation -> first paint -> done,
 * one line each on stderr) and LUXSURF_SHOT (write the picture after the first page is done). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <libnsfb.h>
#include <libnsfb_plot.h>
#include <libnsfb_event.h>

#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "utils/log.h"
#include "utils/utf8.h"
#include "netsurf/browser_window.h"
#include "netsurf/content.h"
#include "netsurf/keypress.h"
#include "content/content.h"
#include "content/hlcache.h"
#include "content/handlers/html/lux_targets.h"
#include "content/lux_sites.h"
#include "content/lux_adb.h"
#include "desktop/textinput.h"
#include "desktop/browser_history.h"
#include "desktop/searchweb.h"
#include "netsurf/plotters.h"

#include "framebuffer/gui.h"
#include "framebuffer/fbtk.h"
#include "framebuffer/font.h"
#include "framebuffer/framebuffer.h"
#include "framebuffer/schedule.h"
#include "framebuffer/lux_nav.h"

#define LUXI18N_IMPLEMENTATION
#include "luxi18n.h"		/* luxmips/src/luxi18n.h, copied next to this file by build.sh */

extern int vf320_extra_fd;
extern bool vf320_cursor_hidden;
extern unsigned long vf320_flush_bytes, vf320_updates;
extern unsigned long luxsurf_net_bytes, luxsurf_net_fetches;
static unsigned long net_bytes0, net_fetches0;
void vf320_cursor_show(nsfb_t *nsfb, bool show);
int vf320_shot(nsfb_t *nsfb, const char *path);

#define MAXT	1024
#define RING	3
#define RING_COLOUR	0xFF00B0FF	/* amber, nsfb ABGR */

static struct lux_target tg[MAXT];
static int ntg;
static const void *focus_id;
static struct lux_target focus;		/* window pixels (scaled), valid while focus_id */
static int tb_sel = -1;			/* toolbar button in focus, -1 = the page */
static int ctl_fd = -1;
static char ctl_buf[4096];
static size_t ctl_len;
static uint64_t esc_down_ms, t_start, t_nav;
static bool painted, shot_done, done_logged;
static char url_saved[2048];
static struct gui_window *lux_gw;
static uint64_t now_ms(void);
static void save_url(struct gui_window *gw);
static bool back_short_press(bool down);

/* ---------------------------------------------------------------- compact bottom-docked OSK */
#define OSK_W		920
#define OSK_H		258
#define OSK_MARGIN_B	10
#define OSK_PAD		10
#define OSK_BAR_H	34
#define OSK_GAP		4
#define OSK_ROWS	5

enum { OSK_ACT_SHIFT, OSK_ACT_SYM, OSK_ACT_LANG, OSK_ACT_SPACE, OSK_ACT_DEL, OSK_ACT_GO, OSK_ACT_COUNT };

/* letter layouts: lower and upper case rows, the label of its LANG key and of its letters key */
struct osk_layout {
	const char *code, *name, *abc;
	const char *rows[2][4];
};
static const struct osk_layout osk_layouts[] = {
	{ "en", "EN", "abc", { { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm./" },
			       { "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM-_" } } },
	{ "ru", "RU", "абв", { { "1234567890", "йцукенгшщзхъ", "фывапролджэ", "ячсмитьбюё" },
			       { "1234567890", "ЙЦУКЕНГШЩЗХЪ", "ФЫВАПРОЛДЖЭ", "ЯЧСМИТЬБЮЁ" } } },
	{ "uk", "UK", "абв", { { "1234567890", "йцукенгшщзхї", "фівапролджє", "ячсмитьбюґ" },
			       { "1234567890", "ЙЦУКЕНГШЩЗХЇ", "ФІВАПРОЛДЖЄ", "ЯЧСМИТЬБЮҐ" } } },
	{ "el", "EL", "αβγ", { { "1234567890", "ςερτυθιοπά", "ασδφγηξκλέή", "ζχψωβνμίόύώ" },
			       { "1234567890", "ΣΕΡΤΥΘΙΟΠΆ", "ΑΣΔΦΓΗΞΚΛΈΉ", "ΖΧΨΩΒΝΜΊΌΎΏ" } } },
	/* Thai Kedmanee: its number row is letters too (digits are on the 123 layout) */
	{ "th", "TH", "กขค", { { "ภถุึคตจขชๅ", "ๆไำพะัีรนยบลฃ", "ฟหกดเ้่าสวง", "ผปแอิืทมใฝ" },
			       { "๑๒๓๔ู฿๕๖๗๘๙", "๐ฎฑธํ๊ณฯญฐฅ", "ฤฆฏโฌ็๋ษศซ", "ฉฮฺ์ฒฬฦ" } } },
	{ "ar", "AR", "أبت", { { "1234567890", "ضصثقفغعهخحجد", "شسيبلاتنمكط", "ئءؤرىةوزظذ" },
			       { "1234567890", "ضصثقفغعهخحجد", "شسيبلأإآتنمكط", "ئءؤرىةوزظذ" } } },
};
static const char *const osk_sym_rows[4] = { "1234567890", "!@#$%^&*()", "-_=+/:.,?!", "'\"()[]~\\@" };
static const struct osk_layout *osk_alt_layout = &osk_layouts[1];	/* set by lux_nav_init */
static const int osk_act_w[OSK_ACT_COUNT] = { 104, 88, 92, 316, 120, 152 };

static bool osk_open;
static bool osk_for_page;	/* true: type into focused page input; false: URL / search bar */
static bool osk_upper, osk_sym, osk_alt;
static int osk_row, osk_col;
static char osk_buf[1024];
static size_t osk_len;

static const char *osk_row_str(int r)
{
	if (osk_sym)
		return osk_sym_rows[r];
	return (osk_alt ? osk_alt_layout : &osk_layouts[0])->rows[osk_upper][r];
}

static size_t osk_char_bytes(const char *s)
{
	unsigned char c = (unsigned char)*s;
	if (c < 0x80) return 1;
	if ((c & 0xE0) == 0xC0) return 2;
	if ((c & 0xF0) == 0xE0) return 3;
	return 4;
}

static int osk_row_count(int r)
{
	int n = 0;
	const char *s;

	if (r == 4)
		return OSK_ACT_COUNT;
	for (s = osk_row_str(r); *s; s += osk_char_bytes(s))
		n++;
	return n;
}

static void osk_bounds(struct gui_window *gw, int *x0, int *y0, int *x1, int *y1)
{
	int vw = 1262, vh = 666, bx = 0, by = 36;

	if (gw && gw->browser) {
		lux_gui_get_size(gw, &vw, &vh);
		bx = fbtk_get_absx(gw->browser);
		by = fbtk_get_absy(gw->browser);
	}
	*x0 = bx + (vw - OSK_W) / 2;
	*x1 = *x0 + OSK_W;
	*y1 = by + vh - OSK_MARGIN_B;
	*y0 = *y1 - OSK_H;
}

static void osk_dirty(struct gui_window *gw)
{
	int x0, y0, x1, y1, bx, by;

	if (!gw || !gw->browser)
		return;
	osk_bounds(gw, &x0, &y0, &x1, &y1);
	bx = fbtk_get_absx(gw->browser);
	by = fbtk_get_absy(gw->browser);
	lux_gui_queue_redraw(gw, x0 - bx - 2, y0 - by - 2, x1 - bx + 2, y1 - by + 2);
}

static void osk_key_rect(int dx0, int dy0, int row, int col, nsfb_bbox_t *out)
{
	int inner_w = OSK_W - 2 * OSK_PAD;
	int keys_y = dy0 + OSK_PAD + OSK_BAR_H + 8;
	int kh = 36;
	int y = keys_y + row * (kh + OSK_GAP);

	if (row < 4) {
		int n = osk_row_count(row);
		int kw = (inner_w - (n - 1) * OSK_GAP) / n;
		int row_w = n * kw + (n - 1) * OSK_GAP;
		int x = dx0 + OSK_PAD + (inner_w - row_w) / 2 + col * (kw + OSK_GAP);

		*out = (nsfb_bbox_t){ x, y, x + kw, y + kh };
	} else {
		int i, total = (OSK_ACT_COUNT - 1) * OSK_GAP, x;

		for (i = 0; i < OSK_ACT_COUNT; i++)
			total += osk_act_w[i];
		x = dx0 + OSK_PAD + (inner_w - total) / 2;
		for (i = 0; i < col; i++)
			x += osk_act_w[i] + OSK_GAP;
		*out = (nsfb_bbox_t){ x, y + 2, x + osk_act_w[col], y + kh + 2 };
	}
}

static void osk_open_dock(struct gui_window *gw, bool for_page)
{
	osk_open = true;
	osk_for_page = for_page;
	osk_buf[0] = 0;
	osk_len = 0;
	osk_row = 1;
	osk_col = 0;
	tb_sel = -1;
	lux_gui_toolbar_focus(gw, -1);
	if (!for_page) {
		save_url(gw);
		fbtk_set_focus(gw->browser);
	}
	osk_dirty(gw);
}

static void osk_close_dock(struct gui_window *gw, bool restore_url)
{
	if (!osk_open)
		return;
	osk_open = false;
	if (!osk_for_page && restore_url && url_saved[0]) {
		fbtk_set_text(gw->url, url_saved);
		url_saved[0] = 0;
	}
	osk_dirty(gw);
}

static void osk_submit(struct gui_window *gw)
{
	if (osk_for_page) {
		osk_close_dock(gw, false);
		browser_window_key_press(gw->bw, NS_KEY_NL);
		return;
	}
	osk_close_dock(gw, false);
	if (osk_len > 0) {
		nsurl *url = NULL;
		if (search_web_omni(osk_buf, SEARCH_WEB_OMNI_NONE, &url) == NSERROR_OK && url) {
			browser_window_navigate(gw->bw, url, NULL, BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
			nsurl_unref(url);
		}
	} else if (url_saved[0]) {
		fbtk_set_text(gw->url, url_saved);
	}
	url_saved[0] = 0;
}

static void osk_press_key(struct gui_window *gw)
{
	if (osk_row < 4) {
		const char *s = osk_row_str(osk_row);
		int i;
		size_t nb;

		for (i = 0; i < osk_col && *s; i++)
			s += osk_char_bytes(s);
		if (!*s)
			return;
		nb = osk_char_bytes(s);
		if (osk_for_page) {
			uint32_t uc = utf8_to_ucs4(s, nb);
			browser_window_key_press(gw->bw, uc);
		}
		if (osk_len + nb < sizeof(osk_buf)) {
			memcpy(osk_buf + osk_len, s, nb);
			osk_len += nb;
			osk_buf[osk_len] = 0;
			if (!osk_for_page && gw->url)
				fbtk_set_text(gw->url, osk_buf);
		}
	} else {
		switch (osk_col) {
		case OSK_ACT_SHIFT:
			osk_sym = false;
			osk_upper = !osk_upper;
			break;
		case OSK_ACT_SYM:
			osk_sym = !osk_sym;
			break;
		case OSK_ACT_LANG:
			osk_sym = false;
			osk_alt = !osk_alt;
			break;
		case OSK_ACT_SPACE:
			if (osk_for_page)
				browser_window_key_press(gw->bw, ' ');
			if (osk_len + 1 < sizeof(osk_buf)) {
				osk_buf[osk_len++] = ' ';
				osk_buf[osk_len] = 0;
				if (!osk_for_page && gw->url)
					fbtk_set_text(gw->url, osk_buf);
			}
			break;
		case OSK_ACT_DEL:
			if (osk_for_page)
				browser_window_key_press(gw->bw, NS_KEY_DELETE_LEFT);
			if (osk_len > 0) {
				osk_len--;
				while (osk_len > 0 && ((unsigned char)osk_buf[osk_len] & 0xC0) == 0x80)
					osk_len--;
				osk_buf[osk_len] = 0;
				if (!osk_for_page && gw->url)
					fbtk_set_text(gw->url, osk_buf);
			}
			break;
		case OSK_ACT_GO:
			osk_submit(gw);
			return;
		}
	}
	osk_dirty(gw);
}

static bool osk_handle_key(struct gui_window *gw, int key, bool down)
{
	int dx0, dy0, dx1, dy1;

	if (key == NSFB_KEY_F1) {
		if (down)
			osk_close_dock(gw, true);
		return true;
	}
	if (key == NSFB_KEY_ESCAPE) {
		if (back_short_press(down))
			osk_close_dock(gw, true);
		return true;
	}
	if (!down)
		return true;
	osk_bounds(gw, &dx0, &dy0, &dx1, &dy1);
	if (key == NSFB_KEY_LEFT || key == NSFB_KEY_RIGHT) {
		int n = osk_row_count(osk_row);
		osk_col = (osk_col + n + (key == NSFB_KEY_LEFT ? -1 : 1)) % n;
	} else if (key == NSFB_KEY_UP || key == NSFB_KEY_DOWN) {
		nsfb_bbox_t cur, cand;
		int nr = (osk_row + OSK_ROWS + (key == NSFB_KEY_UP ? -1 : 1)) % OSK_ROWS;
		int n = osk_row_count(nr), i, best = INT_MAX, best_i = 0, cx;

		osk_key_rect(dx0, dy0, osk_row, osk_col, &cur);
		cx = (cur.x0 + cur.x1) / 2;
		for (i = 0; i < n; i++) {
			int d;
			osk_key_rect(dx0, dy0, nr, i, &cand);
			d = abs((cand.x0 + cand.x1) / 2 - cx);
			if (d < best) {
				best = d;
				best_i = i;
			}
		}
		osk_row = nr;
		osk_col = best_i;
	} else if (key == NSFB_KEY_KP_ENTER || key == NSFB_KEY_RETURN) {
		osk_press_key(gw);
		return true;
	}
	osk_dirty(gw);
	return true;
}

/* the typed text for the preview bar: as typed, or shaped and in visual order when it contains
 * Arabic (luxi18n.h's algorithm; NetSurf itself draws code points left to right, unshaped) */
static void osk_visual(char *out, size_t cap)
{
	static uint32_t in[512], vis[512], tmp[512];
	const char *p = osk_buf;
	char *o = out;
	int n = 0, m;

	if (!lx_has_arabic(osk_buf)) {
		snprintf(out, cap, "%s", osk_buf);
		return;
	}
	while (*p && n < 512)
		in[n++] = lx_utf8(&p);
	m = lx_visual(in, n, vis, tmp);
	for (int i = 0; i < m && (size_t)(o - out) + 4 < cap; i++)
		o = lx_put_utf8(o, vis[i]);
	*o = 0;
}

static void osk_draw_text(struct redraw_context *ctx, int x0, int y0, int x1, int y1,
			  const char *s, size_t len, nsfb_colour_t fg, nsfb_colour_t bg,
			  int size_px, bool bold, int align)	/* 0 left, 1 centred, 2 right */
{
	plot_font_style_t fs = {
		.family = PLOT_FONT_FAMILY_SANS_SERIF,
		.size = size_px * PLOT_STYLE_SCALE,
		.weight = bold ? 700 : 400,
		.flags = FONTF_NONE,
		.background = bg,
		.foreground = fg,
	};
	int tw = 0, tx, ty;

	if (!len)
		return;
	fb_font_width(&fs, s, len, &tw);
	tx = align == 1 ? x0 + (x1 - x0 - tw) / 2 : align == 2 ? x1 - tw : x0;
	ty = y0 + ((y1 - y0) + size_px * 3 / 4) / 2;
	ctx->plot->text(ctx, &fs, tx, ty, s, len);
}

static void osk_draw(nsfb_t *nsfb)
{
	int dx0, dy0, dx1, dy1, r, c;
	nsfb_bbox_t box, bar, kr;
	struct redraw_context ctx = { .interactive = true, .background_images = false, .plot = &fb_plotters };
	const nsfb_colour_t col_bg    = 0xFF0C0F12;
	const nsfb_colour_t col_bdr   = 0xFF333F4A;
	const nsfb_colour_t col_bar   = 0xFF12161B;
	const nsfb_colour_t col_key   = 0xFF14191E;
	const nsfb_colour_t col_act   = 0xFF1A2128;
	const nsfb_colour_t col_go    = 0xFF122C3A;
	const nsfb_colour_t col_foc   = 0xFF3CA6F5;
	const nsfb_colour_t col_ink   = 0xFFDAF0FF;
	const nsfb_colour_t col_dark  = 0xFF0A0F14;
	const nsfb_colour_t col_mute  = 0xFF728594;
	const nsfb_colour_t col_lux   = 0xFF96D6FF;

	if (!osk_open || !lux_gw)
		return;
	osk_bounds(lux_gw, &dx0, &dy0, &dx1, &dy1);
	box = (nsfb_bbox_t){ dx0, dy0, dx1, dy1 };
	nsfb_plot_rectangle_fill(nsfb, &box, col_bg);
	nsfb_plot_rectangle(nsfb, &(nsfb_bbox_t){ dx0, dy0, dx1 - 1, dy1 - 1 }, 2, col_bdr, false, false);

	/* compact input preview bar */
	bar = (nsfb_bbox_t){ dx0 + OSK_PAD, dy0 + OSK_PAD, dx1 - OSK_PAD, dy0 + OSK_PAD + OSK_BAR_H };
	nsfb_plot_rectangle_fill(nsfb, &bar, col_bar);
	nsfb_plot_rectangle(nsfb, &(nsfb_bbox_t){ bar.x0, bar.y0, bar.x1 - 1, bar.y1 - 1 }, 1, col_bdr, false, false);
	if (osk_len > 0) {
		char disp[1030];
		bool rtl_text = lx_has_arabic(osk_buf);

		disp[0] = '|';		/* the caret: after the text, which is on the left for Arabic */
		osk_visual(disp + rtl_text, sizeof(disp) - 2);
		if (!rtl_text)
			strcat(disp, "|");
		osk_draw_text(&ctx, bar.x0 + 10, bar.y0, bar.x1 - 10, bar.y1, disp, strlen(disp), col_ink, col_bar, 15, false,
			      rtl_text || lx_rtl() ? 2 : 0);
	} else {
		const char *ph = LX(osk_for_page ? "osk.hint_field" : "osk.hint_address");
		osk_draw_text(&ctx, bar.x0 + 10, bar.y0, bar.x1 - 10, bar.y1, ph, strlen(ph), col_mute, col_bar, 14, false,
			      lx_rtl() ? 2 : 0);
	}

	/* keys */
	for (r = 0; r < OSK_ROWS; r++) {
		int n = osk_row_count(r);
		const char *s = r < 4 ? osk_row_str(r) : NULL;

		for (c = 0; c < n; c++) {
			bool foc = (r == osk_row && c == osk_col);
			nsfb_colour_t kbg, kfg;
			const char *lbl;
			size_t lbl_len;

			osk_key_rect(dx0, dy0, r, c, &kr);
			if (r < 4) {
				lbl = s;
				lbl_len = osk_char_bytes(s);
				s += lbl_len;
				kbg = foc ? col_foc : col_key;
				kfg = foc ? col_dark : col_ink;
			} else {
				static const char *const act_key[OSK_ACT_COUNT] = {
					"osk.shift", NULL, NULL, "osk.space", "osk.del", "osk.go"
				};
				const struct osk_layout *cur = osk_alt ? osk_alt_layout : &osk_layouts[0];
				lbl = (c == OSK_ACT_LANG) ? (osk_alt ? osk_layouts[0].name : osk_alt_layout->name)
				    : (c == OSK_ACT_SYM)  ? (osk_sym ? cur->abc : "123")
				    : LX((c == OSK_ACT_GO && osk_for_page) ? "osk.enter" : act_key[c]);
				lbl_len = strlen(lbl);
				kbg = foc ? col_foc : (c == OSK_ACT_GO ? col_go : col_act);
				kfg = foc ? col_dark : (c == OSK_ACT_GO ? col_lux : col_ink);
			}
			nsfb_plot_rectangle_fill(nsfb, &kr, kbg);
			osk_draw_text(&ctx, kr.x0, kr.y0, kr.x1, kr.y1, lbl, lbl_len, kfg, kbg, 15, foc || r == 4, 1);
		}
	}
}

static uint64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* the "key:   123 kB" line of a /proc file, -1 when missing */
static long proc_kb(const char *path, const char *key)
{
	char line[128];
	long v = -1;
	size_t n = strlen(key);
	FILE *f = fopen(path, "r");

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, key, n) && line[n] == ':') {
			v = atol(line + n + 1);
			break;
		}
	fclose(f);
	return v;
}

static long self_kb(const char *key) { return proc_kb("/proc/self/status", key); }

static void log_mem(const char *what)
{
	fprintf(stderr, "luxsurf: %s t=%llu rss=%ld KiB (anon %ld, file %ld) hwm=%ld KiB available=%ld KiB flushed=%lu KiB in %lu updates\n",
		what, (unsigned long long)(now_ms() - t_start), self_kb("VmRSS"), self_kb("RssAnon"), self_kb("RssFile"),
		self_kb("VmHWM"), proc_kb("/proc/meminfo", "MemAvailable"), vf320_flush_bytes / 1024, vf320_updates);
}

/* An empty function at the moments the timings measure (0 navigation, 1 first paint, 2 done):
 * the qcount plugin under qemu (tools/qemu-page.py) prints the instruction count at each call. */
void __attribute__((noinline)) lux_mark(int what)
{
	__asm__ volatile("" : : "r"(what) : "memory");
}

/* ---------------------------------------------------------------- targets */
static int scale_i(float s, int v) { return (int)(v * s); }

static void refresh_targets(struct gui_window *gw)
{
	struct hlcache_handle *h = browser_window_get_content(gw->bw);
	float s = browser_window_get_scale(gw->bw);
	int i;

	ntg = h ? lux_targets(h, tg, MAXT) : 0;
	for (i = 0; i < ntg; i++) {
		tg[i].x0 = scale_i(s, tg[i].x0); tg[i].y0 = scale_i(s, tg[i].y0);
		tg[i].x1 = scale_i(s, tg[i].x1); tg[i].y1 = scale_i(s, tg[i].y1);
		tg[i].cx = scale_i(s, tg[i].cx); tg[i].cy = scale_i(s, tg[i].cy);
	}
}

static void ring_dirty(struct gui_window *gw, const struct lux_target *t)
{
	int sx, sy;

	lux_gui_get_scroll(gw, &sx, &sy);
	lux_gui_queue_redraw(gw, t->x0 - RING - 1 - sx, t->y0 - RING - 1 - sy, t->x1 + RING + 1 - sx, t->y1 + RING + 1 - sy);
}

static void set_focus(struct gui_window *gw, const struct lux_target *t)
{
	if (focus_id)
		ring_dirty(gw, &focus);
	focus_id = t ? t->id : NULL;
	if (t) {
		focus = *t;
		ring_dirty(gw, &focus);
	}
}

/* the overlap of [a0,a1) and [b0,b1), negative = gap */
static int overlap(int a0, int a1, int b0, int b1)
{
	return (a1 < b1 ? a1 : b1) - (a0 > b0 ? a0 : b0);
}

enum { D_UP, D_DOWN, D_LEFT, D_RIGHT };

static int pick(int dir, const struct lux_target *cur, int sx, int sy, int vw, int vh)
{
	long best = LONG_MAX;
	int i, bi = -1;

	for (i = 0; i < ntg; i++) {
		const struct lux_target *c = &tg[i];
		long along, across, score;

		if (cur->id && c->id == cur->id)
			continue;
		switch (dir) {
		case D_DOWN:
			if (c->cy <= cur->cy || c->y0 <= cur->y0 || c->y0 > sy + 2 * vh)
				continue;
			along = c->y0 - cur->y1 > 0 ? c->y0 - cur->y1 : 0;
			across = -overlap(c->x0, c->x1, cur->x0, cur->x1);
			break;
		case D_UP:
			if (c->cy >= cur->cy || c->y1 >= cur->y1 || c->y1 < sy - vh)
				continue;
			along = cur->y0 - c->y1 > 0 ? cur->y0 - c->y1 : 0;
			across = -overlap(c->x0, c->x1, cur->x0, cur->x1);
			break;
		case D_RIGHT:
			if (c->cx <= cur->cx || c->x0 < cur->x0 + 1 || c->y1 < sy || c->y0 > sy + vh ||
			    overlap(c->y0, c->y1, cur->y0, cur->y1) <= 0)
				continue;
			along = c->x0 - cur->x1 > 0 ? c->x0 - cur->x1 : 0;
			across = cur->cy > c->cy ? cur->cy - c->cy : c->cy - cur->cy;
			break;
		default:
			if (c->cx >= cur->cx || c->x1 > cur->x1 - 1 || c->y1 < sy || c->y0 > sy + vh ||
			    overlap(c->y0, c->y1, cur->y0, cur->y1) <= 0)
				continue;
			along = cur->x0 - c->x1 > 0 ? cur->x0 - c->x1 : 0;
			across = cur->cy > c->cy ? cur->cy - c->cy : c->cy - cur->cy;
			break;
		}
		if (across < 0)
			across = 0;
		score = along + 3 * across + (labs((long)(c->cx - cur->cx)) + labs((long)(c->cy - cur->cy))) / 16;
		if (score < best) {
			best = score;
			bi = i;
		}
	}
	(void)vw;
	return bi;
}

static bool visible(const struct lux_target *t, int sx, int sy, int vw, int vh)
{
	return t->y0 >= sy && t->y1 <= sy + vh && t->x1 > sx && t->x0 < sx + vw;
}

static void nav_move(struct gui_window *gw, int dir)
{
	int sx, sy, vw, vh, i;
	struct lux_target cur;

	lux_gui_get_scroll(gw, &sx, &sy);
	lux_gui_get_size(gw, &vw, &vh);
	refresh_targets(gw);
	memset(&cur, 0, sizeof(cur));
	for (i = 0; focus_id && i < ntg; i++)
		if (tg[i].id == focus_id && tg[i].y1 > sy && tg[i].y0 < sy + vh) {
			cur = tg[i];
			break;
		}
	if (!cur.id) {		/* nothing focused on screen: start from the edge we move away from */
		cur.x0 = sx;
		cur.x1 = sx + vw;
		cur.cx = sx + vw / 2;
		cur.y0 = cur.y1 = cur.cy = dir == D_UP ? sy + vh : dir == D_DOWN ? sy - 1 : sy + vh / 2;
		if (dir == D_LEFT || dir == D_RIGHT) {
			cur.y0 = sy;
			cur.y1 = sy + vh;
			cur.cx = dir == D_LEFT ? sx + vw : sx;
			cur.x0 = cur.x1 = cur.cx;
		}
	}
	i = pick(dir, &cur, sx, sy, vw, vh);
	if (i >= 0) {
		const struct lux_target *t = &tg[i];
		int margin = 24;

		if (!visible(t, sx, sy, vw, vh)) {
			int dy = 0;

			if (t->y1 > sy + vh)
				dy = t->y1 + margin - (sy + vh);
			else if (t->y0 < sy)
				dy = t->y0 - margin - sy;
			if (dy > vh * 6 / 10 || dy < -vh * 6 / 10) {
				/* far away: read the text in between first */
				lux_gui_scroll(gw, 0, dy > 0 ? vh * 6 / 10 : -vh * 6 / 10);
				return;
			}
			lux_gui_scroll(gw, 0, dy);
		}
		set_focus(gw, t);
		return;
	}
	switch (dir) {
	case D_DOWN:
		lux_gui_scroll(gw, 0, vh * 6 / 10);
		break;
	case D_UP:
		if (sy <= 0) {
			set_focus(gw, NULL);
			tb_sel = LUX_TB_URL;
			lux_gui_toolbar_focus(gw, tb_sel);
		} else {
			lux_gui_scroll(gw, 0, -vh * 6 / 10);
		}
		break;
	case D_RIGHT:
		lux_gui_scroll(gw, 0, vh - 40);
		break;
	default:
		lux_gui_scroll(gw, 0, -(vh - 40));
		break;
	}
}

static void nav_click(struct gui_window *gw)
{
	int sx, sy, vw, vh, i;

	if (!focus_id) {	/* nothing focused: the first target on screen */
		lux_gui_get_scroll(gw, &sx, &sy);
		lux_gui_get_size(gw, &vw, &vh);
		refresh_targets(gw);
		for (i = 0; i < ntg; i++)
			if (visible(&tg[i], sx, sy, vw, vh)) {
				set_focus(gw, &tg[i]);
				return;
			}
		return;
	}
	browser_window_mouse_click(gw->bw, BROWSER_MOUSE_PRESS_1, focus.cx, focus.cy);
	browser_window_mouse_click(gw->bw, BROWSER_MOUSE_CLICK_1, focus.cx, focus.cy);
}

/* ---------------------------------------------------------------- keys */
static bool page_has_caret(struct gui_window *gw)
{
	int x, y, h;

	return fbtk_get_caret(gw->browser, &x, &y, &h);
}

/* BACK acts when released after a short press: a hold of more than 0.8 s is luxmenu's */
static bool back_short_press(bool down)
{
	uint64_t held;

	if (down) {
		if (!esc_down_ms)
			esc_down_ms = now_ms();
		return false;
	}
	held = esc_down_ms ? now_ms() - esc_down_ms : 0;
	esc_down_ms = 0;
	return held <= 800;
}

/* the page's address, for BACK to put back into the address bar */
static void save_url(struct gui_window *gw)
{
	nsurl *u;

	url_saved[0] = 0;
	if (browser_window_get_url(gw->bw, false, &u) == NSERROR_OK) {
		snprintf(url_saved, sizeof(url_saved), "%s", nsurl_access(u));
		nsurl_unref(u);
	}
}

void lux_nav_url_escape(struct gui_window *gw)
{
	if (url_saved[0])
		fbtk_set_text(gw->url, url_saved);
	url_saved[0] = 0;
	fbtk_set_focus(gw->browser);
}

static void url_bar(struct gui_window *gw)
{
	save_url(gw);
	tb_sel = -1;
	lux_gui_toolbar_focus(gw, -1);
	fbtk_set_text(gw->url, "");
	fbtk_set_focus(gw->url);
}

static void toolbar_key(struct gui_window *gw, int key)
{
	switch (key) {
	case NSFB_KEY_LEFT:
		tb_sel = (tb_sel + LUX_TB_COUNT - 1) % LUX_TB_COUNT;
		break;
	case NSFB_KEY_RIGHT:
		tb_sel = (tb_sel + 1) % LUX_TB_COUNT;
		break;
	case NSFB_KEY_DOWN:
	case NSFB_KEY_ESCAPE:
		tb_sel = -1;
		break;
	case NSFB_KEY_KP_ENTER:
	case NSFB_KEY_RETURN:
		if (tb_sel == LUX_TB_URL) {
			url_bar(gw);
			return;
		}
		lux_gui_toolbar_press(gw, tb_sel);
		break;
	default:
		return;
	}
	lux_gui_toolbar_focus(gw, tb_sel);
}

bool lux_nav_input(struct gui_window *gw, nsfb_event_t *ev)
{
	int key = ev->value.keycode;
	bool down = ev->type == NSFB_EVENT_KEY_DOWN;

	if (ev->type != NSFB_EVENT_KEY_DOWN && ev->type != NSFB_EVENT_KEY_UP)
		return false;
	switch (key) {
	case NSFB_KEY_UP: case NSFB_KEY_DOWN: case NSFB_KEY_LEFT: case NSFB_KEY_RIGHT:
	case NSFB_KEY_KP_ENTER: case NSFB_KEY_ESCAPE: case NSFB_KEY_F1:
		break;
	default:
		return false;
	}
	if (down)
		vf320_cursor_show(lux_gui_nsfb(), false);
	if (osk_open)
		return osk_handle_key(gw, key, down);
	if (tb_sel >= 0) {
		if (down) {
			if (key == NSFB_KEY_F1)
				osk_open_dock(gw, false);
			else
				toolbar_key(gw, key);
		}
		return true;
	}
	if (key == NSFB_KEY_F1) {
		if (down)
			osk_open_dock(gw, page_has_caret(gw));
		return true;
	}
	if (key == NSFB_KEY_ESCAPE) {
		if (back_short_press(down)) {
			if (page_has_caret(gw))
				browser_window_remove_caret(gw->bw, false);
			else if (browser_window_back_available(gw->bw))
				browser_window_history_back(gw->bw, false);
		}
		return true;
	}
	if (!down)
		return true;
	if (page_has_caret(gw) && (key == NSFB_KEY_LEFT || key == NSFB_KEY_RIGHT))
		return false;			/* the caret moves in the text */
	if (key == NSFB_KEY_KP_ENTER) {
		if (page_has_caret(gw))
			browser_window_key_press(gw->bw, NS_KEY_NL);
		else
			nav_click(gw);
		return true;
	}
	if (page_has_caret(gw))
		browser_window_remove_caret(gw->bw, false);
	nav_move(gw, key == NSFB_KEY_UP ? D_UP : key == NSFB_KEY_DOWN ? D_DOWN : key == NSFB_KEY_LEFT ? D_LEFT : D_RIGHT);
	return true;
}

/* the focus ring, drawn after the page in fb_redraw (ox, oy: where document (0,0) is on screen) */
void lux_nav_draw(struct gui_window *gw, nsfb_t *nsfb, int ox, int oy)
{
	nsfb_bbox_t r;
	int x0, y0, x1, y1;

	(void)gw;
	if (focus_id && !osk_open) {
		x0 = ox + focus.x0 - RING;
		y0 = oy + focus.y0 - RING;
		x1 = ox + focus.x1 + RING;
		y1 = oy + focus.y1 + RING;
		r = (nsfb_bbox_t){ x0, y0, x1, y0 + RING };
		nsfb_plot_rectangle_fill(nsfb, &r, RING_COLOUR);
		r = (nsfb_bbox_t){ x0, y1 - RING, x1, y1 };
		nsfb_plot_rectangle_fill(nsfb, &r, RING_COLOUR);
		r = (nsfb_bbox_t){ x0, y0, x0 + RING, y1 };
		nsfb_plot_rectangle_fill(nsfb, &r, RING_COLOUR);
		r = (nsfb_bbox_t){ x1 - RING, y0, x1, y1 };
		nsfb_plot_rectangle_fill(nsfb, &r, RING_COLOUR);
	}
	osk_draw(nsfb);
}

/* ---------------------------------------------------------------- page events, timings */
static void shot_cb(void *p)
{
	const char *path = getenv("LUXSURF_SHOT");

	(void)p;
	if (path) {
		vf320_shot(lux_gui_nsfb(), path);
		fprintf(stderr, "luxsurf: shot %s\n", path);
	}
	log_mem("after-shot");
	if (getenv("LUXSURF_EXIT"))
		lux_gui_quit();
}

void lux_nav_event(struct gui_window *gw, int what)
{
	nsurl *u = NULL;
	const char *s = "";

	if (browser_window_get_url(gw->bw, false, &u) == NSERROR_OK)
		s = nsurl_access(u);
	switch (what) {
	case LUX_EV_START:
		if (!strncmp(s, "about:", 6))
			break;
		t_nav = now_ms();
		done_logged = false;
		lux_mark(0);
		net_bytes0 = luxsurf_net_bytes;
		net_fetches0 = luxsurf_net_fetches;
		painted = false;
		fprintf(stderr, "luxsurf: navigate t=%llu %s\n", (unsigned long long)(t_nav - t_start), s);
		break;
	case LUX_EV_NEW_CONTENT:
		focus_id = NULL;
		break;
	case LUX_EV_STOP:
		if (!t_nav || done_logged || !strncmp(s, "about:", 6))
			break;			/* the blank start page, or this navigation already reported */
		done_logged = true;
		lux_mark(2);
		fprintf(stderr, "luxsurf: done +%llu ms %s fetches=%lu bytes=%lu blocked=%u\n",
			(unsigned long long)(now_ms() - t_nav), s, luxsurf_net_fetches - net_fetches0,
			luxsurf_net_bytes - net_bytes0, lux_adb_blocked());
		log_mem("done");
		if (getenv("LUXSURF_SHOT") || getenv("LUXSURF_EXIT")) {
			shot_done = true;
			framebuffer_schedule(atoi(getenv("LUXSURF_SHOT_DELAY") ? getenv("LUXSURF_SHOT_DELAY") : "500"),
					     shot_cb, NULL);
		}
		break;
	}
	if (u)
		nsurl_unref(u);
}

/* called after every page redraw: the first one with the new page's content is the first paint */
void lux_nav_painted(struct gui_window *gw)
{
	struct hlcache_handle *h;

	if (painted || !t_nav)
		return;
	h = browser_window_get_content(gw->bw);
	if (!h || content_get_status(h) < CONTENT_STATUS_READY)
		return;
	painted = true;
	lux_mark(1);
	if (!shot_done && (getenv("LUXSURF_SHOT") || getenv("LUXSURF_EXIT"))) {
		shot_done = true;	/* a page that never reports done (an error page): shot and exit anyway */
		framebuffer_schedule(30000, shot_cb, NULL);
	}
	fprintf(stderr, "luxsurf: first-paint +%llu ms\n", (unsigned long long)(now_ms() - t_nav));
}

/* ---------------------------------------------------------------- control FIFO */
static void ctl_open(void)
{
	const char *path = getenv("LUXSURF_CTL") ? getenv("LUXSURF_CTL") : "/run/luxsurf.ctl";
	struct stat st;

	if (!*path)
		return;
	if (stat(path, &st) || !S_ISFIFO(st.st_mode)) {
		unlink(path);
		if (mkfifo(path, 0600))
			return;
	}
	/* O_RDWR: the FIFO never reports end-of-file when a writer goes away */
	ctl_fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	vf320_extra_fd = ctl_fd;
}

/* the picture at half size (2x2 average), top-down PPM */
static void shot_half(const char *path)
{
	nsfb_t *nsfb = lux_gui_nsfb();
	uint8_t *ptr;
	int stride, w, h, x, y;
	FILE *f;

	if (!nsfb || nsfb_get_buffer(nsfb, &ptr, &stride) || !(f = fopen(path, "wb")))
		return;
	nsfb_get_geometry(nsfb, &w, &h, NULL);
	fprintf(f, "P6\n%d %d\n255\n", w / 2, h / 2);
	for (y = 0; y + 1 < h; y += 2) {
		const uint32_t *a = (const uint32_t *)(void *)(ptr + (long)y * stride);
		const uint32_t *b = (const uint32_t *)(void *)(ptr + (long)(y + 1) * stride);

		for (x = 0; x + 1 < w; x += 2) {
			uint32_t p[4] = { a[x], a[x + 1], b[x], b[x + 1] };
			int sh, k;

			for (sh = 16; sh >= 0; sh -= 8) {
				int sum = 0;

				for (k = 0; k < 4; k++)
					sum += (p[k] >> sh) & 0xff;
				fputc(sum / 4, f);
			}
		}
	}
	fclose(f);
	fprintf(stderr, "luxsurf: shot %s\n", path);
}

static void ctl_key(struct gui_window *gw, const char *name)
{
	static const struct { const char *n; int k; } keys[] = {
		{ "up", NSFB_KEY_UP }, { "down", NSFB_KEY_DOWN }, { "left", NSFB_KEY_LEFT }, { "right", NSFB_KEY_RIGHT },
		{ "ok", NSFB_KEY_KP_ENTER }, { "back", NSFB_KEY_ESCAPE }, { "play", NSFB_KEY_F1 },
		{ "enter", NSFB_KEY_RETURN }, { "pgdn", NSFB_KEY_PAGEDOWN }, { "pgup", NSFB_KEY_PAGEUP },
	};
	nsfb_event_t ev = { 0 };
	unsigned i;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		if (!strcmp(name, keys[i].n)) {
			ev.value.keycode = keys[i].k;
			ev.type = NSFB_EVENT_KEY_DOWN;
			lux_gui_input(gw, &ev);
			ev.type = NSFB_EVENT_KEY_UP;
			lux_gui_input(gw, &ev);
			return;
		}
}

static void ctl_line(struct gui_window *gw, char *l)
{
	if (!strncmp(l, "open ", 5)) {
		nsurl *u;

		if (nsurl_create(l + 5, &u) == NSERROR_OK) {
			browser_window_navigate(gw->bw, u, NULL, BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
			nsurl_unref(u);
		}
	} else if (!strncmp(l, "key ", 4)) {
		ctl_key(gw, l + 4);
	} else if (!strncmp(l, "text ", 5)) {
		const char *p = l + 5;

		while (*p) {
			size_t n = utf8_next(p, strlen(p), 0);
			uint32_t uc = utf8_to_ucs4(p, n);

			browser_window_key_press(gw->bw, uc);
			p += n;
		}
	} else if (!strncmp(l, "shot ", 5)) {
		vf320_shot(lux_gui_nsfb(), l + 5);
		fprintf(stderr, "luxsurf: shot %s\n", l + 5);
	} else if (!strncmp(l, "shot-half ", 10)) {	/* 640x360: small enough to fetch from the device */
		shot_half(l + 10);
	} else if (!strcmp(l, "adblock on") || !strcmp(l, "adblock off")) {
		lux_adb_enable(l[9] == 'n');
		fprintf(stderr, "luxsurf: adblock %s\n", l + 8);
	} else if (!strcmp(l, "mem")) {
		log_mem("mem");
	} else if (!strcmp(l, "quit")) {
		lux_gui_quit();
	}
}

void lux_nav_poll(void)
{
	ssize_t n;
	char *nl;

	if (ctl_fd < 0 || !lux_gw)
		return;
	while ((n = read(ctl_fd, ctl_buf + ctl_len, sizeof(ctl_buf) - 1 - ctl_len)) > 0) {
		ctl_len += (size_t)n;
		ctl_buf[ctl_len] = 0;
		while ((nl = strchr(ctl_buf, '\n'))) {
			*nl = 0;
			ctl_line(lux_gw, ctl_buf);
			memmove(ctl_buf, nl + 1, ctl_len - (size_t)(nl + 1 - ctl_buf) + 1);
			ctl_len -= (size_t)(nl + 1 - ctl_buf);
		}
		if (ctl_len >= sizeof(ctl_buf) - 1)
			ctl_len = 0;
	}
}

/* a text of the menu's language (lang/<code>.lang), for gui.c's own labels too */
const char *lux_text(const char *key)
{
	return LX(key);
}

void lux_nav_init(struct gui_window *gw)
{
	static bool texts;

	lux_gw = gw;
	if (!t_start)
		t_start = now_ms();
	if (!texts) {
		texts = true;
		lx_i18n_open("luxsurf");
		/* the keyboard's second layout: the menu language's own letters, else Russian */
		for (size_t i = 1; i < sizeof(osk_layouts) / sizeof(osk_layouts[0]); i++)
			if (!strcmp(lx_lang(), osk_layouts[i].code))
				osk_alt_layout = &osk_layouts[i];
	}
	ctl_open();
	log_mem("started");
}

void lux_nav_start_clock(void)
{
	t_start = now_ms();
}

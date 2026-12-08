/* SPDX-License-Identifier: GPL-2.0-only */
/* A passive xterm subset: it only watches what the laptop's terminal is sent, so it never answers
 * (status reports, device attributes: the laptop's own terminal does that).
 *
 * UTF-8; C0 controls; ESC 7 8 D E M H c = #8 ( ) ; CSI @ A-H I J K L M P S T X Z ` a b d e f g h l
 * m r s u, private modes 6 7 25 47 1047 1048 1049; SGR with the 16 colours, 256 colours and
 * truecolour mapped to the nearest of Ashen Ember's 16 (or the default colours); background
 * colour erase; DEC special graphics in G0/G1 with SO/SI. OSC, DCS, APC, PM, SOS are skipped;
 * bracketed paste, mouse modes and other unknowns are ignored. No scrollback (the laptop keeps
 * it). */
#include <stdlib.h>
#include <string.h>
#include "lt.h"

enum { S_GND, S_ESC, S_ESCI, S_CSI, S_STR, S_STRESC };

static const uint16_t decgfx[32] = {	/* 0x5f..0x7e */
	0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0, 0x00B1, 0x2424, 0x240B, 0x2518,
	0x2510, 0x250C, 0x2514, 0x253C, 0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
	0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
};

static int wcw(uint32_t c)
{
	if (c < 0x300)
		return 1;
	if ((c >= 0x300 && c <= 0x36F) || (c >= 0x483 && c <= 0x489) || (c >= 0x591 && c <= 0x5C7) ||
	    (c >= 0x200B && c <= 0x200F) || (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE00 && c <= 0xFE0F) ||
	    (c >= 0xFE20 && c <= 0xFE2F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
	    (c >= 0xE0100 && c <= 0xE01EF) || c == 0x200D)
		return 0;
	if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0x303E) || (c >= 0x3041 && c <= 0x33FF) ||
	    (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xA000 && c <= 0xA4CF) ||
	    (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
	    (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) ||
	    (c >= 0x1F680 && c <= 0x1F6FF) || (c >= 0x1F900 && c <= 0x1F9FF) || (c >= 0x20000 && c <= 0x3FFFD))
		return 2;
	return 1;
}

/* ---------------------------------------------------------------- colours: nearest of 16 */
static const uint8_t pal16[18][3] = {
	{74, 80, 86}, {200, 51, 41}, {78, 178, 56}, {220, 183, 72}, {91, 128, 186}, {180, 117, 201}, {78, 171, 179}, {190, 184, 176},
	{112, 118, 124}, {236, 75, 60}, {123, 193, 93}, {233, 186, 99}, {118, 161, 201}, {196, 145, 216}, {112, 194, 185}, {223, 216, 207},
	{245, 243, 239}, {12, 14, 16},		/* default foreground, default background */
};

static int nearest(int r, int g, int b, int is_bg)
{
	int i, best = 0;
	long bd = 0x7fffffff;

	for (i = 0; i < 18; i++) {
		long dr = r - pal16[i][0], dg = g - pal16[i][1], db = b - pal16[i][2];
		long d = 2 * dr * dr + 4 * dg * dg + 3 * db * db;

		if ((i == 16 && is_bg) || (i == 17 && !is_bg))
			continue;	/* default fg only for text, default bg only for backgrounds */
		if (d < bd) { bd = d; best = i; }
	}
	return best >= 16 ? COL_DEF : best;
}

static int col256(int n, int is_bg)
{
	static const uint8_t lv[6] = { 0, 95, 135, 175, 215, 255 };

	if (n < 16)
		return n;
	if (n < 232) {
		n -= 16;
		return nearest(lv[n / 36], lv[n / 6 % 6], lv[n % 6], is_bg);
	}
	n = 8 + (n - 232) * 10;
	return nearest(n, n, n, is_bg);
}

/* ---------------------------------------------------------------- grid */
static struct cell blank(struct emu *e)
{
	struct cell c = { ' ', COL_DEF, e->pen.bg, 0, 0 };	/* background colour erase */

	return c;
}

static void clear_cells(struct emu *e, struct cell *p, int n)
{
	struct cell b = blank(e);

	while (n-- > 0)
		*p++ = b;
}

static int alloc_screen(struct emu *e, int s, int cols, int rows)
{
	int y;

	e->mem[s] = malloc(sizeof(struct cell) * (size_t)cols * rows);
	e->row[s] = malloc(sizeof(struct cell *) * (size_t)rows);
	if (!e->mem[s] || !e->row[s])
		return -1;
	for (y = 0; y < rows; y++)
		e->row[s][y] = e->mem[s] + (size_t)y * cols;
	return 0;
}

static void reset_tabs(struct emu *e)
{
	int x;

	for (x = 0; x < e->cols; x++)
		e->tabs[x] = x && !(x % 8);
}

static void reset(struct emu *e)
{
	int s, y;

	memset(&e->pen, 0, sizeof(e->pen));
	e->pen.ch = ' '; e->pen.fg = e->pen.bg = COL_DEF;
	for (s = 0; s < 2; s++)
		for (y = 0; y < e->rows; y++)
			clear_cells(e, e->row[s][y], e->cols);
	e->alt = 0;
	e->cx = e->cy = e->wrapnext = 0;
	e->top = 0; e->bot = e->rows - 1;
	e->origin = e->insert = 0;
	e->autowrap = e->cursor_on = 1;
	e->cs[0] = e->cs[1] = 0; e->gl = 0;
	memset(e->sv, 0, sizeof(e->sv));
	e->sv[0].pen = e->sv[1].pen = e->pen;
	reset_tabs(e);
	e->st = S_GND;
	e->gen++;
}

struct emu *emu_new(int cols, int rows)
{
	struct emu *e = calloc(1, sizeof(*e));

	if (!e)
		return NULL;
	if (cols < 2) cols = 2;
	if (rows < 1) rows = 1;
	e->cols = cols; e->rows = rows;
	e->tabs = malloc((size_t)cols);
	if (!e->tabs || alloc_screen(e, 0, cols, rows) || alloc_screen(e, 1, cols, rows)) {
		emu_free(e);
		return NULL;
	}
	reset(e);
	return e;
}

/* a still copy of what is visible (the wall's "hold", PLAY) */
struct emu *emu_snapshot(struct emu *e)
{
	struct emu *f;
	int y;

	if (!e || !(f = emu_new(e->cols, e->rows)))
		return NULL;
	for (y = 0; y < e->rows; y++)
		memcpy(f->row[0][y], emu_line(e, y), sizeof(struct cell) * (size_t)e->cols);
	f->cx = e->cx; f->cy = e->cy; f->cursor_on = e->cursor_on;
	return f;
}

void emu_free(struct emu *e)
{
	if (!e)
		return;
	free(e->mem[0]); free(e->mem[1]); free(e->row[0]); free(e->row[1]); free(e->tabs);
	free(e);
}

/* New size: content stays at the top left; if the cursor would fall off the bottom, the screen
 * moves up so that its row stays visible (as xterm does). */
void emu_resize(struct emu *e, int cols, int rows)
{
	struct cell *om[2] = { e->mem[0], e->mem[1] }, **orow[2] = { e->row[0], e->row[1] };
	int oc = e->cols, orr = e->rows, s, y, shift;
	uint8_t *ot = e->tabs;

	if (cols < 2) cols = 2;
	if (rows < 1) rows = 1;
	if (cols > 400) cols = 400;
	if (rows > 200) rows = 200;
	if (cols == oc && rows == orr)
		return;
	e->tabs = malloc((size_t)cols);
	if (!e->tabs || alloc_screen(e, 0, cols, rows) || alloc_screen(e, 1, cols, rows)) {
		free(e->tabs); free(e->mem[0]); free(e->mem[1]); free(e->row[0]); free(e->row[1]);
		e->mem[0] = om[0]; e->mem[1] = om[1]; e->row[0] = orow[0]; e->row[1] = orow[1]; e->tabs = ot;
		return;
	}
	e->cols = cols; e->rows = rows;
	shift = e->cy >= rows ? e->cy - rows + 1 : 0;
	for (s = 0; s < 2; s++) {
		int sh = s == e->alt ? shift : 0;

		for (y = 0; y < rows; y++) {
			struct cell *d = e->row[s][y];

			clear_cells(e, d, cols);
			if (y + sh < orr) {
				memcpy(d, orow[s][y + sh], sizeof(struct cell) * (size_t)(cols < oc ? cols : oc));
			}
		}
	}
	free(om[0]); free(om[1]); free(orow[0]); free(orow[1]); free(ot);
	e->cy -= shift;
	if (e->cx >= cols) e->cx = cols - 1;
	if (e->cy >= rows) e->cy = rows - 1;
	for (s = 0; s < 2; s++) {
		if (e->sv[s].cx >= cols) e->sv[s].cx = cols - 1;
		if (e->sv[s].cy >= rows) e->sv[s].cy = rows - 1;
	}
	e->wrapnext = 0;
	e->top = 0; e->bot = rows - 1;
	reset_tabs(e);
	e->gen++;
}

static void scroll_up(struct emu *e, int t, int b, int n)
{
	struct cell **r = e->row[e->alt], *tmp[200];
	int k;

	if (t > b || t < 0 || b >= e->rows)
		return;
	if (n > b - t + 1) n = b - t + 1;
	if (n <= 0) return;
	memcpy(tmp, r + t, sizeof(*r) * (size_t)n);
	memmove(r + t, r + t + n, sizeof(*r) * (size_t)(b - t + 1 - n));
	memcpy(r + b - n + 1, tmp, sizeof(*r) * (size_t)n);
	for (k = b - n + 1; k <= b; k++)
		clear_cells(e, r[k], e->cols);
	e->gen++;
}

static void scroll_down(struct emu *e, int t, int b, int n)
{
	struct cell **r = e->row[e->alt], *tmp[200];
	int k;

	if (t > b || t < 0 || b >= e->rows)
		return;
	if (n > b - t + 1) n = b - t + 1;
	if (n <= 0) return;
	memcpy(tmp, r + b - n + 1, sizeof(*r) * (size_t)n);
	memmove(r + t + n, r + t, sizeof(*r) * (size_t)(b - t + 1 - n));
	memcpy(r + t, tmp, sizeof(*r) * (size_t)n);
	for (k = t; k < t + n; k++)
		clear_cells(e, r[k], e->cols);
	e->gen++;
}

static void lf(struct emu *e)
{
	if (e->cy == e->bot) {
		scroll_up(e, e->top, e->bot, 1);
		e->scrolled = 1;		/* output that runs on, as a shell's does */
	}
	else if (e->cy < e->rows - 1)
		e->cy++;
	e->gen++;
}

static void ri(struct emu *e)
{
	if (e->cy == e->top)
		scroll_down(e, e->top, e->bot, 1);
	else if (e->cy > 0)
		e->cy--;
	e->gen++;
}

static void put(struct emu *e, uint32_t c)
{
	int w = wcw(c);
	struct cell *r;

	if (!w)
		return;
	if (c >= 0x5f && c <= 0x7e && e->cs[e->gl] == 1)
		c = decgfx[c - 0x5f];
	if (e->wrapnext && e->autowrap) {
		e->cx = 0;
		lf(e);
	}
	e->wrapnext = 0;
	if (w == 2 && e->cx == e->cols - 1) {
		if (!e->autowrap)
			return;
		emu_line(e, e->cy)[e->cx] = blank(e);
		e->cx = 0;
		lf(e);
	}
	r = emu_line(e, e->cy);
	if (e->insert) {
		int n = e->cols - e->cx - w;

		if (n > 0)
			memmove(r + e->cx + w, r + e->cx, sizeof(*r) * (size_t)n);
	}
	if (r[e->cx].at & AT_WIDE2 && e->cx > 0)	/* overwriting the right half of a wide char */
		r[e->cx - 1] = blank(e);
	r[e->cx] = e->pen;
	r[e->cx].ch = c;
	r[e->cx].ex = 0;
	if (w == 2) {
		r[e->cx + 1] = e->pen;
		r[e->cx + 1].ch = ' ';
		r[e->cx + 1].at |= AT_WIDE2;
	} else if (e->cx + 1 < e->cols && r[e->cx + 1].at & AT_WIDE2)
		r[e->cx + 1] = blank(e);
	e->lastch = c;
	e->cx += w;
	if (e->cx >= e->cols) {
		e->cx = e->cols - 1;
		e->wrapnext = 1;
	}
	e->gen++;
}

static int P(struct emu *e, int i, int def)
{
	return i < e->npar && e->par[i] > 0 ? e->par[i] : def;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void cup(struct emu *e, int y, int x)
{
	int lo = e->origin ? e->top : 0, hi = e->origin ? e->bot : e->rows - 1;

	e->cy = clampi(y + (e->origin ? e->top : 0), lo, hi);
	e->cx = clampi(x, 0, e->cols - 1);
	e->wrapnext = 0;
	e->gen++;
}

static void save_cursor(struct emu *e)
{
	int s = e->alt;

	e->sv[s].cx = e->cx; e->sv[s].cy = e->cy; e->sv[s].wrapnext = e->wrapnext;
	e->sv[s].origin = e->origin; e->sv[s].pen = e->pen;
	e->sv[s].cs[0] = e->cs[0]; e->sv[s].cs[1] = e->cs[1]; e->sv[s].gl = e->gl;
}

static void restore_cursor(struct emu *e)
{
	int s = e->alt;

	e->cx = clampi(e->sv[s].cx, 0, e->cols - 1); e->cy = clampi(e->sv[s].cy, 0, e->rows - 1);
	e->wrapnext = e->sv[s].wrapnext; e->origin = e->sv[s].origin; e->pen = e->sv[s].pen;
	e->cs[0] = e->sv[s].cs[0]; e->cs[1] = e->sv[s].cs[1]; e->gl = e->sv[s].gl;
	e->gen++;
}

static void erase(struct emu *e, int y, int x0, int x1)
{
	struct cell *r = emu_line(e, y);

	if (x0 < 0) x0 = 0;
	if (x1 > e->cols) x1 = e->cols;
	if (x1 > x0)
		clear_cells(e, r + x0, x1 - x0);
	e->gen++;
}

static void sgr(struct emu *e)
{
	int i;

	if (!e->npar) {
		e->pen.fg = e->pen.bg = COL_DEF; e->pen.at = 0;
		return;
	}
	for (i = 0; i < e->npar; i++) {
		int v = e->par[i] < 0 ? 0 : e->par[i];

		switch (v) {
		case 0: e->pen.fg = e->pen.bg = COL_DEF; e->pen.at = 0; break;
		case 1: e->pen.at |= AT_BOLD; break;
		case 2: e->pen.at |= AT_FAINT; break;
		case 4: case 21: e->pen.at |= AT_UL; break;
		case 7: e->pen.at |= AT_INV; break;
		case 8: e->pen.at |= AT_HIDDEN; break;
		case 22: e->pen.at &= (uint8_t)~(AT_BOLD | AT_FAINT); break;
		case 24: e->pen.at &= (uint8_t)~AT_UL; break;
		case 27: e->pen.at &= (uint8_t)~AT_INV; break;
		case 28: e->pen.at &= (uint8_t)~AT_HIDDEN; break;
		case 39: e->pen.fg = COL_DEF; break;
		case 49: e->pen.bg = COL_DEF; break;
		case 38: case 48: {
			int bgc = v == 48, c = -1;

			if (i + 2 < e->npar && e->par[i + 1] == 5) {
				c = col256(e->par[i + 2] < 0 ? 0 : e->par[i + 2] & 255, bgc);
				i += 2;
			} else if (i + 4 < e->npar && e->par[i + 1] == 2) {
				c = nearest(e->par[i + 2] & 255, e->par[i + 3] & 255, e->par[i + 4] & 255, bgc);
				i += 4;
			} else
				i = e->npar;
			if (c >= 0) {
				if (bgc) e->pen.bg = (uint8_t)c; else e->pen.fg = (uint8_t)c;
			}
			break;
		}
		default:
			if (v >= 30 && v <= 37) e->pen.fg = (uint8_t)(v - 30);
			else if (v >= 40 && v <= 47) e->pen.bg = (uint8_t)(v - 40);
			else if (v >= 90 && v <= 97) e->pen.fg = (uint8_t)(v - 82);
			else if (v >= 100 && v <= 107) e->pen.bg = (uint8_t)(v - 92);
		}
	}
}

static void altscreen(struct emu *e, int on, int clear)
{
	if (on == e->alt)
		return;
	e->alt = on;
	if (on && clear) {
		int y;

		for (y = 0; y < e->rows; y++)
			clear_cells(e, e->row[1][y], e->cols);
	}
	e->gen++;
}

static void modes(struct emu *e, int set)
{
	int i;

	for (i = 0; i < e->npar; i++) {
		int m = e->par[i];

		if (e->priv != '?') {
			if (m == 4) e->insert = set;
			continue;
		}
		switch (m) {
		case 6: e->origin = set; cup(e, 0, 0); break;
		case 7: e->autowrap = set; if (!set) e->wrapnext = 0; break;
		case 25: e->cursor_on = set; e->gen++; break;
		case 47: case 1047: altscreen(e, set, set); break;
		case 1048: if (set) save_cursor(e); else restore_cursor(e); break;
		case 1049:
			if (set) { save_cursor(e); altscreen(e, 1, 1); }
			else { altscreen(e, 0, 0); restore_cursor(e); }
			break;
		}
	}
}

static void csi(struct emu *e, int f)
{
	int n = P(e, 0, 1), x;
	struct cell *r;

	if (e->priv && e->priv != '?' && f != 'm')
		return;				/* CSI > c, CSI = c, CSI < u ...: questions and keyboard modes */
	if (e->inter) {
		if (e->inter == '!' && f == 'p') {	/* DECSTR */
			e->pen.fg = e->pen.bg = COL_DEF; e->pen.at = 0;
			e->top = 0; e->bot = e->rows - 1; e->origin = e->insert = 0;
			e->autowrap = e->cursor_on = 1; e->cs[0] = e->cs[1] = e->gl = 0;
			e->gen++;
		}
		return;
	}
	switch (f) {
	case '@':
		r = emu_line(e, e->cy);
		n = clampi(n, 1, e->cols - e->cx);
		memmove(r + e->cx + n, r + e->cx, sizeof(*r) * (size_t)(e->cols - e->cx - n));
		clear_cells(e, r + e->cx, n);
		e->wrapnext = 0; e->gen++;
		break;
	case 'A': e->cy = e->cy >= e->top ? clampi(e->cy - n, e->top, e->rows - 1) : clampi(e->cy - n, 0, e->rows - 1); e->wrapnext = 0; e->gen++; break;
	case 'B': case 'e': e->cy = e->cy <= e->bot ? clampi(e->cy + n, 0, e->bot) : clampi(e->cy + n, 0, e->rows - 1); e->wrapnext = 0; e->gen++; break;
	case 'C': case 'a': e->cx = clampi(e->cx + n, 0, e->cols - 1); e->wrapnext = 0; e->gen++; break;
	case 'D': e->cx = clampi(e->cx - n, 0, e->cols - 1); e->wrapnext = 0; e->gen++; break;
	case 'E': e->cx = 0; e->cy = clampi(e->cy + n, 0, e->cy <= e->bot ? e->bot : e->rows - 1); e->wrapnext = 0; e->gen++; break;
	case 'F': e->cx = 0; e->cy = clampi(e->cy - n, e->cy >= e->top ? e->top : 0, e->rows - 1); e->wrapnext = 0; e->gen++; break;
	case 'G': case '`': e->cx = clampi(n - 1, 0, e->cols - 1); e->wrapnext = 0; e->gen++; break;
	case 'H': case 'f': cup(e, P(e, 0, 1) - 1, P(e, 1, 1) - 1); break;
	case 'd': cup(e, n - 1, e->cx); break;
	case 'I':
		while (n-- > 0) {
			do e->cx++; while (e->cx < e->cols - 1 && !e->tabs[e->cx]);
			if (e->cx > e->cols - 1) e->cx = e->cols - 1;
		}
		e->gen++;
		break;
	case 'Z':
		while (n-- > 0 && e->cx > 0)
			do e->cx--; while (e->cx > 0 && !e->tabs[e->cx]);
		e->gen++;
		break;
	case 'J': {
		int y, m = e->npar ? e->par[0] : 0;

		if (m == 0) {
			erase(e, e->cy, e->cx, e->cols);
			for (y = e->cy + 1; y < e->rows; y++) erase(e, y, 0, e->cols);
			if (!e->cx && !e->cy)
				e->scrolled = 0;	/* a program that redraws the whole screen (top) */
		} else if (m == 1) {
			erase(e, e->cy, 0, e->cx + 1);
			for (y = 0; y < e->cy; y++) erase(e, y, 0, e->cols);
		} else if (m == 2) {
			for (y = 0; y < e->rows; y++) erase(e, y, 0, e->cols);
			e->scrolled = 0;
		}
		e->wrapnext = 0;
		break;
	}
	case 'K': {
		int m = e->npar ? e->par[0] : 0;

		if (m == 0) erase(e, e->cy, e->cx, e->cols);
		else if (m == 1) erase(e, e->cy, 0, e->cx + 1);
		else if (m == 2) erase(e, e->cy, 0, e->cols);
		e->wrapnext = 0;
		break;
	}
	case 'L': if (e->cy >= e->top && e->cy <= e->bot) { scroll_down(e, e->cy, e->bot, n); e->cx = 0; } break;
	case 'M': if (e->cy >= e->top && e->cy <= e->bot) { scroll_up(e, e->cy, e->bot, n); e->cx = 0; } break;
	case 'P':
		r = emu_line(e, e->cy);
		n = clampi(n, 1, e->cols - e->cx);
		memmove(r + e->cx, r + e->cx + n, sizeof(*r) * (size_t)(e->cols - e->cx - n));
		clear_cells(e, r + e->cols - n, n);
		e->wrapnext = 0; e->gen++;
		break;
	case 'S': scroll_up(e, e->top, e->bot, n); break;
	case 'T': if (e->npar <= 1) scroll_down(e, e->top, e->bot, n); break;
	case 'X': erase(e, e->cy, e->cx, e->cx + n); e->wrapnext = 0; break;
	case 'b':
		if (e->lastch)
			for (x = 0; x < n && x < 4096; x++) put(e, e->lastch);
		break;
	case 'g':
		if (!e->npar || e->par[0] == 0) e->tabs[e->cx] = 0;
		else if (e->par[0] == 3) memset(e->tabs, 0, (size_t)e->cols);
		break;
	case 'h': modes(e, 1); break;
	case 'l': modes(e, 0); break;
	case 'm': if (!e->priv) sgr(e); break;
	case 'r':
		if (e->priv)
			break;
		{
			int t = P(e, 0, 1) - 1, b = P(e, 1, e->rows) - 1;

			if (b >= e->rows) b = e->rows - 1;
			if (t < b) { e->top = t; e->bot = b; cup(e, 0, 0); }
		}
		break;
	case 's': if (!e->priv) save_cursor(e); break;
	case 'u': if (!e->priv) restore_cursor(e); break;
	}
}

static void esc(struct emu *e, int c)
{
	switch (c) {
	case '7': save_cursor(e); break;
	case '8': restore_cursor(e); break;
	case 'D': lf(e); break;
	case 'E': e->cx = 0; e->wrapnext = 0; lf(e); break;
	case 'M': ri(e); e->wrapnext = 0; break;
	case 'H': e->tabs[e->cx] = 1; break;
	case 'c': reset(e); break;
	}
}

static void esc_inter(struct emu *e, int c)
{
	if (e->inter == '(' || e->inter == ')')
		e->cs[e->inter == ')'] = c == '0';
	else if (e->inter == '#' && c == '8') {	/* DECALN */
		int y, x;

		for (y = 0; y < e->rows; y++)
			for (x = 0; x < e->cols; x++) {
				struct cell *p = &emu_line(e, y)[x];

				p->ch = 'E'; p->fg = p->bg = COL_DEF; p->at = 0;
			}
		e->gen++;
	}
}

static void control(struct emu *e, int c)
{
	switch (c) {
	case 7: e->bells++; break;
	case 8: if (e->cx > 0) e->cx--; e->wrapnext = 0; e->gen++; break;
	case 9:
		do e->cx++; while (e->cx < e->cols - 1 && !e->tabs[e->cx]);
		if (e->cx > e->cols - 1) e->cx = e->cols - 1;
		e->gen++;
		break;
	case 10: case 11: case 12: lf(e); break;
	case 13: e->cx = 0; e->wrapnext = 0; e->gen++; break;
	case 14: e->gl = 1; break;
	case 15: e->gl = 0; break;
	}
}

void emu_feed(struct emu *e, const uint8_t *p, size_t n)
{
	while (n--) {
		uint32_t b = *p++;

		if (e->st == S_STR || e->st == S_STRESC) {		/* OSC / DCS / APC ...: skip */
			if (b == 7 && e->st == S_STR) e->st = S_GND;
			else if (b == 0x1b) e->st = S_STRESC;
			else if (e->st == S_STRESC) e->st = b == '\\' ? S_GND : S_STR;
			continue;
		}
		if (b == 0x1b) {
			e->st = S_ESC; e->u8n = 0;
			continue;
		}
		if (b < 0x20 || b == 0x7f) {
			if (b == 0x18 || b == 0x1a) { e->st = S_GND; continue; }
			if (b != 0x7f) control(e, (int)b);
			continue;
		}
		switch (e->st) {
		case S_GND:
			if (b < 0x80) { e->u8n = 0; put(e, b); }
			else if (e->u8n && (b & 0xC0) == 0x80) {
				e->u8 = e->u8 << 6 | (b & 0x3F);
				if (!--e->u8n) put(e, e->u8 > 0x10FFFF ? 0xFFFD : e->u8);
			} else if ((b & 0xE0) == 0xC0) { e->u8 = b & 0x1F; e->u8n = 1; }
			else if ((b & 0xF0) == 0xE0) { e->u8 = b & 0x0F; e->u8n = 2; }
			else if ((b & 0xF8) == 0xF0) { e->u8 = b & 0x07; e->u8n = 3; }
			else { e->u8n = 0; put(e, 0xFFFD); }
			break;
		case S_ESC:
			if (b == '[') { e->st = S_CSI; e->npar = 0; e->par[0] = -1; e->priv = 0; e->inter = 0; }
			else if (b == ']' || b == 'P' || b == '_' || b == '^' || b == 'X') e->st = S_STR;
			else if (b == '(' || b == ')' || b == '*' || b == '+' || b == '#' || b == '%' || b == ' ') { e->inter = (int)b; e->st = S_ESCI; }
			else { esc(e, (int)b); e->st = S_GND; }
			break;
		case S_ESCI:
			esc_inter(e, (int)b);
			e->st = S_GND;
			break;
		case S_CSI:
			if (b >= '0' && b <= '9') {
				if (!e->npar) e->npar = 1;
				if (e->par[e->npar - 1] < 0) e->par[e->npar - 1] = 0;
				if (e->par[e->npar - 1] < 100000) e->par[e->npar - 1] = e->par[e->npar - 1] * 10 + (int)(b - '0');
			} else if (b == ';' || b == ':') {
				if (!e->npar) e->npar = 1;
				if (e->npar < 16) e->par[e->npar++] = -1;
			} else if (b >= 0x3c && b <= 0x3f) {
				e->priv = (int)b;
			} else if (b >= 0x20 && b <= 0x2f) {
				e->inter = (int)b;
			} else if (b >= 0x40 && b <= 0x7e) {
				csi(e, (int)b);
				e->st = S_GND;
			} else
				e->st = S_GND;
			break;
		}
	}
}

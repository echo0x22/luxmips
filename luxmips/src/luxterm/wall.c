/* SPDX-License-Identifier: GPL-2.0-only */
/* The wall: mirrored sessions, their layout, the highlight rule, the chrome around the panes and
 * the paint scheduler (design 9.6). Shared by luxtermd and the host simulation; it only draws
 * through fbrow[] and is driven by wall_* calls and wall_tick().
 *
 * Painting policy (9.6.7): cells are painted again after a pause of 16 times the last cell paint's
 * CPU time, at least 16 ms and at most 66 ms (a typed character shows within a frame, a flood is
 * painted 15 times a second), each paint at most 12 ms, changed row spans bottom-most first; a
 * flood that does not fit continues upwards in the next paint, so every row is refreshed in turn.
 * Layout changes, showing the app and highlight moves repaint what they touch at once (the soft
 * light behind a header reaches into the first rows of cells). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "lt.h"
#include "localpty.h"
#include "../luxmenu/keyboard.h"
#include "qrcodegen.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"

struct facts FACTS;
long stat_paints, stat_paint_us, stat_cells, stat_bytes, stat_chrome_us, stat_full, stat_dmg, stat_flush_us, stat_cpu_us;
static uint32_t row_est;			/* CPU time of a row, running estimate */
uint32_t stat_max_paint_us;

#define CELL_PAINT_MS	66		/* cells wait at most this long after a cell paint (floods: 15 a second) */
#define CELL_MIN_MS	16		/* ... and at least one frame of the 60 Hz picture */
#define CELL_SHARE	16		/* in between: a paint's CPU time x 16, so cell paints take <= 1/16 of the CPU */
#define BUDGET_US	12000
#define HINT_SEEN	"/usr/share/luxterm/hint-seen"

enum { P_FULL, P_HALF, P_QUAD, P_MAIN, P_STRIP, P_DOCK };
static const struct { int cw, ch, cols, rows; } KIND[6] = {
	{ 13, 26, 88, 23 }, { 11, 23, 50, 26 }, { 11, 23, 50, 11 }, { 13, 26, 88, 14 }, { 11, 23, 24, 6 },
	{ 13, 26, 88, 14 },	/* P_DOCK: the local shell above the docked keyboard (KB_DOCK_Y) */
};

struct sess {
	int used, ended;
	char from[48], user[24];
	uint32_t t_start, t_key, t_out, t_typed, t_typing, t_end, order;
	struct emu *em, *frozen;		/* frozen: the picture kept while "held" (PLAY) */
	int want_c, want_r, sent_c, sent_r;
	int held;
};
static struct sess S[MAXS];
static struct keyboard editor;
static int editing, key_dirty, send_error;
static uint32_t t_local_error;
static int kb_dock;		/* the keyboard is docked: the local shell alone, above it */
static uint32_t t_size_due;
static void relayout(void);
static void close_editor(void)
{
	kb_clear(&editor);
	kb_docked_free();
	editing = key_dirty = send_error = 0;
	if (kb_dock) {
		kb_dock = 0;
		relayout();
		t_size_due = now_ms();	/* the shell gets its rows back at once */
	}
}
/* the keyboard docked at the bottom, the local shell shrunk above it (its pty resized now, so the
 * prompt is redrawn above the keys) */
static void open_editor(void)
{
	kb_open(&editor, 64, local_private(), 0);
	editor.compact = 1;
	editing = key_dirty = 1;
	if (!kb_dock) {
		kb_dock = 1;
		relayout();
	}
}
static struct emu *shown_emu(int s) { return S[s].held && S[s].frozen ? S[s].frozen : S[s].em; }
static uint32_t join_seq;

struct pane {
	int s, kind, side;
	int x0, y0, x1, y1;
	struct view v;
	uint32_t seen_gen;
	char sig[160];			/* what the header shows: redrawn when it changes */
	uint32_t must;			/* rows to paint in this paint (their pixels were just cleared) */
};
static struct pane PN[MAXS];
static struct cell shadows[MAXS][88 * 26];
static int npanes, invite_box = -1, screen_wait = 1;

static int shown, need_full, leave_req, lit = -1, zoom = -1, main_s = -1, strip_page;
static uint32_t t_lit_move, t_pin, t_size_due, t_cells, cell_gap, t_hint_end, t_invite_end;
static uint32_t t_back, t_vol, t_facts, t_frame, t_anim, t_litanim;
static int sweep_y = SH, back_shown, invite_on, hint_on, card_dim;
long stat_anim_frames, stat_anim_us;
static uint32_t stat_anim_max;
static uint32_t t_anykey;
static struct rect dmg[16];
static int ndmg;
static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], qrbits[64 * 64];
static int qrn;
static char qr_text[80];



static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

/* ---------------------------------------------------------------- damage */
void wall_damage(int x0, int y0, int x1, int y1)
{
	int i;

	x0 = imax(x0, 0); y0 = imax(y0, 0); x1 = imin(x1, SW); y1 = imin(y1, SH);
	if (x1 <= x0 || y1 <= y0)
		return;
	for (i = 0; i < ndmg; i++) {		/* merge overlapping rectangles */
		struct rect *r = &dmg[i];

		if (x0 <= r->x1 && x1 >= r->x0 && y0 <= r->y1 && y1 >= r->y0) {
			r->x0 = imin(r->x0, x0); r->y0 = imin(r->y0, y0); r->x1 = imax(r->x1, x1); r->y1 = imax(r->y1, y1);
			return;
		}
	}
	if (ndmg == 16) {
		need_full = 1;
		return;
	}
	dmg[ndmg].x0 = x0; dmg[ndmg].y0 = y0; dmg[ndmg].x1 = x1; dmg[ndmg].y1 = y1;
	ndmg++;
}

static void damage_rect(struct rect r) { wall_damage(r.x0, r.y0, r.x1, r.y1); }

/* a pane's header: user, from, size, minutes, activity */
static void damage_header(const struct pane *p) { wall_damage(p->x0 - 8, p->y0, p->x1 + 8, p->y0 + 46); }

/* over the cells at the bottom: "Local terminal unavailable" for 3 s; the invitation (OK on one
 * pane: the waiting screen in miniature), with a margin around its box */
static const struct rect LOCAL_ERROR_BOX = { 64, 638, 614, 690 }, INVITE_BOX = { 640, 360, 1232, 700 };

static void local_error(uint32_t now)
{
	t_local_error = now + 3000;
	damage_rect(LOCAL_ERROR_BOX);
}

/* ---------------------------------------------------------------- QR */
static void qr_update(void)
{
	uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
	char t[80], host[64] = "luxmips", *dot;

	if (gethostname(host, sizeof(host) - 1) || !host[0])
		snprintf(host, sizeof(host), "luxmips");
	host[sizeof(host) - 1] = 0;
	if ((dot = strchr(host, '.')))
		*dot = 0;
	snprintf(t, sizeof(t), "ssh root@%s.local", host[0] ? host : "luxmips");
	if (!strcmp(t, qr_text))
		return;
	snprintf(qr_text, sizeof(qr_text), "%s", t);
	qrn = 0;
	if (FACTS.ip[0] && qrcodegen_encodeText(t, tmp, qr, qrcodegen_Ecc_MEDIUM, 2, 10, qrcodegen_Mask_AUTO, false))
		qrn = qrcodegen_getSize(qr);
	if (qrn > 64)
		qrn = 0;
	{
		int i, j;

		for (j = 0; j < qrn; j++)
			for (i = 0; i < qrn; i++)
				qrbits[j * qrn + i] = qrcodegen_getModule(qr, i, j);
	}
}

/* dark modules on the light card, quiet zone of 4 modules (part of the card): whole pixels */
static void qr_card(int x, int y, int size, int rad)
{
	int mod = qrn ? size / (qrn + 8) : 0, off, i, j;

	/* after 60 s without a key the card dims to ~55 % luminance, still > 10:1 (design 6.4) */
	p_rrect(x * 16, y * 16, (x + size) * 16, (y + size) * 16, rad * 16, 0, card_dim ? RGB(150, 142, 130) : C_QRL, 255);
	if (!qrn)
		return;
	off = (size - mod * qrn) / 2;
	for (j = 0; j < qrn; j++)
		for (i = 0; i < qrn; i++)
			if (qrcodegen_getModule(qr, i, j))
				p_fill(x + off + i * mod, y + off + j * mod, x + off + (i + 1) * mod, y + off + (j + 1) * mod, C_QRD);
}

/* ---------------------------------------------------------------- furniture */
static int caps(int x, int y, const char *s, uint32_t c) { return text(&FONT_CAPS, x, y, s, c, 255, F(TR_CAPS)); }

static int keycap_w(const char *k) { return text_w(&FONT_CAPS, k, F(TR_KEY)) + 22; }

static int keycap(int x, int y, const char *k, int hold)
{
	int wd = keycap_w(k), top = y - 22;

	p_rrect(x * 16, top * 16, (x + wd) * 16, (top + 30) * 16, F(8), F(1.5), C_MUTE, 255);
	text(&FONT_CAPS, x + 11, y, k, C_DIM, 255, F(TR_KEY));
	if (hold) {				/* the leave bar in miniature: track, light, end ring */
		int bx = x + wd + 8, by = top + 15;

		p_hline(bx * 16, (bx + 28) * 16, by * 16, F(2), 0, C_TRACK, 255);
		p_hline(bx * 16, (bx + 17) * 16, by * 16, F(2.4), 0, C_BEAM, 242);
		p_ring((bx + 33) * 16, by * 16, F(4), F(1.6), C_DIM, 255);
		return wd + 45;
	}
	return wd;
}

static int hint(int x, int y, const char *k, int hold, const char *label)
{
	x += keycap(x, y, k, hold) + 11;
	return x + text(&FONT_22, x, y, label, C_DIM, 255, 0) + 34;
}

void g_hints(const char *const *items, int n, int x, int y)
{
	for (int i = 0; i < n; i++)
		x = hint(x, y, items[i*2], 0, items[i*2 + 1]);
}

static void lens(int cx, int cy, int R)		/* the crisp part of the mark (its glow is soft light) */
{
	int s1000 = R * 1000 / 74;
	int w = imax(F(2), 3 * 16 * s1000 / 1000), wi = imax(F(1), 11 * 16 * s1000 / 10000);

	p_ring(cx * 16, cy * 16, R * 16, w, C_LUX, 255);
	p_ring(cx * 16, cy * 16, R * 16 * 6 / 10, wi, C_LUX, 107);
	p_disc(cx * 16, cy * 16, imax(F(2.6), 6 * 16 * s1000 / 1000), C_CORE, 255);
}

static int ink(const struct uifont *f, int x, int y, const char *s, uint32_t c)	/* first ink at x */
{
	return text(f, x - text_ink_l(f, s), y, s, c, 255, 0);
}

/* ---------------------------------------------------------------- the words (the lang/ catalogs) */
#define HDR_TXT 64		/* a header's duration and size texts */

/* a word of the wall from luxterm's catalog in the current language (luxi18n.h: lx_i18n_open() in
 * wall_show()), else the English text compiled in (no catalog installed: a host test) */
static const char *tx(const char *key, const char *en)
{
	const char *s = LX(key);

	return strcmp(s, key) ? s : en;
}

/* a combining mark (Thai vowel and tone marks, Latin accents): never the first character of a line */
static int is_mark(uint32_t cp)
{
	return (cp >= 0x300 && cp < 0x370) || cp == 0xe31 || (cp >= 0xe34 && cp <= 0xe3a) || (cp >= 0xe47 && cp <= 0xe4e);
}

/* s cut at its end with "…" so that it is no wider than maxw */
static void cut_end(const struct uifont *f, const char *s, int maxw, char *out, size_t cap)
{
	size_t n;

	snprintf(out, cap, "%s", s);
	if (text_w(f, out, 0) <= maxw)
		return;
	for (n = strlen(out); n > 0;) {
		while (n > 0 && ((unsigned char)out[--n] & 0xc0) == 0x80)
			;
		snprintf(out + n, cap - n, "\xe2\x80\xa6");
		if (text_w(f, out, 0) <= maxw)
			return;
	}
}

/* the first of fonts[] in which s is no wider than maxw (else the last one) */
static const struct uifont *fit_font(const struct uifont *const *fonts, int n, const char *s, int maxw)
{
	int i;

	for (i = 0; i < n - 1 && text_w(fonts[i], s, 0) > maxw; i++)
		;
	return fonts[i];
}

/* ink() in the largest of fonts[] that holds s in maxw, cut with "…" if even the last one does not */
static void fit_ink(const struct uifont *const *fonts, int n, int x, int y, const char *s, int maxw, uint32_t c)
{
	const struct uifont *f = fit_font(fonts, n, s, maxw);
	char buf[256];

	cut_end(f, s, maxw, buf, sizeof(buf));
	ink(f, x, y, buf, c);
}

/* where a line of s no wider than maxw ends (copied into line): after its last space, or between
 * two characters where the text has none (Chinese, Japanese, Thai), never before a combining mark;
 * at least one character */
static const char *line_end(const struct uifont *f, const char *s, int maxw, char *line, size_t cap)
{
	const char *p = s, *end = s, *brk = NULL;

	while (*p) {
		const char *q = p, *r;
		uint32_t cp = utf8_next(&q);

		if ((size_t)(q - s) >= cap)
			break;
		memcpy(line, s, (size_t)(q - s));
		line[q - s] = 0;
		if (text_w(f, line, 0) > maxw)
			break;
		r = q;
		if (cp == ' ')
			brk = q;
		else if (!*q || !is_mark(utf8_next(&r)))
			end = q;
		p = q;
	}
	if (brk)
		end = brk;
	if (end == s)
		utf8_next(&end);
	snprintf(line, cap, "%.*s", (int)(end - s), s);
	return end;
}

/* s in lines no wider than maxw (line_end()), from baseline y down by lh, left-aligned at x or
 * centred on it (how & WRAP_CENTRE); at most nmax lines, the last one cut with "…". Returns the
 * number of lines; WRAP_COUNT only counts them. A text that fits is one line, drawn as before. */
#define WRAP_CENTRE 1
#define WRAP_COUNT 2
static int wrap(const struct uifont *f, int x, int y, int lh, int maxw, int nmax, const char *s, uint32_t c, int how)
{
	char line[256];
	int n = 0;

	while (*s && n < nmax) {
		const char *end = s + strlen(s);
		size_t len;

		if (end - s < (long)sizeof(line) && text_w(f, s, 0) <= maxw)
			snprintf(line, sizeof(line), "%s", s);			/* the rest fits */
		else if (n == nmax - 1)
			cut_end(f, s, maxw, line, sizeof(line));		/* the last line */
		else
			end = line_end(f, s, maxw, line, sizeof(line));
		for (len = strlen(line); len && line[len - 1] == ' ';)
			line[--len] = 0;
		if (!(how & WRAP_COUNT))
			text(f, how & WRAP_CENTRE ? x - text_w(f, line, 0) / 2 : x, y + n * lh, line, c, 255, 0);
		n++;
		for (s = end; *s == ' '; s++)
			;
	}
	return n;
}

static int leave_bar_w(const char *label)
{
	return text_w(&FONT_22B, label, 0) + 16 + 12 + 140 + 12 + keycap_w("BACK");
}

static void leave_bar(int xr, int y, int frac1000, const char *label)
{
	int x = xr - leave_bar_w(label), t0, t1;

	x += keycap(x, y, "BACK", 0) + 12;
	t0 = x; t1 = x + 140;
	p_hline(t0 * 16, t1 * 16, (y - 7) * 16, F(2), 0, C_TRACK, 255);
	if (frac1000 > 0)
		p_lightpath(t0 * 16, t0 * 16 + 140 * 16 * imin(frac1000, 1000) / 1000, (y - 7) * 16, 255);
	p_ring((t1 + 6) * 16, (y - 7) * 16, F(6), F(1.8), frac1000 >= 1000 ? C_BEAM : C_DIM, 255);
	text(&FONT_22B, t1 + 24, y, label, C_INK, 255, 0);
}

static void status_line(void)
{
	int x = 1216;

	if (FACTS.clock[0])
		x -= text_r(&FONT_CLOCK, x, 84, FACTS.clock, C_INK, 255, 0) + 26;
	if (FACTS.ip[0])
		x -= text_r(&FONT_22, x, 84, FACTS.ip, C_DIM, 255, 0) + 14;
	if (FACTS.ssid[0]) {
		x -= text_r(&FONT_22, x, 84, FACTS.ssid, C_DIM, 255, 0) + 20;
		p_mask(WIFI, WIFI_W, WIFI_H, x + WIFI_X, 84 - 11 + WIFI_Y, C_DIM, 255);
	}
}

/* ---------------------------------------------------------------- the waiting screen (9.6.1) */
#define QX 296
#define QY 128
#define QS 462
#define LENS_X 150
#define LENS_R 28
#define LENS_Y (QY + QS / 2)

static void draw_waiting(uint32_t now)
{
	char fp[112];
	int x, vx, ph = (int)(now % 2000);

	lens(82, 74, 15);
	x = 116 + text(&FONT_TITLE, 116, 86, tx("title", "Terminal"), C_INK, 255, 0);
	text(&FONT_24, x + 16, 86, tx("subtitle", "Local shell & SSH"), C_DIM, 255, 0);
	p_hline(116 * 16, 148 * 16, 104 * 16, F(3), 0, C_TERM, 242);
	status_line();
	p_hline(0, (LENS_X - LENS_R) * 16, LENS_Y * 16, F(2), 0, C_BEAM, 255);
	lens(LENS_X, LENS_Y, LENS_R);
	qr_card(QX, QY, QS, 10);
	{
		const char *cap = FACTS.ip[0] ? tx("wait.scan", "Scan with a phone to open the SSH command") :
						tx("wait.scan_nonet", "No network yet — the QR code appears once connected");

		int w = 2 * (822 - 24 - QX - QS / 2), l = wrap(&FONT_22, 0, 0, 0, w, 2, cap, 0, WRAP_COUNT);

		wrap(&FONT_22, QX + QS / 2, QY + QS + 34 - (l - 1) * 18, 26, w, 2, cap, C_DIM, WRAP_CENTRE);	/* two lines: higher */
	}
	x = 822;
	p_hline(x * 16, (x + 32) * 16, 170 * 16, F(3), 0, C_TERM, 242);
	caps(x + 44, 176, FACTS.ip[0] ? tx("wait.caps", "TERMINAL  \xc2\xb7  READY") : tx("wait.caps_nonet", "TERMINAL  \xc2\xb7  NO NETWORK"), C_DIM);
	{	/* the right column ends at the screen's margin: longer words take a smaller font */
		static const struct uifont *const big[] = { &FONT_HERO, &FONT_TITLE, &FONT_24 }, *const body[] = { &FONT_24, &FONT_22 };
		const char *hero = tx("wait.hero", "Press OK");

		ink(fit_font(big, 3, hero, SW - 40 - x), x, 240, hero, C_INK);
		/* the shell on the projector needs no network: OK opens it, the phone remote (or a USB
		 * keyboard) types into it; the laptop's way follows below. One line each: wrap() would
		 * break an Arabic paragraph in visual order */
		fit_ink(body, 2, x, 280, tx("wait.local1", "Interactive shell right on the projector."), SW - 40 - x, C_DIM);
		fit_ink(body, 2, x, 310, tx("wait.local2", "Type with the on-screen keyboard or phone remote."), SW - 40 - x, C_DIM);
	}
	caps(x, 366, tx("wait.laptop", "OR FROM A LAPTOP"), C_MUTE);
	p_rrect(x * 16, 382 * 16, 1216 * 16, 440 * 16, F(10), F(1.5), C_BOX, 255);
	text(&FONT_M24, x + 18, 419, "$", C_MUTE, 255, 0);
	text(&FONT_M24, x + 46, 419, qr_text[0] && FACTS.ip[0] ? qr_text : "ssh root@\xe2\x80\xa6", C_INK, 255, 0);
	{	/* the values start after the longer of the two labels */
		char lp[96], lk[96];

		cut_end(&FONT_22, tx("wait.projector", "Projector"), 170, lp, sizeof(lp));
		cut_end(&FONT_22, tx("wait.hostkey", "Host key"), 170, lk, sizeof(lk));
		vx = imax(text_w(&FONT_22, lp, 0), text_w(&FONT_22, lk, 0));
		vx = x + (vx + 8 > 104 ? vx + 12 : 104);
		text(&FONT_22, x, 488, lp, C_MUTE, 255, 0);
		text(&FONT_22B, vx, 488, FACTS.host, C_INK, 255, 0);
		p_hline(x * 16, 1216 * 16, 502 * 16, F(1), 0, C_LINE, 204);
		text(&FONT_22, x, 526, lk, C_MUTE, 255, 0);
	}
	{	/* SHA256:abcdef…uvwxyz12: the ends are what people compare */
		const char *f = FACTS.fp;
		size_t n = strlen(f);

		if (n > 22 && !strncmp(f, "SHA256:", 7))
			snprintf(fp, sizeof(fp), "%.13s\xe2\x80\xa6%s", f, f + n - 8);
		else
			snprintf(fp, sizeof(fp), "%s", f);
		text(&FONT_M22, vx, 526, fp, C_DIM, 255, 0);
	}
	p_hline(x * 16, 1216 * 16, 540 * 16, F(1), 0, C_LINE, 204);
	p_disc((x + 6) * 16, 588 * 16, F(4.5), C_OK, 128 + ((anim_sin((int)(ph * 256 / 2000)) + 32768) >> 9));
	{
		char port[160];

		cut_end(&FONT_22, tx("wait.port", "Port 22  \xc2\xb7  up to four on screen"), SW - 40 - x - 24, port, sizeof(port));
		text(&FONT_22, x + 24, 596, port, C_DIM, 255, 0);
	}
	x = hint(64, 678, "OK", 0, tx("hint.local", "Local shell"));
	x = hint(x, 678, "BACK", 0, tx("hint.leave", "Leave"));
	hint(x, 678, "VOL", 0, tx("hint.volume", "Volume"));
}

/* ---------------------------------------------------------------- sessions */
static int live_count(void)
{
	int i, n = 0;

	for (i = 0; i < MAXS; i++)
		n += S[i].used;
	return n;
}

int wall_count(void)
{
	int i, n = 0;

	for (i = 0; i < MAXS; i++)
		n += S[i].used && !S[i].ended;
	return n;
}

static int order_list(int *o)		/* sessions in join order */
{
	int i, j, n = 0;

	for (i = 0; i < MAXS; i++)
		if (S[i].used)
			o[n++] = i;
	for (i = 1; i < n; i++)
		for (j = i; j > 0 && S[o[j]].order < S[o[j - 1]].order; j--) {
			int t = o[j];

			o[j] = o[j - 1]; o[j - 1] = t;
		}
	return n;
}

/* ---------------------------------------------------------------- layout (9.6.3) */
static void set_pane(int i, int s, int kind, int side, int x0, int y0, int x1, int y1)
{
	struct pane *p = &PN[i];

	p->s = s; p->kind = kind; p->side = side;
	p->x0 = x0; p->y0 = y0; p->x1 = x1; p->y1 = y1;
	p->v.gx = x0; p->v.gy = y0 + 48;
	p->v.cw = KIND[kind].cw; p->v.ch = KIND[kind].ch;
	p->v.cols = KIND[kind].cols; p->v.rows = KIND[kind].rows;
	p->v.atl = p->v.cw == 13 ? &ATL_L : &ATL_M;
	p->v.fade = kind == P_STRIP ? 3 : 0;
	p->v.r0 = 0;
	p->v.shadow = shadows[i];
	p->seen_gen = 0;
	p->sig[0] = 0;
	p->must = ~0u;
	view_invalidate(&p->v);
	if (s >= 0 && kind == P_DOCK) {	/* the shell keeps its full size: no SIGWINCH, no prompt reprinted */
		S[s].want_c = KIND[P_FULL].cols;
		S[s].want_r = KIND[P_FULL].rows;
	} else if (s >= 0 && kind != P_STRIP) {
		S[s].want_c = KIND[kind].cols;
		S[s].want_r = KIND[kind].rows;
	}
}

static void spill_boxes(void);
static void sess_remove(int id);
static void morph_capture(void);
static void morph_begin(void);
static int morph_ok;

static void relayout(void)
{
	int o[MAXS], n = order_list(o), i, k, capture = shown && morph_ok && disp_fg();

	if (capture)
		morph_capture();

	npanes = 0;
	invite_box = -1;
	screen_wait = !n;
	if (zoom >= 0 && (!S[zoom].used || n < 2 || n > 4))
		zoom = -1;
	if (kb_dock && local_session() >= 0) {
		set_pane(npanes++, local_session(), P_DOCK, 0, 64, 40, 1216, KB_DOCK_Y - 8);
		lit = local_session();
	} else if (n == 0) {
		lit = -1;
	} else if (zoom >= 0 || n == 1) {
		set_pane(npanes++, zoom >= 0 ? zoom : o[0], P_FULL, 0, 64, 40, 1216, 686);
	} else if (n == 2) {
		set_pane(npanes++, o[0], P_HALF, 0, 64, 40, 624, 686);
		set_pane(npanes++, o[1], P_HALF, 1, 656, 40, 1216, 686);
	} else if (n <= 4) {
		static const int bx[4][4] = { { 64, 40, 624, 352 }, { 656, 40, 1216, 352 }, { 64, 374, 624, 686 }, { 656, 374, 1216, 686 } };

		for (i = 0; i < 4; i++) {
			if (i < n)
				set_pane(npanes++, o[i], P_QUAD, i & 1, bx[i][0], bx[i][1], bx[i][2], bx[i][3]);
			else if (invite_box < 0)
				invite_box = i;
		}
	} else {
		int strip[MAXS], ns = 0, pages;

		if (main_s < 0 || !S[main_s].used)
			main_s = lit >= 0 && S[lit].used ? lit : o[n - 1];
		set_pane(npanes++, main_s, P_MAIN, 0, 64, 40, 1216, 474);
		for (i = 0; i < n; i++)
			if (o[i] != main_s)
				strip[ns++] = o[i];
		pages = (ns + 3) / 4;
		if (strip_page >= pages) strip_page = pages - 1;
		if (strip_page < 0) strip_page = 0;
		for (k = 0; k < 4 && strip_page * 4 + k < ns; k++) {
			int x0 = 64 + k * 294;

			set_pane(npanes++, strip[strip_page * 4 + k], P_STRIP, k >= 2, x0, 500, x0 + 270, 686);
		}
		for (i = 0; i < n; i++)		/* a newcomer in the strip gets the main pane's size */
			if (!S[o[i]].sent_c) {
				S[o[i]].want_c = KIND[P_MAIN].cols;
				S[o[i]].want_r = KIND[P_MAIN].rows;
			}
	}
	if (lit >= 0 && !S[lit].used)
		lit = -1;
	if (lit < 0 && npanes)
		lit = PN[0].s;
	for (i = 0; i < MAXS; i++)
		if (S[i].used && (S[i].want_c != S[i].sent_c || S[i].want_r != S[i].sent_r))
			t_size_due = now_ms() + 1000;	/* debounced: ptys are resized once */
	spill_boxes();
	need_full = 1;
	if (capture)
		morph_begin();
	if (!screen_wait)
		anim_wait_free();
}

static int pane_of(int s)
{
	int i;

	for (i = 0; i < npanes; i++)
		if (PN[i].s == s)
			return i;
	return -1;
}

/* the plane's soft light, now part of the background: spill under the lit header, the
 * invitation card's glow */
static void spill_boxes(void)
{
	struct softbox b[2];
	int n = 0, p = pane_of(lit);

	if (screen_wait) {
		bg_set(BG_WAIT, NULL, 0);
		return;
	}
	if (p >= 0 && PN[p].kind != P_STRIP) {
		int ly = PN[p].y0 + 38;

		b[n].x0 = PN[p].x0 + 40; b[n].x1 = PN[p].x1 - 39; b[n].y0 = ly - 10; b[n].y1 = ly + 11;
		b[n].ramp = RAMP24; b[n].r = 5202; b[n].g = 4383; b[n].b = 3072;	/* LUX/2 x .16 */
		b[n].ycut = PN[p].y0 + 48;	/* the spill stays above the cells: a highlight move repaints no cell */
		n++;
	}
	if (invite_box >= 0) {
		int y0 = invite_box >= 2 ? 374 : 40, x0 = invite_box & 1 ? 656 : 64, qy = y0 + (312 - 297) / 2;

		b[n].x0 = x0 - 4; b[n].x1 = x0 + 297 + 5; b[n].y0 = qy - 4; b[n].y1 = qy + 297 + 5;
		b[n].ramp = RAMP22; b[n].r = 11264; b[n].g = 10688; b[n].b = 9792;	/* QR_LIGHT x .9 x .25 */
		b[n].ycut = 0;
		n++;
	}
	bg_set(BG_PANES, b, n);
}

int wall_sess_new(const char *from, const char *user, int lc, int lr, int *cols, int *rows)
{
	int i, s = -1;

	for (i = 0; i < MAXS && live_count() >= MAXS; i++)	/* an ended session gives its slot at once */
		if (S[i].used && S[i].ended)
			sess_remove(i);
	if (live_count() >= MAXS)
		return -1;
	for (i = 0; i < MAXS; i++)
		if (!S[i].used) { s = i; break; }
	if (s < 0)
		return -1;
	memset(&S[s], 0, sizeof(S[s]));
	S[s].used = 1;
	S[s].order = ++join_seq;
	S[s].t_start = now_ms();
	snprintf(S[s].from, sizeof(S[s].from), "%s", from && *from ? from : "local");
	snprintf(S[s].user, sizeof(S[s].user), "%s", user && *user ? user : "root");
	relayout();
	S[s].sent_c = S[s].want_c;
	S[s].sent_r = S[s].want_r;
	*cols = S[s].want_c;
	*rows = S[s].want_r;
	S[s].em = emu_new(lc > 0 && lc < *cols ? lc : *cols, lr > 0 && lr < *rows ? lr : *rows);
	if (!S[s].em) {
		S[s].used = 0;
		relayout();
		return -1;
	}
	return s;
}

void wall_sess_output(int id, const uint8_t *p, size_t n)
{
	struct sess *s;
	uint32_t now = now_ms();

	if (id < 0 || id >= MAXS || !S[id].used || !S[id].em)
		return;
	s = &S[id];
	emu_feed(s->em, p, n);
	stat_bytes += (long)n;
	s->t_out = now;
	if (s->t_key && now - s->t_key <= 1000)
		s->t_typed = now;		/* output that follows a key typed in this session */
}

void wall_sess_key(int id)
{
	uint32_t now = now_ms();

	if (id < 0 || id >= MAXS || !S[id].used)
		return;
	if (!S[id].t_key || now - S[id].t_key > 1500)
		S[id].t_typing = now;
	S[id].t_key = now;
}

void wall_sess_resized(int id, int cols, int rows)
{
	int p;

	if (id < 0 || id >= MAXS || !S[id].used || !S[id].em)
		return;
	emu_resize(S[id].em, cols, rows);
	p = pane_of(id);
	if (p >= 0)
		damage_header(&PN[p]);		/* the size in the header */
}

void wall_sess_end(int id)
{
	if (id < 0 || id >= MAXS || !S[id].used || S[id].ended)
		return;
	S[id].ended = 1;
	S[id].t_end = now_ms();		/* the layout reflows after 1 s */
}

static void sess_remove(int id)
{
	emu_free(S[id].em);
	emu_free(S[id].frozen);
	memset(&S[id], 0, sizeof(S[id]));
	if (lit == id) lit = -1;
	if (zoom == id) zoom = -1;
	if (main_s == id) main_s = -1;
	relayout();
}

/* ---------------------------------------------------------------- headers (9.6.3, 9.6.4) */
static void header_text(struct pane *p, uint32_t now, char *dur, char *size, int *act)
{
	struct sess *s = &S[p->s];
	unsigned m = (now - s->t_start) / 60000;

	if (s->ended)
		snprintf(dur, HDR_TXT, "%s", tx("sess.ended", "ended"));
	else if (m < 60)
		snprintf(dur, HDR_TXT, tx("sess.min", "%u min"), m);
	else
		snprintf(dur, HDR_TXT, tx("sess.hours", "%u h %02u"), m / 60, m % 60);
	snprintf(size, HDR_TXT, "%d \xc3\x97 %d", s->em ? s->em->cols : 0, s->em ? s->em->rows : 0);
	*act = p->s != lit && s->t_out && now - s->t_out < 2000;
}

#define LIT_MS		130		/* the light path grows from the screen edge */
#define MORPH_MS	280		/* panes glide into a new layout */

static int ease_out(int u)		/* 1 - (1 - u)^3, 1/4096 */
{
	int v = 4096 - (u < 0 ? 0 : u > 4096 ? 4096 : u);

	return 4096 - (((v * v) >> 12) * v >> 12);
}

static void draw_header(struct pane *p, uint32_t now)
{
	struct sess *s = &S[p->s];
	int on = p->s == lit, hb = p->y0 + 24, ly = p->y0 + 38, x, xr, act, compact = p->kind == P_STRIP;
	char dur[HDR_TXT], size[HDR_TXT], from[64], word[64];

	if (!clip_hits(0, p->y0 - 4, SW, ly + 8))
		return;
	header_text(p, now, dur, size, &act);
	if (on) {
		int e = t_litanim && now - t_litanim < LIT_MS ? ease_out((int)(now - t_litanim) * 4096 / LIT_MS) : 4096;

		p_plate(p->x0 - 8, p->y0 - 2, p->x1 + 8, ly, C_LUX, 28, 40);
		if (!p->side) {
			p_lightpath(0, p->x1 * e >> 8, ly * 16, 255);
			if (e >= 4096)
				p_disc(p->x1 * 16, ly * 16, F(4), C_BEAM, 255);
		} else {
			p_lightpath((SW - ((SW - p->x0) * e >> 12)) * 16, SW * 16, ly * 16, 255);
			if (e >= 4096)
				p_disc(p->x0 * 16, ly * 16, F(4), C_BEAM, 255);
		}
	} else
		p_hline(p->x0 * 16, p->x1 * 16, ly * 16, F(1.5), 0, C_LINE, 255);
	p_ring((p->x0 + 9) * 16, (hb - 8) * 16, F(8), F(2), on ? C_LUX : C_MUTE, 255);
	if (on)
		p_disc((p->x0 + 9) * 16, (hb - 8) * 16, F(2.6), C_BEAM, 255);
	x = p->x0 + 28;
	xr = p->x1;
	if (p->s == local_session() && !s->ended) {
		x += text(&FONT_22B, x, hb, compact ? tx("sess.local", "Local") : tx("sess.local_full", "Local terminal"), C_INK, 255, 0);
		if (!compact && editing)	/* the keys are docked: BACK puts them away */
			hint(x + 24, hb, "BACK", 0, tx("hint.hide_keys", "Hide keys"));
		else if (!compact) {	/* OK: the on-screen keyboard (the remote's MENU belongs to LuxMenu) */
			int hx = hint(x + 24, hb, "OK", 0, tx("hint.keyboard", "Keyboard"));

			if (npanes == 1)	/* Omit BACK hint beside another pane so it does not collide with the neighbour header. */
				hint(hx, hb, "BACK", 0, tx("hint.leave", "Leave"));
		}
		return;
	}
	if (!compact) {
		xr -= text_r(&FONT_22, xr, hb, dur, C_DIM, 255, 0) + 22;
		xr -= text_r(&FONT_M22, xr, hb, size, C_MUTE, 255, 0) + 18;
		if (s->held)
			xr -= text_r(&FONT_22B, xr, hb, tx("sess.held", "held"), C_AMBER, 255, 0) + 18;
		x += text(on ? &FONT_22B : &FONT_22, x, hb, s->user, on ? C_INK : C_DIM, 255, 0);
		snprintf(word, sizeof(word), "  %s  ", tx("sess.from", "from"));
		x += text(&FONT_22, x, hb, word, C_MUTE, 255, 0);
	} else
		xr -= 6;
	if (act)
		p_disc(xr * 16, (hb - 8) * 16, F(4), C_AMBER, 230);
	text_fit(&FONT_M22, s->from, xr - (act ? 14 : 4) - x, from, sizeof(from));
	text(&FONT_M22, x, hb, from, on ? C_INK : C_DIM, 255, 0);
}

static void header_sig(struct pane *p, uint32_t now, char *sig, size_t cap)
{
	char dur[HDR_TXT], size[HDR_TXT];
	int act;

	header_text(p, now, dur, size, &act);
	snprintf(sig, cap, "%d|%d|%d|%s|%s|%s|%s", p->s == lit, act, S[p->s].held, dur, size, S[p->s].from, S[p->s].user);
}

/* ---------------------------------------------------------------- panes glide into place
 * When sessions join or leave (or a pane is zoomed or promoted) every pane's outline, header
 * line, ring and label glide from where they were to where they go, eased out over 280 ms at
 * 60 Hz; a newcomer grows out of its slot (the first one out of the QR card), a pane that goes
 * shrinks away. Then the new layout is painted with its cells. Each frame wipes the thin strips
 * the last one drew and draws the new ones: a few tens of thousands of pixels. */
struct ghost { int s, lit, side, al_a, al_b; struct rect a, b; char label[96]; };
static struct ghost GH[2 * MAXS];
static int ngh, morphing, morph_cleared, nstrip;
static uint32_t t_morph;
static struct rect strips[8 * 2 * MAXS];
static struct { int s, lit; struct rect r; } oldp[MAXS];
static int nold, old_wait;

static struct rect shrink(struct rect r)
{
	struct rect q;
	int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2, hw = (r.x1 - r.x0) / 4, hh = (r.y1 - r.y0) / 4;

	q.x0 = cx - hw; q.x1 = cx + hw; q.y0 = cy - hh; q.y1 = cy + hh;
	return q;
}

static struct rect lerp_rect(struct rect a, struct rect b, int e)
{
	struct rect r;

	r.x0 = a.x0 + ((b.x0 - a.x0) * e >> 12); r.y0 = a.y0 + ((b.y0 - a.y0) * e >> 12);
	r.x1 = a.x1 + ((b.x1 - a.x1) * e >> 12); r.y1 = a.y1 + ((b.y1 - a.y1) * e >> 12);
	return r;
}

static int morph_e(uint32_t now) { return ease_out((int)(now - t_morph) * 4096 / MORPH_MS); }

static void morph_capture(void)
{
	int i, j, e = morphing ? morph_e(now_ms()) : 4096;

	nold = 0;
	old_wait = screen_wait;
	for (i = 0; i < npanes && nold < MAXS; i++) {
		struct rect r = { PN[i].x0, PN[i].y0, PN[i].x1, PN[i].y1 };

		for (j = 0; morphing && j < ngh; j++)	/* a morph in flight continues from where it is */
			if (GH[j].s == PN[i].s && GH[j].al_b)
				r = lerp_rect(GH[j].a, GH[j].b, e);
		oldp[nold].s = PN[i].s;
		oldp[nold].lit = PN[i].s == lit;
		oldp[nold].r = r;
		nold++;
	}
}

static void ghost_label(struct ghost *g, int s)
{
	snprintf(g->label, sizeof(g->label), "%s  %s  %s", S[s].user, tx("sess.from", "from"), S[s].from);
}

static void morph_begin(void)
{
	struct rect card = { QX, QY, QX + QS, QY + QS };
	int i, j;

	ngh = 0;
	for (i = 0; i < npanes; i++) {
		struct ghost *g = &GH[ngh++];
		struct rect nb = { PN[i].x0, PN[i].y0, PN[i].x1, PN[i].y1 };

		g->s = PN[i].s; g->lit = PN[i].s == lit; g->side = PN[i].side;
		g->b = nb; g->al_b = 255; g->al_a = 255;
		ghost_label(g, g->s);
		for (j = 0; j < nold && oldp[j].s != PN[i].s; j++)
			;
		if (j < nold)
			g->a = oldp[j].r;
		else if (old_wait)
			g->a = card;			/* the first session comes out of the QR card */
		else {
			g->a = shrink(nb);		/* a newcomer grows out of its slot */
			g->al_a = 0;
		}
	}
	for (j = 0; j < nold; j++) {			/* panes that leave the wall (or this strip page) */
		struct ghost *g;

		for (i = 0; i < npanes && PN[i].s != oldp[j].s; i++)
			;
		if (i < npanes || ngh >= 2 * MAXS)
			continue;
		g = &GH[ngh++];
		g->s = oldp[j].s; g->lit = 0; g->side = 0;
		g->a = oldp[j].r; g->al_a = 255;
		g->b = screen_wait ? card : shrink(oldp[j].r); g->al_b = 0;
		if (S[g->s].used) ghost_label(g, g->s); else g->label[0] = 0;
	}
	for (i = 0; i < ngh; i++)			/* nothing moves: no morph */
		if (memcmp(&GH[i].a, &GH[i].b, sizeof(struct rect)) || GH[i].al_a != GH[i].al_b)
			break;
	if (i == ngh)
		ngh = 0;
	if (!ngh)
		return;
	if (!morphing)
		morph_cleared = 0;
	morphing = 1;
	t_morph = now_ms();
	t_litanim = 0;
}

static void strip_add(int x0, int y0, int x1, int y1)
{
	if (nstrip < (int)(sizeof(strips) / sizeof(strips[0]))) {
		strips[nstrip].x0 = x0; strips[nstrip].y0 = y0; strips[nstrip].x1 = x1; strips[nstrip].y1 = y1;
		nstrip++;
	}
}

static void draw_ghost(const struct ghost *g, struct rect r, int al)
{
	int x0 = r.x0, y0 = r.y0, x1 = r.x1, y1 = r.y1, ly = y0 + 38, hb = y0 + 24;
	uint32_t edge;

	if (al <= 2 || x1 - x0 < 30 || y1 - y0 < 50)
		return;
	edge = blend(AE_BG, C_LINE, (unsigned)al * 3 / 4);
	p_fill(x0, ly, x0 + 1, y1, edge);
	p_fill(x1 - 1, ly, x1, y1, edge);
	p_fill(x0, y1 - 1, x1, y1, edge);
	strip_add(x0 - 1, ly - 1, x0 + 2, y1 + 1);
	strip_add(x1 - 2, ly - 1, x1 + 1, y1 + 1);
	strip_add(x0 - 1, y1 - 2, x1 + 1, y1 + 1);
	if (g->lit) {
		if (!g->side) {
			p_lightpath(0, x1 * 16, ly * 16, al);
			p_disc(x1 * 16, ly * 16, F(4), C_BEAM, al);
			strip_add(0, ly - 8, x1 + 7, ly + 9);
		} else {
			p_lightpath(x0 * 16, SW * 16, ly * 16, al);
			p_disc(x0 * 16, ly * 16, F(4), C_BEAM, al);
			strip_add(x0 - 7, ly - 8, SW, ly + 9);
		}
	} else {
		p_hline(x0 * 16, x1 * 16, ly * 16, F(1.5), 0, C_LINE, al);
		strip_add(x0 - 1, ly - 2, x1 + 2, ly + 3);
	}
	p_ring((x0 + 9) * 16, (hb - 8) * 16, F(8), F(2), g->lit ? C_LUX : C_MUTE, al);
	strip_add(x0 - 1, hb - 19, x0 + 21, hb + 4);
	if (g->label[0] && x1 - x0 > 240) {
		int w = text(&FONT_22, x0 + 28, hb, g->label, g->lit ? C_INK : C_DIM, al, 0);

		strip_add(x0 + 26, hb - 22, x0 + 30 + w, hb + 8);
	}
}

/* one frame of the morph; 0 when it is over (the new layout is painted next) */
static int morph_frame(uint32_t now)
{
	int i, e;

	clip_all();
	if (!morph_cleared) {			/* the old content goes at once, the structure moves */
		p_fill(0, 0, SW, SH, AE_BG);
		morph_cleared = 1;
	} else
		for (i = 0; i < nstrip; i++)
			p_fill(strips[i].x0, strips[i].y0, strips[i].x1, strips[i].y1, AE_BG);
	nstrip = 0;
	if (now - t_morph >= MORPH_MS) {
		morphing = 0;
		need_full = 1;
		return 0;
	}
	e = morph_e(now);
	for (i = 0; i < ngh; i++)
		draw_ghost(&GH[i], lerp_rect(GH[i].a, GH[i].b, e), GH[i].al_a + ((GH[i].al_b - GH[i].al_a) * e >> 12));
	return 1;
}

/* the invitation: the waiting screen in miniature (2 x 2 with three sessions; OK with one) */
static void draw_invite(int x0, int y0, int x1, int y1)
{
	static const char *const nth[] = { "a second pane opens.", "a second pane opens.", "a third pane opens.", "a fourth pane opens.",
					   "a fifth pane opens.", "a sixth pane opens.", "a seventh pane opens.", "an eighth pane opens." };
	int size = 297, qy = y0 + (y1 - y0 - size) / 2, x = x0 + size + 30, n = wall_count(), w = INVITE_BOX.x1 - x, l;
	char key[16];

	(void)x1;
	qr_card(x0, qy, size, 8);
	caps(x, qy + 72, tx("invite.caps", "OPEN ANOTHER PANE"), C_LUX);
	text(&FONT_M24, x, qy + 120, "ssh root@", C_INK, 255, 0);
	text(&FONT_M24, x, qy + 150, FACTS.ip, C_INK, 255, 0);
	/* Keep left-aligned so the wrapped second line sits flush under the heading. */
	l = wrap(&FONT_22, x, qy + 196, 28, w, 2, tx("invite.line1", "Scan or connect over SSH —"), C_DIM, 0);
	n = n < 1 ? 1 : n > 7 ? 7 : n;
	snprintf(key, sizeof(key), "invite.%d", n + 1);
	wrap(&FONT_22, x, qy + 196 + 28 * l, 28, w, 4 - l, tx(key, nth[n]), C_DIM, 0);
}

/* ---------------------------------------------------------------- overlays over the cells */
#define HINT_LABEL tx("hint.hold_leave", "Hold to leave Terminal")
static int hint_box_w(void) { return keycap_w("BACK") + 34 + 11 + text_w(&FONT_22, HINT_LABEL, 0) + 32; }

static void overlay_rects(void)
{
	novl = 0;
	if (t_local_error) ovl[novl++] = LOCAL_ERROR_BOX;
	if (screen_wait)
		return;
	if (hint_on && !back_shown) {
		ovl[novl].x0 = 1216 - hint_box_w(); ovl[novl].y0 = 640; ovl[novl].x1 = 1218; ovl[novl].y1 = 688; novl++;
	}
	if (back_shown) {
		ovl[novl].x0 = 1216 - leave_bar_w(tx("hint.leave", "Leave")) - 32; ovl[novl].y0 = 640; ovl[novl].x1 = 1218; ovl[novl].y1 = 688; novl++;
	}
	if (invite_on)
		ovl[novl++] = INVITE_BOX;
}

/* a dark box over the cells, a little transparent, with a thin outline (whole px) */
static void overlay_box(int x0, int y0, int x1, int y1, int rad, int alpha)
{
	p_rrect(x0 * 16, y0 * 16, x1 * 16, y1 * 16, rad, 0, RGB(8, 9, 10), alpha);
	p_rrect(x0 * 16, y0 * 16, x1 * 16, y1 * 16, rad, F(1.5), C_HINTBOX, 255);
}

static void draw_overlays(uint32_t now)
{
	int i;

	for (i = 0; i < novl; i++)
		if (clip_hits(ovl[i].x0, ovl[i].y0, ovl[i].x1, ovl[i].y1))
			bg_fill(ovl[i].x0, ovl[i].y0, ovl[i].x1, ovl[i].y1);
	if (t_local_error) {
		p_rrect(LOCAL_ERROR_BOX.x0 * 16, LOCAL_ERROR_BOX.y0 * 16, LOCAL_ERROR_BOX.x1 * 16, LOCAL_ERROR_BOX.y1 * 16, F(10), 0, C_BOX, 255);
		char msg[160];

		cut_end(&FONT_22B, tx("local.unavailable", "Local terminal unavailable"), LOCAL_ERROR_BOX.x1 - 78 - 14, msg, sizeof(msg));
		text(&FONT_22B, 78, 671, msg, C_INK, 255, 0);
	}
	if (invite_on) {
		overlay_box(656, 368, 1216, 692, F(14), 235);
		draw_invite(672, 374, 1216, 686);
	}
	if (hint_on && !back_shown) {
		int w = hint_box_w(), xr = 1216, y = 672;

		overlay_box(xr - w, y - 30, xr, y + 14, F(12), 219);
		hint(xr - w + 16, y + 2, "BACK", 1, HINT_LABEL);
	}
	if (back_shown) {
		int frac = (int)(now - t_back);

		if (!screen_wait) {
			int w = leave_bar_w(tx("hint.leave", "Leave")) + 32;

			overlay_box(1216 - w, 642, 1216, 686, F(12), 219);
			leave_bar(1216 - 16, 674, frac, tx("hint.leave", "Leave"));
		} else
			leave_bar(1216, 678, frac, tx("hint.leave", "Leave"));
	}
}

static void draw_chrome(uint32_t now)
{
	int i;

	if (screen_wait) {
		draw_waiting(now);
	} else {
		for (i = 0; i < npanes; i++)
			draw_header(&PN[i], now);
		if (invite_box >= 0)
			draw_invite(invite_box & 1 ? 656 : 64, invite_box >= 2 ? 374 : 40, invite_box & 1 ? 1216 : 624, invite_box >= 2 ? 686 : 352);
	}
	draw_overlays(now);
}

/* ---------------------------------------------------------------- painting */
static void strip_window(struct pane *p)
{
	struct emu *e = S[p->s].em;
	int end = 0, r, c, r0;

	if (!e)
		return;
	/* top, htop, less: their head is the interesting part (cursor hidden, alternate screen, or a
	 * screen redrawn in place with the cursor parked on the last row, as busybox top does) */
	if (!e->cursor_on || e->alt || (!e->scrolled && e->cy == e->rows - 1))
		end = -1;
	for (r = e->rows - 1; r >= 0 && !end; r--)
		for (c = 0; c < e->cols; c++)
			if (emu_line(e, r)[c].ch != ' ' || emu_line(e, r)[c].bg != COL_DEF) { end = r; break; }
	end = end < 0 ? p->v.rows - 1 : imax(end, e->cy);
	r0 = imax(0, imin(end - (p->v.rows - 1), e->rows - p->v.rows));
	if (r0 != p->v.r0) {
		p->v.r0 = r0;
		view_invalidate(&p->v);
	}
}

struct dirty { int p, r, y, c0, c1; };

static int cmp_dirty(const void *a, const void *b) { return ((const struct dirty *)b)->y - ((const struct dirty *)a)->y; }

enum { PC_BUDGET, PC_ALL, PC_MUST };

/* the rows painted (the budget's part; rows cleared by chrome do not count) */
static int paint_cells(uint32_t t0, int mode)
{
	static struct dirty D[MAXS * 26];
	int n = 0, i, k, start = 0, stopped = 0, painted = 0;

	for (i = 0; i < npanes; i++) {
		struct pane *p = &PN[i];
		struct sess *s = &S[p->s];
		struct emu *e = shown_emu(p->s);
		int r, c0, c1;

		if (!e || (s->held && !p->must) || (mode == PC_MUST && !p->must))
			continue;
		p->v.cursor = e->cursor_on ? (p->s == lit ? 1 : 2) : 0;
		if (p->kind == P_STRIP || p->kind == P_DOCK)	/* Keep the cursor rows visible above the docked keyboard. */
			strip_window(p);
		if (p->seen_gen == e->gen + 1 && !p->must)
			continue;
		for (r = 0; r < p->v.rows; r++)
			if (view_row_diff(&p->v, e, r, &c0, &c1) || (p->must >> r & 1)) {
				if (c0 < 0) { c0 = 0; c1 = 0; }
				D[n].p = i; D[n].r = r; D[n].y = p->v.gy + r * p->v.ch; D[n].c0 = c0; D[n].c1 = c1;
				n++;
			}
	}
	qsort(D, (size_t)n, sizeof(D[0]), cmp_dirty);
	/* rows whose pixels were cleared in this paint first, then the rest within the budget,
	 * continuing upwards from where the last paint stopped */
	for (k = 0; k < n; k++) {
		struct pane *p = &PN[D[k].p];

		if (p->must >> D[k].r & 1) {
			if (D[k].c1 > D[k].c0)
				view_paint_row(&p->v, shown_emu(p->s), D[k].r, D[k].c0, D[k].c1);
			D[k].c1 = D[k].c0 = -1;
		}
	}
	for (i = 0; i < npanes; i++)
		PN[i].must = 0;
	if (mode == PC_MUST)
		return 0;
	if (sweep_y < SH)
		while (start < n && D[start].y >= sweep_y)
			start++;
	if (start == n)
		start = 0;
	for (k = 0; k < n; k++) {
		struct dirty *d = &D[(start + k) % n];
		struct pane *p = &PN[d->p];
		uint32_t t1 = cpu_us(), dt;

		if (d->c0 < 0)
			continue;
		/* the budget is CPU time (a paint preempted by the sessions themselves is not "long");
		 * a row is started only if it is expected to fit, but every paint makes progress */
		if (mode == PC_BUDGET && painted && t1 - t0 + row_est > BUDGET_US) {
			sweep_y = d->y + 1;
			stopped = 1;
			break;
		}
		view_paint_row(&p->v, shown_emu(p->s), d->r, d->c0, d->c1);
		painted++;
		dt = cpu_us() - t1;
		row_est = dt > row_est ? dt : (row_est * 7 + dt) / 8;
	}
	if (!stopped) {
		sweep_y = SH;
		for (i = 0; i < npanes; i++)
			if (shown_emu(PN[i].s))
				PN[i].seen_gen = shown_emu(PN[i].s)->gen + 1;
	}
	return painted;
}

static void invalidate_rect(int x0, int y0, int x1, int y1)
{
	int i, r;

	for (i = 0; i < npanes; i++) {
		struct view *v = &PN[i].v;

		view_invalidate_rect(v, x0, y0, x1, y1);
		for (r = 0; r < v->rows; r++) {
			int cy = v->gy + r * v->ch;

			if (cy < y1 && cy + v->ch > y0 && v->gx < x1 && v->gx + v->cols * v->cw > x0)
				PN[i].must |= 1u << r;
		}
	}
}

void wall_paint(int force_full)
{
	uint32_t t0 = cpu_us(), w0 = now_us(), now = now_ms(), dt;
	int i, cells_due = now - t_cells >= cell_gap, full, cells = 0;

	if (!shown || !disp_fg())
		return;
	if (editing && !editor.compact) {	/* Legacy full-page editor path (no longer opened from the wall). */
		if (key_dirty || force_full) {
			clip_all();
			kb_draw(&editor, tx("sess.local_full", "Local terminal"),
				editor.secret ? tx("editor.hidden", "Hidden input") : tx("editor.input", "Terminal input"),
				tx("editor.enter", "Enter"), send_error ? tx("editor.error", "Input could not be sent") : "", 0);
			disp_flush();
			key_dirty = 0;
		}
		return;
	}
	if (morphing && morph_frame(now)) {
		disp_flush();
		stat_paints++;
		stat_cpu_us += cpu_us() - t0;
		stat_paint_us += now_us() - w0;
		return;
	}
	full = need_full || force_full;
	int had_dmg = 0;	/* the docked keys need painting again only where damage reached them */
	for (i = 0; i < ndmg; i++)
		had_dmg |= dmg[i].y1 > KB_DOCK_Y;
	overlay_rects();
	if (full) {
		disp_full_begin();	/* off screen, shown in one copy at the end */
		need_full = 0;
		ndmg = 0;
		struct rect holes[MAXS];
		int nh = 0;

		clip_all();
		for (i = 0; i < npanes; i++, nh++) {	/* the cells cover their grids themselves */
			holes[nh].x0 = PN[i].v.gx; holes[nh].y0 = PN[i].v.gy;
			holes[nh].x1 = PN[i].v.gx + PN[i].v.cols * PN[i].v.cw; holes[nh].y1 = PN[i].v.gy + PN[i].v.rows * PN[i].v.ch;
		}
		bg_fill_except(holes, screen_wait ? 0 : nh);
		draw_chrome(now);
		if (screen_wait) {		/* the static frame under the waiting screen's light */
			struct anim_card c;

			c.x = QX; c.y = QY; c.size = QS; c.n = qrn;
			c.mod = qrn ? QS / (qrn + 8) : 1; c.off = (QS - c.mod * qrn) / 2;
			c.bits = qrbits; c.light = card_dim ? RGB(150, 142, 130) : C_QRL; c.dark = C_QRD;
			anim_wait_snapshot(&c, now);
		}
		for (i = 0; i < npanes; i++) {
			view_invalidate(&PN[i].v);
			PN[i].must = ~0u;
			PN[i].seen_gen = 0;
		}
		cells_due = 1;
	}
	for (i = 0; i < ndmg; i++) {
		clip_set(dmg[i].x0, dmg[i].y0, dmg[i].x1, dmg[i].y1);
		bg_fill(dmg[i].x0, dmg[i].y0, dmg[i].x1, dmg[i].y1);
		draw_chrome(now);
		invalidate_rect(dmg[i].x0, dmg[i].y0, dmg[i].x1, dmg[i].y1);
	}
	stat_dmg += ndmg;
	ndmg = 0;
	clip_all();
	stat_chrome_us += cpu_us() - t0;
	stat_full += full;
	if (!screen_wait && cells_due)
		cells = paint_cells(t0, full ? PC_ALL : PC_BUDGET) || full;
	else if (!screen_wait)	/* rows whose pixels were just cleared cannot wait */
		paint_cells(t0, PC_MUST);
	{
		uint32_t tf = now_us();

		if (editing && editor.compact && (full || key_dirty || had_dmg)) {	/* the docked keys, over the frame */
			clip_all();
			kb_draw_docked(&editor, tx("editor.enter", "Enter"),	/* only what changed, drawn off screen */
				       send_error ? tx("editor.error", "Input could not be sent") : "",
				       full ? KBD_FRAME : had_dmg ? KBD_BAND : KBD_KEYS);
			key_dirty = 0;
		}
		if (full)
			disp_full_end();
		disp_flush();
		stat_flush_us += now_us() - tf;
	}
	dt = now_us() - w0;
	if (cells) {	/* a paint that only showed what was typed lets the next one follow soon; a flood waits */
		uint32_t gap = (cpu_us() - t0) * CELL_SHARE / 1000;

		t_cells = now;
		cell_gap = gap < CELL_MIN_MS ? CELL_MIN_MS : gap > CELL_PAINT_MS ? CELL_PAINT_MS : gap;
	}
	stat_cpu_us += cpu_us() - t0;
	stat_paints++;
	stat_paint_us += dt;
	if (dt > stat_max_paint_us)
		stat_max_paint_us = dt;
}

/* ---------------------------------------------------------------- the highlight (9.6.4) */
static void set_lit(int s, uint32_t now)
{
	int a = pane_of(lit), b = pane_of(s);

	if (s == lit || b < 0)
		return;
	if (a >= 0) PN[a].seen_gen = 0;		/* cursors change between solid and hollow */
	PN[b].seen_gen = 0;
	lit = s;
	t_lit_move = now;
	t_litanim = now;
	spill_boxes();
	if (a >= 0) wall_damage(0, PN[a].y0 - 30, SW, PN[a].y0 + 48);	/* header bands only */
	wall_damage(0, PN[b].y0 - 30, SW, PN[b].y0 + 48);
}

static void highlight_rule(uint32_t now)
{
	int i, cand = -1;
	uint32_t best = 0, lastkey = 0;

	if (screen_wait || (t_pin && (int32_t)(t_pin - now) > 0))
		return;
	t_pin = 0;
	for (i = 0; i < MAXS; i++)
		if (S[i].used && S[i].t_key > lastkey) lastkey = S[i].t_key;
	if (lastkey && now - lastkey < 10000) {
		for (i = 0; i < MAXS; i++)
			if (S[i].used && !S[i].ended && pane_of(i) >= 0 && S[i].t_typed && S[i].t_typed >= best) { best = S[i].t_typed; cand = i; }
	} else {
		for (i = 0; i < MAXS; i++)
			if (S[i].used && !S[i].ended && pane_of(i) >= 0 && S[i].t_out && S[i].t_out >= best) { best = S[i].t_out; cand = i; }
	}
	if (cand >= 0 && cand != lit && now - t_lit_move >= 800)
		set_lit(cand, now);
	/* five or more: the one who has been typing for 2 s gets the main pane */
	if (npanes && PN[0].kind == P_MAIN)
		for (i = 0; i < MAXS; i++)
			if (S[i].used && !S[i].ended && i != main_s && S[i].t_key && now - S[i].t_key < 1500 &&
			    now - S[i].t_typing >= 2000) {
				main_s = i;
				lit = i;
				relayout();
				break;
			}
}

/* ---------------------------------------------------------------- keys (9.6.5) */
static void move_highlight(int key, uint32_t now)
{
	int p = pane_of(lit), q = -1;

	if (p < 0 || npanes < 2)
		return;
	if (PN[0].kind == P_HALF) {
		if (key == K_LEFT) q = 0;
		if (key == K_RIGHT) q = 1;
	} else if (PN[0].kind == P_QUAD) {
		int slot = (PN[p].y0 > 300 ? 2 : 0) + PN[p].side, t = -1, i;

		if (key == K_LEFT && slot & 1) t = slot - 1;
		if (key == K_RIGHT && !(slot & 1)) t = slot + 1;
		if (key == K_UP && slot >= 2) t = slot - 2;
		if (key == K_DOWN && slot < 2) t = slot + 2;
		for (i = 0; i < npanes; i++)
			if ((PN[i].y0 > 300 ? 2 : 0) + PN[i].side == t) q = i;
	} else if (PN[0].kind == P_MAIN) {
		if (key == K_UP) q = 0;
		else if (key == K_DOWN && p == 0) q = npanes > 1 ? 1 : -1;
		else if (key == K_LEFT && p > 1) q = p - 1;
		else if (key == K_RIGHT && p >= 1 && p + 1 < npanes) q = p + 1;
		else if ((key == K_RIGHT && p == npanes - 1 && p >= 4) || (key == K_LEFT && p == 1 && strip_page > 0)) {
			strip_page += key == K_RIGHT ? 1 : -1;
			relayout();
			q = key == K_RIGHT ? 1 : npanes - 1;
			if (q >= npanes) q = npanes - 1;
		}
	}
	if (q >= 0 && q < npanes) {
		set_lit(PN[q].s, now);
		t_pin = now + 15000;
	}
}

static void short_back(uint32_t now)
{
	int s = lit;

	if (invite_on) { invite_on = 0; damage_rect(INVITE_BOX); return; }
	if (zoom >= 0) { zoom = -1; relayout(); return; }
	if (s >= 0 && S[s].held) {
		int p = pane_of(s);

		S[s].held = 0;
		emu_free(S[s].frozen);
		S[s].frozen = NULL;
		if (p >= 0) {
			PN[p].seen_gen = 0;
			damage_header(&PN[p]);
		}
		return;
	}
	leave_req = 1;
}

void wall_key(int key, int value, uint32_t t)
{
	uint32_t now = t ? t : now_ms();

	if (!shown)
		return;
	t_anykey = now;
	if (editing && key != K_HOME && key != K_BACK && key != K_VOL) {
		if (key == K_MENU && value == 1) {
			close_editor();
			need_full = 1;
		} else if (value == 1 || (value == 2 && key >= K_UP && key <= K_RIGHT)) {
			char seq[8];	/* each key goes straight into the shell: no draft, no Enter step */
			int n = kb_press(&editor, key, now, seq, sizeof(seq));

			if (n > 0)
				send_error = local_write(seq, (size_t)n) < 0;
			else
				key_dirty = 1;	/* the focus or the layout changed: the panel is redrawn */
		}
		return;
	}
	if (card_dim) {
		card_dim = 0;
		wall_damage(QX - 2, QY - 2, QX + QS + 2, QY + QS + 2);
		if (invite_box >= 0 || invite_on)
			need_full = 1;
	}
	if (t_pin && value == 1)
		t_pin = now + 15000;
	if (key == K_BACK) {	/* one press, on release: closes what is open, else leaves the Terminal */
		if (value == 1 && !t_back)
			t_back = now;
		else if (value == 0 && t_back) {
			t_back = 0;
			if (editing) { close_editor(); need_full = 1; }
			else short_back(now);
		}
		return;
	}
	if (value != 1)
		return;
	switch (key) {
	case K_HOME: leave_req = 1; break;
	case K_MENU: {		/* a keyboard's or the phone's MENU: the local shell with the keyboard open */
		int id = local_start();
		if (id < 0) {
			local_error(now);
			break;
		}
		if (zoom >= 0 && zoom != id) { zoom = -1; relayout(); }
		if (pane_of(id) < 0) { main_s = id; relayout(); }
		set_lit(id, now);
		t_pin = now + 15000;
		open_editor();
		break;
	}
	case K_UP: case K_DOWN: case K_LEFT: case K_RIGHT: move_highlight(key, now); break;
	case K_OK:
		if (!screen_wait && lit >= 0 && lit == local_session() && zoom < 0 && !invite_on) {
			open_editor();	/* the local shell: OK types with the keyboard */
			break;
		}
		if (screen_wait) {
			int id = local_start();
			if (id < 0) {
				local_error(now);
			} else {
				set_lit(id, now);
				t_pin = now + 15000;
			}
			break;
		}
		if (PN[0].kind == P_FULL && zoom < 0) {
			invite_on = !invite_on;
			t_invite_end = now + 10000;
			damage_rect(INVITE_BOX);
		} else if (PN[0].kind == P_MAIN) {
			if (lit >= 0 && lit != main_s) { main_s = lit; relayout(); }
		} else if (zoom >= 0) {
			zoom = -1; relayout();
		} else if (lit >= 0) {
			zoom = lit; relayout();
		}
		break;
	case K_PLAY:
		if (lit >= 0 && !screen_wait) {
			int p = pane_of(lit);

			S[lit].held = !S[lit].held;
			emu_free(S[lit].frozen);
			S[lit].frozen = S[lit].held ? emu_snapshot(S[lit].em) : NULL;
			if (p >= 0) {
				PN[p].seen_gen = 0;
				damage_header(&PN[p]);
			}
		}
		break;
	case K_VOL:
		t_vol = now;		/* luxvol draws its bar into the framebuffer and puts back what it saw */
		break;
	}
}

int wall_leave_requested(void)
{
	int r = leave_req;

	leave_req = 0;
	return r;
}

/* ---------------------------------------------------------------- show, hide, tick */
int wall_init(void)
{
	memset(S, 0, sizeof(S));
	relayout();
	return 0;
}

void wall_show(void)
{
	uint32_t now = now_ms();
	const char *seen = getenv("LUXTERM_HINT_SEEN") ? getenv("LUXTERM_HINT_SEEN") : HINT_SEEN;

	lx_i18n_open("luxterm");	/* the words follow the language LuxMenu has now */
	kb_text(NULL);
	shown = 1;
	leave_req = 0;
	t_local_error = 0;
	card_dim = 0;
	t_anykey = now;
	t_back = 0; back_shown = 0; invite_on = 0;
	facts_refresh(&FACTS);
	qr_update();
	t_facts = now;
	/* panes change layout in one step (a full frame, drawn off screen): the 280 ms glide ran at a
	 * few frames a second on the projector and looked like lag */
	morph_ok = 0;
	relayout();
	morphing = 0;
	/* the first-launch hint (9.1.1) said "hold BACK to leave": one press leaves now, the header says so */
	hint_on = 0;
	(void)seen;
	t_hint_end = now + 4000;
	if (hint_on) {
		FILE *f = fopen(seen, "w");

		if (f) fclose(f);
	}
	need_full = 1;
	sweep_y = SH;
}

void wall_hide(void)
{
	close_editor();
	local_close();
	shown = 0;
	zoom = -1;
	t_pin = 0;
	relayout();
}

int wall_shown(void) { return shown; }

void wall_facts_changed(void)
{
	qr_update();
	need_full = 1;
}

/* a deadline in ms from now: a tick returns the earliest (-1: none) */
static void due(int *next, int ms)
{
	if (ms < 0)
		ms = 0;
	if (*next < 0 || ms < *next)
		*next = ms;
}

/* ended sessions leave after 1 s; the pty sizes of a new layout are sent once it has settled */
static void tick_sessions(uint32_t now, int *next)
{
	int i;

	for (i = 0; i < MAXS; i++)
		if (S[i].used && S[i].ended) {
			if (now - S[i].t_end >= 1000)
				sess_remove(i);
			else
				due(next, 1000 - (now - S[i].t_end));
		}
	if (t_size_due) {
		if ((int32_t)(now - t_size_due) >= 0) {
			t_size_due = 0;
			for (i = 0; i < MAXS; i++)
				if (S[i].used && !S[i].ended && (S[i].want_c != S[i].sent_c || S[i].want_r != S[i].sent_r)) {
					S[i].sent_c = S[i].want_c; S[i].sent_r = S[i].want_r;
					host_send_size(i, S[i].want_c, S[i].want_r);
				}
		} else
			due(next, t_size_due - now);
	}
}

/* the local terminal's keyboard editor is open: 1 = it had this tick (0: it closed, the shell is gone) */
static int tick_editor(uint32_t now, int *next)
{
	if (local_session() < 0) {
		close_editor();
		need_full = 1;
		return 0;
	}
	int secret = !editor.compact && local_private();	/* Docked keyboard streams straight to the pty; no local draft buffer to mask. */
	/* Once a draft is private it stays masked until dismissed. */
	if (secret && !editor.secret) { editor.secret = 1; key_dirty = 1; }
	int reveal = kb_reveal_wait(&editor, now);
	if (!reveal) key_dirty = 1;
	if (reveal > 0) due(next, reveal);
	if (key_dirty) wall_paint(0);
	due(next, 250);
	return 1;
}

/* the waiting screen and the invitation show a QR card, the address and the clock */
static int card_shown(void) { return screen_wait || invite_box >= 0 || invite_on; }

/* address, network and clock again every 10 s, only while they are on the wall */
static void tick_facts(uint32_t now, int *next)
{
	if (now - t_facts >= 10000 && card_shown()) {
		struct facts old = FACTS;

		t_facts = now;
		facts_refresh(&FACTS);
		if (strcmp(old.ip, FACTS.ip) || strcmp(old.ssid, FACTS.ssid) || strcmp(old.host, FACTS.host) || strcmp(old.fp, FACTS.fp))
			wall_facts_changed();
		else if (strcmp(old.clock, FACTS.clock) && screen_wait)
			wall_damage(860, 50, 1216, 96);
	}
	if (card_shown())
		due(next, 10000 - (now - t_facts));
}

/* what comes and goes on a timer: the first-launch hint, the invitation, the leave bar while
 * BACK is held, the QR card dimming after a minute without keys, luxvol's bar */
static void tick_overlays(uint32_t now, int *next)
{
	if (hint_on && (int32_t)(now - t_hint_end) >= 0) {
		hint_on = 0;
		wall_damage(600, 630, SW, 700);
	} else if (hint_on)
		due(next, t_hint_end - now);
	if (invite_on && (int32_t)(now - t_invite_end) >= 0) {
		invite_on = 0;
		damage_rect(INVITE_BOX);
	} else if (invite_on)
		due(next, t_invite_end - now);
	if (!card_dim && card_shown()) {
		if (now - t_anykey >= 60000) {
			card_dim = 1;
			need_full = 1;
		} else
			due(next, 60000 - (now - t_anykey));
	}
	if (t_vol && now - t_vol >= 1900) {	/* luxvol's bar is gone: repaint what it covered */
		t_vol = 0;
		wall_damage(340, 590, 940, 674);
	} else if (t_vol)
		due(next, 1900 - (now - t_vol));
}

/* the waiting screen's light: 60 Hz while the screen is ours (a full repaint follows its return) */
static void tick_waiting_light(uint32_t now, int *next)
{
	if (!disp_fg())
		return;
	if (now - t_anim >= 16) {
		uint32_t c0 = cpu_us(), dt;

		t_anim = now;
		if (anim_wait_frame(now)) {
			dt = cpu_us() - c0;
			stat_anim_frames++;
			stat_anim_us += dt;
			if (dt > stat_anim_max) stat_anim_max = dt;
		}
		if (now - t_frame >= 50) {		/* the breathing dot: 20 Hz is plenty for a 2 s breath */
			t_frame = now;
			wall_damage(820, 580, 838, 597);
		}
	}
	due(next, 16 - (int)(now - t_anim));
}

/* the panes: the growing light path, headers (activity dots, minutes, sizes), cells that changed
 * (cell_gap after the last cell paint). 1 = paint now */
static int tick_panes(uint32_t now, int *next)
{
	uint32_t mn = 60000;
	int i;

	if (t_litanim && now - t_litanim <= LIT_MS + 20) {	/* the light path growing */
		int p = pane_of(lit);

		if (now - t_anim >= 16 && p >= 0) {
			t_anim = now;
			wall_damage(0, PN[p].y0 + 30, SW, PN[p].y0 + 47);
		}
		due(next, 16 - (int)(now - t_anim));
	} else
		t_litanim = 0;
	for (i = 0; i < npanes; i++) {
		char sig[160];

		header_sig(&PN[i], now, sig, sizeof(sig));
		if (strcmp(sig, PN[i].sig)) {
			if (PN[i].sig[0])
				damage_header(&PN[i]);
			snprintf(PN[i].sig, sizeof(PN[i].sig), "%s", sig);
		}
		if (S[PN[i].s].t_out && now - S[PN[i].s].t_out < 2000)
			mn = imin(mn, 2000 - (now - S[PN[i].s].t_out) + 5);
		mn = imin(mn, 60000 - (now - S[PN[i].s].t_start) % 60000 + 5);
	}
	due(next, mn);
	for (i = 0; i < npanes; i++)
		if (S[PN[i].s].em && PN[i].seen_gen != S[PN[i].s].em->gen + 1 && !S[PN[i].s].held) {
			int w = (int)cell_gap - (int)(now - t_cells);

			if (w <= 0) return 1;
			due(next, w);
			break;
		}
	return 0;
}

int wall_tick(uint32_t now)
{
	int next = -1, want_paint = 0;

	tick_sessions(now, &next);
	if (!shown)
		return next;
	if (t_local_error) {
		if ((int32_t)(now - t_local_error) >= 0) {
			t_local_error = 0;
			damage_rect(LOCAL_ERROR_BOX);
		} else due(&next, t_local_error - now);
	}
	if (editing && tick_editor(now, &next)) {
		/* With the keys docked the shell answers every key in its pane above them: paint that
		 * output as the wall does (it waited for the next focus move before) */
		if (!editor.compact)
			return next;
		if ((tick_panes(now, &next) || need_full || ndmg) && disp_fg()) {
			wall_paint(0);
			return 0;
		}
		return next;
	}
	highlight_rule(now);
	if (t_pin && (int32_t)(t_pin - now) <= 0)
		t_pin = 0;			/* 15 s without a key: the pin is released */
	if (t_pin) due(&next, t_pin - now);
	tick_facts(now, &next);
	tick_overlays(now, &next);
	if (morphing) {				/* panes gliding: 60 Hz */
		if (now - t_anim >= 16) {
			t_anim = now;
			want_paint = 1;
		} else
			due(&next, 16 - (int)(now - t_anim));
	} else if (screen_wait)
		tick_waiting_light(now, &next);
	else
		want_paint = tick_panes(now, &next);
	if (need_full || ndmg)
		want_paint = 1;
	if (want_paint && disp_fg()) {
		wall_paint(0);
		return 0;		/* the caller comes back at once: the next deadline is computed then */
	}
	return next;
}

void wall_status(char *out, size_t cap)
{
	size_t n = 0;
	int i;
	uint32_t now = now_ms();

	n += (size_t)snprintf(out, cap, "shown=%d sessions=%d lit=%d zoom=%d paints=%ld paint_us=%ld avg_paint_us=%ld max_paint_us=%u cells=%ld bytes=%ld chrome_us=%ld full=%ld damage=%ld\n",
		shown, wall_count(), lit, zoom, stat_paints, stat_paint_us, stat_paints ? stat_paint_us / stat_paints : 0, stat_max_paint_us, stat_cells, stat_bytes,
		stat_chrome_us, stat_full, stat_dmg);
	if (n < cap)			/* snprintf returns what it would have written: never past cap */
		n += (size_t)snprintf(out + n, cap - n, "flush_us=%ld paint_cpu_us=%ld anim_frames=%ld anim_cpu_us=%ld anim_max_us=%u\n",
			stat_flush_us, stat_cpu_us, stat_anim_frames, stat_anim_us, stat_anim_max);
	for (i = 0; i < MAXS && n < cap; i++)
		if (S[i].used)
			n += (size_t)snprintf(out + n, cap - n, "  [%d] %s@%s %dx%d (wall %dx%d) %us%s%s\n", i, S[i].user, S[i].from,
				S[i].em ? S[i].em->cols : 0, S[i].em ? S[i].em->rows : 0, S[i].sent_c, S[i].sent_r,
				(now - S[i].t_start) / 1000, S[i].ended ? " ended" : "", S[i].held ? " held" : "");
}

/* simulation only: pretend a session started minutes ago and when it last typed / printed */
void wall_debug(int id, int minutes, int typed_ago_ms, int out_ago_ms)
{
	uint32_t now = now_ms();

	if (id < 0 || id >= MAXS || !S[id].used)
		return;
	S[id].t_start = now - (uint32_t)minutes * 60000u - 1000u;
	if (typed_ago_ms >= 0) { S[id].t_key = now - (uint32_t)typed_ago_ms - 50; S[id].t_typed = now - (uint32_t)typed_ago_ms; S[id].t_typing = S[id].t_key; }
	if (out_ago_ms >= 0) S[id].t_out = now - (uint32_t)out_ago_ms;
	t_lit_move = 0;
}

void wall_debug_focus(int id)
{
	if (id >= 0 && id < MAXS && S[id].used) {
		lit = main_s = id;
		relayout();
	}
}

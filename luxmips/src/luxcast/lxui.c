/* SPDX-License-Identifier: GPL-2.0-only */
/* lxui: luxcastd's screens (see lxui.h). Integer only (the 74Kc has no FPU). */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lxscreen.h"
#include "lxui.h"
#include "lxfont.h"
#include "../luxterm/qrcodegen.h"

/* lxui keeps its own instance of luxi18n.h for the "luxcast" domain, under private names, so a
 * program that links lxui.c can still open its own domain with the usual lx_i18n_open()/LX(). */
#define LUXI18N_IMPLEMENTATION
#define lx_i18n_open lxui_i18n_open_
#define LX lxui_LX_
#define lx_raw lxui_raw_
#define lx_lang lxui_lang_
#define lx_rtl lxui_rtl_
#define lx_i18n_close lxui_i18n_close_
#include "../luxi18n.h"

/* LuxMenu palette (luxmenu/lm.h) */
#define C_BG	0x050403
#define C_INK	0xFFF0DA
#define C_BEAM	0xFFF4E4
#define C_LUX	0xFFD696
#define C_DIM	0xBEAC94
#define C_MUTE	0x948572
#define C_LINE	0x463D33
#define C_CAST	0xFF6054
#define QR_LIGHT 0xC4BAAA
#define QR_DARK	0x0A0908

static int dirty0 = LXS_H, dirty1;

/* ---------------------------------------------------------------- language and glyph packs */
/* A pack (/usr/share/luxmips/lang/luxcast/<code>.lxp, written by mkfont.py) holds the glyphs a
 * language needs beyond the built-in Latin, Greek and Cyrillic of lxfont.h (CJK, Thai, Arabic):
 * "LXP1", u32 font count, then per font {u32 id, n, glyph offset, coverage offset, coverage size};
 * glyphs are struct lxglyph sorted by code point, offsets from the file start. It is mapped
 * read-only, so its pages stay in the page cache and are shared between programs. */
struct lxp_font { uint32_t id, n, goff, aoff, asize; };

static const uint8_t *pack;
static size_t pack_len;
static const struct lxp_font *pack_fonts;
static uint32_t pack_nfonts;

static void pack_drop(void)
{
	if (pack)
		munmap((void *)pack, pack_len);
	pack = NULL;
	pack_len = 0;
	pack_fonts = NULL;
	pack_nfonts = 0;
}

static void pack_load(const char *code)
{
	const char *root = getenv("LUXMIPS_ROOT");
	char path[512];
	struct stat st;
	void *m;
	int fd;

	pack_drop();
	snprintf(path, sizeof(path), "%s/usr/share/luxmips/lang/luxcast/%s.lxp", root ? root : "", code);
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return;
	if (fstat(fd, &st) || st.st_size < 8 || st.st_size > (16 << 20) ||
	    (m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0)) == MAP_FAILED) {
		close(fd);
		return;
	}
	close(fd);
	pack = m;
	pack_len = (size_t)st.st_size;
	{
		uint32_t nf;

		memcpy(&nf, pack + 4, 4);
		if (memcmp(pack, "LXP1", 4) || nf > 16 || 8 + (size_t)nf * sizeof(struct lxp_font) > pack_len)
			goto bad;
		pack_fonts = (const struct lxp_font *)(pack + 8);
		for (uint32_t i = 0; i < nf; i++) {
			const struct lxp_font *pf = &pack_fonts[i];
			const struct lxglyph *g = (const struct lxglyph *)(pack + pf->goff);

			if (pf->goff % 4 || pf->n > 65536 || pf->goff + (size_t)pf->n * sizeof(*g) > pack_len ||
			    pf->aoff + (size_t)pf->asize > pack_len)
				goto bad;
			for (uint32_t k = 0; k < pf->n; k++)
				if (g[k].off + (size_t)g[k].w * g[k].h > pf->asize)
					goto bad;
		}
		pack_nfonts = nf;
	}
	return;
bad:
	pack_drop();
}

/* (re)load the catalog and the pack when the language file changed; reload is limited to the
 * prompt screens and lxui_text(), which never draw while another thread shows a cast */
static void i18n_sync(int reload)
{
	static int opened;
	static struct stat seen;
	const char *root = getenv("LUXMIPS_ROOT");
	char path[512];
	struct stat st;

	if (opened && !reload)
		return;
	snprintf(path, sizeof(path), "%s/var/lib/luxmips/lang", root ? root : "");
	if (stat(path, &st))
		memset(&st, 0, sizeof(st));
	if (opened && (getenv("LUXMIPS_LANG") || (st.st_mtime == seen.st_mtime && st.st_size == seen.st_size &&
						    st.st_ino == seen.st_ino)))
		return;
	opened = 1;
	seen = st;
	lxui_i18n_open_("luxcast");
	pack_load(lxui_lang_());
}

const char *lxui_text(const char *key)
{
	i18n_sync(1);
	return lxui_LX_(key);
}

const char *lxui_text_raw(const char *key)
{
	i18n_sync(1);
	return lxui_raw_(key);
}

const char *lxui_lang(void)
{
	i18n_sync(0);
	return lxui_lang_();
}

int lxui_rtl(void)
{
	i18n_sync(0);
	return lxui_rtl_();
}

static void touch(int y0, int y1)
{
	if (y0 < dirty0)
		dirty0 = y0 < 0 ? 0 : y0;
	if (y1 > dirty1)
		dirty1 = y1 > LXS_H ? LXS_H : y1;
}

static void flush(void)
{
	if (dirty1 > dirty0)
		lxs_flush(dirty0, dirty1);
	dirty0 = LXS_H;
	dirty1 = 0;
}

/* straight-alpha "over" onto the layer pixel (fast paths avoid MIPS 32-bit divu) */
static void put(int x, int y, uint32_t rgb, int a)
{
	uint32_t *d, p;
	unsigned da, oa, r, g, b;

	if (a <= 0 || x < 0 || y < 0 || x >= LXS_W || y >= LXS_H)
		return;
	d = lxs_row(y) + x;
	if (a >= 255) {
		*d = 0xFF000000u | rgb;
		return;
	}
	p = *d;
	da = p >> 24;
	if (da == 0) {
		*d = ((uint32_t)a << 24) | rgb;
		return;
	}
	if (da == 255) {
		unsigned ia = 255 - (unsigned)a;
		r = (((rgb >> 16) & 255) * (unsigned)a + ((p >> 16) & 255) * ia + 128) >> 8;
		g = (((rgb >> 8) & 255) * (unsigned)a + ((p >> 8) & 255) * ia + 128) >> 8;
		b = ((rgb & 255) * (unsigned)a + (p & 255) * ia + 128) >> 8;
		*d = 0xFF000000u | (r << 16) | (g << 8) | b;
		return;
	}
	oa = (unsigned)a * 255 + da * (255 - (unsigned)a);	/* x255 */
	if (!oa) {
		*d = 0;
		return;
	}
#define CH(s) ((((rgb >> s) & 255) * (unsigned)a * 255 + ((p >> s) & 255) * da * (255 - (unsigned)a)) / oa)
	r = CH(16); g = CH(8); b = CH(0);
#undef CH
	*d = ((oa + 127) / 255) << 24 | r << 16 | g << 8 | b;
}

static void fill(int x0, int y0, int x1, int y1, uint32_t rgb, int a)
{
	int x, y;

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > LXS_W) x1 = LXS_W;
	if (y1 > LXS_H) y1 = LXS_H;
	for (y = y0; y < y1; y++) {
		uint32_t *r = lxs_row(y);

		if (a >= 255 || a < 0)
			for (x = x0; x < x1; x++)
				r[x] = a < 0 ? 0 : 0xFF000000u | rgb;
		else
			for (x = x0; x < x1; x++)
				put(x, y, rgb, a);
	}
	touch(y0, y1);
}

static const struct lxglyph *find(const struct lxglyph *g, int n, uint32_t cp)
{
	int lo = 0, hi = n - 1;

	while (lo <= hi) {
		int m = (lo + hi) / 2;

		if (g[m].cp == cp)
			return &g[m];
		if (g[m].cp < cp)
			lo = m + 1;
		else
			hi = m - 1;
	}
	return NULL;
}

/* the glyph for cp (built in, else from the language's pack, else '?') and its coverage base */
static const struct lxglyph *glyph(const struct lxfont *f, uint32_t cp, const uint8_t **cov)
{
	const struct lxglyph *g = find(f->g, f->n, cp);

	*cov = f->a;
	if (g)
		return g;
	for (uint32_t i = 0; i < pack_nfonts; i++)
		if (pack_fonts[i].id == (uint32_t)f->id) {
			g = find((const struct lxglyph *)(pack + pack_fonts[i].goff), (int)pack_fonts[i].n, cp);
			if (g) {
				*cov = pack + pack_fonts[i].aoff;
				return g;
			}
		}
	return find(f->g, f->n, '?');
}

static uint32_t utf8_next(const char **ps)
{
	const unsigned char *s = (const unsigned char *)*ps;
	uint32_t c = *s++;

	if (c >= 0xC0 && c < 0xE0 && (s[0] & 0xC0) == 0x80)
		c = (c & 0x1F) << 6 | (*s++ & 0x3F);
	else if (c >= 0xE0 && c < 0xF0 && (s[0] & 0xC0) == 0x80 && (s[1] & 0xC0) == 0x80) {
		c = (c & 0x0F) << 12 | (s[0] & 0x3F) << 6 | (s[1] & 0x3F);
		s += 2;
	} else if (c >= 0x80)
		c = '?';
	*ps = (const char *)s;
	return c;
}

static char *put_utf8(char *o, uint32_t c)
{
	if (c < 0x80) {
		*o++ = (char)c;
	} else if (c < 0x800) {
		*o++ = (char)(0xC0 | c >> 6);
		*o++ = (char)(0x80 | (c & 0x3F));
	} else {
		*o++ = (char)(0xE0 | c >> 12);
		*o++ = (char)(0x80 | (c >> 6 & 0x3F));
		*o++ = (char)(0x80 | (c & 0x3F));
	}
	return o;
}

/* upper case for the CAPS headers: the 1:1 pairs of the built-in glyph sets (LXF_UPPER, from
 * mkfont.py; Greek loses its accents, as Greek capitals do); Turkish dotted i */
static uint32_t upper(uint32_t c)
{
	int lo = 0, hi = (int)(sizeof(LXF_UPPER) / sizeof(LXF_UPPER[0])) - 1;

	if (c == 'i' && !strcmp(lxui_lang_(), "tr"))
		return 0x130;
	while (lo <= hi) {
		int m = (lo + hi) / 2;

		if (LXF_UPPER[m][0] == c)
			return LXF_UPPER[m][1];
		if (LXF_UPPER[m][0] < c)
			lo = m + 1;
		else
			hi = m - 1;
	}
	return c;
}

/* draw (or measure when a < 0) a string at baseline y; track = extra pixels between letters */
static int text(const struct lxfont *f, int x, int y, const char *s, uint32_t rgb, int a, int track)
{
	int x0 = x;

	while (*s) {
		const uint8_t *base;
		const struct lxglyph *g = glyph(f, utf8_next(&s), &base);
		int i, j;

		if (!g)
			continue;
		if (a > 0) {
			const uint8_t *cov = base + g->off;
			int gx = x + g->left - (g->adv ? 0 : track);	/* a mark (Thai) sits on the letter before */

			for (j = 0; j < g->h; j++)
				for (i = 0; i < g->w; i++)
					if (cov[j * g->w + i])
						put(gx + i, y - g->top + j, rgb, cov[j * g->w + i] * a / 255);
			touch(y - g->top, y - g->top + g->h);
		}
		x += g->adv ? g->adv + track : 0;
	}
	return x - x0;
}

static int text_w(const struct lxfont *f, const char *s, int track) { return text(f, 0, 0, s, 0, -1, track); }

static void caps_upper(const char *s, char *u, size_t n)
{
	char *o = u;

	while (*s && (size_t)(o - u) + 5 < n)
		o = put_utf8(o, upper(utf8_next(&s)));
	*o = 0;
}

/* a CAPS header at x (or ending at x when right is set); returns its width */
static int caps(int x, int y, const char *s, uint32_t rgb, int right)
{
	char u[256];
	int w;

	caps_upper(s, u, sizeof(u));
	w = text_w(&LXF_CAPS, u, 2);
	text(&LXF_CAPS, right ? x - w : x, y, u, rgb, 255, 2);
	return w;
}

/* filled disc / ring with 4x4 supersampled edges; centre and radius in 1/16 px */
static void disc(int cx16, int cy16, int r16, uint32_t rgb, int a, int ring_w16)
{
	int x0 = (cx16 - r16) / 16 - 1, x1 = (cx16 + r16) / 16 + 2, y0 = (cy16 - r16) / 16 - 1, y1 = (cy16 + r16) / 16 + 2, x, y;
	int64_t ro = (int64_t)r16 * r16, ri = ring_w16 ? (int64_t)(r16 - ring_w16) * (r16 - ring_w16) : -1;

	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++) {
			int n = 0, sx, sy;

			for (sy = 0; sy < 4; sy++)
				for (sx = 0; sx < 4; sx++) {
					int64_t dx = x * 16 + sx * 4 + 2 - cx16, dy = y * 16 + sy * 4 + 2 - cy16, d = dx * dx + dy * dy;

					n += d <= ro && d > ri;
				}
			if (n)
				put(x, y, rgb, a * n / 16);
		}
	touch(y0, y1);
}

static void rrect(int x0, int y0, int x1, int y1, int rad, uint32_t rgb, int a)
{
	fill(x0 + rad, y0, x1 - rad, y0 + 2, rgb, a);
	fill(x0 + rad, y1 - 2, x1 - rad, y1, rgb, a);
	fill(x0, y0 + rad, x0 + 2, y1 - rad, rgb, a);
	fill(x1 - 2, y0 + rad, x1, y1 - rad, rgb, a);
	/* corners: quarter rings */
	{
		int c[4][2] = { { x0 + rad, y0 + rad }, { x1 - rad, y0 + rad }, { x0 + rad, y1 - rad }, { x1 - rad, y1 - rad } };
		int k, x, y;

		for (k = 0; k < 4; k++)
			for (y = -rad; y <= rad; y++)
				for (x = -rad; x <= rad; x++) {
					int px = c[k][0] + x, py = c[k][1] + y, d2 = x * x + y * y;

					if ((k & 1 ? x < 0 : x > 0) || (k & 2 ? y < 0 : y > 0))
						continue;
					if (d2 <= rad * rad && d2 >= (rad - 2) * (rad - 2))
						put(px, py, rgb, a);
				}
	}
}

static int keycap(int x, int y, const char *key)
{
	int w = text_w(&LXF_CAPS, key, 2) + 22;

	rrect(x, y - 21, x + w, y + 7, 6, C_DIM, 200);
	caps(x + 11, y - 1, key, C_INK, 0);
	return w;
}

static void qr_card(int x, int y, int size, const char *s)
{
	static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
	int n, mod, off, i, j;

	if (!qrcodegen_encodeText(s, tmp, qr, qrcodegen_Ecc_MEDIUM, 2, 10, qrcodegen_Mask_AUTO, false))
		return;
	n = qrcodegen_getSize(qr);
	mod = size / (n + 8);
	off = (size - mod * n) / 2;
	fill(x, y, x + size, y + size, QR_LIGHT, 255);
	for (j = 0; j < n; j++)
		for (i = 0; i < n; i++)
			if (qrcodegen_getModule(qr, i, j))
				fill(x + off + i * mod, y + off + j * mod, x + off + (i + 1) * mod, y + off + (j + 1) * mod, QR_DARK, 255);
}

/* Subtle warm ember backdrop + optical lens ring on the left, matching LuxMenu's Cast/HDMI screens. */
static void backdrop_lens(void)
{
	int y, x;

	for (y = 0; y < LXS_H; y++) {
		uint32_t *row = lxs_row(y);
		int dy = (y - 352) >> 3;
		int dy2 = dy * dy;

		for (x = 0; x < LXS_W; x++) {
			int dx = (x - 368) >> 3;
			int d2 = dx * dx + dy2;
			int g = d2 < 2400 ? (2400 - d2) * 24 / 2400 : 0;
			int r = 5 + g + (x > 800 ? (x - 800) * 14 / 480 : 0);
			int gr = 4 + (g * 9) / 16 + (y > 420 ? (y - 420) * 5 / 300 : 0);
			int b = 3 + (g * 7) / 16;

			row[x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)gr << 8) | (uint32_t)b;
		}
	}
	/* Phone icon + subtle dashed beam + optical lens rings at (368, 352) */
	rrect(80, 326, 106, 378, 4, C_DIM, 215);
	fill(90, 370, 96, 372, C_DIM, 180);
	for (x = 120; x <= 264; x += 24)
		fill(x, 351, x + 12, 353, C_DIM, 130);
	disc(368 * 16, 352 * 16, 66 * 16, C_LUX, 175, 24);
	disc(368 * 16, 352 * 16, 38 * 16, C_DIM, 85, 16);
	touch(0, LXS_H);
}

/* the longest prefix of s (whole UTF-8 characters) that fits in w px, "…" appended when cut; a
 * right-to-left text (already in visual order, its start on the right) keeps its end and gets the
 * "…" in front */
static void fit(const struct lxfont *f, const char *s, int w, char *out, size_t n, int rtl)
{
	size_t len = strlen(s), cut;

	snprintf(out, n, "%s", s);
	if (text_w(f, out, 0) <= w)
		return;
	if (rtl) {
		for (cut = len > n - 4 ? len - (n - 4) : 0; cut < len; cut++) {
			if (((unsigned char)s[cut] & 0xC0) == 0x80)
				continue;
			snprintf(out, n, "\xe2\x80\xa6%s", s + cut + (s[cut] == ' '));
			if (text_w(f, out, 0) <= w)
				return;
		}
		out[0] = 0;
		return;
	}
	for (cut = len < n - 4 ? len : n - 4; cut > 0; cut--) {
		if (((unsigned char)s[cut] & 0xC0) == 0x80)
			continue;
		memcpy(out, s, cut);
		while (cut > 0 && out[cut - 1] == ' ')
			cut--;
		memcpy(out + cut, "\xe2\x80\xa6", 4);
		if (text_w(f, out, 0) <= w)
			return;
	}
	out[0] = 0;
}

/* never start a line with one: Thai vowel and tone marks (they sit on the letter before them),
 * CJK closing punctuation, small kana and the long vowel mark (line-start rules of CJK text) */
static int combining(uint32_t c)
{
	return c == 0x0E31 || (c >= 0x0E34 && c <= 0x0E3A) || (c >= 0x0E47 && c <= 0x0E4E) ||
	       c == 0x3001 || c == 0x3002 || c == 0x300D || c == 0x300F || c == 0x3011 || c == 0x30FC ||
	       c == 0xFF01 || c == 0xFF09 || c == 0xFF0C || c == 0xFF0E || c == 0xFF1A || c == 0xFF1B || c == 0xFF1F ||
	       (c >= 0x3041 && c <= 0x3049 && (c & 1)) || c == 0x3063 || c == 0x3083 || c == 0x3085 || c == 0x3087 ||
	       (c >= 0x30A1 && c <= 0x30A9 && (c & 1)) || c == 0x30C3 || c == 0x30E3 || c == 0x30E5 || c == 0x30E7 ||
	       c == '.' || c == ',' || c == ')' || c == '!' || c == '?' || c == ':' || c == ';';
}

/* Draw s in lines of at most w px (at x, or ending at x + w when right is set), from
 * baseline y every dy px, at most max lines; the last line is cut with "…". Lines break at
 * spaces, or between any two characters where a line has none (CJK, Thai). A right-to-left text
 * is in visual order, so its first line is the end of the string. Returns the lines drawn. */
/* the text reads right to left: it has Arabic (luxi18n.h gives such texts in visual order) */
static int arabic(const char *s)
{
	while (*s) {
		uint32_t c = utf8_next(&s);

		if ((c >= 0x0600 && c <= 0x06FF) || (c >= 0xFB50 && c <= 0xFEFF))
			return 1;
	}
	return 0;
}

static int text_wrap(const struct lxfont *f, int x, int w, int y, int dy, int max, const char *s,
		     uint32_t rgb, int right)
{
	char rest[512], line[512];
	int drawn = 0, rtl = arabic(s);

	snprintf(rest, sizeof(rest), "%s", s);
	while (rest[0] && drawn < max) {
		size_t len = strlen(rest), best = 0, space = 0, i;

		if (drawn == max - 1 || text_w(f, rest, 0) <= w) {
			fit(f, rest, w, line, sizeof(line), rtl);
			text(f, right ? x + w - text_w(f, line, 0) : x, y + drawn * dy, line, rgb, 255, 0);
			return drawn + 1;
		}
		/* the longest run from the reading start that fits: a prefix, or for rtl a suffix */
		for (i = 1; i < len; i++) {
			size_t at = rtl ? len - i : i;
			const char *q = rest + at;

			if (((unsigned char)rest[at] & 0xC0) == 0x80 || combining(utf8_next(&q)))
				continue;
			snprintf(line, sizeof(line), "%.*s", (int)i, rtl ? rest + at : rest);
			if (text_w(f, line, 0) > w)
				break;
			best = i;
			if (rest[at] == ' ' || (rtl && rest[at - 1] == ' '))
				space = i;
		}
		if (!best)
			best = 1;
		if (space && space * 2 > best)		/* break at a space unless that wastes half the line */
			best = space;
		snprintf(line, sizeof(line), "%.*s", (int)best, rtl ? rest + len - best : rest);
		{
			char *a = line, *e = line + strlen(line);

			while (*a == ' ')
				a++;
			while (e > a && e[-1] == ' ')
				*--e = 0;
			text(f, right ? x + w - text_w(f, a, 0) : x, y + drawn * dy, a, rgb, 255, 0);
		}
		drawn++;
		if (rtl) {
			len -= best;
			while (len && rest[len - 1] == ' ')
				len--;
			rest[len] = 0;
		} else {
			size_t k = best;

			while (rest[k] == ' ')
				k++;
			memmove(rest, rest + k, len - k + 1);
		}
	}
	return drawn;
}

void lxui_prompt(const struct lxui_prompt *p)
{
	const int x0 = 504, right = 1216, qr_x = 956, qr_size = 240;
	int limit = (p->qr ? qr_x - 24 : right) - x0;
	int panel_w = limit < 520 ? limit : 520;
	int y, w, rtl, xr = x0 + limit, px0;
	char t[512];

	if (!lxs_row(0))
		return;
	i18n_sync(1);
	rtl = lxui_rtl_();
	backdrop_lens();
	text(&LXF_S22B, 64, 92, "luxmips", C_LUX, 255, 1);
	if (rtl) {
		fill(xr - 28, 168, xr, 171, C_CAST, 242);
		caps(xr - 40, 176, p->caps ? p->caps : lxui_LX_("ui.cast"), C_CAST, 1);
	} else {
		fill(x0, 168, x0 + 28, 171, C_CAST, 242);
		caps(x0 + 40, 176, p->caps ? p->caps : lxui_LX_("ui.cast"), C_CAST, 0);
	}
	if (p->title) {		/* a title too wide for the big face drops to the 28 px one */
		const struct lxfont *tf = text_w(&LXF_H52, p->title, 0) <= limit ? &LXF_H52 : &LXF_L28;

		fit(tf, p->title, limit, t, sizeof(t), arabic(p->title));
		w = text_w(tf, t, 0);
		text(tf, rtl ? xr - w : x0, 244, t, C_INK, 255, 0);
	}
	if (p->who) {
		fit(&LXF_L28, p->who, limit, t, sizeof(t), arabic(p->who));
		w = text_w(&LXF_L28, t, 0);
		text(&LXF_L28, rtl ? xr - w : x0, 294, t, C_DIM, 255, 0);
	}
	fill(x0, 322, right, 323, C_LINE, 120);
	px0 = x0;
	if (p->code) {
		char g[32];
		size_t n = strlen(p->code);
		const struct lxfont *font = &LXF_PIN;
		const struct lxglyph *digit;
		const uint8_t *cov;
		const int padding = 16;
		int track = 6;

		if (n == 6)	/* 482 193: easier to read off a wall */
			snprintf(g, sizeof(g), "%.3s %.3s", p->code, p->code + 3);
		else
			snprintf(g, sizeof(g), "%s", p->code);
		if (text_w(font, g, 0) + 2 * padding > limit)
			font = &LXF_H52;
		if (text_w(font, g, 0) + 2 * padding > limit)
			font = &LXF_CAPS;
		for (;;) {
			w = text_w(font, g, track);
			if (w)
				w -= track; /* no tracking after the last glyph */
			if (w + 2 * padding <= limit || !track)
				break;
			track--;
		}
		if (panel_w < w + 2 * padding)
			panel_w = w + 2 * padding;
		if (rtl)
			px0 = xr - panel_w;
		rrect(px0, 344, px0 + panel_w, 488, 14, C_LINE, 220);
		digit = glyph(font, '8', &cov);
		text(font, px0 + (panel_w - w) / 2, (344 + 488 - digit->h) / 2 + digit->top,
		     g, C_LUX, 255, track);
		y = 532;
	} else {
		y = 376;
	}
	if (p->qr && ((p->line1 && text_w(&LXF_S22, p->line1, 0) > limit) ||
		      (p->line2 && text_w(&LXF_S22, p->line2, 0) > limit)))
		y = 646; /* long instructions go below the QR caption */
	{
		int max = y >= 646 ? 1 : 2, n = 0;

		if (p->line1)
			n = text_wrap(&LXF_S22, x0, limit, y, 36, max, p->line1, C_INK, rtl);
		if (p->line2)
			text_wrap(&LXF_S22, x0, limit, y + 36 * n, 36, max, p->line2, C_MUTE, rtl);
	}
	if (p->seconds_total > 0) {
		int left = p->seconds_left < p->seconds_total ? p->seconds_left : p->seconds_total;
		int len = (int64_t)panel_w * (left > 0 ? left : 0) / p->seconds_total;

		fill(px0, 502, px0 + panel_w, 504, C_LINE, 255);
		if (rtl)
			fill(px0 + panel_w - len, 502, px0 + panel_w, 504, C_CAST, 255);
		else
			fill(px0, 502, px0 + len, 504, C_CAST, 255);
	}
	if (p->qr) {
		qr_card(qr_x, 338, qr_size, p->qr);
		w = text_w(&LXF_S22, p->qr, 0);
		text(&LXF_S22, qr_x + (qr_size - w) / 2, 608, p->qr, C_MUTE, 255, 0);
	}
	{
		const char *label = p->back_label ? p->back_label :
			lxui_LX_((p->seconds_total > 0 || p->code) ? "ui.cancel" : "ui.return");
		int kw = text_w(&LXF_CAPS, "BACK", 2) + 22;

		if (rtl) {	/* mirrored: the key on the right edge, its label to the left of it */
			keycap(right - kw, 678, "BACK");
			text(&LXF_S22, right - kw - 11 - text_w(&LXF_S22, label, 0), 678, label, C_DIM, 255, 0);
		} else {
			w = 64 + keycap(64, 678, "BACK") + 11;
			text(&LXF_S22, w, 678, label, C_DIM, 255, 0);
		}
	}
	lxs_flush(0, LXS_H);
	dirty0 = LXS_H;
	dirty1 = 0;
}

/* the info line: y 600..720, a dark scrim fading in toward the bottom (design cast_picture) */
void lxui_info(const char *s, int hold)
{
	int y, x;

	if (!lxs_row(0))
		return;
	fill(0, 600, LXS_W, LXS_H, 0, -1);
	if (s) {
		for (y = 600; y < LXS_H; y++) {
			int t = (y - 600) * 256 / 120, a = t * t * (768 - 2 * t) / 65536 * 184 / 256;	/* smoothstep x 0.72 */

			fill(0, y, LXS_W, y + 1, 0x040302, a);
		}
		disc(70 * 16, 670 * 16, 72, C_CAST, 255, 0);
		i18n_sync(0);
		x = 84 + text(&LXF_S22B, 84, 678, lxui_LX_("ui.cast"), C_INK, 255, 0);
		text(&LXF_S22, x, 678, s, C_DIM, 255, 0);
		if (hold >= 0) {
			const char *label = lxui_LX_("ui.stop_casting");
			int lw = text_w(&LXF_S22B, label, 0), t0, t1;

			x = 1216 - lw - 24 - 140 - 12 - (text_w(&LXF_CAPS, "BACK", 2) + 22);
			x += keycap(x, 678, "BACK") + 12;
			t0 = x;
			t1 = x + 140;
			fill(t0, 670, t1, 672, C_LINE, 255);
			fill(t0, 669, t0 + 140 * (hold > 1000 ? 1000 : hold) / 1000, 673, C_BEAM, 255);
			disc((t1 + 6) * 16, 671 * 16, 96, hold >= 1000 ? C_BEAM : C_DIM, 255, 29);
			text(&LXF_S22B, t1 + 24, 678, label, C_INK, 255, 0);
		}
	}
	touch(600, LXS_H);
	flush();
}

void lxui_hud(const char *s)
{
	int y = 54;

	if (!lxs_row(0))
		return;
	fill(24, 20, 560, 230, 0, -1);
	if (!s) {
		flush();
		return;
	}
	fill(24, 20, 560, 230, 0x040302, 170);
	while (*s && y < 226) {
		char line[96];
		size_t n = strcspn(s, "\n");

		snprintf(line, sizeof(line), "%.*s", (int)(n < sizeof(line) - 1 ? n : sizeof(line) - 1), s);
		text(&LXF_S22, 40, y, line, C_INK, 255, 0);
		s += n + (s[n] == '\n');
		y += 30;
	}
	flush();
}

static void clock_text(char *out, size_t n, int ms)
{
	int s = ms < 0 ? 0 : ms / 1000;

	if (s >= 3600)
		snprintf(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else
		snprintf(out, n, "%d:%02d", s / 60, s % 60);
}

void lxui_player(const struct lxui_player *p)
{
	static int pause_drawn;
	const int x0 = 64, x1 = 1216, top = 520;
	char t[400], a[32], b[32];
	int y, x, w;

	if (!lxs_row(0))
		return;
	i18n_sync(0);
	if (!p) {
		fill(0, top, LXS_W, LXS_H, 0, -1);
		touch(top, LXS_H);
		if (pause_drawn) {
			fill(560, 280, 720, 440, 0, -1);
			touch(280, 440);
			pause_drawn = 0;
		}
		flush();
		return;
	}
	/* Direct scrim write (zero divisions, zero prior clear needed) */
	for (y = top; y < LXS_H; y++) {
		int k = (y - top) * 256 / (LXS_H - top);
		unsigned al = (unsigned)(k * k * (768 - 2 * k) / 65536 * 210 / 256);
		uint32_t px = al ? (al << 24) | 0x040302u : 0u;
		uint32_t *row = lxs_row(y);

		for (x = 0; x < LXS_W; x++)
			row[x] = px;
	}
	if (p->paused) {			/* two soft bars in a dark disc, centre of the picture */
		if (!pause_drawn) {
			fill(560, 280, 720, 440, 0, -1);
			disc(640 * 16, 360 * 16, 70 * 16, 0x040302, 150, 0);
			fill(612, 326, 630, 394, C_INK, 235);
			fill(650, 326, 668, 394, C_INK, 235);
			touch(280, 440);
			pause_drawn = 1;
		}
	} else if (pause_drawn) {
		fill(560, 280, 720, 440, 0, -1);
		touch(280, 440);
		pause_drawn = 0;
	}
	disc((x0 + 6) * 16, 590 * 16, 6 * 16, C_CAST, 255, 0);
	x = x0 + 22 + text(&LXF_S22B, x0 + 22, 598, p->brand ? p->brand : lxui_LX_("ui.cast"), C_INK, 255, 0);
	if (p->state) {
		x += 14;
		fill(x, 588, x + 2, 600, C_LINE, 255);
		text(&LXF_S22B, x + 14, 598, p->state, C_LUX, 255, 0);
	}
	fit(&LXF_L28, p->title ? p->title : "", x1 - x0, t, sizeof(t), 0);
	text(&LXF_L28, x0, 640, t, C_INK, 255, 0);
	if (p->dur_ms > 0) {
		int len = x1 - x0, pos = (int)((int64_t)len * (p->pos_ms < 0 ? 0 : p->pos_ms > p->dur_ms ? p->dur_ms : p->pos_ms) / p->dur_ms);
		int bp = (int)((int64_t)len * (p->buf_ms < 0 ? 0 : p->buf_ms > p->dur_ms ? p->dur_ms : p->buf_ms) / p->dur_ms);

		fill(x0, 664, x1, 668, C_LINE, 255);
		if (bp > pos)
			fill(x0 + pos, 664, x0 + bp, 668, C_MUTE, 200);
		fill(x0, 664, x0 + pos, 668, C_LUX, 255);
		disc((x0 + pos) * 16, 666 * 16, 7 * 16, C_BEAM, 255, 0);
		clock_text(a, sizeof(a), p->pos_ms);
		clock_text(b, sizeof(b), p->dur_ms);
		snprintf(t, sizeof(t), "%s / %s", a, b);
	} else {
		snprintf(t, sizeof(t), "%s%s", p->dur_ms < 0 ? "" : "\xe2\x80\xa2 ", p->dur_ms < 0 ? "" : lxui_LX_("ui.live"));
		fill(x0, 664, x1, 668, C_LINE, 255);
	}
	w = text_w(&LXF_S22, t, 0);
	text(&LXF_S22, x1 - w, 700, t, C_DIM, 255, 0);
	x = x0;
	if (p->sub && p->sub[0]) {
		char sub[240];

		fit(&LXF_S22, p->sub, 420, sub, sizeof(sub), 0);
		x += text(&LXF_S22, x0, 700, sub, C_DIM, 255, 0) + 28;
	}
	for (int i = 0; i < 8 && p->keys[i] && p->keys[i + 1]; i += 2) {
		int kw = text_w(&LXF_CAPS, p->keys[i], 2) + 22, tw = text_w(&LXF_S22, p->keys[i + 1], 0);

		if (x + kw + 8 + tw > x1 - w - 28)
			break;
		x += keycap(x, 700, p->keys[i]) + 8;
		x += text(&LXF_S22, x, 700, p->keys[i + 1], C_MUTE, 255, 0) + 22;
	}
	touch(top, LXS_H);
	flush();
}

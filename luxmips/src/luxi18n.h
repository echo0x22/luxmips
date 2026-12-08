/* SPDX-License-Identifier: GPL-2.0-only */
/* luxi18n.h: the UI language and translated texts for LuxMIPS programs.
 *
 * The language is the one LuxMenu stores in /var/lib/luxmips/lang ("en", "de", "zh-CN", ...; the
 * LUXMIPS_LANG environment variable overrides it, for tests). A program keeps its texts in catalogs
 * of LuxMenu's format, /usr/share/luxmips/lang/<domain>/<code>.lang: UTF-8 "key = value" lines,
 * "#" comments, "\n" for a line break and "@rtl = 1" for a right-to-left language. The empty domain
 * "" is LuxMenu's own catalog (/usr/share/luxmips/lang/<code>.lang). Every program ships all
 * languages LuxMenu offers; luxmips/tools/luxi18n.py checks the catalogs and lists the glyphs a
 * program's font needs.
 *
 * LX(key) returns the current language's text, else the English one, else the key itself, so a
 * missing catalog never shows an empty label. Texts that contain Arabic come back shaped
 * (Presentation Forms-B, Lam-Alef ligatures) and in visual order, with numbers, Latin words and
 * printf conversions kept left to right: a renderer that draws code points from left to right
 * shows them correctly. This is the same algorithm LuxMenu's gfx.c applies when it draws (LuxMenu
 * shapes after printf; here the conversions are rewritten as positional ones, "%2$d", so printf
 * still takes the arguments in the order of the logical text). lx_raw(key) returns the text as
 * written in the catalog, for a program that hands it to another one that shapes by itself.
 *
 * Use: one .c file of the program defines LUXI18N_IMPLEMENTATION before it includes this header;
 * call lx_i18n_open("domain") once at start-up. LUXMIPS_ROOT (environment) prefixes both paths for
 * host simulations. Integer code only (the 74Kc has no FPU); memory is allocated once per catalog. */
#ifndef LUXI18N_H
#define LUXI18N_H

/* Load the catalogs of domain for the current language and English; 0, or -1 when neither could be
 * read (LX() then returns the keys). Calling it again reloads (after a language change). */
int lx_i18n_open(const char *domain);
/* the text for key (never NULL), ready to draw left to right */
const char *LX(const char *key);
/* the same text in logical order, unshaped (never NULL) */
const char *lx_raw(const char *key);
/* the current language code, "en" when none is set */
const char *lx_lang(void);
/* 1 when the current language is written right to left */
int lx_rtl(void);
/* free the catalogs */
void lx_i18n_close(void);

#ifdef LUXI18N_IMPLEMENTATION
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct lx_cat {
	char *buf;			/* the file, keys and values cut out of it in place */
	char *shaped;			/* visual-order copies of Arabic values */
	const char **key, **val, **raw;	/* open-addressing table, cap entries; raw = logical order */
	unsigned cap;
	int rtl;
};

static struct lx_cat lx_cur, lx_en;
static char lx_code[16] = "en";

static uint32_t lx_hash(const char *s)
{
	uint32_t h = 2166136261u;
	while (*s)
		h = (h ^ (uint8_t)*s++) * 16777619u;
	return h;
}

static uint32_t lx_utf8(const char **ps)
{
	const uint8_t *s = (const uint8_t *)*ps;
	uint32_t c = *s++;

	if (c >= 0xc0 && c < 0xe0 && (*s & 0xc0) == 0x80) c = (c & 0x1f) << 6 | (*s++ & 0x3f);
	else if (c >= 0xe0 && c < 0xf0 && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80) {
		c = (c & 0x0f) << 12 | (s[0] & 0x3f) << 6 | (s[1] & 0x3f);
		s += 2;
	} else if (c >= 0xf0 && c < 0xf8 && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
		c = (c & 0x07) << 18 | (s[0] & 0x3f) << 12 | (s[1] & 0x3f) << 6 | (s[2] & 0x3f);
		s += 3;
	} else if (c >= 0x80) c = '?';
	*ps = (const char *)s;
	return c;
}

static char *lx_put_utf8(char *o, uint32_t c)
{
	if (c < 0x80) *o++ = (char)c;
	else if (c < 0x800) { *o++ = (char)(0xc0 | c >> 6); *o++ = (char)(0x80 | (c & 0x3f)); }
	else if (c < 0x10000) {
		*o++ = (char)(0xe0 | c >> 12); *o++ = (char)(0x80 | (c >> 6 & 0x3f)); *o++ = (char)(0x80 | (c & 0x3f));
	} else {
		*o++ = (char)(0xf0 | c >> 18); *o++ = (char)(0x80 | (c >> 12 & 0x3f));
		*o++ = (char)(0x80 | (c >> 6 & 0x3f)); *o++ = (char)(0x80 | (c & 0x3f));
	}
	return o;
}

/* Arabic letters U+0621..U+064A: isolated, final, initial, medial forms (0: none) */
struct lx_ar_form { uint16_t iso, fin, ini, med; };
static const struct lx_ar_form lx_ar[42] = {
	[0x621 - 0x621] = { 0xFE80, 0, 0, 0 },
	[0x622 - 0x621] = { 0xFE81, 0xFE82, 0, 0 },
	[0x623 - 0x621] = { 0xFE83, 0xFE84, 0, 0 },
	[0x624 - 0x621] = { 0xFE85, 0xFE86, 0, 0 },
	[0x625 - 0x621] = { 0xFE87, 0xFE88, 0, 0 },
	[0x626 - 0x621] = { 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C },
	[0x627 - 0x621] = { 0xFE8D, 0xFE8E, 0, 0 },
	[0x628 - 0x621] = { 0xFE8F, 0xFE90, 0xFE91, 0xFE92 },
	[0x629 - 0x621] = { 0xFE93, 0xFE94, 0, 0 },
	[0x62A - 0x621] = { 0xFE95, 0xFE96, 0xFE97, 0xFE98 },
	[0x62B - 0x621] = { 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C },
	[0x62C - 0x621] = { 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0 },
	[0x62D - 0x621] = { 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4 },
	[0x62E - 0x621] = { 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8 },
	[0x62F - 0x621] = { 0xFEA9, 0xFEAA, 0, 0 },
	[0x630 - 0x621] = { 0xFEAB, 0xFEAC, 0, 0 },
	[0x631 - 0x621] = { 0xFEAD, 0xFEAE, 0, 0 },
	[0x632 - 0x621] = { 0xFEAF, 0xFEB0, 0, 0 },
	[0x633 - 0x621] = { 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4 },
	[0x634 - 0x621] = { 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8 },
	[0x635 - 0x621] = { 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC },
	[0x636 - 0x621] = { 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0 },
	[0x637 - 0x621] = { 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4 },
	[0x638 - 0x621] = { 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8 },
	[0x639 - 0x621] = { 0xFEC9, 0xFECA, 0xFECB, 0xFECC },
	[0x63A - 0x621] = { 0xFECD, 0xFECE, 0xFECF, 0xFED0 },
	[0x640 - 0x621] = { 0x640, 0x640, 0x640, 0x640 },
	[0x641 - 0x621] = { 0xFED1, 0xFED2, 0xFED3, 0xFED4 },
	[0x642 - 0x621] = { 0xFED5, 0xFED6, 0xFED7, 0xFED8 },
	[0x643 - 0x621] = { 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC },
	[0x644 - 0x621] = { 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0 },
	[0x645 - 0x621] = { 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4 },
	[0x646 - 0x621] = { 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8 },
	[0x647 - 0x621] = { 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC },
	[0x648 - 0x621] = { 0xFEED, 0xFEEE, 0, 0 },
	[0x649 - 0x621] = { 0xFEEF, 0xFEF0, 0, 0 },
	[0x64A - 0x621] = { 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4 },
};

static int lx_ar_joins_next(uint32_t c) { return c >= 0x621 && c <= 0x64A && lx_ar[c - 0x621].ini; }
static int lx_ar_joins_prev(uint32_t c) { return c >= 0x621 && c <= 0x64A && lx_ar[c - 0x621].fin; }
/* While a text is reordered, printf conversions stand in as one private-use code point each:
 * LX_CONV + n for the n-th conversion (an atom, like the digits it becomes) and LX_PCT for "%%"
 * (behaves like the "%" it prints). */
#define LX_CONV 0xE000u
#define LX_PCT 0xE0FFu
#define LX_NCONV 16
static int lx_ltr_atom(uint32_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
	       (c > LX_CONV && c <= LX_CONV + LX_NCONV);
}
static int lx_pct(uint32_t c) { return c == '%' || c == LX_PCT; }
static int lx_ltr_glue(uint32_t c)
{
	return c == '.' || c == ':' || c == '/' || c == '-' || c == '_' || c == '+' || lx_pct(c) || c == '@';
}

/* in[0..n) logical order -> out (n entries at most) visual order; returns the count. The same steps
 * as shape_arabic_bidi() in luxmenu/gfx.c: contextual forms and Lam-Alef, mirrored brackets, the
 * whole line reversed, then every left-to-right span (digits, Latin, "%d", "1.5", URLs) turned back. */
static int lx_visual(const uint32_t *in, int n, uint32_t *out, uint32_t *tmp)
{
	int m = 0;

	for (int i = 0; i < n; i++) {
		uint32_t c = in[i];
		int prev_j = i > 0 && lx_ar_joins_next(in[i - 1]);
		if (c == 0x644 && i + 1 < n) {
			uint32_t nx = in[i + 1], lig = 0;
			if (nx == 0x622) lig = prev_j ? 0xFEF6 : 0xFEF5;
			else if (nx == 0x623) lig = prev_j ? 0xFEF8 : 0xFEF7;
			else if (nx == 0x625) lig = prev_j ? 0xFEFA : 0xFEF9;
			else if (nx == 0x627) lig = prev_j ? 0xFEFC : 0xFEFB;
			if (lig) { tmp[m++] = lig; i++; continue; }
		}
		if (c >= 0x621 && c <= 0x64A && lx_ar[c - 0x621].iso) {
			const struct lx_ar_form *af = &lx_ar[c - 0x621];
			int next_j = i + 1 < n && lx_ar_joins_prev(in[i + 1]);
			if (prev_j && next_j && af->med) c = af->med;
			else if (prev_j && af->fin) c = af->fin;
			else if (next_j && af->ini) c = af->ini;
			else c = af->iso;
		} else if (c == '(') c = ')';
		else if (c == ')') c = '(';
		else if (c == '[') c = ']';
		else if (c == ']') c = '[';
		tmp[m++] = c;
	}
	for (int i = 0; i < m; i++)
		out[i] = tmp[m - 1 - i];
	for (int i = 0; i < m;) {
		if (!lx_ltr_atom(out[i])) { i++; continue; }
		int a = i, b = i;
		while (b + 1 < m) {
			if (lx_ltr_atom(out[b + 1])) { b++; continue; }
			if ((lx_ltr_glue(out[b + 1]) || out[b + 1] == ' ') && b + 2 < m && lx_ltr_atom(out[b + 2])) { b += 2; continue; }
			if (lx_pct(out[b + 1]) && lx_ltr_atom(out[b])) { b++; continue; }
			break;
		}
		for (int l = a, r = b; l < r; l++, r--) {
			uint32_t t = out[l];
			out[l] = out[r];
			out[r] = t;
		}
		i = b + 1;
	}
	return m;
}

static int lx_has_arabic(const char *s)
{
	while (*s) {
		uint32_t c = lx_utf8(&s);
		if (c >= 0x600 && c <= 0x6FF)
			return 1;
	}
	return 0;
}

static void lx_free(struct lx_cat *c)
{
	free(c->buf);
	free(c->shaped);
	free((void *)c->key);
	free((void *)c->val);
	free((void *)c->raw);
	memset(c, 0, sizeof(*c));
}

static void lx_path(char *out, size_t cap, const char *rel)
{
	const char *root = getenv("LUXMIPS_ROOT");
	snprintf(out, cap, "%s%s", root ? root : "", rel);
}

/* trim blanks at both ends, in place */
static char *lx_trim(char *s)
{
	char *e;
	while (*s == ' ' || *s == '\t')
		s++;
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = 0;
	return s;
}

static void lx_put(struct lx_cat *c, const char *k, const char *v, const char *raw)
{
	unsigned i = lx_hash(k) & (c->cap - 1);
	while (c->key[i] && strcmp(c->key[i], k))
		i = (i + 1) & (c->cap - 1);
	c->key[i] = k;
	c->val[i] = v;
	c->raw[i] = raw;
}

/* length of the printf conversion at s ("%d", "%-5.2s", "%lu", "%%"), 0 if s is not one */
static int lx_conv_len(const char *s)
{
	const char *p = s + 1;
	if (*s != '%')
		return 0;
	if (*p == '%')
		return 2;
	while (*p && strchr("-+# 0", *p)) p++;
	while (*p >= '0' && *p <= '9') p++;
	if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
	while (*p == 'l' || *p == 'h' || *p == 'z') p++;
	return *p && strchr("diuoxXfFeEgGcsp", *p) ? (int)(p - s + 1) : 0;
}

/* logical Arabic text -> shaped, visual order, conversions made positional; returns the end of out */
static char *lx_shape_value(const char *v, char *out)
{
	uint32_t in[512], vis[512], tmp[512];
	char spec[LX_NCONV + 1][16];
	int n = 0, m, nconv = 0;

	while (*v && n < 512) {
		int cl = lx_conv_len(v);
		if (cl == 2 && v[1] == '%') { in[n++] = LX_PCT; v += 2; continue; }
		if (cl && cl < 16 && nconv < LX_NCONV) {
			nconv++;
			memcpy(spec[nconv], v + 1, (size_t)cl - 1);	/* without the "%" */
			spec[nconv][cl - 1] = 0;
			in[n++] = LX_CONV + (uint32_t)nconv;
			v += cl;
			continue;
		}
		in[n++] = lx_utf8(&v);
	}
	m = lx_visual(in, n, vis, tmp);
	for (int i = 0; i < m; i++) {
		if (vis[i] == LX_PCT) { *out++ = '%'; *out++ = '%'; }
		else if (vis[i] > LX_CONV && vis[i] <= LX_CONV + LX_NCONV)
			out += sprintf(out, "%%%u$%s", (unsigned)(vis[i] - LX_CONV), spec[vis[i] - LX_CONV]);
		else
			out = lx_put_utf8(out, vis[i]);
	}
	*out++ = 0;
	return out;
}

static int lx_load(struct lx_cat *c, const char *domain, const char *code)
{
	char rel[160], path[512];
	FILE *f;
	long size;
	unsigned lines = 0;

	lx_free(c);
	snprintf(rel, sizeof(rel), "/usr/share/luxmips/lang/%s%s%s.lang", domain, *domain ? "/" : "", code);
	lx_path(path, sizeof(path), rel);
	if (!(f = fopen(path, "rb")))
		return -1;
	if (fseek(f, 0, SEEK_END) || (size = ftell(f)) < 0 || size > (4 << 20) || fseek(f, 0, SEEK_SET) ||
	    !(c->buf = malloc((size_t)size + 1)) || fread(c->buf, 1, (size_t)size, f) != (size_t)size) {
		fclose(f);
		lx_free(c);
		return -1;
	}
	fclose(f);
	c->buf[size] = 0;
	for (long i = 0; i < size; i++)
		lines += c->buf[i] == '\n';
	for (c->cap = 16; c->cap < 2 * (lines + 1); c->cap <<= 1)
		;
	c->key = calloc(c->cap, sizeof(*c->key));
	c->val = calloc(c->cap, sizeof(*c->val));
	c->raw = calloc(c->cap, sizeof(*c->raw));
	/* shaping turns 2-byte Arabic letters into 3-byte presentation forms and "%d" into "%12$d":
	 * 3x the file is enough */
	c->shaped = malloc((size_t)size * 3 + 64);
	if (!c->key || !c->val || !c->raw || !c->shaped) {
		lx_free(c);
		return -1;
	}
	char *sp = c->shaped;
	for (char *line = c->buf, *next; line && *line; line = next) {
		char *eq, *k, *v, *o;
		if ((next = strchr(line, '\n')))
			*next++ = 0;
		line = lx_trim(line);
		if (!*line || *line == '#' || !(eq = strchr(line, '=')))
			continue;
		*eq = 0;
		k = lx_trim(line);
		v = lx_trim(eq + 1);
		o = v;
		for (const char *r = v; *r; r++) {	/* "\n" and "\t" escapes, in place */
			if (r[0] == '\\' && (r[1] == 'n' || r[1] == 't')) { *o++ = r[1] == 'n' ? '\n' : '\t'; r++; }
			else *o++ = *r;
		}
		*o = 0;
		if (*k == '@') {
			if (!strcmp(k, "@rtl"))
				c->rtl = atoi(v) != 0;
			continue;
		}
		if (lx_has_arabic(v)) {
			char *start = sp;
			sp = lx_shape_value(v, sp);
			lx_put(c, k, start, v);
		} else
			lx_put(c, k, v, v);
	}
	return 0;
}

static const char *lx_get(const struct lx_cat *c, const char *key, int raw)
{
	unsigned i;
	if (!c->cap)
		return NULL;
	for (i = lx_hash(key) & (c->cap - 1); c->key[i]; i = (i + 1) & (c->cap - 1))
		if (!strcmp(c->key[i], key))
			return raw ? c->raw[i] : c->val[i];
	return NULL;
}

static void lx_read_code(void)
{
	const char *env = getenv("LUXMIPS_LANG");
	char path[512], line[32] = "";
	FILE *f;

	snprintf(lx_code, sizeof(lx_code), "en");
	if (env && *env)
		snprintf(line, sizeof(line), "%s", env);
	else {
		lx_path(path, sizeof(path), "/var/lib/luxmips/lang");
		if ((f = fopen(path, "r"))) {
			if (!fgets(line, sizeof(line), f))
				line[0] = 0;
			fclose(f);
		}
	}
	char *s = lx_trim(line), *e = s;
	while ((*e >= 'a' && *e <= 'z') || (*e >= 'A' && *e <= 'Z') || (*e >= '0' && *e <= '9') || *e == '-')
		e++;
	if (e > s && e - s < (long)sizeof(lx_code) && (*e == 0 || *e == '\n' || *e == ' '))
		snprintf(lx_code, sizeof(lx_code), "%.*s", (int)(e - s), s);
}

int lx_i18n_open(const char *domain)
{
	int en, cur = -1;

	if (!domain)
		domain = "";
	lx_read_code();
	en = lx_load(&lx_en, domain, "en");
	if (strcmp(lx_code, "en"))
		cur = lx_load(&lx_cur, domain, lx_code);
	else
		lx_free(&lx_cur);
	if (cur < 0 && strcmp(lx_code, "en"))
		snprintf(lx_code, sizeof(lx_code), "en");	/* (an unknown language reads as English) */
	return en == 0 || cur == 0 ? 0 : -1;
}

const char *LX(const char *key)
{
	const char *v = lx_get(&lx_cur, key, 0);
	if (!v)
		v = lx_get(&lx_en, key, 0);
	return v ? v : key;
}

const char *lx_raw(const char *key)
{
	const char *v = lx_get(&lx_cur, key, 1);
	if (!v)
		v = lx_get(&lx_en, key, 1);
	return v ? v : key;
}

const char *lx_lang(void) { return lx_code; }
int lx_rtl(void) { return lx_cur.cap ? lx_cur.rtl : lx_en.rtl; }

void lx_i18n_close(void)
{
	lx_free(&lx_cur);
	lx_free(&lx_en);
}
#endif /* LUXI18N_IMPLEMENTATION */
#endif /* LUXI18N_H */

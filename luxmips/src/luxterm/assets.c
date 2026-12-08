/* SPDX-License-Identifier: GPL-2.0-only */
/* luxterm.dat: glyph atlases, the waiting screen's soft light, the Wi-Fi icon, ramps (mkassets.py).
 * The file is mapped read-only: its pages are shared page cache, touched only when drawn. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lt.h"

struct uifont FONT_CAPS, FONT_22, FONT_22B, FONT_24, FONT_CLOCK, FONT_TITLE, FONT_HERO, FONT_M22, FONT_M24;
struct tatlas ATL_L, ATL_M;
const uint8_t *SOFT, *WIFI, *PLATE_V;
int SOFT_W, SOFT_H, WIFI_W, WIFI_H, WIFI_X, WIFI_Y;
const uint16_t *RAMP24, *RAMP22;

static const uint8_t *dat;
static size_t datlen;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static const uint8_t *entry(const char *tag, size_t *len)
{
	uint32_t n = rd32(dat + 8), i;

	if (n > (datlen - 12) / 12)		/* the directory itself runs past the end */
		return NULL;
	for (i = 0; i < n; i++) {
		const uint8_t *e = dat + 12 + 12 * i;

		if (!memcmp(e, tag, 4)) {
			uint32_t off = rd32(e + 4), l = rd32(e + 8);

			if ((size_t)off + l > datlen)
				return NULL;
			if (len)
				*len = l;
			return dat + off;
		}
	}
	return NULL;
}

static int load_font(struct uifont *f, const char *tag)
{
	const uint8_t *p = entry(tag, NULL);
	int i;

	if (!p)
		return -1;
	f->px = rd16(p);
	f->ng = rd16(p + 2);
	f->nk = rd16(p + 4);
	f->asc = (int16_t)rd16(p + 6);
	f->g = (const struct uiglyph *)(p + 12);
	f->k = (const struct uikern *)(p + 12 + 16 * f->ng);
	f->base = p;
	for (i = 0; i < 0x460; i++)
		f->lut[i] = -1;
	for (i = 0; i < f->ng; i++)
		if (f->g[i].cp < 0x460)
			f->lut[f->g[i].cp] = (int16_t)i;
	return 0;
}

static int load_atlas(struct tatlas *a, const char *tag)
{
	const uint8_t *p = entry(tag, NULL);
	int i;

	if (!p)
		return -1;
	a->cw = rd16(p);
	a->ch = rd16(p + 2);
	a->ng = rd16(p + 4);
	a->base = rd16(p + 6);
	a->cps = (const uint32_t *)(p + 8);
	a->reg = p + 8 + 4 * a->ng;
	a->bold = a->reg + (size_t)a->ng * a->cw * a->ch;
	for (i = 0; i < 0x460; i++)
		a->lut[i] = -1;
	for (i = 0; i < a->ng; i++)
		if (a->cps[i] < 0x460)
			a->lut[a->cps[i]] = (int16_t)i;
	return 0;
}

int assets_load(const char *path)
{
	struct stat st;
	const uint8_t *p;
	int fd = open(path, O_RDONLY | O_CLOEXEC), bad = 0;

	if (fd < 0 || fstat(fd, &st)) {
		perror(path);
		if (fd >= 0)
			close(fd);
		return -1;
	}
	datlen = (size_t)st.st_size;
	dat = mmap(NULL, datlen, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (dat == MAP_FAILED || datlen < 12 || memcmp(dat, "LXTD", 4)) {
		fprintf(stderr, "luxterm: %s is not a LuxTerm asset file\n", path);
		return -1;
	}
	bad |= load_font(&FONT_CAPS, "U18B");
	bad |= load_font(&FONT_22, "U22R");
	bad |= load_font(&FONT_22B, "U22B");
	bad |= load_font(&FONT_24, "U24R");
	bad |= load_font(&FONT_CLOCK, "U28B");
	bad |= load_font(&FONT_TITLE, "U36B");
	bad |= load_font(&FONT_HERO, "U52B");
	bad |= load_font(&FONT_M22, "UM22");
	bad |= load_font(&FONT_M24, "UM24");
	bad |= load_atlas(&ATL_L, "TL  ");
	bad |= load_atlas(&ATL_M, "TM  ");
	if ((p = entry("SOFT", NULL))) {
		SOFT_W = rd16(p);
		SOFT_H = rd16(p + 2);
		SOFT = p + 4;
	} else
		bad = 1;
	if ((p = entry("WIFI", NULL))) {
		WIFI_W = rd16(p);
		WIFI_H = rd16(p + 2);
		WIFI_X = (int16_t)rd16(p + 4);
		WIFI_Y = (int16_t)rd16(p + 6);
		WIFI = p + 8;
	} else
		bad = 1;
	if ((p = entry("TABS", NULL))) {
		RAMP24 = (const uint16_t *)p;
		RAMP22 = (const uint16_t *)(p + 512);
		PLATE_V = p + 1024;
	} else
		bad = 1;
	if (bad)
		fprintf(stderr, "luxterm: %s is incomplete\n", path);
	return bad ? -1 : 0;
}

const struct uiglyph *ui_glyph(const struct uifont *f, uint32_t cp, int *idx)
{
	int i = -1, lo, hi;

	if (cp < 0x460)
		i = f->lut[cp];
	else {
		lo = 0; hi = f->ng - 1;
		while (lo <= hi) {
			int m = (lo + hi) / 2;

			if (f->g[m].cp == cp) { i = m; break; }
			if (f->g[m].cp < cp) lo = m + 1; else hi = m - 1;
		}
	}
	if (i < 0) {			/* not in this atlas: '?' */
		i = f->lut['?'];
		if (i < 0)
			i = f->lut[' '];
	}
	if (idx)
		*idx = i;
	return i < 0 ? NULL : &f->g[i];
}

int tat_index(const struct tatlas *a, uint32_t cp)
{
	int lo = 0, hi = a->ng - 1;

	if (cp < 0x460)
		return a->lut[cp];
	while (lo <= hi) {
		int m = (lo + hi) / 2;

		if (a->cps[m] == cp)
			return m;
		if (a->cps[m] < cp) lo = m + 1; else hi = m - 1;
	}
	return -1;
}

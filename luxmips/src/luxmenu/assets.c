/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu assets: luxmenu.dat (made on the laptop by mkassets.py from the design generator).
 * Everything is decoded once at start and kept in RAM (~5 MiB): fonts, icon masks, sprites, and
 * the soft pictures for the video plane as 640x360 YCbCr 4:2:0. */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lm.h"

/* LZ4 block format (no frame header): what python-lz4's lz4.block.compress(store_size=False) makes */
int lz4_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t cap)
{
	const uint8_t *s = src, *se = src + n;
	uint8_t *d = dst, *de = dst + cap;

	while (s < se) {
		unsigned tok = *s++;
		size_t lit = tok >> 4, ml, off;

		if (lit == 15) {
			unsigned b;
			do { if (s >= se) return -1; b = *s++; lit += b; } while (b == 255);
		}
		if ((size_t)(se - s) < lit || (size_t)(de - d) < lit)
			return -1;
		memcpy(d, s, lit);
		d += lit; s += lit;
		if (s >= se)
			break;			/* the last sequence has literals only */
		if (se - s < 2)
			return -1;
		off = s[0] | s[1] << 8;
		s += 2;
		ml = (tok & 15) + 4;
		if ((tok & 15) == 15) {
			unsigned b;
			do { if (s >= se) return -1; b = *s++; ml += b; } while (b == 255);
		}
		if (!off || off > (size_t)(d - dst) || (size_t)(de - d) < ml)
			return -1;
		while (ml--) {			/* overlapping copies are the point: byte by byte */
			*d = *(d - off);
			d++;
		}
	}
	return (int)(d - dst);
}

#define MAXB 256
struct blk { char kind[5], name[24]; uint8_t *data; const uint8_t *src; uint32_t size, raw, stored; int lz, ready, slot; };
static struct blk B[MAXB];
static int nb;
static size_t ram;

static struct font fonts[24];
static int nfonts;
static struct mask masks[200];
static char mask_names[200][24];
static int nmasks;
static struct sprite sprites[24];
static char sprite_names[24][24];
static int nsprites;
static struct still stills[24];
static int nstills;
static struct patch patches[8];
static char patch_names[8][24];
static int npatches;

static inline uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline int16_t s16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

/* One plane of a still: MED-predicted residuals, zigzag bytes, 255 = escape + u16. */
/* the next residual (zigzag byte, 255 = escape + u16); -32768 = data ends */
static inline int resid(const uint8_t **ps, const uint8_t *se)
{
	const uint8_t *s = *ps;
	uint32_t z;

	if (s >= se)
		return -32768;
	z = *s++;
	if (z == 255) {
		if (se - s < 2)
			return -32768;
		z = u16(s);
		s += 2;
	}
	*ps = s;
	return (z & 1) ? -(int)((z + 1) >> 1) : (int)(z >> 1);
}

static inline unsigned dith(unsigned x, unsigned y);

/* One plane of a still: MED-predicted residuals, decoded a row at a time (two int16 rows, no
 * frame-sized intermediate: memory traffic is what costs on this SoC). ydither: the values
 * are 10-bit luma, dithered to 8 bit on the way out; otherwise 8-bit chroma. */
static const uint8_t *unmed(const uint8_t *s, const uint8_t *se, int w, int h, int ydither, uint8_t *out)
{
	int16_t rows[2][PW], *prev = rows[0], *cur = rows[1], *t;
	int x, y, r;

	for (y = 0; y < h; y++) {
		uint8_t *o = out + (size_t)y * w;

		if ((r = resid(&s, se)) == -32768)
			return NULL;
		cur[0] = (int16_t)((y ? prev[0] : 0) + r);
		for (x = 1; x < w; x++) {
			int a = cur[x - 1], p;

			if ((r = resid(&s, se)) == -32768)
				return NULL;
			if (!y) {
				p = a;
			} else {
				int b = prev[x], c = prev[x - 1], mx = a > b ? a : b, mn = a < b ? a : b;

				p = c >= mx ? mn : c <= mn ? mx : a + b - c;
			}
			cur[x] = (int16_t)(p + r);
		}
		if (ydither)
			for (x = 0; x < w; x++) {
				int v = (cur[x] + (int)dith((unsigned)x, (unsigned)y)) >> 2;

				o[x] = (uint8_t)(v < 16 ? 16 : v > 235 ? 235 : v);
			}
		else
			for (x = 0; x < w; x++)
				o[x] = (uint8_t)cur[x];
		t = prev; prev = cur; cur = t;
	}
	return s;
}

/* Y is stored at 10 bit; dither it to 8 bit with a fixed per-position pattern, so the same
 * picture always gives the same bytes (stills that agree somewhere stay identical there). */
static inline unsigned dith(unsigned x, unsigned y)
{
	uint32_t h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;

	h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
	return h & 3;
}

/* Stills stay LZ4-compressed in RAM (10-35 KB each) and are decoded into a cache that holds
 * all twelve (4.1 MiB): the one a screen needs at once, the others in idle time (see
 * stills_prefetch). The cache is dropped while an app runs. */
#define NCACHE 12
static struct { const struct still *who; uint8_t *y, *u, *v; unsigned age; } cache[NCACHE];
static unsigned cache_clock;

static int decode_still(const struct still *st, uint8_t *Y, uint8_t *U, uint8_t *V)
{
	uint8_t *raw = malloc(st->rawn + 4);
	const uint8_t *s, *se;
	int rc = -1;

	if (!raw)
		goto out;
	if (st->lz ? lz4_decode(st->z, st->zn, raw, st->rawn) != (int)st->rawn : (memcpy(raw, st->z, st->rawn), 0))
		goto out;
	if (u16(raw) != PW || u16(raw + 2) != PH)
		goto out;
	s = raw + 4; se = raw + st->rawn;
	if (!(s = unmed(s, se, PW, PH, 1, Y)) || !(s = unmed(s, se, PW / 2, PH / 2, 0, U)) ||
	    !(s = unmed(s, se, PW / 2, PH / 2, 0, V)))
		goto out;
	rc = 0;
out:
	free(raw);
	return rc;
}

/* Idle time: decode one more still into the cache, so no key press ever waits for one
 * (~40 ms each on the 74Kc). Returns 1 when it did some work. */
static int still_cached(const struct still *s)
{
	int j;

	for (j = 0; j < NCACHE; j++)
		if (cache[j].who == s && cache[j].y)
			return 1;
	return 0;
}

static int prefetch_index;

int stills_prefetch(void)
{
	while (prefetch_index < nstills) {
		const struct still *s = &stills[prefetch_index++];
		const uint8_t *y, *u, *v;
		if (!strncmp(s->name, "intro", 5) || still_cached(s)) continue;
		s = still_get(s->name);
		if (s && !still_planes(s, &y, &u, &v)) return 1;
	}
	return 0;
}

int still_planes(const struct still *st, const uint8_t **y, const uint8_t **u, const uint8_t **v)
{
	int i, k = 0;

	for (i = 0; i < NCACHE; i++)
		if (cache[i].who == st && cache[i].y) {
			cache[i].age = ++cache_clock;
			*y = cache[i].y; *u = cache[i].u; *v = cache[i].v;
			return 0;
		}
	for (i = 1; i < NCACHE; i++)
		if (cache[i].age < cache[k].age)
			k = i;
	if (!cache[k].y) {
		cache[k].y = malloc(PW * PH);
		cache[k].u = malloc(PW * PH / 4);
		cache[k].v = malloc(PW * PH / 4);
		if (!cache[k].y || !cache[k].u || !cache[k].v) {
			free(cache[k].y); free(cache[k].u); free(cache[k].v);
			cache[k].y = cache[k].u = cache[k].v = NULL;
			return -1;
		}
	}
	cache[k].who = NULL;
	{
		uint32_t t0 = now_us();

		if (decode_still(st, cache[k].y, cache[k].u, cache[k].v))
			return fprintf(stderr, "luxmenu: bad still %s\n", st->name), -1;
		if (opt_verbose)
			fprintf(stderr, "luxmenu: decoded still %s in %u us\n", st->name, now_us() - t0);
	}
	cache[k].who = st;
	cache[k].age = ++cache_clock;
	*y = cache[k].y; *u = cache[k].u; *v = cache[k].v;
	return 0;
}

void stills_drop(void)
{
	int i;
	prefetch_index = 0;

	for (i = 0; i < NCACHE; i++) {
		free(cache[i].y); free(cache[i].u); free(cache[i].v);
		cache[i].y = cache[i].u = cache[i].v = NULL;
		cache[i].who = NULL;
	}
}

/* LMD2: an index up front, blocks behind it. The file is mapped, not read: at start only the
 * index is touched, and a block is read and unpacked when it is first asked for (the boot intro
 * draws its first frames before the fonts exist). The background unpacker prepares the other blocks. */
static pthread_mutex_t amtx = PTHREAD_MUTEX_INITIALIZER;
static int prepare_locked(struct blk *b);

/* the getters and the background unpacker (below) meet here: a block is unpacked once */
static int prepare(struct blk *b)
{
	int r = __atomic_load_n(&b->ready, __ATOMIC_ACQUIRE);

	if (r)
		return r > 0;
	pthread_mutex_lock(&amtx);
	r = prepare_locked(b);
	pthread_mutex_unlock(&amtx);
	return r;
}

static int prepare_locked(struct blk *b)
{
	const uint8_t *d;

	if (b->ready)
		return b->ready > 0;
	b->ready = -1;					/* (failed, unless it becomes 1 below) */
	if (!strcmp(b->kind, "STIL")) {			/* kept compressed, decoded per use (still_planes) */
		b->data = (uint8_t *)b->src;
		b->size = b->stored;
	} else {
		b->data = malloc(b->raw + 4);		/* malloc: 8-byte aligned, the tables inside are 4-aligned */
		if (!b->data)
			return 0;
		if (b->lz) {
			if (lz4_decode(b->src, b->stored, b->data, b->raw) != (int)b->raw) {
				fprintf(stderr, "luxmenu: bad block %s\n", b->name);
				free(b->data);
				b->data = NULL;
				return 0;
			}
		} else {
			memcpy(b->data, b->src, b->raw);
		}
		b->size = b->raw;
	}
	d = b->data;
	ram += b->size;
	if (!strcmp(b->kind, "FONT")) {
		struct font *f = &fonts[b->slot];

		f->size = u16(d); f->asc = u16(d + 2); f->desc = u16(d + 4);
		f->nglyph = u16(d + 6); f->nkern = u16(d + 8);
		f->g = (const struct glyph *)(d + 12);
		f->kern = (const uint32_t *)(d + 12 + (size_t)f->nglyph * sizeof(struct glyph));
		f->bits = d + 12 + (size_t)f->nglyph * sizeof(struct glyph) + (size_t)f->nkern * 8;
	} else if (!strcmp(b->kind, "MASK")) {
		struct mask *m = &masks[b->slot];

		m->w = u16(d); m->h = u16(d + 2); m->ox = s16(d + 4); m->oy = s16(d + 6); m->a = d + 8;
	} else if (!strcmp(b->kind, "ARGB")) {
		struct sprite *s = &sprites[b->slot];

		s->w = u16(d); s->h = u16(d + 2); s->ox = s16(d + 4); s->oy = s16(d + 6); s->adv = s16(d + 8);
		s->px = (const uint32_t *)(d + 12);
	} else if (!strcmp(b->kind, "STIL")) {
		struct still *s = &stills[b->slot];

		s->z = b->data; s->zn = b->size; s->rawn = b->raw; s->lz = b->lz;
	} else if (!strcmp(b->kind, "PTCH")) {
		struct patch *t = &patches[b->slot];
		int w = u16(d), h = u16(d + 2);

		t->w = w; t->h = h; t->cx = s16(d + 4); t->cy = s16(d + 6);
		t->dy = (const int8_t *)(d + 8);
		t->du = t->dy + w * h;
		t->dv = t->du + (w / 2) * (h / 2);
	}
	__atomic_store_n(&b->ready, 1, __ATOMIC_RELEASE);
	return 1;
}

/* The rest is unpacked by a thread of normal priority: the boot intro runs SCHED_FIFO, so this
 * only gets the CPU while the intro waits for the next frame, and no frame waits for it. */
static void *unpacker(void *arg)
{
	int i;

	(void)arg;
	for (i = 0; i < nb; i++)
		prepare(&B[i]);
	return NULL;
}

void assets_background(void)
{
	pthread_attr_t at;
	struct sched_param sp = { .sched_priority = 0 };
	pthread_t th;

	pthread_attr_init(&at);
	pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&at, SCHED_OTHER);
	pthread_attr_setschedparam(&at, &sp);
	pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&th, &at, unpacker, NULL))
		unpacker(NULL);			/* (no threads: now, then) */
	pthread_attr_destroy(&at);
}

static int font_blk[24], mask_blk[200], sprite_blk[24], still_blk[24], patch_blk[8];

int assets_load(const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC), i;
	struct stat st;
	const uint8_t *file, *p;
	uint32_t n;

	if (fd < 0 || fstat(fd, &st) || st.st_size < 8) {
		if (fd >= 0) close(fd);
		return -1;
	}
	file = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (file != MAP_FAILED)			/* read ahead now, so no frame of the intro waits for it */
		madvise((void *)file, (size_t)st.st_size, MADV_WILLNEED);
	if (file == MAP_FAILED || memcmp(file, "LMD2", 4))
		return -1;
	n = file[4] | file[5] << 8 | file[6] << 16 | (uint32_t)file[7] << 24;
	if ((uint64_t)8 + (uint64_t)n * 44 > (uint64_t)st.st_size)
		return -1;
	p = file + 8;
	for (i = 0; i < (int)n && nb < MAXB; i++, p += 44) {
		struct blk *b = &B[nb];
		uint32_t off = p[28] | p[29] << 8 | p[30] << 16 | (uint32_t)p[31] << 24;

		memcpy(b->kind, p, 4); b->kind[4] = 0;
		memcpy(b->name, p + 4, 24); b->name[23] = 0;
		b->raw = p[32] | p[33] << 8 | p[34] << 16 | (uint32_t)p[35] << 24;
		b->stored = p[36] | p[37] << 8 | p[38] << 16 | (uint32_t)p[39] << 24;
		b->lz = (p[40] & 1) != 0;
		if (off > (uint32_t)st.st_size || b->stored > (uint32_t)st.st_size - off)
			return -1;
		b->src = file + off;
		b->ready = 0;
		if (!strcmp(b->kind, "FONT") && nfonts < 24) {
			snprintf(fonts[nfonts].name, sizeof(fonts[nfonts].name), "%s", b->name);
			b->slot = nfonts; font_blk[nfonts++] = nb;
		} else if (!strcmp(b->kind, "MASK") && nmasks < 200) {
			snprintf(mask_names[nmasks], 24, "%s", b->name);
			b->slot = nmasks; mask_blk[nmasks++] = nb;
		} else if (!strcmp(b->kind, "ARGB") && nsprites < 24) {
			snprintf(sprite_names[nsprites], 24, "%s", b->name);
			b->slot = nsprites; sprite_blk[nsprites++] = nb;
		} else if (!strcmp(b->kind, "STIL") && nstills < 24) {
			snprintf(stills[nstills].name, sizeof(stills[nstills].name), "%s", b->name);
			b->slot = nstills; still_blk[nstills++] = nb;
		} else if (!strcmp(b->kind, "PTCH") && npatches < 8) {
			snprintf(patch_names[npatches], 24, "%s", b->name);
			b->slot = npatches; patch_blk[npatches++] = nb;
		} else {
			continue;
		}
		nb++;
	}
	return nfonts ? 0 : -1;
}

const struct font *font_get(const char *name)
{
	int i;

	for (i = 0; i < nfonts; i++)
		if (!strcmp(fonts[i].name, name))
			return prepare(&B[font_blk[i]]) ? &fonts[i] : NULL;
	return NULL;
}

const struct mask *mask_get(const char *name)
{
	int i;

	for (i = 0; i < nmasks; i++)
		if (!strcmp(mask_names[i], name))
			return prepare(&B[mask_blk[i]]) ? &masks[i] : NULL;
	return NULL;
}

const struct sprite *sprite_get(const char *name)
{
	int i;

	for (i = 0; i < nsprites; i++)
		if (!strcmp(sprite_names[i], name))
			return prepare(&B[sprite_blk[i]]) ? &sprites[i] : NULL;
	return NULL;
}

const struct still *still_get(const char *name)
{
	int i;

	for (i = 0; i < nstills; i++)
		if (!strcmp(stills[i].name, name))
			return prepare(&B[still_blk[i]]) ? &stills[i] : NULL;
	return NULL;
}

/* icons are masks named like mkassets.py's icon_key(): "name@scale/stroke" with %g numbers */
static void g10(char *o, size_t cap, int v10)
{
	if (v10 % 10)
		snprintf(o, cap, "%d.%d", v10 / 10, v10 % 10);
	else
		snprintf(o, cap, "%d", v10 / 10);
}

const struct mask *icon_get(const char *name, int s10, int w10)
{
	char key[48], s[12], w[12];

	g10(s, sizeof(s), s10);
	g10(w, sizeof(w), w10);
	snprintf(key, sizeof(key), "%s@%s/%s", name, s, w);
	return mask_get(key);
}

const struct patch *patch_get(const char *name)
{
	int i;

	for (i = 0; i < npatches; i++)
		if (!strcmp(patch_names[i], name))
			return prepare(&B[patch_blk[i]]) ? &patches[i] : NULL;
	return NULL;
}

size_t assets_ram(void) { return ram; }

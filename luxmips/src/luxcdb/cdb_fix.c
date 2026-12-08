/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: PNG reduction with libpng (row streaming, premultiplied box filter). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <png.h>
#include "cdb_fix.h"

#define MAX_INTERLACED (4u << 20)	/* bytes of RGBA an interlaced image may decode to (whole) */
#define CAP_MAX_SIDE 16384		/* larger images are left alone (cap256 needs nothing bigger) */
#define CAP_MAX_PIXELS (64ull << 20)	/* one image: 64 Mpx (8192 x 8192) */

struct memsrc {
	const unsigned char *p;
	size_t len, off;
};

static void mem_read(png_structp rp, png_bytep out, png_size_t n)
{
	struct memsrc *m = png_get_io_ptr(rp);

	if (n > m->len - m->off)
		png_error(rp, "truncated");
	memcpy(out, m->p + m->off, n);
	m->off += n;
}

static void quiet_warn(png_structp rp, png_const_charp msg)
{
	(void)rp; (void)msg;
}

static void fail_err(png_structp rp, png_const_charp msg)
{
	(void)msg;
	png_longjmp(rp, 1);
}

/* the reducer: f x f boxes of straight RGBA rows, averaged in premultiplied alpha */
struct box {
	int w, h, f, ow, oh;
	uint32_t *acc;	/* ow x 4: sum r*a, g*a, b*a, a */
	uint32_t *cnt;
	unsigned char *orow;	/* ow x 4 straight RGBA */
};

static int box_init(struct box *b, int w, int h, int f)
{
	b->w = w; b->h = h; b->f = f;
	b->ow = (w + f - 1) / f;
	b->oh = (h + f - 1) / f;
	b->acc = calloc((size_t)b->ow * 4, sizeof(uint32_t));
	b->cnt = calloc((size_t)b->ow, sizeof(uint32_t));
	b->orow = malloc((size_t)b->ow * 4);
	return b->acc && b->cnt && b->orow ? 0 : -1;
}

static void box_free(struct box *b)
{
	free(b->acc);
	free(b->cnt);
	free(b->orow);
}

static void box_add(struct box *b, const unsigned char *row)
{
	for (int x = 0; x < b->w; x++) {
		const unsigned char *p = row + 4 * x;
		uint32_t *a = b->acc + 4 * (x / b->f), al = p[3];

		a[0] += p[0] * al;
		a[1] += p[1] * al;
		a[2] += p[2] * al;
		a[3] += al;
		b->cnt[x / b->f]++;
	}
}

/* finish an output row: straight RGBA in b->orow */
static void box_emit(struct box *b)
{
	for (int x = 0; x < b->ow; x++) {
		uint32_t *a = b->acc + 4 * x, n = b->cnt[x] ? b->cnt[x] : 1, A = a[3];
		unsigned char *o = b->orow + 4 * x;

		o[3] = (unsigned char)((A + n / 2) / n);
		for (int c = 0; c < 3; c++)
			o[c] = A ? (unsigned char)((a[c] + A / 2) / A) : 0;
		a[0] = a[1] = a[2] = a[3] = 0;
		b->cnt[x] = 0;
	}
}

/* read a PNG (already opened in rp/ri) and call out() for each reduced row */
typedef int (*row_out_fn)(void *ctx, int y, const unsigned char *rgba, int w);

/* The buffers of one decode live in the caller's frame: png_error() longjmps out of
 * decode_reduced, and the caller's setjmp branch frees them (dec_free) */
struct dec {
	unsigned char *row, *full;
	png_bytep *rows;
	struct box b;
};

static void dec_free(struct dec *d)
{
	free(d->row);
	free(d->full);
	free(d->rows);
	box_free(&d->b);
	memset(d, 0, sizeof(*d));
}

/* stop (may be NULL): asked every 64 source rows; non-zero ends the decode with -1 */
static int decode_reduced(png_structp rp, png_infop ri, int f, row_out_fn out, void *ctx,
			  int (*stop)(void *), void *sctx, struct dec *d)
{
	png_uint_32 w = png_get_image_width(rp, ri), h = png_get_image_height(rp, ri);
	int interlaced = png_get_interlace_type(rp, ri) != PNG_INTERLACE_NONE, ct = png_get_color_type(rp, ri);
	int r = -1, oy = 0;

	if (ct == PNG_COLOR_TYPE_PALETTE)
		png_set_palette_to_rgb(rp);
	if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA)
		png_set_gray_to_rgb(rp);
	if (png_get_bit_depth(rp, ri) < 8)
		png_set_expand(rp);
	if (png_get_valid(rp, ri, PNG_INFO_tRNS))
		png_set_tRNS_to_alpha(rp);
	png_set_strip_16(rp);
	png_set_filler(rp, 0xFF, PNG_FILLER_AFTER);	/* no alpha channel: opaque */
	if (interlaced)
		png_set_interlace_handling(rp);
	png_read_update_info(rp, ri);
	if (png_get_rowbytes(rp, ri) != (size_t)w * 4)
		return -1;
	if (box_init(&d->b, (int)w, (int)h, f))
		goto out;
	if (interlaced) {
		/* 64-bit: on the 32-bit projector w * h * 4 wraps (32768 x 32768 is 2^32 = 0) */
		if ((uint64_t)w * h * 4 > MAX_INTERLACED)
			goto out;
		d->full = malloc((size_t)((uint64_t)w * h * 4));
		d->rows = malloc((size_t)h * sizeof(*d->rows));
		if (!d->full || !d->rows)
			goto out;
		for (png_uint_32 y = 0; y < h; y++)
			d->rows[y] = d->full + (size_t)y * w * 4;
		png_read_image(rp, d->rows);
	} else if (!(d->row = malloc((size_t)w * 4))) {
		goto out;
	}
	for (png_uint_32 y = 0; y < h; y++) {
		const unsigned char *src = d->full ? d->full + (size_t)y * w * 4 : d->row;

		if (stop && !(y & 63) && stop(sctx))
			goto out;
		if (!d->full)
			png_read_row(rp, d->row, NULL);
		box_add(&d->b, src);
		if ((int)(y + 1) % f == 0 || y + 1 == h) {
			box_emit(&d->b);
			if (out(ctx, oy++, d->b.orow, d->b.ow))
				goto out;
		}
	}
	r = 0;
out:
	dec_free(d);
	return r;
}

/* ---------------------------------------------------------------- thumbnails */
struct argb_ctx {
	uint32_t *px;
	int w;
};

static int argb_row(void *ctx, int y, const unsigned char *p, int w)
{
	struct argb_ctx *c = ctx;

	for (int x = 0; x < w; x++, p += 4) {
		uint32_t a = p[3];

		c->px[(size_t)y * (size_t)c->w + (size_t)x] = a << 24 | (p[0] * a + 127) / 255 << 16 |
							      (p[1] * a + 127) / 255 << 8 | (p[2] * a + 127) / 255;
	}
	return 0;
}

int cdb_png_argb(const void *data, size_t len, int maxw, int maxh, uint32_t **px, int *w, int *h)
{
	png_structp rp;
	png_infop ri;
	struct memsrc m = { data, len, 0 };
	struct argb_ctx c = { NULL, 0 };
	struct dec dec = { 0 };		/* freed after a longjmp too */
	uint32_t *volatile vpx = NULL;	/* what to free after a longjmp */
	volatile int r = -1;

	*px = NULL;
	if (len < 8 || png_sig_cmp(data, 0, 8))
		return -1;
	rp = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, fail_err, quiet_warn);
	ri = rp ? png_create_info_struct(rp) : NULL;
	if (!ri) {
		png_destroy_read_struct(&rp, NULL, NULL);
		return -1;
	}
	if (setjmp(png_jmpbuf(rp))) {
		free(vpx);
		dec_free(&dec);
		goto out;
	}
	png_set_read_fn(rp, &m, mem_read);
	png_set_user_limits(rp, 8192, 8192);
	png_read_info(rp, ri);
	{
		int iw = (int)png_get_image_width(rp, ri), ih = (int)png_get_image_height(rp, ri), f = 1;

		while (iw / f > maxw || ih / f > maxh)
			f *= 2;
		*w = (iw + f - 1) / f;
		*h = (ih + f - 1) / f;
		c.w = *w;
		c.px = malloc((size_t)*w * (size_t)*h * 4);
		vpx = c.px;
		if (!c.px || decode_reduced(rp, ri, f, argb_row, &c, NULL, NULL, &dec)) {
			free(c.px);
			vpx = NULL;
			goto out;
		}
	}
	*px = c.px;
	r = 0;
out:
	png_destroy_read_struct(&rp, &ri, NULL);
	return r;
}

/* ---------------------------------------------------------------- the image cap */
struct wr_ctx {
	png_structp wp;
};

static int write_row(void *ctx, int y, const unsigned char *p, int w)
{
	struct wr_ctx *c = ctx;

	(void)y; (void)w;
	png_write_row(c->wp, (png_const_bytep)p);
	return 0;
}

static int png_dims(int fd, unsigned *w, unsigned *h)
{
	unsigned char b[24];

	if (pread(fd, b, 24, 0) != 24 || png_sig_cmp(b, 0, 8) || memcmp(b + 12, "IHDR", 4))
		return -1;
	*w = (unsigned)b[16] << 24 | (unsigned)b[17] << 16 | (unsigned)b[18] << 8 | b[19];
	*h = (unsigned)b[20] << 24 | (unsigned)b[21] << 16 | (unsigned)b[22] << 8 | b[23];
	return 0;
}

int cdb_png_cap_file(int dirfd, const char *name, int cap, uint64_t *budget, int (*stop)(void *), void *sctx)
{
	int fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC), ofd = -1, f = 1;
	unsigned w0 = 0, h0 = 0;
	volatile unsigned w, h;	/* used after png's setjmp */
	char tmp[300];
	FILE *in = NULL, *outf = NULL;
	png_structp rp = NULL, wp = NULL;
	png_infop ri = NULL, wi = NULL;
	volatile int r = -1;
	struct wr_ctx wc;
	struct dec dec = { 0 };		/* freed after a longjmp too */

	if (fd < 0)
		return -1;
	if (png_dims(fd, &w0, &h0) || !w0 || !h0) {
		close(fd);
		return 0;	/* not a PNG we understand: left alone (Luanti will say so) */
	}
	w = w0;
	h = h0;
	if ((w > h ? w : h) <= (unsigned)cap) {
		close(fd);
		return 0;
	}
	if (h > w && h % w == 0 && h / w >= 2) {	/* vertical frame strip: by its width */
		while (w / (unsigned)f > (unsigned)cap)
			f *= 2;
		if (f == 1 || w % (unsigned)f) {
			close(fd);
			return 0;
		}
	} else {
		while ((w > h ? w : h) / (unsigned)f > (unsigned)cap)
			f *= 2;
	}
	/* the decode costs w x h pixels of CPU: one image and the whole install are bounded */
	if (w > CAP_MAX_SIDE || h > CAP_MAX_SIDE || (uint64_t)w * h > CAP_MAX_PIXELS ||
	    (budget && (uint64_t)w * h > *budget)) {
		close(fd);
		return -2;
	}
	if (budget)
		*budget -= (uint64_t)w * h;
	snprintf(tmp, sizeof(tmp), ".%.200s.cap.tmp", name);
	if (!(in = fdopen(fd, "rb"))) {
		close(fd);
		return -1;
	}
	ofd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (ofd < 0 || !(outf = fdopen(ofd, "wb")))
		goto out;
	ofd = -1;
	rp = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, fail_err, quiet_warn);
	ri = rp ? png_create_info_struct(rp) : NULL;
	wp = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, fail_err, quiet_warn);
	wi = wp ? png_create_info_struct(wp) : NULL;
	if (!ri || !wi)
		goto out;
	if (setjmp(png_jmpbuf(rp))) {
		dec_free(&dec);
		goto out;
	}
	if (setjmp(png_jmpbuf(wp))) {
		dec_free(&dec);
		goto out;
	}
	png_init_io(rp, in);
	png_set_user_limits(rp, CAP_MAX_SIDE, CAP_MAX_SIDE);
	png_read_info(rp, ri);
	png_init_io(wp, outf);
	png_set_compression_level(wp, 6);
	png_set_IHDR(wp, wi, (w + (unsigned)f - 1) / (unsigned)f, (h + (unsigned)f - 1) / (unsigned)f, 8,
		     PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(wp, wi);
	wc.wp = wp;
	if (png_get_image_width(rp, ri) != w || png_get_image_height(rp, ri) != h)
		goto out;
	if (decode_reduced(rp, ri, f, write_row, &wc, stop, sctx, &dec)) {
		if (stop && stop(sctx))
			r = -3;
		goto out;
	}
	png_write_end(wp, NULL);
	if (fflush(outf) || fclose(outf)) {
		outf = NULL;
		goto out;
	}
	outf = NULL;
	if (renameat(dirfd, tmp, dirfd, name))
		goto out;
	r = 1;
out:
	if (rp)
		png_destroy_read_struct(&rp, ri ? &ri : NULL, NULL);
	if (wp)
		png_destroy_write_struct(&wp, wi ? &wi : NULL);
	if (outf)
		fclose(outf);
	if (ofd >= 0)
		close(ofd);
	if (in)
		fclose(in);
	if (r != 1)
		unlinkat(dirfd, tmp, 0);
	return r;
}

static int match_nocap(const char *nocap, const char *rel)
{
	char pat[200];
	const char *p = nocap;

	while (p && *p) {
		const char *sp = strchr(p, ' ');
		size_t n = sp ? (size_t)(sp - p) : strlen(p);

		if (n && n < sizeof(pat)) {
			memcpy(pat, p, n);
			pat[n] = 0;
			if (!fnmatch(pat, rel, FNM_PATHNAME))
				return 1;
		}
		p = sp ? sp + 1 : NULL;
	}
	return 0;
}

struct cap_run {
	int cap;
	const char *nocap;
	struct cdb_fix_stats *st;
	uint64_t budget;
	int (*stop)(void *);
	void *sctx;
	int stopped;
};

static int cap_tree(int dirfd, const char *prefix, struct cap_run *cr, int depth)
{
	DIR *d;
	struct dirent *de;
	int dfd = dup(dirfd);

	if (depth > 20 || dfd < 0 || !(d = cdb_fdopendir(dfd))) {
		if (dfd >= 0)
			close(dfd);
		return depth > 20 ? 0 : -1;
	}
	while ((de = readdir(d))) {
		char rel[1100];
		struct stat s;
		size_t l = strlen(de->d_name);

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (cr->stopped || (cr->stop && cr->stop(cr->sctx))) {
			cr->stopped = 1;
			break;
		}
		snprintf(rel, sizeof(rel), "%s%s%s", prefix, prefix[0] ? "/" : "", de->d_name);
		if (fstatat(dirfd, de->d_name, &s, AT_SYMLINK_NOFOLLOW))
			continue;
		if (S_ISDIR(s.st_mode)) {
			int sub = openat(dirfd, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

			if (sub >= 0) {
				cap_tree(sub, rel, cr, depth + 1);
				close(sub);
			}
		} else if (S_ISREG(s.st_mode) && l > 4 && !strcasecmp(de->d_name + l - 4, ".png")) {
			struct cdb_fix_stats *st = cr->st;
			int r;

			st->seen++;
			if (cr->nocap && match_nocap(cr->nocap, rel)) {
				st->skipped++;
				continue;
			}
			r = cdb_png_cap_file(dirfd, de->d_name, cr->cap, &cr->budget, cr->stop, cr->sctx);
			if (r == -3) {
				cr->stopped = 1;
				break;
			}
			if (r == -2)
				st->too_big++;
			if (r == 1) {
				struct stat a;

				st->changed++;
				st->bytes_before += (uint64_t)s.st_size;
				if (!fstatat(dirfd, de->d_name, &a, AT_SYMLINK_NOFOLLOW))
					st->bytes_after += (uint64_t)a.st_size;
			} else if (r < 0) {
				st->skipped++;
			}
		}
	}
	closedir(d);
	return 0;
}

int cdb_fix_cap(int dirfd, int cap, const char *nocap, struct cdb_fix_stats *st, int (*stop)(void *), void *sctx,
		struct cdb_error *e)
{
	struct cap_run cr = { cap, nocap, st, CDB_FIX_BUDGET, stop, sctx, 0 };

	memset(st, 0, sizeof(*st));
#ifdef LUXCDB_TEST
	if (getenv("LUXCDB_FIX_BUDGET_MPX"))
		cr.budget = strtoull(getenv("LUXCDB_FIX_BUDGET_MPX"), NULL, 10) << 20;
#endif
	if (cap_tree(dirfd, "", &cr, 0))
		return cdb_fail(e, "io", "image cap");
	if (cr.stopped)
		return cdb_fail(e, "stopped", "stopped");
	return 0;
}

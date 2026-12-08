/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: install-time fixes (DESIGN-content.md 8.6) and PNG decoding for thumbnails.
 * Images are read row by row with libpng and reduced with a power-of-two box filter in
 * premultiplied alpha; an interlaced image is decoded whole only up to 4 MB (64-bit size checks: the
 * projector is 32-bit). The cap decodes at most 16384 px a side and 64 Mpx per image, and
 * CDB_FIX_BUDGET pixels per install; larger images are left as they are (counted in too_big). */
#ifndef CDB_FIX_H
#define CDB_FIX_H
#include <stddef.h>
#include <stdint.h>
#include "cdb_util.h"

/* PNG in memory -> premultiplied 0xAARRGGBB, reduced by 2^k until it fits maxw x maxh */
int cdb_png_argb(const void *data, size_t len, int maxw, int maxh, uint32_t **px, int *w, int *h);

/* Every PNG under dirfd whose larger side is above cap px is reduced (vertical frame strips by
 * their width). nocap: space-separated fnmatch patterns of relative paths left alone. */
struct cdb_fix_stats {
	unsigned seen, changed, skipped, too_big;
	uint64_t bytes_before, bytes_after;
};
#define CDB_FIX_BUDGET (256ull << 20)	/* pixels decoded per install (the 21-package corpus: 30 Mpx at most) */
/* stop (may be NULL) is asked between files and every 64 rows: then code "stopped" */
int cdb_fix_cap(int dirfd, int cap, const char *nocap, struct cdb_fix_stats *st, int (*stop)(void *), void *sctx,
		struct cdb_error *e);

/* one file: 1 changed, 0 left as it is, -1 error, -2 above the size limits or the budget (left as
 * it is; the budget is charged otherwise), -3 stopped. budget and stop may be NULL. */
int cdb_png_cap_file(int dirfd, const char *name, int cap, uint64_t *budget, int (*stop)(void *), void *sctx);

#endif

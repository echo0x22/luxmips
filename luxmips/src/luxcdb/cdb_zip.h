/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: a streaming zip reader for ContentDB packages (DESIGN-content.md 8.5).
 * The central directory is walked from the file with a 64 KiB buffer (memory does not grow with
 * the number of entries); zip64, multi-disk, encryption and methods other than store/deflate are
 * refused; names are checked component by component; entries are extracted with openat/mkdirat
 * from the stage directory's fd (O_EXCL|O_NOFOLLOW), so nothing can land outside it.
 * The same walker reads a central directory held in memory (preflight over HTTP Range). */
#ifndef CDB_ZIP_H
#define CDB_ZIP_H
#include <stdint.h>
#include "cdb_util.h"

#define ZIP_MAX_ENTRIES 65535u
#define ZIP_MAX_NAME 1024
#define ZIP_MAX_COMPONENT 255
#define ZIP_MAX_DEPTH 16
#define ZIP_MAX_NAMES (4u << 20)	/* all names together: bounds the install manifest (~names + 20 B/file) */
#define ZIP_TAIL (65536u + 22u)

struct zsrc {
	int fd;				/* the archive file, or -1 */
	const unsigned char *mem;	/* or bytes [mem_off, mem_off + mem_len) of it in memory */
	uint64_t mem_off;
	size_t mem_len;
	uint64_t size;			/* the whole archive's size */
};

enum { ZE_FILE, ZE_DIR, ZE_SKIP };
struct zentry {
	char name[ZIP_MAX_NAME + 1];	/* UTF-8, checked; a directory's trailing '/' removed */
	unsigned char raw[ZIP_MAX_NAME + 1];	/* the bytes as stored (for the local header check) */
	unsigned raw_len;
	unsigned method, flags;
	uint32_t crc;
	uint64_t csize, usize, loff;
	int kind;
	const char *why;		/* ZE_SKIP: "symlink", "device", ... */
};

struct zip {
	struct zsrc src;
	uint64_t cd_off, cd_size, eocd_off;
	unsigned entries;
};

struct zstats {
	unsigned entries, files, dirs, skipped, depth;
	uint64_t unpacked, packed, names;
	uint64_t lua_bytes, png_bytes, ogg_bytes, model_bytes;
	unsigned png_count, ogg_count, model_count;
};

/* Limits for extraction: total unpacked bytes (min(1 GiB, free - 256 MiB) is the caller's) */
struct zlimits {
	uint64_t max_total;
};

int zip_open(struct zip *z, const struct zsrc *src, struct cdb_error *e);
/* every central directory entry, checked; cb returns non-zero to stop (that value is returned) */
int zip_walk(struct zip *z, int (*cb)(void *ctx, const struct zentry *ze), void *ctx, struct cdb_error *e);
/* counts (preflight) and the limits that need no extraction: entries, ratio, total */
int zip_scan(struct zip *z, struct zstats *st, uint64_t max_total, struct cdb_error *e);

/* extraction progress: return non-zero to stop at the next file boundary (code "stopped") */
struct zip_progress {
	int (*cb)(void *ctx, uint64_t done, unsigned files);
	void *ctx;
};
struct wbw;
int zip_extract(struct zip *z, int stage_fd, const struct zlimits *lim, struct wbw *w,
		const struct zip_progress *pr, struct cdb_error *e);

/* Write-behind window (luxremote's upload pattern for many files): start writeback every 256 KiB,
 * wait for the oldest data once more than 4 MiB is unconfirmed, drop it from the page cache;
 * files stay open (at most 64) until their data is confirmed. */
struct wbw *wbw_new(void);
void wbw_wrote(struct wbw *w, int fd, uint64_t off, uint64_t n);	/* after each write */
int wbw_close(struct wbw *w, int fd);	/* the file is complete: closed now or later */
void wbw_flush(struct wbw *w);		/* wait for everything, close every file */
void wbw_free(struct wbw *w);

#endif

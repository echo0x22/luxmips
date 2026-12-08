/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: streaming zip reader and extractor (DESIGN-content.md 8.5). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include "cdb_zip.h"

#define SIG_EOCD 0x06054b50u
#define SIG_Z64LOC 0x07064b50u
#define SIG_CDH 0x02014b50u
#define SIG_LFH 0x04034b50u
#define CHUNK (64u * 1024u)

static unsigned le16(const unsigned char *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static uint32_t le32(const unsigned char *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int zread(const struct zsrc *s, uint64_t off, void *buf, size_t n)
{
	if (off > s->size || n > s->size - off)
		return -1;
	if (s->fd >= 0) {
		size_t got = 0;

		while (got < n) {
			ssize_t r = pread(s->fd, (char *)buf + got, n - got, (off_t)(off + got));

			if (r < 0 && errno == EINTR)
				continue;
			if (r <= 0)
				return -1;
			got += (size_t)r;
		}
		return 0;
	}
	if (!s->mem || off < s->mem_off || off - s->mem_off > s->mem_len || n > s->mem_len - (off - s->mem_off))
		return -1;
	memcpy(buf, s->mem + (off - s->mem_off), n);
	return 0;
}

static int zfail(struct cdb_error *e, const char *why)
{
	return cdb_fail(e, "zip", "%s", why);
}

int zip_open(struct zip *z, const struct zsrc *src, struct cdb_error *e)
{
	unsigned char *buf, b4[4];
	uint64_t tail;
	long i;
	int found = 0;

	memset(z, 0, sizeof(*z));
	z->src = *src;
	if (src->size < 22)
		return zfail(e, "too small");
	tail = src->size < ZIP_TAIL ? src->size : ZIP_TAIL;
	if (!(buf = malloc((size_t)tail)))
		return cdb_fail(e, "memory", "zip tail");
	if (zread(src, src->size - tail, buf, (size_t)tail)) {
		free(buf);
		return zfail(e, "cannot read the end of the archive");
	}
	for (i = (long)tail - 22; i >= 0; i--) {
		const unsigned char *p = buf + i;

		if (le32(p) != SIG_EOCD || (uint64_t)i + 22 + le16(p + 20) > tail)
			continue;
		if (le16(p + 4) || le16(p + 6) || le16(p + 8) != le16(p + 10)) {
			free(buf);
			return zfail(e, "multi-disk archive");
		}
		if (le16(p + 8) == 0xFFFF || le32(p + 12) == 0xFFFFFFFFu || le32(p + 16) == 0xFFFFFFFFu) {
			free(buf);
			return zfail(e, "zip64");
		}
		z->entries = le16(p + 10);
		z->cd_size = le32(p + 12);
		z->cd_off = le32(p + 16);
		z->eocd_off = src->size - tail + (uint64_t)i;
		found = 1;
		break;
	}
	free(buf);
	if (!found)
		return zfail(e, "no end of central directory");
	if (z->eocd_off >= 20 && !zread(src, z->eocd_off - 20, b4, 4) && le32(b4) == SIG_Z64LOC)
		return zfail(e, "zip64");
	if (z->cd_off > z->eocd_off || z->cd_size > z->eocd_off - z->cd_off || z->cd_off + z->cd_size != z->eocd_off)
		return zfail(e, "central directory outside the archive");
	if (z->entries > ZIP_MAX_ENTRIES)
		return zfail(e, "too many entries");
	return 0;
}

/* CP437 0x80..0xFF as Unicode (names without the UTF-8 flag) */
static const unsigned short cp437[128] = {
	0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
	0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
	0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
	0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
	0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
	0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
	0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
	0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

/* the stored name -> checked UTF-8 path; kind from the trailing '/'. 0 or an error text */
static const char *check_name(const unsigned char *raw, unsigned n, unsigned flags, char *out, int *is_dir)
{
	size_t o = 0;
	unsigned i, comp = 0, depth = 0;
	char *start;

	if (!n)
		return "empty name";
	for (i = 0; i < n; i++) {
		unsigned c = raw[i];

		if (c >= 0x80 && !(flags & 0x800)) {	/* CP437 */
			unsigned u = cp437[c - 0x80];

			if (o + 3 > ZIP_MAX_NAME)
				return "name too long";
			if (u < 0x800) {
				out[o++] = (char)(0xC0 | u >> 6);
				out[o++] = (char)(0x80 | (u & 63));
			} else {
				out[o++] = (char)(0xE0 | u >> 12);
				out[o++] = (char)(0x80 | ((u >> 6) & 63));
				out[o++] = (char)(0x80 | (u & 63));
			}
			continue;
		}
		if (c < 0x20 || c == 0x7F)
			return "control character in a name";
		if (c == '\\')
			return "backslash in a name";
		if (o + 1 > ZIP_MAX_NAME)
			return "name too long";
		out[o++] = (char)c;
	}
	out[o] = 0;
	if ((flags & 0x800) && !cdb_utf8_valid(out, o))
		return "invalid UTF-8 name";
	if (out[0] == '/')
		return "absolute path";
	*is_dir = out[o - 1] == '/';
	if (*is_dir)
		out[--o] = 0;
	if (!o)
		return "empty name";
	for (start = out;; ) {
		char *slash = strchr(start, '/');
		size_t cl = slash ? (size_t)(slash - start) : strlen(start);

		if (!cl)
			return "empty path component";
		if ((cl == 1 && start[0] == '.') || (cl == 2 && start[0] == '.' && start[1] == '.'))
			return "'.' or '..' in a path";
		if (cl > ZIP_MAX_COMPONENT)
			return "path component too long";
		if (++depth > ZIP_MAX_DEPTH)
			return "path too deep";
		comp++;
		if (!slash)
			break;
		start = slash + 1;
	}
	(void)comp;
	return NULL;
}

int zip_walk(struct zip *z, int (*cb)(void *ctx, const struct zentry *ze), void *ctx, struct cdb_error *e)
{
	unsigned char *buf = malloc(CHUNK);
	uint64_t pos = z->cd_off, end = z->cd_off + z->cd_size, win = 0;
	size_t have = 0;
	unsigned k;
	struct zentry *ze = malloc(sizeof(*ze));
	int r = 0;

	if (!buf || !ze) {
		free(buf);
		free(ze);
		return cdb_fail(e, "memory", "zip walk");
	}
	for (k = 0; k < z->entries; k++) {
		const unsigned char *p;
		unsigned nlen, xlen, clen, made_by, os;
		uint32_t ext;
		int is_dir = 0;
		const char *why;

		/* the window must hold the fixed part and the name (<= 46 + 65535 bytes would not fit;
		 * names above ZIP_MAX_NAME are refused before that) */
		if (pos < win || pos + 46 > win + have) {
			size_t want = end - pos < CHUNK ? (size_t)(end - pos) : CHUNK;

			if (end - pos < 46 || zread(&z->src, pos, buf, want)) {
				r = zfail(e, "central directory truncated");
				goto out;
			}
			win = pos;
			have = want;
		}
		p = buf + (pos - win);
		if (le32(p) != SIG_CDH) {
			r = zfail(e, "bad central directory entry");
			goto out;
		}
		nlen = le16(p + 28);
		xlen = le16(p + 30);
		clen = le16(p + 32);
		if (nlen > ZIP_MAX_NAME) {
			r = zfail(e, "name too long");
			goto out;
		}
		if (pos + 46 + nlen > win + have) {	/* refill so that the name is in the window */
			size_t want = end - pos < CHUNK ? (size_t)(end - pos) : CHUNK;

			if (end - pos < 46 + (uint64_t)nlen || zread(&z->src, pos, buf, want)) {
				r = zfail(e, "central directory truncated");
				goto out;
			}
			win = pos;
			have = want;
			p = buf;
		}
		memset(ze, 0, offsetof(struct zentry, raw));
		made_by = le16(p + 4);
		ze->flags = le16(p + 8);
		ze->method = le16(p + 10);
		ze->crc = le32(p + 16);
		ze->csize = le32(p + 20);
		ze->usize = le32(p + 24);
		ext = le32(p + 38);
		ze->loff = le32(p + 42);
		memcpy(ze->raw, p + 46, nlen);
		ze->raw[nlen] = 0;
		ze->raw_len = nlen;
		if (ze->csize == 0xFFFFFFFFu || ze->usize == 0xFFFFFFFFu || ze->loff == 0xFFFFFFFFu || le16(p + 34) == 0xFFFF) {
			r = zfail(e, "zip64");
			goto out;
		}
		if (le16(p + 34)) {
			r = zfail(e, "multi-disk archive");
			goto out;
		}
		if (ze->flags & 0x41) {
			r = zfail(e, "encrypted entry");
			goto out;
		}
		if ((why = check_name(ze->raw, nlen, ze->flags, ze->name, &is_dir))) {
			r = zfail(e, why);
			goto out;
		}
		os = made_by >> 8;
		ze->kind = is_dir ? ZE_DIR : ZE_FILE;
		if (os == 3) {	/* Unix: the mode is in the high 16 bits */
			unsigned mode = ext >> 16, type = mode & S_IFMT;

			if (type == S_IFLNK)
				ze->kind = ZE_SKIP, ze->why = "symlink";
			else if (type == S_IFDIR)
				ze->kind = ZE_DIR;
			else if (type && type != S_IFREG)
				ze->kind = ZE_SKIP, ze->why = "device or fifo";
		} else if (ext & 0x10) {
			ze->kind = ZE_DIR;
		}
		if (ze->kind != ZE_SKIP && ze->method != 0 && ze->method != 8) {
			r = cdb_fail(e, "zip", "compression method %u", ze->method);
			goto out;
		}
		if (ze->kind == ZE_FILE && ze->method == 0 && ze->csize != ze->usize) {
			r = zfail(e, "stored entry with two sizes");
			goto out;
		}
		if (ze->loff + 30 > z->cd_off || ze->csize > z->cd_off) {
			r = zfail(e, "entry outside the archive");
			goto out;
		}
		pos += 46 + (uint64_t)nlen + xlen + clen;
		if (pos > end) {
			r = zfail(e, "central directory truncated");
			goto out;
		}
		if ((r = cb(ctx, ze)))
			goto out;
	}
	if (pos != end)
		r = zfail(e, "central directory size does not match its entries");
out:
	free(buf);
	free(ze);
	return r;
}

/* ---------------------------------------------------------------- scan (limits, preflight counts) */
struct scan_ctx {
	struct zstats *st;
	uint64_t max_total;
	struct cdb_error *e;
};

static int has_ext(const char *name, const char *ext)
{
	size_t n = strlen(name), m = strlen(ext);

	return n > m && !strcasecmp(name + n - m, ext);
}

static int scan_cb(void *ctx, const struct zentry *ze)
{
	struct scan_ctx *c = ctx;
	struct zstats *st = c->st;
	unsigned depth = 1;

	st->entries++;
	for (const char *p = ze->name; *p; p++)
		depth += *p == '/';
	st->names += strlen(ze->name) + 1;
	if (st->names > ZIP_MAX_NAMES)
		return zfail(c->e, "names too long in total");
	if (depth > st->depth)
		st->depth = depth;
	if (ze->kind == ZE_SKIP) {
		st->skipped++;
		return 0;
	}
	if (ze->kind == ZE_DIR) {
		st->dirs++;
		return 0;
	}
	st->files++;
	if (ze->usize > 200 * ze->csize + (1u << 20))
		return zfail(c->e, "compression ratio too high");
	st->unpacked += ze->usize;
	st->packed += ze->csize;
	if (st->unpacked > c->max_total)
		return cdb_fail(c->e, "zip", "unpacked size above the limit (%llu MB)",
				(unsigned long long)(c->max_total >> 20));
	if (has_ext(ze->name, ".lua"))
		st->lua_bytes += ze->usize;
	else if (has_ext(ze->name, ".png"))
		st->png_bytes += ze->usize, st->png_count++;
	else if (has_ext(ze->name, ".ogg"))
		st->ogg_bytes += ze->usize, st->ogg_count++;
	else if (has_ext(ze->name, ".b3d") || has_ext(ze->name, ".obj") || has_ext(ze->name, ".x") ||
		 has_ext(ze->name, ".gltf") || has_ext(ze->name, ".glb"))
		st->model_bytes += ze->usize, st->model_count++;
	return 0;
}

int zip_scan(struct zip *z, struct zstats *st, uint64_t max_total, struct cdb_error *e)
{
	struct scan_ctx c = { st, max_total, e };

	memset(st, 0, sizeof(*st));
	return zip_walk(z, scan_cb, &c, e) ? -1 : 0;
}

/* ---------------------------------------------------------------- write-behind window */
#define WBW_FILES 64
#define WBW_START (256u * 1024u)
#define WBW_LIMIT (4u << 20)
struct wbw_file {
	int fd, closed;
	uint64_t confirmed, started, written;	/* offsets: on disk / writeback started / written */
};
struct wbw {
	struct wbw_file f[WBW_FILES];
	int n;
	uint64_t pending;	/* written but not confirmed, all files */
};

struct wbw *wbw_new(void)
{
	return calloc(1, sizeof(struct wbw));
}

static void wbw_wait(struct wbw *w, int i, int all)
{
	struct wbw_file *f = &w->f[i];
	uint64_t to = all ? f->written : f->started;

	if (to > f->confirmed) {
		sync_file_range(f->fd, (off_t)f->confirmed, (off_t)(to - f->confirmed),
				SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
		posix_fadvise(f->fd, (off_t)f->confirmed, (off_t)(to - f->confirmed), POSIX_FADV_DONTNEED);
		w->pending -= to - f->confirmed;
		f->confirmed = to;
	}
}

static void wbw_drop(struct wbw *w, int i)
{
	if (w->f[i].closed)	/* a file still being written belongs to its writer */
		close(w->f[i].fd);
	memmove(&w->f[i], &w->f[i + 1], (size_t)(w->n - i - 1) * sizeof(w->f[0]));
	w->n--;
}

/* wait for the oldest data until at most the limit is pending */
static void wbw_trim(struct wbw *w)
{
	int i = 0;

	while (w->pending > WBW_LIMIT && i < w->n) {
		wbw_wait(w, i, w->f[i].closed);
		if (w->f[i].closed && w->f[i].confirmed == w->f[i].written)
			wbw_drop(w, i);
		else
			i++;
	}
}

void wbw_wrote(struct wbw *w, int fd, uint64_t off, uint64_t n)
{
	struct wbw_file *f = NULL;

	if (!w)
		return;
	for (int i = 0; i < w->n; i++)
		if (w->f[i].fd == fd && !w->f[i].closed)
			f = &w->f[i];
	if (!f) {
		if (w->n == WBW_FILES) {	/* make room: the oldest closed file */
			for (int i = 0; i < w->n; i++)
				if (w->f[i].closed) {
					wbw_wait(w, i, 1);
					wbw_drop(w, i);
					break;
				}
			if (w->n == WBW_FILES)
				return;	/* 64 files open at once: not tracked */
		}
		f = &w->f[w->n++];
		*f = (struct wbw_file){ fd, 0, off, off, off };
	}
	if (off + n > f->written) {
		w->pending += off + n - (f->written > off ? f->written : off);
		f->written = off + n;
	}
	if (f->written - f->started >= WBW_START) {
		sync_file_range(fd, (off_t)f->started, (off_t)(f->written - f->started), SYNC_FILE_RANGE_WRITE);
		f->started = f->written;
	}
	wbw_trim(w);
}

int wbw_close(struct wbw *w, int fd)
{
	if (w)
		for (int i = 0; i < w->n; i++)
			if (w->f[i].fd == fd && !w->f[i].closed) {
				struct wbw_file *f = &w->f[i];

				if (f->written > f->started) {
					sync_file_range(fd, (off_t)f->started, 0, SYNC_FILE_RANGE_WRITE);
					f->started = f->written;
				}
				f->closed = 1;
				if (f->confirmed == f->written)
					wbw_drop(w, i);
				wbw_trim(w);
				return 0;
			}
	return close(fd);
}

void wbw_flush(struct wbw *w)
{
	if (!w)
		return;
	while (w->n) {
		wbw_wait(w, 0, 1);
		wbw_drop(w, 0);
	}
	w->pending = 0;
}

void wbw_free(struct wbw *w)
{
	if (w) {
		wbw_flush(w);
		free(w);
	}
}

/* ---------------------------------------------------------------- extraction */
struct x_ctx {
	struct zip *z;
	int stage;
	const struct zlimits *lim;
	struct wbw *w;
	const struct zip_progress *pr;
	struct cdb_error *e;
	unsigned char *in, *out;
	uint64_t total;
	unsigned files;
	char dir[ZIP_MAX_NAME + 1];	/* the parent directory last used, and its fd */
	int dir_fd;
};

/* open (creating) the directory path relative to the stage; -1 + error on a clash */
static int open_path(struct x_ctx *c, const char *path)
{
	char comp[ZIP_MAX_COMPONENT + 1];
	const char *p = path;
	int cur = dup(c->stage);

	while (cur >= 0 && *p) {
		const char *s = strchr(p, '/');
		size_t n = s ? (size_t)(s - p) : strlen(p);
		int next;

		memcpy(comp, p, n);
		comp[n] = 0;
		p += n + (s != NULL);
		next = openat(cur, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next < 0 && errno == ENOENT) {
			if (mkdirat(cur, comp, 0755) && errno != EEXIST) {
				close(cur);
				cdb_fail(c->e, errno == ENOSPC ? "space" : "io", "mkdir %s: %s", path, strerror(errno));
				return -1;
			}
			next = openat(cur, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		}
		close(cur);
		if (next < 0) {
			zfail(c->e, "a file and a directory with the same name");
			return -1;
		}
		cur = next;
	}
	return cur;
}

static int parent_fd(struct x_ctx *c, const char *name, const char **base)
{
	const char *slash = strrchr(name, '/');
	size_t n = slash ? (size_t)(slash - name) : 0;

	*base = slash ? slash + 1 : name;
	if (c->dir_fd >= 0 && strlen(c->dir) == n && !memcmp(c->dir, name, n))
		return c->dir_fd;
	if (c->dir_fd >= 0)
		close(c->dir_fd);
	c->dir_fd = -1;
	memcpy(c->dir, name, n);
	c->dir[n] = 0;
	c->dir_fd = open_path(c, c->dir);
	return c->dir_fd;
}

static int write_all(struct x_ctx *c, int fd, const unsigned char *b, size_t n, uint64_t off)
{
	size_t done = 0;

	while (done < n) {
		ssize_t w = write(fd, b + done, n - done);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return cdb_fail(c->e, w < 0 && errno == ENOSPC ? "space" : "io", "write: %s",
					w < 0 ? strerror(errno) : "short");
		done += (size_t)w;
	}
	wbw_wrote(c->w, fd, off, n);
	return 0;
}

static int extract_file(struct x_ctx *c, const struct zentry *ze)
{
	unsigned char lh[30];
	uint64_t data, left, outn = 0;
	const char *base;
	int dfd, fd, r = -1;
	uint32_t crc = (uint32_t)crc32(0L, Z_NULL, 0);
	z_stream zs;
	int zinit = 0;

	if (zread(&c->z->src, ze->loff, lh, 30) || le32(lh) != SIG_LFH)
		return zfail(c->e, "bad local header");
	if (le16(lh + 26) != ze->raw_len || le16(lh + 8) != ze->method)
		return zfail(c->e, "local header differs from the central directory");
	{
		unsigned char nm[ZIP_MAX_NAME];

		if (zread(&c->z->src, ze->loff + 30, nm, ze->raw_len) || memcmp(nm, ze->raw, ze->raw_len))
			return zfail(c->e, "local name differs from the central directory");
	}
	data = ze->loff + 30 + le16(lh + 26) + le16(lh + 28);
	if (data > c->z->cd_off || ze->csize > c->z->cd_off - data)
		return zfail(c->e, "entry data overlaps the central directory");
	if (c->total + ze->usize > c->lim->max_total)
		return zfail(c->e, "unpacked size above the limit");
	if ((dfd = parent_fd(c, ze->name, &base)) < 0)
		return -1;
	fd = openat(dfd, base, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) {
		if (errno == EEXIST)
			return zfail(c->e, "duplicate name");
		return cdb_fail(c->e, errno == ENOSPC ? "space" : "io", "create %s: %s", ze->name, strerror(errno));
	}
	left = ze->csize;
	if (ze->method == 8) {
		memset(&zs, 0, sizeof(zs));
		if (inflateInit2(&zs, -15) != Z_OK) {
			cdb_fail(c->e, "memory", "inflate");
			goto out;
		}
		zinit = 1;
	}
	for (;;) {
		size_t n = left < CHUNK ? (size_t)left : CHUNK;

		if (ze->method == 0) {
			if (!n)
				break;
			if (zread(&c->z->src, data, c->in, n)) {
				zfail(c->e, "entry data truncated");
				goto out;
			}
			crc = (uint32_t)crc32(crc, c->in, (uInt)n);
			if (write_all(c, fd, c->in, n, outn))
				goto out;
			outn += n;
			data += n;
			left -= n;
			continue;
		}
		if (zs.avail_in == 0) {
			if (!n) {	/* all of csize consumed and the stream has not ended */
				zfail(c->e, "deflate stream truncated");
				goto out;
			}
			if (zread(&c->z->src, data, c->in, n)) {
				zfail(c->e, "entry data truncated");
				goto out;
			}
			zs.next_in = c->in;
			zs.avail_in = (uInt)n;
			data += n;
			left -= n;
		}
		zs.next_out = c->out;
		zs.avail_out = CHUNK;
		{
			int zr = inflate(&zs, Z_NO_FLUSH);
			size_t got = CHUNK - zs.avail_out;

			if (zr != Z_OK && zr != Z_STREAM_END && zr != Z_BUF_ERROR) {
				zfail(c->e, "bad deflate data");
				goto out;
			}
			if (outn + got > ze->usize) {
				zfail(c->e, "entry larger than its stated size");
				goto out;
			}
			crc = (uint32_t)crc32(crc, c->out, (uInt)got);
			if (got && write_all(c, fd, c->out, got, outn))
				goto out;
			outn += got;
			if (zr == Z_STREAM_END)
				break;
		}
	}
	if (outn != ze->usize) {
		zfail(c->e, "entry size differs from the central directory");
		goto out;
	}
	if (crc != ze->crc) {
		zfail(c->e, "CRC mismatch");
		goto out;
	}
	c->total += outn;
	c->files++;
	r = 0;
out:
	if (zinit)
		inflateEnd(&zs);
	if (r)
		close(fd);
	else if (wbw_close(c->w, fd))
		r = cdb_fail(c->e, "io", "close: %s", strerror(errno));
	return r;
}

static int x_cb(void *ctx, const struct zentry *ze)
{
	struct x_ctx *c = ctx;

	if (ze->kind == ZE_SKIP) {
		cdb_log("zip: %s skipped (%s)", ze->name, ze->why);
		return 0;
	}
	if (ze->kind == ZE_DIR) {
		int fd = open_path(c, ze->name);

		if (fd < 0)
			return -1;
		close(fd);
		return 0;
	}
	if (ze->usize > 200 * ze->csize + (1u << 20))
		return zfail(c->e, "compression ratio too high");
	if (extract_file(c, ze))
		return -1;
	if (c->pr && c->pr->cb && c->pr->cb(c->pr->ctx, c->total, c->files))
		return cdb_fail(c->e, "stopped", "stopped");
	return 0;
}

int zip_extract(struct zip *z, int stage_fd, const struct zlimits *lim, struct wbw *w,
		const struct zip_progress *pr, struct cdb_error *e)
{
	struct x_ctx c = { .z = z, .stage = stage_fd, .lim = lim, .w = w, .pr = pr, .e = e, .dir_fd = -1 };
	int r;

	c.in = malloc(CHUNK);
	c.out = malloc(CHUNK);
	if (!c.in || !c.out) {
		free(c.in);
		free(c.out);
		return cdb_fail(e, "memory", "zip buffers");
	}
	r = zip_walk(z, x_cb, &c, e);
	if (c.dir_fd >= 0)
		close(c.dir_fd);
	free(c.in);
	free(c.out);
	return r ? -1 : 0;
}

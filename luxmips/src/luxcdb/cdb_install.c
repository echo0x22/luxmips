/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: the install pipeline (DESIGN-content.md 8.4), removal and recovery (8.7).
 * Invariant: games|mods|textures/<name> always holds a complete old tree or a complete new one;
 * everything else is in .luxcdb/{dl,stage,trash} and can be thrown away; the only durable intent
 * is .luxcdb/dirty. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>
#include "cdb_api.h"
#include "cdb_fix.h"
#include "cdb_install.h"
#include "cdb_world.h"
#include "cdb_zip.h"
#include "ltconf.h"
#include "luxcdb_proto.h"

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif
#ifndef RENAME_EXCHANGE
#define RENAME_EXCHANGE (1 << 1)
#endif
#define MIB (1024ULL * 1024ULL)
#ifdef LUXCDB_TEST	/* LUXCDB_RESERVE_MB: a small file system can reach ENOSPC inside the unpack */
#define RESERVE (getenv("LUXCDB_RESERVE_MB") ? (uint64_t)atoll(getenv("LUXCDB_RESERVE_MB")) * MIB : 256 * MIB)
#else
#define RESERVE (256 * MIB)
#endif
#define SYNC_WATCHDOG_MS 60000

void cdb_crash_point(const char *step)
{
#ifdef LUXCDB_TEST
	const char *c = getenv("LUXCDB_CRASH_AT");

	if (c && !strcmp(c, step)) {
		fprintf(stderr, "luxcdb: crash point %s\n", step);
		_exit(99);
	}
#else
	(void)step;
#endif
}

/* a name in the trash nobody else uses */
static void trash_name(char *out, size_t cap, const char *dir, const char *name, const char *what)
{
	static unsigned seq;

	snprintf(out, cap, "%s-%s%s%s-%lld-%d-%u", dir, name, what[0] ? "-" : "", what, (long long)time(NULL),
		 (int)getpid(), __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED));
}

static int renameat2_(int a, const char *an, int b, const char *bn, unsigned flags)
{
	return (int)syscall(SYS_renameat2, a, an, b, bn, flags);
}

static void phase(const struct cdb_ictx *ic, const char *ph, const char *paused, uint64_t done, uint64_t total,
		  unsigned files)
{
	if (ic && ic->phase)
		ic->phase(ic->ctx, ph, paused, done, total, files);
}

static int stopped(const struct cdb_ictx *ic)
{
	return ic && ic->stop && ic->stop(ic->ctx);
}

/* ---------------------------------------------------------------- syncfs with a watchdog */
static int sync_with_watchdog(int fd)
{
	pid_t pid = fork();
	uint64_t t0 = cdb_now_ms();

	if (pid < 0)
		return syncfs(fd) ? -1 : 0;
	if (!pid) {
		_exit(syncfs(fd) ? 1 : 0);
	}
	while (cdb_now_ms() - t0 < SYNC_WATCHDOG_MS) {
		int st;
		pid_t w = waitpid(pid, &st, WNOHANG);

		if (w == pid)
			return WIFEXITED(st) && !WEXITSTATUS(st) ? 0 : -1;
		usleep(100000);
	}
	cdb_log("writing to the USB stick is slow: syncfs still running after 60 s (pid %d)", (int)pid);
	return -1;	/* the child is reaped later (serve's waitpid(-1)) */
}

/* ---------------------------------------------------------------- dirty list */
/* One line per install not yet confirmed on the stick: "<dir>/<name>\t<key>\t<release>" (older
 * builds wrote "<dir>/<name>" alone). Recovery verifies only a tree that carries that key and
 * release in its manifest (DESIGN-content.md 8.7). With key NULL, add=0 drops every line of target. */
static int dirty_edit(const char *target, const char *key, long release, int add)
{
	int fd = cdb_user_dir(".luxcdb"), r;
	char *buf, *out, *save = NULL, *line, mine[300];
	size_t o = 0, cap, tl = strlen(target);

	if (fd < 0)
		return -1;
	if (key)
		snprintf(mine, sizeof(mine), "%s\t%s\t%ld", target, key, release);
	else
		cdb_strlcpy(mine, target, sizeof(mine));
	buf = cdb_read_at(fd, "dirty", 64 * 1024, NULL);
	cap = (buf ? strlen(buf) : 0) + strlen(mine) + 2;
	if (!(out = malloc(cap))) {
		free(buf);
		close(fd);
		return -1;
	}
	for (line = buf ? strtok_r(buf, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
		int same = key ? !strcmp(line, mine) : !strncmp(line, target, tl) && (!line[tl] || line[tl] == '\t');

		if (!same)
			o += (size_t)snprintf(out + o, cap - o, "%s\n", line);
	}
	if (add)
		o += (size_t)snprintf(out + o, cap - o, "%s\n", mine);
	r = cdb_write_at(fd, "dirty", out, o, 0);
	free(out);
	free(buf);
	close(fd);
	return r;
}

/* ---------------------------------------------------------------- manifest */
/* CRC-32 of a whole file read through buf (64 KiB), then dropped from the page cache; 0 or -1 */
static int crc_file(int fd, unsigned char *buf, uLong *crc)
{
	ssize_t r;

	*crc = crc32(0L, Z_NULL, 0);
	while ((r = read(fd, buf, 65536)) > 0)
		*crc = crc32(*crc, buf, (uInt)r);
	posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
	return r < 0 ? -1 : 0;
}

struct mf {
	FILE *o;
	unsigned files;
	uint64_t bytes;
	unsigned char *buf;
};

static int mf_walk(struct mf *m, int dfd, const char *prefix, int depth)
{
	DIR *d;
	struct dirent *de;
	int dd = dup(dfd);

	if (depth > 20 || dd < 0 || !(d = cdb_fdopendir(dd))) {
		if (dd >= 0)
			close(dd);
		return -1;
	}
	while ((de = readdir(d))) {
		char rel[1100];
		struct stat st;

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..") ||
		    (!depth && !strncmp(de->d_name, ".luxcdb.manifest", 16)))	/* the manifest and its .tmp */
			continue;
		snprintf(rel, sizeof(rel), "%s%s%s", prefix, prefix[0] ? "/" : "", de->d_name);
		if (fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW))
			continue;
		if (S_ISDIR(st.st_mode)) {
			int sub = openat(dfd, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

			if (sub < 0 || mf_walk(m, sub, rel, depth + 1)) {
				if (sub >= 0)
					close(sub);
				closedir(d);
				return -1;
			}
			close(sub);
		} else if (S_ISREG(st.st_mode)) {
			int fd = openat(dfd, de->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC), r;
			uLong crc;

			if (fd < 0) {
				closedir(d);
				return -1;
			}
			r = crc_file(fd, m->buf, &crc);
			close(fd);
			if (r) {
				closedir(d);
				return -1;
			}
			fprintf(m->o, "f %lld %08lx %s\n", (long long)st.st_size, (unsigned long)crc, rel);
			m->files++;
			m->bytes += (uint64_t)st.st_size;
		}
	}
	closedir(d);
	return 0;
}

/* streamed to .luxcdb.manifest.tmp and renamed: memory stays constant whatever the tree */
#define MF_TMP ".luxcdb.manifest.tmp"
static int write_manifest(int base_fd, const char *key, long release, const char *sha, const char *fixes,
			  unsigned *files)
{
	struct mf m = { 0 };
	char *obuf = malloc(32768);
	int fd = openat(base_fd, MF_TMP, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644), r = -1;

	m.buf = malloc(65536);
	if (fd >= 0 && !(m.o = fdopen(fd, "w")))
		close(fd);
	if (!m.o || !m.buf || !obuf)
		goto out;
	setvbuf(m.o, obuf, _IOFBF, 32768);
	fprintf(m.o, "key=%s\nrelease=%ld\nsha256=%s\ninstalled=%lld\nfixes=%s\nluxcdb=%s\n", key, release, sha,
		(long long)time(NULL), fixes, LUXCDB_VERSION);
	r = mf_walk(&m, base_fd, "", 0);
	if (fflush(m.o) || ferror(m.o))
		r = -1;
out:
	if (m.o && fclose(m.o))
		r = -1;
	free(obuf);
	free(m.buf);
	if (!r && renameat(base_fd, MF_TMP, base_fd, ".luxcdb.manifest"))
		r = -1;
	if (r)
		unlinkat(base_fd, MF_TMP, 0);
	if (files)
		*files = m.files;
	return r;
}

/* the manifest, read line by line (no size cap: the writer streams it too) */
int cdb_verify_tree(int base_fd, const char *want_key, long want_release, char *why, size_t cap)
{
	int mfd = openat(base_fd, ".luxcdb.manifest", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	FILE *in = mfd >= 0 ? fdopen(mfd, "r") : NULL;
	unsigned char *buf = malloc(65536);
	char *line = NULL, key[160] = "";
	size_t lcap = 0;
	ssize_t ll;
	long release = -1;
	int bad = 0, files = 0, head = 1;

	if (!in && mfd >= 0)
		close(mfd);
	if (!in || !buf) {
		snprintf(why, cap, "no manifest");
		if (in)
			fclose(in);
		free(buf);
		return -2;
	}
	while (!bad && (ll = getline(&line, &lcap, in)) > 0) {
		long long size;
		unsigned long want;
		int pos = 0, pfd, fd;
		const char *path, *slash;
		struct stat st;

		if (line[ll - 1] == '\n')
			line[--ll] = 0;
		if (head && !strncmp(line, "key=", 4))
			cdb_strlcpy(key, line + 4, sizeof(key));
		else if (head && !strncmp(line, "release=", 8))
			release = atol(line + 8);
		if (line[0] != 'f' || sscanf(line, "f %lld %lx %n", &size, &want, &pos) != 2 || !pos)
			continue;
		if (head) {	/* the header is over: is this the tree the caller expects? */
			head = 0;
			if (want_key && (strcmp(key, want_key) || release != want_release)) {
				snprintf(why, cap, "manifest of %.80s release %ld", key[0] ? key : "?", release);
				fclose(in);
				free(line);
				free(buf);
				return -3;
			}
		}
		path = line + pos;
		files++;
		slash = strrchr(path, '/');
		if (slash) {
			char dir[1100];

			snprintf(dir, sizeof(dir), "%.*s", (int)(slash - path), path);
			pfd = cdb_dir_at(base_fd, dir, 0);
		} else {
			pfd = dup(base_fd);
		}
		fd = pfd >= 0 ? openat(pfd, slash ? slash + 1 : path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
		if (pfd >= 0)
			close(pfd);
		if (fd < 0 || fstat(fd, &st) || st.st_size != size) {
			snprintf(why, cap, "%.150s missing or wrong size", path);
			bad = 1;
		} else {
			uLong crc;

			if (crc_file(fd, buf, &crc) || crc != want) {
				snprintf(why, cap, "%.150s damaged", path);
				bad = 1;
			}
		}
		if (fd >= 0)
			close(fd);
	}
	if (!bad && ferror(in)) {
		snprintf(why, cap, "manifest unreadable");
		fclose(in);
		free(line);
		free(buf);
		return -2;
	}
	fclose(in);
	free(line);
	free(buf);
	if (!bad && !files) {
		snprintf(why, cap, "empty manifest");
		return want_key && strcmp(key, want_key) ? -3 : -1;
	}
	return bad ? -1 : 0;
}

/* ---------------------------------------------------------------- base folder and type */
enum { T_NONE, T_MOD, T_MODPACK, T_GAME, T_TXP, T_INVALID };
static const char *const type_word[] = { "nothing", "mod", "modpack", "game", "texture pack", "unknown" };
static const char *const type_key[] = { "type.nothing", "type.mod", "type.modpack", "type.game", "type.texture_pack",
					"type.unknown" };
#define TYPE_TR(t) cdb_tr(type_key[t], type_word[t])	/* the word in the menu's language */

static int folder_type(int fd)	/* pkgmgr.get_folder_type */
{
	if (cdb_exists_at(fd, "init.lua") == 1) return T_MOD;
	if (cdb_exists_at(fd, "modpack.conf") == 1 || cdb_exists_at(fd, "modpack.txt") == 1) return T_MODPACK;
	if (cdb_exists_at(fd, "game.conf") == 1) return T_GAME;
	if (cdb_exists_at(fd, "texture_pack.conf") == 1) return T_TXP;
	return T_NONE;
}

/* pkgmgr.get_base_folder: the folder itself, or its single subfolder. base: "" or the subfolder */
static int base_folder(int xfd, char *base, size_t cap)
{
	int t = folder_type(xfd), n = 0, sfd;
	DIR *d;
	struct dirent *de;
	int dd;

	base[0] = 0;
	if (t)
		return t;
	if ((dd = dup(xfd)) < 0 || !(d = cdb_fdopendir(dd))) {
		if (dd >= 0)
			close(dd);
		return T_NONE;
	}
	while ((de = readdir(d))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (cdb_exists_at(xfd, de->d_name) == 2) {
			if (!n++)
				cdb_strlcpy(base, de->d_name, cap);
		}
	}
	closedir(d);
	if (n != 1) {
		base[0] = 0;
		return T_NONE;
	}
	sfd = openat(xfd, base, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	t = sfd >= 0 ? folder_type(sfd) : T_NONE;
	if (sfd >= 0)
		close(sfd);
	return t ? t : T_INVALID;
}

static int expected_type(const char *t)
{
	return !strcmp(t, "mod") ? T_MOD : !strcmp(t, "txp") ? T_TXP : T_GAME;
}

/* ---------------------------------------------------------------- download with resume */
struct dl {
	int fd;
	uint64_t off;
	struct cdb_sha256 sha;
	struct wbw *w;
	const struct cdb_ictx *ic;
	uint64_t total, last_report;
	struct cdb_error *e;
};

static int dl_data(void *ctx, const void *p, size_t n)
{
	struct dl *d = ctx;
	size_t done = 0;

	while (done < n) {
		ssize_t w = pwrite(d->fd, (const char *)p + done, n - done, (off_t)(d->off + done));

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			cdb_fail(d->e, w < 0 && errno == ENOSPC ? "space" : "io", "write: %s", w < 0 ? strerror(errno) : "short");
			return 1;
		}
		done += (size_t)w;
	}
	cdb_sha256_update(&d->sha, p, n);
	wbw_wrote(d->w, d->fd, d->off, n);
	d->off += n;
	cdb_crash_point("download");
	return 0;
}

static int dl_progress(void *ctx, uint64_t now)
{
	struct dl *d = ctx;

	(void)now;
	if (d->off - d->last_report >= 64 * 1024 || d->off == d->total) {
		d->last_report = d->off;
		phase(d->ic, "downloading", "", d->off, d->total, 0);
	}
	return stopped(d->ic);
}

static int hash_existing(struct dl *d, uint64_t have)
{
	unsigned char *buf = malloc(65536);
	uint64_t off = 0;

	if (!buf)
		return -1;
	while (off < have) {
		size_t n = have - off < 65536 ? (size_t)(have - off) : 65536;
		ssize_t r = pread(d->fd, buf, n, (off_t)off);

		if (r <= 0) {
			free(buf);
			return -1;
		}
		cdb_sha256_update(&d->sha, buf, (size_t)r);
		off += (uint64_t)r;
		if (!(off & (4 * MIB - 1)))
			posix_fadvise(d->fd, 0, (off_t)off, POSIX_FADV_DONTNEED);
	}
	free(buf);
	return 0;
}

static int sleep_unless_stopped(const struct cdb_ictx *ic, int s)
{
	for (int i = 0; i < s * 4 / cdb_backoff_div() + 1; i++) {
		if (stopped(ic))
			return 1;
		usleep(250000);
	}
	return 0;
}

/* The .rec file names the release that .zip.part and .zip belong to. Returns 0 or -1 (*e set). */
static int check_record(int dfd, const char *recn, const char *recbuf, const char *part, const char *zipn,
			struct cdb_error *e)
{
	char *old = cdb_read_at(dfd, recn, 4096, NULL);

	if (!old || strcmp(old, recbuf)) {	/* another record: what is there cannot be resumed */
		unlinkat(dfd, part, 0);
		unlinkat(dfd, zipn, 0);
		if (cdb_write_at(dfd, recn, recbuf, strlen(recbuf), 0)) {
			free(old);
			return cdb_fail(e, errno == ENOSPC ? "space" : "io", "cannot write the record");
		}
	}
	free(old);
	return 0;
}

/* Fetches the rest of the file into d (d->off up to size) with range requests. A server that
 * ignores the range makes it start again; net, stall and http errors are retried after 2, 8 and
 * 30 s, then the job pauses with the .part kept; stopped, space, io, tls, clock and 404 end it at
 * once. Returns 0 when the file is complete (still to be verified), -1 with *e set. */
static int fetch_rest(struct cdb_net *n, struct dl *d, const char *dlurl, const char *key, uint64_t size,
		      const struct cdb_ictx *ic, struct cdb_error *e)
{
	for (int tries = 0; d->off < size; ) {
		struct cdb_fetch f = { 0 };
		uint64_t before = d->off;

		f.url = dlurl;
		f.kind = NB_ZIP;
		f.range_from = d->off;
		f.size = size;
		f.on_data = dl_data;
		f.on_progress = dl_progress;
		f.ctx = d;
		phase(ic, "downloading", "", d->off, size, 0);
		memset(e, 0, sizeof(*e));
		if (!cdb_get(n, &f, e)) {	/* d->off moved on; the loop ends when complete */
			if (d->off == before && ++tries > 3) {
				cdb_fail(e, "net", "the server sends nothing");
				return -1;
			}
			continue;
		}
		free(f.body);
		if (!strcmp(e->code, "restart")) {	/* the server ignored the range: from the start */
			if (ftruncate(d->fd, 0))
				return -1;
			d->off = 0;
			cdb_sha256_init(&d->sha);
			if (++tries > 3)
				return -1;
			continue;
		}
		if (!strcmp(e->code, "416"))
			return 0;	/* the file is complete: verify */
		if (!strcmp(e->code, "stopped") || !strcmp(e->code, "space") || !strcmp(e->code, "io") ||
		    !strcmp(e->code, "tls") || !strcmp(e->code, "clock") || !strcmp(e->code, "404"))
			return -1;
		if (++tries > 3) {	/* net, stall, http: three tries, then paused (the .part stays) */
			char why[200];

			cdb_strlcpy(why, e->text, sizeof(why));
			cdb_fail(e, !strcmp(e->code, "http") ? "http" : "net", "download failed: %s", why);
			return -1;
		}
		cdb_log("%s: %s, resuming (try %d)", key, e->text, tries);
		cdb_net_close_idle(n);
		if (sleep_unless_stopped(ic, tries == 1 ? 2 : tries == 2 ? 8 : 30)) {
			cdb_fail(e, "stopped", "stopped");
			return -1;
		}
	}
	return 0;
}

/* returns 0 with the verified .zip in place, else -1 */
static int download(struct cdb_net *n, const char *key, const struct cdb_release *rec, int dfd, const char *base,
		    const struct cdb_ictx *ic, struct cdb_error *e)
{
	char part[260], zipn[260], recn[260], recbuf[700], dlurl[400], author[80], name[80];
	const char *slash = strchr(key, '/');
	struct dl d = { .fd = -1, .ic = ic, .total = rec->size, .e = e };
	int r = -1, fresh_retry = 0;
	struct stat st;

	snprintf(part, sizeof(part), "%s.zip.part", base);
	snprintf(zipn, sizeof(zipn), "%s.zip", base);
	snprintf(recn, sizeof(recn), "%s.rec", base);
	snprintf(author, sizeof(author), "%.*s", (int)(slash - key), key);
	cdb_strlcpy(name, slash + 1, sizeof(name));
	/* downloads count in ContentDB's statistics: through /download/?reason=, which redirects */
	snprintf(dlurl, sizeof(dlurl), "%s/packages/%s/%s/releases/%ld/download/?reason=new", cdb_api_base(), author, name,
		 rec->id);
	snprintf(recbuf, sizeof(recbuf), "key=%s\nrelease=%ld\nsize=%llu\nsha256=%s\nurl=%s\n", key, rec->id, rec->size,
		 rec->sha256, rec->url);
	if (check_record(dfd, recn, recbuf, part, zipn, e))
		return -1;
	if (!fstatat(dfd, zipn, &st, AT_SYMLINK_NOFOLLOW) && (uint64_t)st.st_size == rec->size) {
		int zfd = openat(dfd, zipn, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);	/* complete before: verify again */

		if (zfd >= 0) {
			renameat(dfd, zipn, dfd, part);
			close(zfd);
		}
	}
again:
	d.w = wbw_new();
	d.fd = openat(dfd, part, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (d.fd < 0 || fstat(d.fd, &st)) {
		cdb_fail(e, errno == ENOSPC ? "space" : "io", "cannot open the download: %s", strerror(errno));
		goto out;
	}
	d.off = (uint64_t)st.st_size;
	if (d.off > rec->size) {
		if (ftruncate(d.fd, 0)) {
			cdb_fail(e, "io", "truncate");
			goto out;
		}
		d.off = 0;
	}
	cdb_sha256_init(&d.sha);
	if (d.off) {
		phase(ic, "verifying", "", d.off, rec->size, 0);
		if (hash_existing(&d, d.off)) {
			cdb_fail(e, "io", "cannot read the partial download");
			goto out;
		}
		cdb_log("%s: resuming at %llu of %llu bytes", key, (unsigned long long)d.off, rec->size);
	}
	if (fetch_rest(n, &d, dlurl, key, rec->size, ic, e))
		goto out;
	wbw_flush(d.w);
	cdb_crash_point("verify");
	phase(ic, "verifying", "", d.off, rec->size, 0);
	{
		char hex[65];

		if (fstat(d.fd, &st) || (uint64_t)st.st_size != rec->size || cdb_sha256_hex(&d.sha, hex) || strcmp(hex, rec->sha256)) {
			cdb_log("%s: download damaged (size %lld, want %llu)", key, (long long)st.st_size, rec->size);
			close(d.fd);
			d.fd = -1;
			wbw_free(d.w);
			d.w = NULL;
			unlinkat(dfd, part, 0);
			if (!fresh_retry++) {	/* once more from scratch */
				memset(e, 0, sizeof(*e));
				goto again;
			}
			cdb_fail(e, "hash", "Download was damaged");
			goto out;
		}
	}
	if (renameat(dfd, part, dfd, zipn)) {
		cdb_fail(e, "io", "rename: %s", strerror(errno));
		goto out;
	}
	r = 0;
out:
	if (d.w)
		wbw_free(d.w);
	if (d.fd >= 0)
		close(d.fd);
	return r;
}

/* ---------------------------------------------------------------- metadata (contentdb.lua 92-132) */
static int write_metadata(int base_fd, int type, const char *key, long release, const char *title, const char *desc,
			  const char *aliases)
{
	const char *conf = type == T_GAME ? "game.conf" : type == T_MODPACK ? "modpack.conf" :
			   type == T_MOD ? "mod.conf" : "texture_pack.conf";
	const char *name = strchr(key, '/') + 1;
	char rel[24], author[80];
	struct ltconf *c = ltconf_read_at(base_fd, conf, NULL, NULL);
	int r;

	if (!c)
		return -1;
	snprintf(author, sizeof(author), "%.*s", (int)(strchr(key, '/') - key), key);
	if (!ltconf_get(c, "title") && title[0])
		ltconf_set(c, "title", title);
	if (type != T_GAME)
		ltconf_set(c, "name", name);
	if (!ltconf_get(c, "description") && desc[0])
		ltconf_set(c, "description", desc);
	ltconf_set(c, "author", author);
	snprintf(rel, sizeof(rel), "%ld", release);
	ltconf_set(c, "release", rel);
	if (type == T_GAME && aliases[0]) {	/* the last component of each alias that differs from the name */
		char out[400] = "", tmp[400], *save = NULL, *a;

		cdb_strlcpy(tmp, aliases, sizeof(tmp));
		for (a = strtok_r(tmp, ",", &save); a; a = strtok_r(NULL, ",", &save)) {
			const char *cut = strrchr(a, '/') ? strrchr(a, '/') + 1 : a;

			if (!strcmp(cut, name) || strlen(out) + strlen(cut) + 2 >= sizeof(out))
				continue;
			if (out[0])
				strcat(out, ",");
			strcat(out, cut);
		}
		ltconf_set(c, "aliases", out);
	}
	r = ltconf_write_at(c, base_fd, conf);
	ltconf_free(c);
	return r;
}

static void info_field(const char *key, const char *field, char *out, size_t cap)
{
	char kf[180], *buf, *save = NULL, *line;
	int fd = cdb_user_dir(LUXCDB_CACHE "/info");

	out[0] = 0;
	if (fd < 0)
		return;
	cdb_key_file(key, kf, sizeof(kf));
	strcat(kf, ".tsv");
	buf = cdb_read_at(fd, kf, 64 * 1024, NULL);
	close(fd);
	for (line = buf ? strtok_r(buf, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
		char *tab = strchr(line, '\t');

		if (tab && (size_t)(tab - line) == strlen(field) && !strncmp(line, field, strlen(field)))
			cdb_strlcpy(out, tab + 1, cap);
	}
	free(buf);
}

/* ---------------------------------------------------------------- install */
static int unpack_progress(void *ctx, uint64_t done, unsigned files)
{
	const struct cdb_ictx *ic = ctx;
	static uint64_t last;

	if (done - last >= 256 * 1024 || done < last) {
		last = done;
		phase(ic, "unpacking", "", done, 0, files);
	}
	cdb_crash_point("unpack");
	return stopped(ic);
}

static int has_word(const char *list, const char *w)
{
	size_t n = strlen(w);

	for (const char *p = list; p && *p; ) {
		while (*p == ' ' || *p == ',')
			p++;
		if (!strncmp(p, w, n) && (!p[n] || p[n] == ' ' || p[n] == ','))
			return 1;
		p += strcspn(p, " ,");
	}
	return 0;
}

static void nocap_list(const char *fixes, char *out, size_t cap)
{
	out[0] = 0;
	for (const char *p = fixes; p && *p; ) {
		size_t n;

		while (*p == ' ' || *p == ',')
			p++;
		n = strcspn(p, " ,");
		if (n > 6 && !strncmp(p, "nocap=", 6) && strlen(out) + n < cap) {
			if (out[0])
				strcat(out, " ");
			strncat(out, p + 6, n - 6);
		}
		p += n;
	}
}

/* What the package's metadata gets (title, short description, aliases) and the live release: from
 * the list (games.tsv, list.tsv) when it has the key, else from ContentDB's details. */
struct pkg_text {
	char title[200], desc[400], aliases[400];
	long live;
};

static int package_text(struct cdb_net *n, const char *key, const struct cdb_ictx *ic, struct pkg_text *t,
			struct cdb_error *e)
{
	if (cdb_list_lookup(key, t->title, sizeof(t->title), &t->live, t->aliases, sizeof(t->aliases))) {
		if (cdb_package_info(n, key, e, ic ? ic->stop : NULL, ic ? ic->ctx : NULL))
			return -1;
		info_field(key, "title", t->title, sizeof(t->title));
		info_field(key, "release", t->desc, sizeof(t->desc));
		t->live = atol(t->desc);
	}
	info_field(key, "short_description", t->desc, sizeof(t->desc));
	if (!t->desc[0]) {	/* the list's short description */
		char line[2048], *f[GT_NCOL + 1];
		int fd = cdb_user_dir(LUXCDB_CACHE);
		FILE *in = NULL;

		if (fd >= 0) {
			int gf = openat(fd, "games.tsv", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

			in = gf >= 0 ? fdopen(gf, "r") : NULL;
			if (!in && gf >= 0)
				close(gf);
			close(fd);
		}
		while (in && fgets(line, sizeof(line), in))
			if (line[0] != '#' && cdb_split_tabs(line, f, GT_NCOL) > GT_DESC && !strcmp(f[0], key)) {
				cdb_strlcpy(t->desc, f[GT_DESC], sizeof(t->desc));
				break;
			}
		if (in)
			fclose(in);
	}
	return 0;
}

/* the install-time fixes: the catalogue's, with cap256 added or dropped as the job asks */
static void job_fixes(const struct cat_row *row, const char *cap, char *fixes, size_t fcap)
{
	if (row && row->fixes[0])
		cdb_strlcpy(fixes, row->fixes, fcap);
	if (!strcmp(cap, "256") && !has_word(fixes, "cap256") && strlen(fixes) + 8 < fcap)
		strcat(fixes, fixes[0] ? " cap256" : "cap256");
	if (!strcmp(cap, "off")) {
		char *p = strstr(fixes, "cap256");

		if (p)
			memmove(p, p + 6, strlen(p + 6) + 1);
	}
}

/* admission: memory, then space for the zip, its unpacked tree and a reserve */
static int admit(const struct cdb_ictx *ic, const struct cat_row *row, const struct cdb_release *rec,
		 struct cdb_error *e)
{
	uint64_t unpacked, need;
	long long freeb;

	if (ic && ic->mem_wait && ic->mem_wait(ic->ctx))
		return cdb_fail(e, "memory", "Paused: memory is low");
	unpacked = row && cdb_tenths(row->unpacked) > 0 ? (uint64_t)cdb_tenths(row->unpacked) * MIB / 10 : 0;
	need = rec->size + (3 * rec->size > unpacked ? 3 * rec->size : unpacked) + RESERVE;
	freeb = cdb_free_bytes();
	if (freeb >= 0 && (uint64_t)freeb < need)
		return cdb_fail_user(e, "space", "err.space_needs", "Needs %llu MB, %lld MB free",
				     (unsigned long long)(need / MIB), freeb / (long long)MIB);
	return 0;
}

/* the central directory of the verified download: the exact unpacked size, space again. *zip_fd
 * (the caller closes it) stays open for the unpack. */
static int scan_download(int dl_fd, const char *base, int *zip_fd, struct zip *z, struct zstats *zs,
			 struct zlimits *lim, struct cdb_error *e)
{
	char zn[240];
	struct stat st;
	struct zsrc src;
	long long freeb;

	snprintf(zn, sizeof(zn), "%s.zip", base);
	*zip_fd = openat(dl_fd, zn, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (*zip_fd < 0 || fstat(*zip_fd, &st))
		return cdb_fail(e, "io", "cannot open the download");
	src = (struct zsrc){ .fd = *zip_fd, .size = (uint64_t)st.st_size };
	freeb = cdb_free_bytes();
	lim->max_total = 1ULL << 30;
	if (freeb >= 0 && (uint64_t)freeb < RESERVE + lim->max_total)
		lim->max_total = (uint64_t)freeb > RESERVE ? (uint64_t)freeb - RESERVE : 0;
	if (zip_open(z, &src, e) || zip_scan(z, zs, lim->max_total, e))
		return -1;
	if (freeb >= 0 && (uint64_t)freeb < zs->unpacked + RESERVE)
		return cdb_fail_user(e, "space", "err.space_needs", "Needs %llu MB, %lld MB free",
				     (unsigned long long)((zs->unpacked + RESERVE) / MIB), freeb / (long long)MIB);
	return 0;
}

/* the zip into the stage's empty folder x_fd, with progress */
static int unpack(struct zip *z, int x_fd, const struct zlimits *lim, const struct zstats *zs,
		  const struct cdb_ictx *ic, struct cdb_error *e)
{
	struct wbw *w = wbw_new();
	struct zip_progress pr = { unpack_progress, (void *)ic };
	int r = zip_extract(z, x_fd, lim, w, &pr, e);

	phase(ic, "unpacking", "", zs->unpacked, zs->unpacked, zs->files);
	wbw_free(w);
	return r ? -1 : 0;
}

/* the base folder (sub: "" or its single subfolder) and its type, as pkgmgr finds them; -1 when
 * that is not what the job installs */
static int check_type(int x_fd, int want, char *sub, size_t scap, struct cdb_error *e)
{
	int type = base_folder(x_fd, sub, scap);

	if (want == T_TXP) {
		if (type != T_NONE && type != T_INVALID && type != T_TXP)
			return cdb_fail_user(e, "type", "err.type_not_txp", "Not a texture pack (%s)", TYPE_TR(type));
		if (type == T_NONE)
			sub[0] = 0;
	} else if (type == T_NONE) {
		return cdb_fail_user(e, "type", "err.type_none", "Unable to find a valid mod, modpack, or game");
	} else if (type != want && !(type == T_MODPACK && want == T_MOD)) {
		return cdb_fail_user(e, "type", "err.type_wrong", "Not a %s (a %s)", TYPE_TR(want), TYPE_TR(type));
	}
	return type;
}

/* an installed folder of that name from another author is not replaced */
static int check_owner(int tgt_fd, const char *name, int want, const char *author, struct cdb_error *e)
{
	int ofd = openat(tgt_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct ltconf *oc = ofd >= 0 ? ltconf_read_at(ofd, want == T_GAME ? "game.conf" : "mod.conf", NULL, NULL) : NULL;
	const char *oa = oc ? ltconf_get(oc, "author") : NULL;
	int other = !oa || strcmp(oa, author);

	ltconf_free(oc);
	if (ofd >= 0)
		close(ofd);
	if (other)
		return cdb_fail_user(e, "exists", "err.exists", "A different %s named %s is installed", TYPE_TR(want), name);
	return 0;
}

/* the cap256 fix: PNGs reduced to 256 px (the fixes' nocap= patterns left alone) */
static int apply_cap256(int base_fd, const char *key, const char *fixes, const struct cdb_ictx *ic,
			struct cdb_error *e)
{
	struct cdb_fix_stats fs;
	char nocap[200];

	phase(ic, "fixing", "", 0, 0, 0);
	nocap_list(fixes, nocap, sizeof(nocap));
	if (cdb_fix_cap(base_fd, 256, nocap[0] ? nocap : NULL, &fs, ic ? ic->stop : NULL, ic ? ic->ctx : NULL, e))
		return -1;
	cdb_log("%s: images reduced to 256 px: %u of %u PNGs, %llu -> %llu KB%s", key, fs.changed, fs.seen,
		(unsigned long long)(fs.bytes_before >> 10), (unsigned long long)(fs.bytes_after >> 10),
		fs.too_big ? " (some too large to reduce: left as they are)" : "");
	if (fs.too_big)
		cdb_log("%s: %u PNGs above the size limits or the pixel budget", key, fs.too_big);
	return 0;
}

/* The new tree (from_fd, from) becomes tgt_fd/name, under the content lock (a running game keeps
 * its files). An old tree is exchanged with it atomically and goes to the trash. */
static int swap_in(int from_fd, const char *from, int tgt_fd, const char *target_dir, const char *name, int exists,
		   unsigned files, const struct cdb_ictx *ic, struct cdb_error *e)
{
	int lock;

	while ((lock = cdb_lock_content()) < 0) {
		phase(ic, "waiting", "busy", 0, 0, files);
		if (sleep_unless_stopped(ic, 2))
			return cdb_fail(e, "stopped", "stopped");
	}
	if (exists) {
		char tn[200];
		int trash = cdb_user_dir(".luxcdb/trash");

		if (renameat2_(from_fd, from, tgt_fd, name, RENAME_EXCHANGE)) {
			cdb_fail(e, "io", "cannot swap: %s", strerror(errno));
			cdb_unlock_content(lock);
			if (trash >= 0)
				close(trash);
			return -1;
		}
		cdb_crash_point("swap");
		trash_name(tn, sizeof(tn), target_dir, name, "old");
		if (trash < 0 || renameat(from_fd, from, trash, tn))
			cdb_log("old %s stays in the stage (removed with it)", name);
		if (trash >= 0)
			close(trash);
	} else if (renameat2_(from_fd, from, tgt_fd, name, RENAME_NOREPLACE)) {
		cdb_fail(e, errno == EEXIST || errno == ENOTEMPTY ? "exists" : "io", "cannot install: %s", strerror(errno));
		cdb_unlock_content(lock);
		return -1;
	} else {
		cdb_crash_point("swap");
	}
	cdb_unlock_content(lock);
	return 0;
}

int cdb_install(struct cdb_net *n, const struct cdb_job *j, const struct cdb_ictx *ic, struct cdb_error *e)
{
	struct cat cat = { 0 };
	const struct cat_row *row;
	struct cdb_release rec;
	struct cdb_installed inst = { 0 };
	struct pkg_text pt;
	char author[80], name[80], gid[80], kf[180], base[220], stage[120], sub[256], fixes[64] = "", target_dir[16],
		tg[200];
	long release = j->release;
	int dl_fd = -1, stage_fd = -1, x_fd = -1, base_fd = -1, tgt_fd = -1, zip_fd = -1, type, want, r = -1;
	int exists, synced = 0, xparent = -1;
	struct zip z;
	struct zstats zs;
	struct zlimits lim;
	unsigned files = 0;
	const char *slash = strchr(j->key, '/');

	if (!cdb_valid_key(j->key))
		return cdb_fail(e, "internal", "bad key");
	snprintf(author, sizeof(author), "%.*s", (int)(slash - j->key), j->key);
	cdb_strlcpy(name, slash + 1, sizeof(name));
	cdb_normalize_game_id(name, gid, sizeof(gid));
	want = expected_type(j->type[0] ? j->type : "game");
	cdb_strlcpy(target_dir, want == T_GAME ? "games" : want == T_TXP ? "textures" : "mods", sizeof(target_dir));
	phase(ic, "resolving", "", 0, 0, 0);
	cdb_catalog_load(&cat);
	row = cdb_catalog_find(&cat, j->key);
	if (package_text(n, j->key, ic, &pt, e))
		goto out;
	if (!release)
		release = row && row->release ? row->release : pt.live;
	if (release <= 0) {
		cdb_fail(e, "404", "no release known for %s", j->key);
		goto out;
	}
	if (row && !strcmp(row->cls, "X") && !has_word(row->fixes, "fix")) {
		cdb_fail(e, "broken", "Broken on this engine version");
		goto out;
	}
	if (row && !strcmp(row->cls, "C") && !j->unfit) {
		cdb_fail(e, "unfit", "Too big for this projector: confirm with a 2 s hold");
		goto out;
	}
	cdb_installed_scan(&inst);
	if (want == T_GAME && (cdb_installed_builtin(&inst, gid) || !strcmp(gid, "minetest") || !strcmp(gid, "minetest_lite"))) {
		cdb_fail(e, "conflict", "Already built in");
		goto out;
	}
	job_fixes(row, j->cap, fixes, sizeof(fixes));

	/* 1. release record */
	if (cdb_release_record(n, j->key, release, &rec, e, ic ? ic->stop : NULL, ic ? ic->ctx : NULL))
		goto out;
	cdb_crash_point("record");

	/* 2. admission: memory, then space for the zip, its unpacked tree and a reserve */
	if (admit(ic, row, &rec, e))
		goto out;

	/* 3, 4. download, verify */
	if ((dl_fd = cdb_user_dir(".luxcdb/dl")) < 0) {
		cdb_fail(e, "io", "download folder");
		goto out;
	}
	cdb_key_file(j->key, kf, sizeof(kf));
	snprintf(base, sizeof(base), "%s__%ld", kf, rec.id);
	if (download(n, j->key, &rec, dl_fd, base, ic, e))
		goto out;

	/* 5. the central directory: the exact unpacked size, space again */
	phase(ic, "unpacking", "", 0, 0, 0);
	if (scan_download(dl_fd, base, &zip_fd, &z, &zs, &lim, e))
		goto out;
	cdb_crash_point("scan");

	/* 6. unpack into a fresh stage */
	snprintf(stage, sizeof(stage), "%s", j->name[0] ? j->name : "cli");
	for (char *p = stage; *p; p++)
		if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_')
			*p = '_';
	if ((stage_fd = cdb_user_dir(".luxcdb/stage")) < 0) {
		cdb_fail(e, "io", "stage folder");
		goto out;
	}
	cdb_rmtree_at(stage_fd, stage, NULL);
	if (mkdirat(stage_fd, stage, 0755) || (x_fd = cdb_dir_at(stage_fd, stage, 0)) < 0 || mkdirat(x_fd, "x", 0755)) {
		cdb_fail(e, errno == ENOSPC ? "space" : "io", "cannot make the stage: %s", strerror(errno));
		goto out;
	}
	xparent = x_fd;
	x_fd = openat(xparent, "x", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (unpack(&z, x_fd, &lim, &zs, ic, e))
		goto out;
	posix_fadvise(zip_fd, 0, 0, POSIX_FADV_DONTNEED);
	cdb_crash_point("unpacked");

	/* 7. base folder and type, as pkgmgr does */
	if ((type = check_type(x_fd, want, sub, sizeof(sub), e)) < 0)
		goto out;
	base_fd = sub[0] ? openat(x_fd, sub, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : dup(x_fd);
	if (base_fd < 0) {
		cdb_fail(e, "io", "base folder");
		goto out;
	}
	if (want == T_MOD && !cdb_valid_name(name)) {
		cdb_fail_user(e, "type", "err.type_folder", "Install: Unable to find suitable folder name for %s", name);
		goto out;
	}

	/* 8. target */
	if ((tgt_fd = cdb_user_dir(target_dir)) < 0) {
		cdb_fail(e, "io", "%s folder", target_dir);
		goto out;
	}
	exists = cdb_exists_at(tgt_fd, name) == 2;
	if (exists && !j->replace && check_owner(tgt_fd, name, want, author, e))
		goto out;

	/* 9. fixes */
	if (has_word(fixes, "cap256") && apply_cap256(base_fd, j->key, fixes, ic, e))
		goto out;
	cdb_crash_point("fixes");

	/* 10. metadata, manifest */
	if (write_metadata(base_fd, type == T_NONE || type == T_INVALID ? T_TXP : type, j->key, rec.id, pt.title, pt.desc,
			   pt.aliases) ||
	    write_manifest(base_fd, j->key, rec.id, rec.sha256, fixes, &files)) {
		cdb_fail(e, errno == ENOSPC ? "space" : "io", "cannot write the metadata");
		goto out;
	}
	cdb_crash_point("manifest");

	/* 11. durability: one syncfs (watchdog), never per file */
	snprintf(tg, sizeof(tg), "%s/%s", target_dir, name);
	dirty_edit(tg, j->key, rec.id, 1);
	phase(ic, "syncing", "", 0, 0, files);
	synced = !sync_with_watchdog(base_fd);
	cdb_crash_point("sync");

	/* 12. swap, under the content lock (a running game keeps its files) */
	phase(ic, "installing", "", 0, 0, files);
	if (swap_in(sub[0] ? x_fd : xparent, sub[0] ? sub : "x", tgt_fd, target_dir, name, exists, files, ic, e))
		goto out;

	/* 13. finish */
	if (synced) {
		char zn[240];

		dirty_edit(tg, j->key, rec.id, 0);
		snprintf(zn, sizeof(zn), "%s.zip", base);
		unlinkat(dl_fd, zn, 0);
		snprintf(zn, sizeof(zn), "%s.rec", base);
		unlinkat(dl_fd, zn, 0);
	}
	cdb_crash_point("finish");
	cdb_log("%s release %ld installed: %u files, %llu MB unpacked%s", j->key, rec.id, files,
		(unsigned long long)(zs.unpacked / MIB), synced ? "" : " (not yet confirmed on the stick)");
	r = 0;
out:
	if (base_fd >= 0) close(base_fd);
	if (x_fd >= 0) close(x_fd);
	if (xparent >= 0) close(xparent);
	if (stage_fd >= 0) {
		cdb_rmtree_at(stage_fd, stage, NULL);
		close(stage_fd);
	}
	if (zip_fd >= 0) close(zip_fd);
	if (tgt_fd >= 0) close(tgt_fd);
	if (dl_fd >= 0) close(dl_fd);
	cdb_installed_free(&inst);
	cdb_catalog_free(&cat);
	{
		struct cdb_error se = { { 0 }, { 0 }, 0 };

		cdb_scan_write(&se);
	}
	return r;
}

/* ---------------------------------------------------------------- removal */
int cdb_remove(const char *target, const struct cdb_ictx *ic, struct cdb_error *e)
{
	char dir[16], name[80], tn[200];
	const char *slash = strchr(target, '/');
	int tfd = -1, trash = -1, lock = -1, r = -1;

	if (!slash || (size_t)(slash - target) >= sizeof(dir) || !cdb_valid_name(slash + 1))
		return cdb_fail(e, "internal", "bad target");
	snprintf(dir, sizeof(dir), "%.*s", (int)(slash - target), target);
	cdb_strlcpy(name, slash + 1, sizeof(name));
	if (strcmp(dir, "games") && strcmp(dir, "mods") && strcmp(dir, "textures"))
		return cdb_fail(e, "internal", "bad target");
	tfd = cdb_user_dir(dir);
	trash = cdb_user_dir(".luxcdb/trash");
	if (tfd < 0 || trash < 0 || cdb_exists_at(tfd, name) != 2) {
		cdb_fail(e, "404", "not installed");
		goto out;
	}
	while ((lock = cdb_lock_content()) < 0) {
		phase(ic, "waiting", "busy", 0, 0, 0);
		if (sleep_unless_stopped(ic, 2)) {
			cdb_fail(e, "stopped", "stopped");
			goto out;
		}
	}
	trash_name(tn, sizeof(tn), dir, name, "");
	if (renameat(tfd, name, trash, tn)) {
		cdb_fail(e, "io", "cannot remove: %s", strerror(errno));
		goto out;
	}
	cdb_unlock_content(lock);
	lock = -1;
	phase(ic, "installing", "", 0, 0, 0);
	cdb_rmtree_at(trash, tn, NULL);
	dirty_edit(target, NULL, 0, 0);
	r = 0;
out:
	cdb_unlock_content(lock);
	if (tfd >= 0) close(tfd);
	if (trash >= 0) close(trash);
	{
		struct cdb_error se = { { 0 }, { 0 }, 0 };

		cdb_scan_write(&se);
	}
	return r;
}

/* ---------------------------------------------------------------- recovery */
static void empty_dir(int dfd, void (*yield)(void))
{
	DIR *d;
	struct dirent *de;
	int dd = dup(dfd);

	if (dd < 0 || !(d = cdb_fdopendir(dd))) {
		if (dd >= 0)
			close(dd);
		return;
	}
	while ((de = readdir(d)))
		if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
			cdb_rmtree_at(dfd, de->d_name, yield);
	closedir(d);
}

void cdb_empty_trash(void (*yield)(void))
{
	int t = cdb_user_dir(".luxcdb/trash");

	if (t >= 0) {
		empty_dir(t, yield);
		close(t);
	}
}

int cdb_recover(struct cdb_error *e)
{
	int lfd = cdb_user_dir(".luxcdb"), sfd, dfd;
	char *dirty, *save = NULL, *line;

	if (lfd < 0)
		return cdb_fail(e, "io", ".luxcdb folder");
	/* 1. stage: disposable */
	if ((sfd = cdb_user_dir(".luxcdb/stage")) >= 0) {
		empty_dir(sfd, NULL);
		close(sfd);
	}
	/* 2. what was not confirmed on the stick: verify the tree that install left, and only that.
	 * A tree without a readable manifest (copied by hand), or with another install's manifest (the
	 * swap never happened), is not ours to judge: it stays where it is. */
	dirty = cdb_read_at(lfd, "dirty", 64 * 1024, NULL);
	for (line = dirty ? strtok_r(dirty, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
		char dir[16], why[200] = "", target[120], key[160] = "";
		const char *slash;
		long release = 0;
		int tfd, bfd, v;

		if (sscanf(line, "%119[^\t]\t%159[^\t]\t%ld", target, key, &release) < 1)
			continue;
		slash = strchr(target, '/');
		if (!slash || (size_t)(slash - target) >= sizeof(dir) || !cdb_valid_name(slash + 1))
			continue;
		snprintf(dir, sizeof(dir), "%.*s", (int)(slash - target), target);
		if ((tfd = cdb_user_dir(dir)) < 0)
			continue;
		bfd = openat(tfd, slash + 1, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		v = bfd < 0 ? 1 : cdb_verify_tree(bfd, key[0] ? key : NULL, release, why, sizeof(why));
		if (v == -1) {
			char tn[200], mkey[160] = "";
			char *mf = cdb_read_at(bfd, ".luxcdb.manifest", 4096, NULL);
			int trash = cdb_user_dir(".luxcdb/trash");

			if (mf && !strncmp(mf, "key=", 4))
				sscanf(mf + 4, "%159[^\n]", mkey);
			free(mf);
			cdb_log("recover: %s damaged (%s): moved to the trash", target, why);
			trash_name(tn, sizeof(tn), dir, slash + 1, "damaged");
			if (trash >= 0 && !renameat(tfd, slash + 1, trash, tn) && cdb_valid_key(mkey))
				cdb_mark_set(mkey, "broken", 1);
			if (trash >= 0)
				close(trash);
		} else if (v == -2 || v == -3) {
			cdb_log("recover: %s left as it is (%s)", target, why);
		} else if (!v) {
			cdb_log("recover: %s verified", target);
		}
		if (bfd >= 0)
			close(bfd);
		close(tfd);
	}
	free(dirty);
	/* 3. clear the list once the stick has it all */
	if (!sync_with_watchdog(lfd)) {
		if (cdb_exists_at(lfd, "dirty"))
			unlinkat(lfd, "dirty", 0);
	}
	/* 4. partial downloads older than 7 days go */
	if ((dfd = cdb_user_dir(".luxcdb/dl")) >= 0) {
		DIR *d;
		struct dirent *de;
		int dd = dup(dfd);

		if (dd >= 0 && (d = cdb_fdopendir(dd))) {
			time_t now = time(NULL);

			while ((de = readdir(d))) {
				struct stat st;
				size_t l = strlen(de->d_name);

				if (l > 9 && !strcmp(de->d_name + l - 9, ".zip.part") &&
				    !fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) && now - st.st_mtime > 7 * 86400) {
					char rec[300];

					unlinkat(dfd, de->d_name, 0);
					snprintf(rec, sizeof(rec), "%.*s.rec", (int)(l - 9), de->d_name);
					unlinkat(dfd, rec, 0);
				}
			}
			closedir(d);
		} else if (dd >= 0) {
			close(dd);
		}
		close(dfd);
	}
	close(lfd);
	return cdb_scan_write(e);
}

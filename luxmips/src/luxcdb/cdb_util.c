/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: paths, errors, files under fixed directory fds, strings. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "cdb_util.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"

struct cdb_paths P;
int cdb_verbose;

static void env_path(char *out, size_t cap, const char *env, const char *def)
{
	const char *v = getenv(env);

	cdb_strlcpy(out, v && v[0] == '/' ? v : def, cap);
}

void cdb_paths_init(void)
{
	char share[200];

	env_path(P.user, sizeof(P.user), "LUANTI_USER_PATH", "/root/.local/share/luxanti");
	env_path(P.run, sizeof(P.run), "LUXCDB_RUN", "/run/luxcdb");
	env_path(P.share, sizeof(P.share), "LUXCDB_SHARE", "/usr/share/luxcdb");
	env_path(share, sizeof(share), "LUXANTI_SHARE", "/usr/share/games/luxanti");
	snprintf(P.games_share, sizeof(P.games_share), "%s/games", share);
	env_path(P.front, sizeof(P.front), "LUXMENU_FRONT", "/run/luxmenu.front");
}

int cdb_fail(struct cdb_error *e, const char *code, const char *fmt, ...)
{
	va_list ap;

	if (!e)
		return -1;
	cdb_strlcpy(e->code, code, sizeof(e->code));
	va_start(ap, fmt);
	vsnprintf(e->text, sizeof(e->text), fmt, ap);
	va_end(ap);
	e->user = 0;
	return -1;
}

int cdb_fail_user(struct cdb_error *e, const char *code, const char *key, const char *en, ...)
{
	const char *fmt = cdb_tr(key, en);	/* luxi18n.py check: the same conversions in the same order */
	int conv = 0;
	va_list ap;

	if (!e)
		return -1;
	/* luxi18n.h gives right-to-left texts in visual order, and that reverses the order of two
	 * conversions: printf would put the arguments in each other's place. Such a text stays
	 * English until luxi18n.h keeps the argument order (positional conversions). */
	for (const char *s = fmt; (s = strchr(s, '%')); s += 2)
		conv += s[1] != '%';
	if (lx_rtl() && conv > 1)
		fmt = en;
	cdb_strlcpy(e->code, code, sizeof(e->code));
	va_start(ap, en);
	vsnprintf(e->text, sizeof(e->text), fmt, ap);
	va_end(ap);
	e->user = 1;
	return -1;
}

void cdb_lang_init(void)
{
	lx_i18n_open("luxcdb");
}

const char *cdb_tr(const char *key, const char *en)
{
	const char *t = LX(key);

	return t == key ? en : t;	/* LX() hands back the key itself when no catalog has it */
}

const char *cdb_note(const char *note)
{
	char key[64] = "note.";
	size_t n = 5;

	if (!note[0])
		return note;
	for (const char *s = note; *s; s++) {
		char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
		int alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');

		if (alnum) {
			if (n < sizeof(key) - 1)
				key[n++] = c;
		} else if (n > 5 && key[n - 1] != '_' && n < sizeof(key) - 1) {
			key[n++] = '_';
		}
	}
	while (n > 5 && key[n - 1] == '_')
		n--;
	if (n > 5 + 48)
		n = 5 + 48;			/* (a trailing "_" of the cut stays, as in lang/en.lang) */
	key[n] = 0;
	return cdb_tr(key, note);
}

uint64_t cdb_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

void cdb_log(const char *fmt, ...)
{
	char buf[600];
	va_list ap;
	time_t t = time(NULL);
	struct tm tm;
	int n;

	localtime_r(&t, &tm);
	n = snprintf(buf, sizeof(buf), "%02d:%02d:%02d luxcdb[%d]: ", tm.tm_hour, tm.tm_min, tm.tm_sec,
		     (int)getpid());
	va_start(ap, fmt);
	vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
	va_end(ap);
	fprintf(stderr, "%s\n", buf);
}

/* ---------------------------------------------------------------- directories and files */
int cdb_dir_at(int at, const char *rel, int create)
{
	char comp[256];
	int cur = openat(at, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	const char *p = rel;

	while (cur >= 0 && *p) {
		const char *e = strchr(p, '/');
		size_t n = e ? (size_t)(e - p) : strlen(p);
		int next;

		if (n >= sizeof(comp)) {
			close(cur);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(comp, p, n);
		comp[n] = 0;
		p += n + (e != NULL);
		if (!n || !strcmp(comp, "."))
			continue;
		if (!strcmp(comp, "..")) {
			close(cur);
			errno = EINVAL;
			return -1;
		}
		next = openat(cur, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (next < 0 && errno == ENOENT && create) {
			if (mkdirat(cur, comp, 0755) && errno != EEXIST) {
				close(cur);
				return -1;
			}
			next = openat(cur, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		}
		close(cur);
		cur = next;
	}
	return cur;
}

int cdb_user_dir(const char *rel)
{
	int root = open(P.user, O_RDONLY | O_DIRECTORY | O_CLOEXEC), fd;

	if (root < 0 && errno == ENOENT) {	/* first start: make the user path (mkdir -p) */
		char tmp[sizeof(P.user)];

		cdb_strlcpy(tmp, P.user, sizeof(tmp));
		for (char *s = tmp + 1; *s; s++)
			if (*s == '/') {
				*s = 0;
				mkdir(tmp, 0755);
				*s = '/';
			}
		mkdir(tmp, 0755);
		root = open(P.user, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	}
	if (root < 0)
		return -1;
	if (!rel || !*rel)
		return root;
	fd = cdb_dir_at(root, rel, 1);
	close(root);
	return fd;
}

char *cdb_read_at(int dirfd, const char *name, size_t cap, size_t *len)
{
	int fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	char *buf = NULL;
	size_t got = 0;

	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || (unsigned long long)st.st_size > cap)
		goto out;
	buf = malloc((size_t)st.st_size + 1);
	if (!buf)
		goto out;
	while (got < (size_t)st.st_size) {
		ssize_t r = read(fd, buf + got, (size_t)st.st_size - got);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		got += (size_t)r;
	}
	buf[got] = 0;
	if (len)
		*len = got;
out:
	close(fd);
	return buf;
}

int cdb_write_at(int dirfd, const char *name, const void *data, size_t len, int fsync_it)
{
	char tmp[300];
	const char *p = data;
	int fd;

	if (snprintf(tmp, sizeof(tmp), "%s.%d.tmp", name, (int)getpid()) >= (int)sizeof(tmp))
		return -1;
	fd = openat(dirfd, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0)
		return -1;
	while (len) {
		ssize_t w = write(fd, p, len);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0) {
			close(fd);
			unlinkat(dirfd, tmp, 0);
			return -1;
		}
		p += w;
		len -= (size_t)w;
	}
	if ((fsync_it && fsync(fd)) || close(fd) || renameat(dirfd, tmp, dirfd, name)) {
		unlinkat(dirfd, tmp, 0);
		return -1;
	}
	return 0;
}

DIR *cdb_fdopendir(int fd)
{
	DIR *d = fdopendir(fd);

	if (d)
		rewinddir(d);
	return d;
}

int cdb_exists_at(int dirfd, const char *name)
{
	struct stat st;

	if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW))
		return 0;
	return S_ISREG(st.st_mode) ? 1 : S_ISDIR(st.st_mode) ? 2 : 3;
}

static int rmtree_rec(int dirfd, const char *name, void (*yield)(void), unsigned *count, int depth)
{
	struct stat st;
	int fd, pass, more = 1, err = 0;

	if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW))
		return errno == ENOENT ? 0 : -1;
	if (yield && ++*count % 500 == 0)
		yield();
	if (!S_ISDIR(st.st_mode))
		return unlinkat(dirfd, name, 0) && errno != ENOENT ? -1 : 0;
	if (depth > 128)
		return -1;
	fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	for (pass = 0; more && pass < 8; pass++) {	/* removing while reading may skip entries */
		DIR *d;
		struct dirent *de;
		int dfd = dup(fd);

		if (dfd < 0 || !(d = cdb_fdopendir(dfd))) {
			if (dfd >= 0)
				close(dfd);
			err = -1;
			break;
		}
		rewinddir(d);
		more = 0;
		while ((de = readdir(d))) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
				continue;
			more = 1;
			if (rmtree_rec(fd, de->d_name, yield, count, depth + 1))
				err = -1;
		}
		closedir(d);
		if (err)
			break;
	}
	close(fd);
	if (err)
		return -1;
	return unlinkat(dirfd, name, AT_REMOVEDIR) && errno != ENOENT ? -1 : 0;
}

int cdb_rmtree_at(int dirfd, const char *name, void (*yield)(void))
{
	unsigned count = 0;

	return rmtree_rec(dirfd, name, yield, &count, 0);
}

/* ---------------------------------------------------------------- strings */
size_t cdb_strlcpy(char *dst, const char *src, size_t cap)
{
	size_t n = strlen(src);

	if (cap) {
		size_t m = n < cap - 1 ? n : cap - 1;

		memcpy(dst, src, m);
		dst[m] = 0;
	}
	return n;
}

/* length of the valid UTF-8 sequence at s (1..4), or 0 */
static int utf8_seq(const unsigned char *s, size_t n, unsigned *cp)
{
	unsigned c = s[0], v;
	int len, i;

	if (c < 0x80) {
		*cp = c;
		return 1;
	}
	if (c >= 0xC2 && c <= 0xDF)
		len = 2, v = c & 0x1F;
	else if (c >= 0xE0 && c <= 0xEF)
		len = 3, v = c & 0x0F;
	else if (c >= 0xF0 && c <= 0xF4)
		len = 4, v = c & 0x07;
	else
		return 0;
	if ((size_t)len > n)
		return 0;
	for (i = 1; i < len; i++) {
		if ((s[i] & 0xC0) != 0x80)
			return 0;
		v = v << 6 | (s[i] & 0x3F);
	}
	if ((len == 3 && (v < 0x800 || (v >= 0xD800 && v <= 0xDFFF))) || (len == 4 && (v < 0x10000 || v > 0x10FFFF)))
		return 0;
	*cp = v;
	return len;
}

int cdb_utf8_valid(const char *s, size_t n)
{
	const unsigned char *p = (const unsigned char *)s;
	unsigned cp;

	while (n) {
		int l = utf8_seq(p, n, &cp);

		if (!l)
			return 0;
		p += l;
		n -= (size_t)l;
	}
	return 1;
}

void cdb_sanitize(const char *in, size_t n, char *out, size_t cap)
{
	const unsigned char *p = (const unsigned char *)in;
	size_t o = 0;

	while (n) {
		unsigned cp;
		int l = utf8_seq(p, n, &cp);
		const char *rep = NULL;
		size_t rl;

		if (!l) {
			rep = "\xEF\xBF\xBD";
			l = 1;
		} else if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0) || cp == 0x2028 || cp == 0x2029) {
			rep = " ";
		}
		rl = rep ? strlen(rep) : (size_t)l;
		if (o + rl > cap)
			break;
		memcpy(out + o, rep ? (const void *)rep : (const void *)p, rl);
		o += rl;
		p += l;
		n -= (size_t)l;
	}
	out[o] = 0;
}

void cdb_tsv_put(FILE *o, const char *s, size_t cap, int last)
{
	char buf[1024];

	cdb_sanitize(s, strlen(s), buf, cap < sizeof(buf) - 1 ? cap : sizeof(buf) - 1);
	fputs(buf, o);
	fputc(last ? '\n' : '\t', o);
}

int cdb_valid_name(const char *name)
{
	size_t n = strlen(name);

	if (!n || n > 64)
		return 0;
	for (const char *p = name; *p; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_'))
			return 0;
	return 1;
}

int cdb_valid_key(const char *key)
{
	const char *slash = strchr(key, '/');
	size_t a;

	if (!slash || slash == key || *key == '.')
		return 0;
	a = (size_t)(slash - key);
	if (a > 64)
		return 0;
	for (const char *p = key; p < slash; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
		      *p == '_' || *p == '.' || *p == '-'))
			return 0;
	return cdb_valid_name(slash + 1);
}

void cdb_key_file(const char *key, char *out, size_t cap)
{
	const char *slash = strchr(key, '/');

	if (!slash) {
		cdb_strlcpy(out, key, cap);
		return;
	}
	snprintf(out, cap, "%.*s__%s", (int)(slash - key), key, slash + 1);
}

void cdb_normalize_game_id(const char *in, char *out, size_t cap)
{
	size_t n = strlen(in);

	cdb_strlcpy(out, in, cap);
	if (n > 5 && !strcmp(in + n - 5, "_game") && n - 5 < cap)
		out[n - 5] = 0;
}

int cdb_split_tabs(char *line, char **f, int max)
{
	int n = 0;
	char *p = line, *e;

	if ((e = strpbrk(p, "\r\n")))
		*e = 0;
	while (n < max) {
		f[n++] = p;
		if (!(e = strchr(p, '\t')))
			break;
		*e = 0;
		p = e + 1;
	}
	return n;
}

long long cdb_free_bytes(void)
{
	struct statvfs sv;

	if (statvfs(P.user, &sv))
		return -1;
	return (long long)sv.f_bavail * (long long)sv.f_frsize;
}

static int read_small(const char *path, char *buf, size_t cap)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t r;

	if (fd < 0)
		return -1;
	r = read(fd, buf, cap - 1);
	close(fd);
	if (r < 0)
		return -1;
	buf[r] = 0;
	return 0;
}

int cdb_meminfo(long *avail_kb, unsigned long long *pswpin)
{
	char buf[16384];	/* /proc/vmstat is ~6 KB on 7.4 */
	const char *p;
	const char *mi = getenv("LUXCDB_MEMINFO"), *vm = getenv("LUXCDB_VMSTAT");	/* tests */

	if (avail_kb) {
		*avail_kb = -1;
		if (read_small(mi ? mi : "/proc/meminfo", buf, sizeof(buf)))
			return -1;
		if ((p = strstr(buf, "MemAvailable:")))
			*avail_kb = strtol(p + 13, NULL, 10);
	}
	if (pswpin) {
		*pswpin = 0;
		if (!read_small(vm ? vm : "/proc/vmstat", buf, sizeof(buf)) && (p = strstr(buf, "pswpin ")))
			*pswpin = strtoull(p + 7, NULL, 10);
	}
	return 0;
}

// SPDX-License-Identifier: GPL-2.0-only
/* luxcopy: one copy or move in the background, for LuxMenu's Files screen.
 *
 *   luxcopy [--move] [--state FILE] SRC DST            a file or a whole directory; DST is the new
 *                                                      path, not the directory to put it in
 *   luxcopy [--state FILE] --mtp BUS:DEV HANDLE SIZE DST   a file from a phone (MTP)
 *
 * The menu used to copy inside its own main loop: the screen stood still for minutes behind
 * "Copying file…", and a film from a phone was copied twice (into a cache, then into place).
 * This program reports where it is in a small mapped state file (luxcopy_proto.h; default
 * /run/luxcopy.state) and takes two signals: SIGUSR1 pauses and goes on, SIGTERM cancels.
 *
 * A file is written as DST.part and renamed when complete; a cancelled or failed copy removes
 * the part, and a directory this run created. Data is pushed to the disk every 8 MiB, so the
 * progress shown is what has reached the stick, not what sits in the page cache (and the page
 * cache of a 76 MiB machine is not filled with a film). --move renames when it can and copies,
 * then deletes the source, when it cannot (another file system).
 *
 * From a phone the file is read in whole 2 MiB transactions (the phone needs ~9 ms for one of
 * any size), and a pause or a cancel takes effect between two of them: a transaction left
 * unfinished makes the phone refuse sessions until it is plugged in again, and its error
 * handling has reset the system stick on the same USB controller (docs/linux/FILES_MEDIA). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "luxcopy_proto.h"
#ifndef LUXCOPY_NO_MTP
#include "../luxmtp/mtp_stream.h"
#endif

#define CHUNK (64u << 10)
#define SYNC_EVERY (8u << 20)
#define MTP_BLOCK (2u << 20)
#define MAX_DEPTH 12

static struct luxcopy_state local_state, *st = &local_state;
static volatile sig_atomic_t want_pause, want_cancel;
static uint64_t rate_t0, rate_done0;
static int test_delay_ms;	/* LUXCOPY_TEST_DELAY_MS: a wait after every piece, so a test can catch a copy in flight */

static void on_pause(int sig) { (void)sig; want_pause = !want_pause; }
static void on_cancel(int sig) { (void)sig; want_cancel = 1; }

static uint64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* After every piece: count it, keep the rate, and wait here while paused. 0 = go on, -1 = cancelled. */
static int progress(uint64_t bytes)
{
	uint64_t t = now_ms();

	st->done += bytes;
	if (!rate_t0) { rate_t0 = t; rate_done0 = st->done - bytes; }
	if (t - rate_t0 >= 1000) {
		uint32_t now = (uint32_t)((st->done - rate_done0) * 1000u / (t - rate_t0));

		st->bps = st->bps ? (st->bps + now) / 2 : now;
		rate_t0 = t;
		rate_done0 = st->done;
	}
	if (test_delay_ms)
		usleep((useconds_t)test_delay_ms * 1000);
	while (want_pause && !want_cancel) {
		st->state = LUXCOPY_PAUSED;
		st->bps = 0;
		usleep(100000);
		rate_t0 = 0;
	}
	if (want_cancel)
		return -1;
	st->state = LUXCOPY_RUN;
	return 0;
}

static void set_name(const char *path)
{
	const char *base = strrchr(path, '/');

	snprintf(st->name, sizeof(st->name), "%s", base ? base + 1 : path);
}

static int write_all(int fd, const uint8_t *p, size_t n)
{
	while (n) {
		ssize_t w = write(fd, p, n);

		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) return -1;
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

/* 0 = copied, -1 = failed (errno), -2 = cancelled; the part file is gone unless it was copied. */
static int copy_file(const char *src, const char *dst, mode_t mode)
{
	static uint8_t buf[CHUNK];
	char part[PATH_MAX];
	int in, out, rc = 0;
	uint64_t unsynced = 0;
	ssize_t n;

	set_name(dst);
	if (snprintf(part, sizeof(part), "%s.part", dst) >= (int)sizeof(part)) { errno = ENAMETOOLONG; return -1; }
	if ((in = open(src, O_RDONLY | O_CLOEXEC)) < 0)
		return -1;
	if ((out = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode & 0777 ? mode & 0777 : 0644)) < 0) {
		int e = errno;

		close(in);
		errno = e;
		return -1;
	}
	while (!rc && (n = read(in, buf, sizeof(buf))) != 0) {
		if (n < 0) {
			if (errno == EINTR) continue;
			rc = -1;
		} else if (write_all(out, buf, (size_t)n) < 0) {
			rc = -1;
		} else {
			if ((unsynced += (uint64_t)n) >= SYNC_EVERY) { fdatasync(out); unsynced = 0; }
			if (progress((uint64_t)n) < 0) rc = -2;
		}
	}
	{
		int e = errno;

		close(in);
		if (!rc && fsync(out) < 0) { rc = -1; e = errno; }
		if (close(out) < 0 && !rc) { rc = -1; e = errno; }
		if (!rc && rename(part, dst) < 0) { rc = -1; e = errno; }
		if (rc) unlink(part);
		errno = e;
	}
	if (!rc) st->files_done++;
	return rc;
}

/* Size and number of the regular files under path (a file itself counts as one). */
static void measure(const char *path, int depth)
{
	struct stat s;

	if (depth > MAX_DEPTH || lstat(path, &s) < 0) return;
	if (S_ISREG(s.st_mode)) {
		st->total += (uint64_t)s.st_size;
		st->files_total++;
	} else if (S_ISDIR(s.st_mode)) {
		DIR *d = opendir(path);
		struct dirent *de;

		if (!d) return;
		while ((de = readdir(d))) {
			char sub[PATH_MAX];

			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
			if (snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name) < (int)sizeof(sub))
				measure(sub, depth + 1);
		}
		closedir(d);
	}
}

static int copy_tree(const char *src, const char *dst, int depth)
{
	struct stat s;
	struct dirent *de;
	DIR *d;
	int rc = 0;

	if (depth > MAX_DEPTH) { errno = ELOOP; return -1; }
	if (lstat(src, &s) < 0) return -1;
	if (S_ISREG(s.st_mode)) return copy_file(src, dst, s.st_mode);
	if (!S_ISDIR(s.st_mode)) return 0;			/* links and devices are left out */
	if (mkdir(dst, 0755) < 0 && errno != EEXIST) return -1;
	if (!(d = opendir(src))) return -1;
	while (!rc && (de = readdir(d))) {
		char a[PATH_MAX], b[PATH_MAX];

		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		if (snprintf(a, sizeof(a), "%s/%s", src, de->d_name) >= (int)sizeof(a) ||
		    snprintf(b, sizeof(b), "%s/%s", dst, de->d_name) >= (int)sizeof(b)) { errno = ENAMETOOLONG; rc = -1; break; }
		rc = copy_tree(a, b, depth + 1);
	}
	{
		int e = errno;

		closedir(d);
		errno = e;
	}
	return rc;
}

static void remove_tree(const char *path, int depth)
{
	struct stat s;

	if (depth > MAX_DEPTH || !path[0] || !strcmp(path, "/") || lstat(path, &s) < 0) return;
	if (S_ISDIR(s.st_mode)) {
		DIR *d = opendir(path);
		struct dirent *de;

		while (d && (de = readdir(d))) {
			char sub[PATH_MAX];

			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
			if (snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name) < (int)sizeof(sub))
				remove_tree(sub, depth + 1);
		}
		if (d) closedir(d);
		rmdir(path);
	} else {
		unlink(path);
	}
}

#ifndef LUXCOPY_NO_MTP
static int copy_mtp(const char *dev, const char *handle, const char *size, const char *dst)
{
	static struct mtp_stream ms;
	char uri[160], part[PATH_MAX];
	uint8_t *buf = malloc(MTP_BLOCK);
	uint64_t off = 0, unsynced = 0;
	int out = -1, rc = 0, e = 0;

	set_name(dst);
	st->total = strtoull(size, NULL, 10);
	st->files_total = 1;
	snprintf(uri, sizeof(uri), "mtp://%s/%s/%s", dev, handle, size);
	if (!buf || snprintf(part, sizeof(part), "%s.part", dst) >= (int)sizeof(part)) { free(buf); errno = ENOMEM; return -1; }
	if (mtp_stream_open(&ms, uri) < 0) { free(buf); errno = EIO; return -1; }
	if ((out = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) < 0) { rc = -1; e = errno; }
	while (!rc && off < ms.file_size) {
		uint32_t want = ms.file_size - off > MTP_BLOCK ? MTP_BLOCK : (uint32_t)(ms.file_size - off);
		ssize_t got = mtps_fetch_range(&ms, off, buf, want);	/* a whole transaction, never left half read */

		if (got != (ssize_t)want) { rc = -1; e = EIO; break; }
		if (write_all(out, buf, want) < 0) { rc = -1; e = errno; break; }
		off += want;
		if ((unsynced += want) >= SYNC_EVERY) { fdatasync(out); unsynced = 0; }
		if (progress(want) < 0) rc = -2;
	}
	mtp_stream_close(&ms);						/* closes the session whatever happened */
	free(buf);
	if (out >= 0) {
		if (!rc && fsync(out) < 0) { rc = -1; e = errno; }
		if (close(out) < 0 && !rc) { rc = -1; e = errno; }
		if (!rc && rename(part, dst) < 0) { rc = -1; e = errno; }
		if (rc) unlink(part);
	}
	if (!rc) st->files_done = 1;
	errno = e;
	return rc;
}
#endif

static int usage(void)
{
	fprintf(stderr, "usage: luxcopy [--move] [--state FILE] SRC DST\n"
			"       luxcopy [--state FILE] --mtp BUS:DEV HANDLE SIZE DST\n");
	return 2;
}

int main(int argc, char **argv)
{
	const char *state_path = LUXCOPY_STATE_PATH, *src, *dst;
	struct sigaction sa;
	struct stat s;
	int move = 0, mtp = 0, i = 1, fd, rc, created = 0;

	for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; i++) {
		if (!strcmp(argv[i], "--move")) move = 1;
		else if (!strcmp(argv[i], "--mtp")) mtp = 1;
		else if (!strcmp(argv[i], "--state") && i + 1 < argc) state_path = argv[++i];
		else return usage();
	}
	if (argc - i != (mtp ? 4 : 2) || (mtp && move))
		return usage();
	src = argv[i];
	dst = argv[argc - 1];

	if ((fd = open(state_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644)) >= 0) {
		if (!ftruncate(fd, sizeof(*st))) {
			void *m = mmap(NULL, sizeof(*st), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);

			if (m != MAP_FAILED) st = m;
		}
		close(fd);
	}
	memset(st, 0, sizeof(*st));
	st->pid = (uint32_t)getpid();
	st->state = LUXCOPY_RUN;
	set_name(dst);
	st->magic = LUXCOPY_MAGIC;

	if (getenv("LUXCOPY_TEST_DELAY_MS"))
		test_delay_ms = atoi(getenv("LUXCOPY_TEST_DELAY_MS"));
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_pause;
	sigaction(SIGUSR1, &sa, NULL);
	sa.sa_handler = on_cancel;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	if (mtp) {
#ifndef LUXCOPY_NO_MTP
		rc = copy_mtp(argv[i], argv[i + 1], argv[i + 2], dst);
#else
		errno = ENOSYS;
		rc = -1;
#endif
	} else if (move && !rename(src, dst)) {
		measure(dst, 0);				/* the same file system: done at once */
		st->done = st->total;
		st->files_done = st->files_total;
		rc = 0;
	} else {
		size_t n = strlen(src);

		if (!strncmp(dst, src, n) && dst[n] == '/') {	/* a directory into itself would never end */
			errno = EINVAL;
			rc = -1;
		} else {
			measure(src, 0);
			created = lstat(dst, &s) < 0;
			rc = copy_tree(src, dst, 0);
			if (rc && created && !lstat(dst, &s) && S_ISDIR(s.st_mode))
				remove_tree(dst, 0);		/* half a directory helps nobody */
			if (!rc && move)
				remove_tree(src, 0);
		}
	}
	st->err = rc == -1 ? errno : 0;
	st->bps = 0;
	st->state = rc == 0 ? LUXCOPY_DONE : rc == -2 ? LUXCOPY_CANCELLED : LUXCOPY_FAILED;
	sync();
	return rc == 0 ? 0 : rc == -2 ? 2 : 1;
}

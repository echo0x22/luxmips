/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: Luanti content from ContentDB on the VF320 projector (luxmips/src/luxanti/DESIGN-content.md).
 *
 *   luxcdb serve [--detach]     work the queue in /run/luxcdb (LuxMenu spawns it; one instance)
 *   luxcdb recover | scan        clean up after a power cut / write installed.tsv, worlds.tsv
 *   luxcdb list | info KEY | thumb KEY | preflight KEY [RELEASE]
 *   luxcdb install KEY [--release R] [--unfit] [--cap 256|off] [--replace] [--type game|mod|txp]
 *   luxcdb remove games/NAME
 *   luxcdb world new --game ID --title T [--mapgen M] [--mode creative|survival] [--key A/N]
 *   luxcdb world rename FOLDER TITLE | world delete FOLDER
 *   luxcdb queue OP [KEY] [name=value ...]     write a job file (tests, SSH)
 *
 * serve runs only while LuxMenu is in front (/run/luxmenu.front state=menu): otherwise it stops at
 * the next safe point and exits, and LuxMenu starts it again later. Two lanes: interactive (lists,
 * details, thumbnails, preflight) and install (installs, removals, the trash). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "cdb_api.h"
#include "cdb_install.h"
#include "cdb_world.h"
#include "luxcdb_proto.h"

static uint64_t idle_exit_ms = 60000;	/* test builds: LUXCDB_IDLE_MS */
#define MEM_START_KB (8 * 1024)
#define MEM_LOW_KB (4 * 1024)
#define SWAPIN_HIGH 1500	/* pages/s */
#define SWAPIN_OK 200
#define MEM_GIVE_UP_MS 120000
#define NET_WAIT_MS 600000

/* ---------------------------------------------------------------- shared state of serve */
static struct {
	pthread_mutex_t mx;
	pthread_cond_t cv;
	/* what the install lane is doing (the state file) */
	char job[96], op[16], key[160], title[120], phase[16], paused[16];
	uint64_t done, total;
	unsigned files;
	uint64_t rate_t0, rate_d0, rate;	/* bytes/s over the last few seconds */
	int changed;
	/* control */
	volatile int stop_all;		/* LuxMenu is not in front: stop at a safe point, exit */
	volatile int stop_install;	/* cancel (1) or pause (2) of the running install */
	volatile int mem_paused;
	uint64_t mem_since;
	int busy[2];
	char claimed[2][96];
} S = { .mx = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static int run_fd = -1;	/* /run/luxcdb */

static int run_dir(const char *sub)
{
	if (run_fd < 0) {
		mkdir(P.run, 0755);
		run_fd = open(P.run, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (run_fd < 0)
			return -1;
	}
	return sub ? cdb_dir_at(run_fd, sub, 1) : dup(run_fd);
}

static int front_is_menu(void)
{
	char buf[512];
	int fd = open(P.front, O_RDONLY | O_CLOEXEC);
	ssize_t r;

	if (fd < 0)
		return errno == ENOENT;	/* no LuxMenu (SSH, tests): nothing to yield to */
	r = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (r <= 0)
		return 1;
	buf[r] = 0;
	return !strncmp(buf, "state=menu", 10);
}

/* ---------------------------------------------------------------- jobs */
static int parse_job(const char *text, struct cdb_job *j)
{
	char buf[2048], *save = NULL, *line;

	cdb_strlcpy(buf, text, sizeof(buf));
	for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *eq = strchr(line, '='), *v;

		if (!eq)
			continue;
		*eq = 0;
		v = eq + 1;
		if (!strcmp(line, "op")) cdb_strlcpy(j->op, v, sizeof(j->op));
		else if (!strcmp(line, "key")) cdb_strlcpy(j->key, v, sizeof(j->key));
		else if (!strcmp(line, "release")) j->release = atol(v);
		else if (!strcmp(line, "reason")) cdb_strlcpy(j->reason, v, sizeof(j->reason));
		else if (!strcmp(line, "world")) cdb_strlcpy(j->world, v, sizeof(j->world));
		else if (!strcmp(line, "unfit")) j->unfit = atoi(v);
		else if (!strcmp(line, "replace")) j->replace = atoi(v);
		else if (!strcmp(line, "cap")) cdb_strlcpy(j->cap, v, sizeof(j->cap));
		else if (!strcmp(line, "type")) cdb_strlcpy(j->type, v, sizeof(j->type));
		else if (!strcmp(line, "target") || !strcmp(line, "job")) cdb_strlcpy(j->target, v, sizeof(j->target));
	}
	return j->op[0] ? 0 : -1;
}

static int lane_of(const char *op)
{
	if (!strcmp(op, "install") || !strcmp(op, "update") || !strcmp(op, "remove") || !strcmp(op, "gc"))
		return 1;
	if (!strcmp(op, "cancel") || !strcmp(op, "pause"))
		return 2;	/* control: the main thread */
	return 0;
}

static void write_done(const char *job, const struct cdb_error *e, int ok)
{
	int fd = run_dir("done");
	char buf[300];

	if (fd < 0)
		return;
	if (ok || !e) {
		snprintf(buf, sizeof(buf), ok ? "ok\n" : "err internal\n");
	} else {
		const char *code = e->code[0] ? e->code : "internal", *text = e->text;

		/* LuxMenu shows the text of these codes as it is: a technical one is replaced by a
		 * sentence in the menu's language (and kept in the log) */
		if (!e->user && (!strcmp(code, "space") || !strcmp(code, "exists"))) {
			cdb_log("%s: %s", code, e->text);
			text = !strcmp(code, "space") ? cdb_tr("err.no_space", "The USB stick is full")
						      : cdb_tr("err.exists_folder", "A folder with that name is already there");
		}
		snprintf(buf, sizeof(buf), "err %s %s\n", code, text);
	}
	cdb_write_at(fd, job, buf, strlen(buf), 0);
	close(fd);
}

static int cmp_name(const void *a, const void *b)
{
	return strcmp(a, b);
}

/* the queue, sorted (priority first, then time): job names into out */
static int list_queue(char out[][96], int max)
{
	int qfd = run_dir("queue"), n = 0;
	DIR *d;
	struct dirent *de;

	if (qfd < 0 || !(d = cdb_fdopendir(qfd))) {
		if (qfd >= 0)
			close(qfd);
		return 0;
	}
	while ((de = readdir(d)) && n < max) {
		size_t l = strlen(de->d_name);

		if (l > 4 && l < 96 && !strcmp(de->d_name + l - 4, ".job"))
			cdb_strlcpy(out[n++], de->d_name, 96);
	}
	closedir(d);
	qsort(out, (size_t)n, 96, cmp_name);
	return n;
}

static int read_job(const char *name, struct cdb_job *j)
{
	int qfd = run_dir("queue");
	char *t;

	memset(j, 0, sizeof(*j));
	if (qfd < 0)
		return -1;
	t = cdb_read_at(qfd, name, 2048, NULL);
	close(qfd);
	if (!t)
		return -1;
	cdb_strlcpy(j->name, name, sizeof(j->name));
	if (parse_job(t, j)) {
		free(t);
		return -1;
	}
	free(t);
	return 0;
}

static void drop_job(const char *name)
{
	int qfd = run_dir("queue");

	if (qfd >= 0) {
		unlinkat(qfd, name, 0);
		close(qfd);
	}
}

/* a cancelled install's partial download (.luxcdb/dl/<A>__<N>__<release>.*) is thrown away */
static void drop_downloads(const char *key)
{
	char kf[180];
	int dfd = cdb_user_dir(".luxcdb/dl");
	DIR *d;
	struct dirent *de;

	if (dfd < 0)
		return;
	cdb_key_file(key, kf, sizeof(kf));
	d = cdb_fdopendir(dup(dfd));
	while (d && (de = readdir(d)))
		if (!strncmp(de->d_name, kf, strlen(kf)) && !strncmp(de->d_name + strlen(kf), "__", 2))
			unlinkat(dfd, de->d_name, 0);
	if (d)
		closedir(d);
	close(dfd);
}

static int install_lock(void)
{
	int d = cdb_user_dir(".luxcdb"), fd;

	if (d < 0)
		return -1;
	fd = openat(d, "install.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	close(d);
	if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB)) {
		close(fd);
		return -1;
	}
	return fd;
}

/* ---------------------------------------------------------------- lanes */
static int lane_stop(void *ctx)
{
	long lane = (long)ctx;

	if (S.stop_all)
		return 1;
	if (lane == 1) {
		if (S.stop_install)
			return 1;
		while (S.mem_paused && !S.stop_all && !S.stop_install) {	/* memory guard: wait here */
			pthread_mutex_lock(&S.mx);
			cdb_strlcpy(S.paused, "memory", sizeof(S.paused));
			S.changed = 1;
			pthread_mutex_unlock(&S.mx);
			if (cdb_now_ms() - S.mem_since > MEM_GIVE_UP_MS)
				return 1;
			usleep(500000);
		}
		if (S.paused[0] && !strcmp(S.paused, "memory")) {
			pthread_mutex_lock(&S.mx);
			S.paused[0] = 0;
			S.changed = 1;
			pthread_mutex_unlock(&S.mx);
		}
	}
	return 0;
}

static void lane_phase(void *ctx, const char *ph, const char *paused, uint64_t done, uint64_t total, unsigned files)
{
	uint64_t now = cdb_now_ms();

	(void)ctx;
	pthread_mutex_lock(&S.mx);
	if (strcmp(S.phase, ph)) {
		S.rate_t0 = now;
		S.rate_d0 = done;
		S.rate = 0;
	} else if (now - S.rate_t0 >= 2000) {
		S.rate = done > S.rate_d0 ? (done - S.rate_d0) * 1000 / (now - S.rate_t0) : 0;
		S.rate_t0 = now;
		S.rate_d0 = done;
	}
	cdb_strlcpy(S.phase, ph, sizeof(S.phase));
	cdb_strlcpy(S.paused, paused ? paused : "", sizeof(S.paused));
	S.done = done;
	S.total = total;
	S.files = files;
	S.changed = 1;
	pthread_mutex_unlock(&S.mx);
}

static int lane_mem_wait(void *ctx)
{
	uint64_t t0 = cdb_now_ms();

	for (;;) {
		long avail;

		cdb_meminfo(&avail, NULL);
		if (avail < 0 || avail >= MEM_START_KB)
			return 0;
		lane_phase(ctx, "waiting", "memory", 0, 0, 0);
		if (S.stop_all || S.stop_install || cdb_now_ms() - t0 > MEM_GIVE_UP_MS)
			return -1;
		usleep(1000000);
	}
}

static int wait_route(long lane)
{
	uint64_t t0 = cdb_now_ms();

	while (!cdb_net_route()) {
		if (lane == 1)
			lane_phase(NULL, "waiting", "net", 0, 0, 0);
		if (cdb_now_ms() - t0 > NET_WAIT_MS)
			return -1;
		for (int i = 0; i < 40; i++) {
			if (lane_stop((void *)lane))
				return -2;
			usleep(250000);
		}
	}
	return 0;
}

static void run_job(struct cdb_net *net, struct cdb_job *j, long lane, struct cdb_error *e, int *ok)
{
	struct cdb_ictx ic = { lane_stop, lane_phase, lane_mem_wait, (void *)lane };
	int r;

	*ok = 0;
	memset(e, 0, sizeof(*e));
	if (strcmp(j->op, "remove") && strcmp(j->op, "gc")) {
		int w = wait_route(lane);

		if (w == -2) {
			cdb_fail(e, "stopped", "stopped");
			return;
		}
		if (w) {
			cdb_fail(e, "net", "No connection");
			return;
		}
	}
	if (!strcmp(j->op, "list"))
		r = cdb_list_games(net, e, lane_stop, (void *)lane);
	else if (!strcmp(j->op, "info"))
		r = cdb_package_info(net, j->key, e, lane_stop, (void *)lane);
	else if (!strcmp(j->op, "thumb"))
		r = cdb_thumbnail(net, j->key, e, lane_stop, (void *)lane);
	else if (!strcmp(j->op, "preflight"))
		r = cdb_preflight(net, j->key, j->release, e, lane_stop, (void *)lane);
	else if (!strcmp(j->op, "install") || !strcmp(j->op, "update"))
		r = cdb_install(net, j, &ic, e);
	else if (!strcmp(j->op, "remove"))
		r = cdb_remove(j->target, &ic, e);
	else if (!strcmp(j->op, "gc")) {
		cdb_empty_trash(NULL);
		r = 0;
	} else
		r = cdb_fail(e, "internal", "unknown operation %s", j->op);
	*ok = !r;
}

/* The first queued job of this lane that the other lane has not claimed; called with S.mx held.
 * Lane 0 coalesces: a request with a newer twin (same operation and key) later in the queue is
 * answered "coalesced" and dropped. Returns its index in q (and the job in *j), or -1. */
static int pick_job(long lane, char (*q)[96], int n, struct cdb_job *j)
{
	for (int i = 0; i < n; i++) {
		struct cdb_job t;

		if (!strcmp(q[i], S.claimed[!lane]) || read_job(q[i], &t))
			continue;
		if (lane_of(t.op) != lane)
			continue;
		if (lane == 0) {	/* coalesce: a newer request for the same thing replaces this one */
			int newer = 0;

			for (int k = i + 1; k < n && !newer; k++) {
				struct cdb_job u;

				if (!read_job(q[k], &u) && !strcmp(u.op, t.op) && !strcmp(u.key, t.key))
					newer = 1;
			}
			if (newer) {
				struct cdb_error ce = { "coalesced", "replaced by a newer request", 0 };

				write_done(q[i], &ce, 0);
				drop_job(q[i]);
				continue;
			}
		}
		*j = t;
		return i;
	}
	return -1;
}

/* The end of a job, called with S.mx held: its done file and the lane's state. A job stopped by
 * the pause rule stays queued (downloads resume next time); a stopped install is reported as
 * cancelled, paused or paused for memory. */
static void finish_job(long lane, const struct cdb_job *j, struct cdb_error *e, int ok)
{
	if (!ok && !strcmp(e->code, "stopped") && S.stop_all) {
		/* the pause rule: the job stays queued */
	} else {
		if (!ok && !strcmp(e->code, "stopped") && lane == 1 && S.stop_install) {
			int cancel = S.stop_install == 1;

			cdb_fail(e, cancel ? "cancelled" : "paused", cancel ? "Cancelled" : "Paused");
			if (cancel)
				drop_downloads(j->key);
		}
		if (!ok && !strcmp(e->code, "stopped") && lane == 1 && S.mem_paused)
			cdb_fail(e, "memory", "Paused: memory is low");
		write_done(j->name, e, ok);
		drop_job(j->name);
		if (lane == 1) {
			cdb_strlcpy(S.phase, ok ? "done" : "failed", sizeof(S.phase));
			S.changed = 1;
		}
	}
	S.claimed[lane][0] = 0;
	S.busy[lane] = 0;
	if (lane == 1)
		S.stop_install = 0;
}

/* One worker thread per lane (lane_of(): 0 = list, info, thumb, preflight; 1 = install, update,
 * remove, gc). Takes queued jobs until the server stops; lane 1 also holds the install lock. */
static void *lane_main(void *arg)
{
	long lane = (long)arg;
	struct cdb_net *net = cdb_net_new();
	uint64_t last_use = cdb_now_ms();

	for (;;) {
		char q[64][96];
		int n, pick = -1;
		struct cdb_job j;
		struct cdb_error e;
		int ok;

		pthread_mutex_lock(&S.mx);
		while (!S.stop_all) {
			n = list_queue(q, 64);
			pick = pick_job(lane, q, n, &j);
			if (pick >= 0)
				break;
			S.busy[lane] = 0;
			if (cdb_now_ms() - last_use > 15000)
				cdb_net_close_idle(net);	/* idle connections go after 15 s */
			{
				struct timespec ts;

				clock_gettime(CLOCK_REALTIME, &ts);
				ts.tv_sec += 1;
				pthread_cond_timedwait(&S.cv, &S.mx, &ts);
			}
		}
		if (S.stop_all) {
			S.busy[lane] = 0;
			pthread_mutex_unlock(&S.mx);
			break;
		}
		S.busy[lane] = 1;
		cdb_strlcpy(S.claimed[lane], q[pick], sizeof(S.claimed[lane]));
		if (lane == 1) {
			char title[120] = "";

			cdb_list_lookup(j.key, title, sizeof(title), NULL, NULL, 0);
			cdb_strlcpy(S.job, j.name, sizeof(S.job));
			cdb_strlcpy(S.op, j.op, sizeof(S.op));
			cdb_strlcpy(S.key, j.key, sizeof(S.key));
			cdb_strlcpy(S.title, title[0] ? title : j.key, sizeof(S.title));
			cdb_strlcpy(S.phase, "queued", sizeof(S.phase));
			S.paused[0] = 0;
			S.done = S.total = 0;
			S.files = 0;
			S.stop_install = 0;
			S.changed = 1;
		}
		pthread_mutex_unlock(&S.mx);

		cdb_log("lane %ld: %s %s", lane, j.op, j.key);
		if (lane == 1) {	/* not at the same time as a foreground "luxcdb install" */
			int lk = install_lock();

			if (lk < 0) {
				memset(&e, 0, sizeof(e));
				cdb_fail(&e, "busy", "another install is running");
				ok = 0;
			} else {
				run_job(net, &j, lane, &e, &ok);
				close(lk);
			}
		} else {
			run_job(net, &j, lane, &e, &ok);
		}
		last_use = cdb_now_ms();
		if (!ok)
			cdb_log("lane %ld: %s %s failed: %s %s", lane, j.op, j.key, e.code, e.text);

		pthread_mutex_lock(&S.mx);
		finish_job(lane, &j, &e, ok);
		pthread_mutex_unlock(&S.mx);
		if (lane == 1 && ok)
			cdb_empty_trash(NULL);
	}
	cdb_net_free(net);
	return NULL;
}

/* ---------------------------------------------------------------- the state file */
static void write_state(void)
{
	char buf[1024], eta[24] = "";
	int fd, n, queued;
	char q[64][96];

	queued = list_queue(q, 64);
	pthread_mutex_lock(&S.mx);
	if (S.rate && S.total > S.done)
		snprintf(eta, sizeof(eta), "%llu", (unsigned long long)((S.total - S.done) / S.rate));
	n = snprintf(buf, sizeof(buf),
		     "pid=%d\njob=%s\nop=%s\nkey=%s\ntitle=%s\nphase=%s\ndone=%llu\ntotal=%llu\nfiles=%u\nrate=%llu\neta=%s\n"
		     "paused=%s\nqueued=%d\n",
		     (int)getpid(), S.busy[1] ? S.job : "", S.busy[1] ? S.op : "", S.busy[1] ? S.key : "",
		     S.busy[1] ? S.title : "", S.busy[1] ? S.phase : "idle", (unsigned long long)S.done,
		     (unsigned long long)S.total, S.files, (unsigned long long)S.rate, eta, S.paused, queued);
	S.changed = 0;
	pthread_mutex_unlock(&S.mx);
	for (char *p = buf; *p; p++)	/* titles come from the network: no control characters */
		if ((unsigned char)*p < 0x20 && *p != '\n')
			*p = ' ';
	if ((fd = run_dir(NULL)) >= 0) {
		cdb_write_at(fd, "state", buf, (size_t)n, 0);
		close(fd);
	}
}

/* ---------------------------------------------------------------- control jobs (main thread) */
static void control_jobs(void)
{
	char q[64][96];
	int n = list_queue(q, 64);

	for (int i = 0; i < n; i++) {
		struct cdb_job j;
		struct cdb_error e = { "", "", 0 };

		if (read_job(q[i], &j) || lane_of(j.op) != 2)
			continue;
		pthread_mutex_lock(&S.mx);
		if (S.busy[1] && (!j.target[0] || !strcmp(j.target, S.job) || (j.key[0] && !strcmp(j.key, S.key))))
			S.stop_install = !strcmp(j.op, "cancel") ? 1 : 2;
		pthread_mutex_unlock(&S.mx);
		/* a queued install that has not started: just drop it */
		for (int k = 0; k < n; k++) {
			struct cdb_job t;

			if (k != i && !read_job(q[k], &t) && lane_of(t.op) == 1 && strcmp(q[k], S.claimed[1]) &&
			    ((j.target[0] && !strcmp(j.target, q[k])) || (!j.target[0] && j.key[0] && !strcmp(j.key, t.key)))) {
				struct cdb_error ce = { "cancelled", "Cancelled", 0 };

				write_done(q[k], &ce, 0);
				drop_job(q[k]);
			}
		}
		write_done(q[i], &e, 1);
		drop_job(q[i]);
	}
}

/* ---------------------------------------------------------------- serve */
static void reap(int sig)
{
	(void)sig;
}

static void prune_done(void)
{
	int fd = run_dir("done");
	DIR *d;
	struct dirent *de;
	time_t now = time(NULL);

	if (fd < 0 || !(d = cdb_fdopendir(dup(fd)))) {
		if (fd >= 0)
			close(fd);
		return;
	}
	while ((de = readdir(d))) {
		struct stat st;

		if (de->d_name[0] != '.' && !fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) && now - st.st_mtime > 900)
			unlinkat(fd, de->d_name, 0);
	}
	closedir(d);
	close(fd);
}

/* serve --detach: a session of its own, stdin from /dev/null, stdout and stderr to run/log (cut at
 * 256 KiB). 0 in the daemon, 1 in the process that started it, -1 when fork fails. */
static int daemonize(void)
{
	pid_t p = fork();
	int nul, lf;
	char lp[260];
	struct stat st;

	if (p < 0)
		return -1;
	if (p > 0)
		return 1;
	setsid();
	if ((p = fork()) != 0)
		_exit(p < 0);
	nul = open("/dev/null", O_RDWR | O_CLOEXEC);
	snprintf(lp, sizeof(lp), "%s/log", P.run);
	if (!stat(lp, &st) && st.st_size > 256 * 1024)
		unlink(lp);
	lf = open(lp, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (nul >= 0) {
		dup2(nul, 0);
		if (lf < 0)
			lf = nul;
	}
	if (lf >= 0) {
		dup2(lf, 1);
		dup2(lf, 2);
	}
	return 0;
}

/* The memory guard (vf320-swap-wifi thresholds), every 2 s: installs pause while MemAvailable is
 * low or swap-in stays heavy, and go on after 5 calm samples in a row. */
struct mem_guard {
	uint64_t last;			/* time of the last sample, 0 = none yet */
	unsigned long long last_swap;	/* pswpin then */
	int swap_high, ok_samples;
};

static void mem_guard(struct mem_guard *g, uint64_t now)
{
	long avail;
	unsigned long long swp;

	if (now - g->last < 2000)
		return;
	cdb_meminfo(&avail, &swp);
	if (g->last) {
		unsigned long long rate = g->last_swap && swp >= g->last_swap ? (swp - g->last_swap) * 1000 / (now - g->last) : 0;

		g->swap_high = rate > SWAPIN_HIGH ? g->swap_high + 1 : 0;
		g->ok_samples = (avail < 0 || avail > MEM_START_KB) && rate < SWAPIN_OK ? g->ok_samples + 1 : 0;
		if (!S.mem_paused && ((avail >= 0 && avail < MEM_LOW_KB) || g->swap_high >= 3)) {
			cdb_log("memory guard: pause (MemAvailable %ld kB, swap-in %llu pages/s)", avail, rate);
			S.mem_since = now;
			S.mem_paused = 1;
		} else if (S.mem_paused && g->ok_samples >= 5) {
			cdb_log("memory guard: resume");
			S.mem_paused = 0;
		}
	}
	g->last_swap = swp;
	g->last = now;
}

static int serve(int detach)
{
	int lock_fd, ino, wq = -1, wf = -1;
	pthread_t th[2];
	pthread_attr_t at;
	uint64_t idle_since = cdb_now_ms(), last_state = 0;
	struct mem_guard guard = { 0, 0, 0, 0 };
	struct cdb_error e = { "", "", 0 };

	if (run_dir(NULL) < 0) {
		fprintf(stderr, "luxcdb: cannot use %s\n", P.run);
		return 1;
	}
	if (detach) {
		int d = daemonize();

		if (d)
			return d < 0 ? 1 : 0;
	}
	lock_fd = openat(run_fd, "serve.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB))
		return 0;	/* another serve is running */
	{
		char pid[24];

		snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
		cdb_write_at(run_fd, "pid", pid, strlen(pid), 0);
	}
#ifdef LUXCDB_TEST
	if (getenv("LUXCDB_IDLE_MS"))
		idle_exit_ms = strtoull(getenv("LUXCDB_IDLE_MS"), NULL, 10);
#endif
	setpriority(PRIO_PROCESS, 0, 10);
	syscall(SYS_ioprio_set, 1, 0, (2 << 13) | 7);	/* best effort, lowest */
	signal(SIGCHLD, reap);
	signal(SIGPIPE, SIG_IGN);
	cdb_log("serve: started");
	prune_done();
	if (cdb_recover(&e))
		cdb_log("recover: %s %s", e.code, e.text);
	if (cdb_net_global_init(&e)) {
		cdb_log("serve: %s", e.text);
		return 1;
	}
	ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (ino >= 0) {
		char qp[260], fd_dir[260], *slash;

		snprintf(qp, sizeof(qp), "%s/queue", P.run);
		mkdir(qp, 0755);
		wq = inotify_add_watch(ino, qp, IN_MOVED_TO | IN_CLOSE_WRITE | IN_DELETE);
		cdb_strlcpy(fd_dir, P.front, sizeof(fd_dir));
		if ((slash = strrchr(fd_dir, '/')))
			*slash = 0;
		wf = inotify_add_watch(ino, fd_dir, IN_MOVED_TO | IN_CLOSE_WRITE);
	}
	(void)wq;
	(void)wf;
	pthread_attr_init(&at);
	pthread_attr_setstacksize(&at, 512 * 1024);
	for (long i = 0; i < 2; i++)
		pthread_create(&th[i], &at, lane_main, (void *)i);
	write_state();
	for (;;) {
		struct pollfd pf = { ino, POLLIN, 0 };
		uint64_t now;

		poll(&pf, ino >= 0 ? 1 : 0, 250);
		if (ino >= 0 && (pf.revents & POLLIN)) {
			char buf[4096];

			while (read(ino, buf, sizeof(buf)) > 0)
				;
			pthread_mutex_lock(&S.mx);
			pthread_cond_broadcast(&S.cv);
			pthread_mutex_unlock(&S.mx);
		}
		while (waitpid(-1, NULL, WNOHANG) > 0)	/* syncfs children that outlived their watchdog */
			;
		now = cdb_now_ms();
		if (!front_is_menu() && !S.stop_all) {
			cdb_log("serve: LuxMenu is not in front: stopping");
			S.stop_all = 1;
			pthread_mutex_lock(&S.mx);
			pthread_cond_broadcast(&S.cv);
			pthread_mutex_unlock(&S.mx);
		}
		control_jobs();
		mem_guard(&guard, now);
		if (S.changed || now - last_state >= 2000) {
			write_state();
			last_state = now;
		}
		pthread_mutex_lock(&S.mx);
		{
			char q[64][96];
			int busy = S.busy[0] || S.busy[1], queued = list_queue(q, 64);

			if (busy || queued)
				idle_since = now;
			pthread_mutex_unlock(&S.mx);
			if (S.stop_all && !busy)
				break;
			if (!busy && !queued && now - idle_since > idle_exit_ms) {
				cdb_log("serve: idle, exiting");
				S.stop_all = 1;
				pthread_mutex_lock(&S.mx);
				pthread_cond_broadcast(&S.cv);
				pthread_mutex_unlock(&S.mx);
				break;
			}
		}
	}
	for (int i = 0; i < 2; i++)
		pthread_join(th[i], NULL);
	pthread_mutex_lock(&S.mx);
	S.busy[0] = S.busy[1] = 0;
	pthread_mutex_unlock(&S.mx);
	write_state();
	unlinkat(run_fd, "pid", 0);
	cdb_net_global_cleanup();
	cdb_log("serve: exit");
	return 0;
}

/* ---------------------------------------------------------------- CLI */
static int cli_stop(void *ctx)
{
	(void)ctx;
	return 0;
}

static void cli_phase(void *ctx, const char *ph, const char *paused, uint64_t done, uint64_t total, unsigned files)
{
	static char last[16];
	static uint64_t lastd;

	(void)ctx;
	if (strcmp(last, ph) || done - lastd >= (1u << 20) || done < lastd) {
		fprintf(stderr, "luxcdb: %s%s%s %llu/%llu %u files\n", ph, paused && paused[0] ? " paused=" : "",
			paused ? paused : "", (unsigned long long)done, (unsigned long long)total, files);
		cdb_strlcpy(last, ph, sizeof(last));
		lastd = done;
	}
}


static int usage(void)
{
	fprintf(stderr,
		"usage: luxcdb serve [--detach] | recover | scan | list | info KEY | thumb KEY | preflight KEY [RELEASE]\n"
		"       luxcdb install KEY [--release R] [--unfit] [--cap 256|off] [--replace] [--type game|mod|txp]\n"
		"       luxcdb remove games/NAME\n"
		"       luxcdb world new --game ID --title T [--mapgen M] [--mode creative|survival] [--key A/N]\n"
		"       luxcdb world rename FOLDER TITLE | world delete FOLDER\n"
		"       luxcdb queue OP [KEY] [name=value ...]\n");
	return 2;
}

static int report(int r, const struct cdb_error *e)
{
	if (r)
		fprintf(stderr, "luxcdb: error %s: %s\n", e->code[0] ? e->code : "internal", e->text);
	return r ? 1 : 0;
}

static int queue_job(int argc, char **argv)
{
	char body[1024], name[96];
	int o, fd;
	unsigned long long ms;
	struct timespec ts;

	if (argc < 3)
		return usage();
	o = snprintf(body, sizeof(body), "op=%s\n", argv[2]);
	for (int i = 3; i < argc && o < (int)sizeof(body) - 1; i++) {
		if (strchr(argv[i], '=') || strchr(argv[i], '\n'))
			o += snprintf(body + o, sizeof(body) - (size_t)o, "%s\n", strchr(argv[i], '\n') ? "" : argv[i]);
		else
			o += snprintf(body + o, sizeof(body) - (size_t)o, "key=%s\n", argv[i]);
	}
	clock_gettime(CLOCK_REALTIME, &ts);
	ms = (unsigned long long)ts.tv_sec * 1000 + (unsigned long long)ts.tv_nsec / 1000000;
	snprintf(name, sizeof(name), "%d-%013llu-%05d.job", lane_of(argv[2]) == 0 ? LUXCDB_PRIO_UI : LUXCDB_PRIO_BG, ms,
		 (int)(getpid() % 100000));
	if ((fd = run_dir("queue")) < 0 || cdb_write_at(fd, name, body, strlen(body), 0))
		return 1;
	close(fd);
	printf("%s\n", name);
	return 0;
}

int main(int argc, char **argv)
{
	struct cdb_error e = { "", "", 0 };
	const char *cmd = argc > 1 ? argv[1] : "";
	int r;

	umask(022);
	cdb_paths_init();
	cdb_lang_init();
	signal(SIGPIPE, SIG_IGN);
	if (!strcmp(cmd, "serve"))
		return serve(argc > 2 && !strcmp(argv[2], "--detach"));
	if (!strcmp(cmd, "recover"))
		return report(cdb_recover(&e), &e);
	if (!strcmp(cmd, "scan"))
		return report(cdb_scan_write(&e), &e);
	if (!strcmp(cmd, "queue"))
		return queue_job(argc, argv);
	if (!strcmp(cmd, "version")) {
		printf("luxcdb %s\n", LUXCDB_VERSION);
		return 0;
	}
	if (!strcmp(cmd, "world")) {
		const char *sub = argc > 2 ? argv[2] : "";

		if (!strcmp(sub, "new")) {
			const char *game = NULL, *title = "", *mapgen = NULL, *mode = "survival", *key = NULL;
			char folder[64];

			for (int i = 3; i + 1 < argc; i += 2) {
				if (!strcmp(argv[i], "--game")) game = argv[i + 1];
				else if (!strcmp(argv[i], "--title")) title = argv[i + 1];
				else if (!strcmp(argv[i], "--mapgen")) mapgen = argv[i + 1];
				else if (!strcmp(argv[i], "--mode")) mode = argv[i + 1];
				else if (!strcmp(argv[i], "--key")) key = argv[i + 1];
				else return usage();
			}
			if (!game)
				return usage();
			r = cdb_world_new(game, title, mapgen, mode, key, folder, sizeof(folder), &e);
			if (!r) {
				struct cdb_error se = { "", "", 0 };

				printf("%s\n", folder);
				cdb_scan_write(&se);
			}
			return report(r, &e);
		}
		if (!strcmp(sub, "rename") && argc == 5) {
			r = cdb_world_rename(argv[3], argv[4], &e);
			if (!r)
				cdb_scan_write(&e);
			return report(r, &e);
		}
		if (!strcmp(sub, "delete") && argc == 4) {
			r = cdb_world_delete(argv[3], &e);
			if (!r)
				cdb_scan_write(&e);
			return report(r, &e);
		}
		return usage();
	}
	if (!strcmp(cmd, "remove") && argc == 3) {
		int lk = install_lock();

		if (lk < 0)
			return report(cdb_fail(&e, "busy", "another install is running"), &e);
		r = cdb_remove(argv[2], NULL, &e);
		cdb_empty_trash(NULL);
		close(lk);
		return report(r, &e);
	}
	/* the network commands */
	if (strcmp(cmd, "list") && strcmp(cmd, "info") && strcmp(cmd, "thumb") && strcmp(cmd, "preflight") &&
	    strcmp(cmd, "install"))
		return usage();
	if (strcmp(cmd, "list") && (argc < 3 || !cdb_valid_key(argv[2])))
		return usage();
	if (cdb_net_global_init(&e))
		return report(-1, &e);
	{
		struct cdb_net *n = cdb_net_new();

		if (!strcmp(cmd, "list"))
			r = cdb_list_games(n, &e, NULL, NULL);
		else if (!strcmp(cmd, "info"))
			r = cdb_package_info(n, argv[2], &e, NULL, NULL);
		else if (!strcmp(cmd, "thumb"))
			r = cdb_thumbnail(n, argv[2], &e, NULL, NULL);
		else if (!strcmp(cmd, "preflight")) {
			long rel = argc > 3 ? atol(argv[3]) : 0;

			if (!rel)
				cdb_list_lookup(argv[2], NULL, 0, &rel, NULL, 0);
			r = cdb_preflight(n, argv[2], rel, &e, NULL, NULL);
		} else {
			struct cdb_job j;
			struct cdb_ictx ic = { cli_stop, cli_phase, NULL, NULL };
			int lk;

			memset(&j, 0, sizeof(j));
			cdb_strlcpy(j.op, "install", sizeof(j.op));
			cdb_strlcpy(j.key, argv[2], sizeof(j.key));
			snprintf(j.name, sizeof(j.name), "cli-%d", (int)getpid());
			for (int i = 3; i < argc; i++) {
				if (!strcmp(argv[i], "--release") && i + 1 < argc) j.release = atol(argv[++i]);
				else if (!strcmp(argv[i], "--unfit")) j.unfit = 1;
				else if (!strcmp(argv[i], "--replace")) j.replace = 1;
				else if (!strcmp(argv[i], "--cap") && i + 1 < argc) cdb_strlcpy(j.cap, argv[++i], sizeof(j.cap));
				else if (!strcmp(argv[i], "--type") && i + 1 < argc) cdb_strlcpy(j.type, argv[++i], sizeof(j.type));
				else {
					cdb_net_free(n);
					return usage();
				}
			}
			lk = install_lock();
			if (lk < 0)
				r = cdb_fail(&e, "busy", "another install is running");
			else {
				r = cdb_install(n, &j, &ic, &e);
				cdb_empty_trash(NULL);
				close(lk);
			}
		}
		cdb_net_free(n);
	}
	cdb_net_global_cleanup();
	return report(r, &e);
}

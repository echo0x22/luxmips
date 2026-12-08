/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess engine jobs: one question at a time (the computer's move or a hint) to our engine in
 * a thread or to Stockfish over UCI (sf.c). The answer waits until it may be shown (job_at) and
 * then goes to deliver() in game.c; a cancelled job's answer is dropped. */
#define _GNU_SOURCE
#include "ui.h"
#include "sf.h"
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static struct {
	int busy, purpose, backend; /* backend: 0 own engine thread, 1 Stockfish, 2 opening book */
	uint64_t t0, min_ms;
	int ready;
	move_t move;
} job;
static struct sf sf;
static int sf_attempts;
static const char *sf_path = "/usr/local/bin/luxchess-sf";
static uint64_t job_at; /* when the answer may be shown: a computer that answers at once feels abrupt */
static struct {
	pthread_t th;
	int running, level, ms, pipe[2];
	volatile int stop;
	unsigned gen;
	uint32_t seed;
	pos_t pos;
} own;
struct own_result {
	move_t m;
	unsigned gen;
};

static void *own_main(void *arg)
{
	(void)arg;
	struct own_result r = { 0, own.gen };
	int score, depth;
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 6); /* the UI comes first */
	r.m = think(&own.pos, own.level, own.ms, &own.stop, &score, &depth, &own.seed);
	if (write(own.pipe[1], &r, sizeof(r)) != (ssize_t)sizeof(r))
		perror("luxchess: engine pipe");
	return NULL;
}

static void own_stop(void)
{
	struct own_result r;
	if (!own.running)
		return;
	own.stop = 1;
	pthread_join(own.th, NULL);
	while (read(own.pipe[0], &r, sizeof(r)) > 0)
		;
	own.running = 0;
}

static void sf_ensure(void)
{
	if (!sf_alive(&sf) && sf_attempts < 3) {
		sf_attempts++;
		if (sf_start(&sf, sf_path))
			fprintf(stderr, "luxchess: no Stockfish at %s, using the built-in engine\n", sf_path);
	}
}

void job_cancel(void)
{
	own_stop();
	if (job.backend == 1)
		sf_cancel(&sf);
	if (job.busy)
		V.dirty_panel = 1;
	job.busy = job.ready = 0;
}

static void job_result(move_t m)
{
	if (!job.busy)
		return;
	job.move = m;
	job.ready = 1;
	job_at = job.t0 + job.min_ms;
}

static void job_own(int lv, int ms)
{
	job.backend = 0;
	own.level = lv;
	own.ms = ms;
	memcpy(&own.pos, &G.pos, sizeof(G.pos));
	own.stop = 0;
	own.gen++;
	if (pthread_create(&own.th, NULL, own_main, NULL)) {
		perror("luxchess: engine thread");
		job.busy = 0;
		return;
	}
	own.running = 1;
}

void job_start(int purpose)
{
	job_cancel();
	job.purpose = purpose;
	job.t0 = now_ms();
	job.min_ms = purpose == P_MOVE ? 550 : 0;
	job.busy = 1;
	job.ready = 0;
	V.dirty_panel = 1;
	if (purpose == P_MOVE && G.level >= 2) {
		move_t m = book_move(&G.pos, &own.seed);
		if (m) {
			job.backend = 2;
			job.min_ms = 700;
			job_result(m);
			return;
		}
	}
	const struct lc_level *L = &LEVELS_TABLE[G.level];
	if (purpose == P_HINT || L->sf) {
		sf_ensure();
		if (sf_alive(&sf)) {
			job.backend = 1;
			if (purpose == P_HINT)
				sf_go(&sf, &G.pos, 20, 40000, 2500);
			else
				sf_go(&sf, &G.pos, L->skill, L->nodes, L->ms);
			return;
		}
		job_own(5, purpose == P_HINT ? 1500 : 2000); /* the stand-in */
		return;
	}
	job_own(L->own, 0);
}

int job_busy(void)
{
	return job.busy;
}

int job_purpose(void)
{
	return job.purpose;
}

/* the same generator the engine thread seeds from: a random colour for "random" */
uint32_t jobs_random(void)
{
	return own.seed = own.seed * 1103515245u + 12345u;
}

void jobs_newgame(void)
{
	if (sf_alive(&sf))
		sf_newgame(&sf);
}

int jobs_init(const char *path)
{
	sf_path = path;
	if (pipe(own.pipe))
		return -1;
	fcntl(own.pipe[0], F_SETFL, O_NONBLOCK);
	own.seed = (uint32_t)time(NULL) ^ (uint32_t)getpid() << 16;
	return 0;
}

/* the descriptors to wait on: the engine thread's answer pipe, Stockfish's output */
int jobs_fds(struct pollfd *pf)
{
	int n = 0;
	pf[n++] = (struct pollfd){ own.pipe[0], POLLIN, 0 };
	if (sf_alive(&sf))
		pf[n++] = (struct pollfd){ sf.out, POLLIN, 0 };
	return n;
}

void jobs_poll(const struct pollfd *pf, int n)
{
	if (pf[0].revents & POLLIN) {
		struct own_result r;
		if (read(own.pipe[0], &r, sizeof(r)) == (ssize_t)sizeof(r) && r.gen == own.gen && own.running) {
			pthread_join(own.th, NULL);
			own.running = 0;
			if (job.busy && job.backend == 0)
				job_result(r.m);
		}
	}
	if (n > 1 && (pf[1].revents & (POLLIN | POLLHUP | POLLERR))) {
		int r = sf_read(&sf);
		if (r == 1 && job.busy && job.backend == 1) {
			move_t m = parse_uci(&G.pos, sf.best);
			if (m)
				job_result(m);
			else
				job_own(5, 1500);
		} else if (r < 0 && job.busy && job.backend == 1) {
			fprintf(stderr, "luxchess: Stockfish stopped, the built-in engine takes over\n");
			job_own(5, job.purpose == P_HINT ? 1500 : 2000);
		}
	}
}

long jobs_timeout(uint64_t now, long timeout)
{
	if (job.ready) {
		long d = job_at > now ? (long)(job_at - now) : 0;
		timeout = d < timeout ? d : timeout;
	}
	return timeout;
}

void jobs_tick(uint64_t now)
{
	if (job.ready && now >= job_at) {
		int purpose = job.purpose;
		move_t m = job.move;
		job.busy = job.ready = 0;
		V.dirty_panel = 1;
		deliver(purpose, m);
	}
}

void jobs_shutdown(void)
{
	job_cancel();
	sf_kill(&sf);
}


void jobs_warm(void)
{
	sf_ensure();
}

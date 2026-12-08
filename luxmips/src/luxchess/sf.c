/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess: the Stockfish child process (sf.h): start it with pipes, send UCI commands, read
 * its answers without blocking. Used by jobs.c and tools/match.c. */
#define _GNU_SOURCE
#include "sf.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

static void sf_send(struct sf *s, const char *fmt, ...)
{
	char b[8192];
	va_list ap;
	if (s->in < 0)
		return;
	va_start(ap, fmt);
	int n = vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if (n >= (int)sizeof(b))
		n = (int)sizeof(b) - 1;
	for (int off = 0; off < n;) {
		ssize_t w = write(s->in, b + off, (size_t)(n - off));
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return; /* gone: sf_read() notices */
		off += (int)w;
	}
}

int sf_start(struct sf *s, const char *path)
{
	int to[2], from[2];
	memset(s, 0, sizeof(*s));
	s->in = s->out = -1;
	s->pid = -1;
	if (access(path, X_OK))
		return -1;
	if (pipe2(to, O_CLOEXEC))
		return -1;
	if (pipe2(from, O_CLOEXEC)) {
		close(to[0]);
		close(to[1]);
		return -1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(to[0]), close(to[1]), close(from[0]), close(from[1]);
		return -1;
	}
	if (!pid) {
		prctl(PR_SET_PDEATHSIG, SIGKILL); /* never outlive the game */
		setpriority(PRIO_PROCESS, 0, 5);  /* the UI comes first */
		signal(SIGPIPE, SIG_DFL);
		dup2(to[0], 0);
		dup2(from[1], 1);
		execl(path, path, (char *)NULL);
		_exit(127);
	}
	close(to[0]);
	close(from[1]);
	s->pid = pid;
	s->in = to[1];
	s->out = from[0];
	fcntl(s->out, F_SETFL, O_NONBLOCK);
	sf_send(s, "uci\nsetoption name Threads value 1\nsetoption name Hash value 4\nsetoption name Contempt value 0\nisready\n");
	return 0;
}

int sf_alive(const struct sf *s)
{
	return s->pid > 0 && s->out >= 0;
}

int sf_busy(const struct sf *s)
{
	return sf_alive(s) && s->done != s->sent;
}

void sf_kill(struct sf *s)
{
	if (s->in >= 0) {
		sf_send(s, "quit\n");
		close(s->in);
	}
	if (s->out >= 0)
		close(s->out);
	if (s->pid > 0) {
		for (int i = 0; i < 20 && waitpid(s->pid, NULL, WNOHANG) == 0; i++)
			usleep(10000);
		if (waitpid(s->pid, NULL, WNOHANG) == 0) {
			kill(s->pid, SIGKILL);
			waitpid(s->pid, NULL, 0);
		}
	}
	s->in = s->out = -1;
	s->pid = -1;
}

void sf_go(struct sf *s, const pos_t *p, int skill, int nodes, int ms)
{
	static char cmd[8192];
	char u[6];
	int len = snprintf(cmd, sizeof(cmd), "setoption name Skill Level value %d\nposition startpos", skill);
	if (p->nhist) {
		len += snprintf(cmd + len, sizeof(cmd) - (size_t)len, " moves");
		for (int i = 0; i < p->nhist && len < (int)sizeof(cmd) - 16; i++) {
			move_to_uci(p->hist[i].m, u);
			len += snprintf(cmd + len, sizeof(cmd) - (size_t)len, " %s", u);
		}
	}
	len += snprintf(cmd + len, sizeof(cmd) - (size_t)len, "\ngo");
	if (nodes)
		len += snprintf(cmd + len, sizeof(cmd) - (size_t)len, " nodes %d", nodes);
	if (ms)
		len += snprintf(cmd + len, sizeof(cmd) - (size_t)len, " movetime %d", ms);
	snprintf(cmd + len, sizeof(cmd) - (size_t)len, "\n");
	s->best[0] = 0;
	s->score = s->mate = s->depth = 0;
	s->want = ++s->sent;
	sf_send(s, "%s", cmd);
}

void sf_cancel(struct sf *s)
{
	if (sf_busy(s))
		sf_send(s, "stop\n");
	s->want = 0;
}

void sf_newgame(struct sf *s)
{
	sf_send(s, "ucinewgame\nisready\n");
}

static int sf_line(struct sf *s, char *l)
{
	if (!strcmp(l, "readyok")) {
		s->ready = 1;
		return 0;
	}
	if (!strncmp(l, "bestmove ", 9)) {
		s->done++;
		if (s->done != s->want)
			return 0;
		snprintf(s->best, sizeof(s->best), "%.5s", l + 9);
		s->best[strcspn(s->best, " ")] = 0;
		return 1;
	}
	if (!strncmp(l, "info ", 5) && s->sent == s->want) {
		char *t = strstr(l, " depth ");
		if (t)
			s->depth = atoi(t + 7);
		if ((t = strstr(l, " score cp ")))
			s->score = atoi(t + 10), s->mate = 0;
		else if ((t = strstr(l, " score mate ")))
			s->mate = atoi(t + 12);
	}
	return 0;
}

int sf_read(struct sf *s)
{
	int got = 0;
	if (s->out < 0)
		return -1;
	for (;;) {
		ssize_t n = read(s->out, s->line + s->len, sizeof(s->line) - 1 - (size_t)s->len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			break; /* EAGAIN: all read */
		if (n == 0) { /* it exited or crashed */
			sf_kill(s);
			return got ? 1 : -1;
		}
		s->len += (int)n;
		s->line[s->len] = 0;
		char *start = s->line, *nl;
		while ((nl = strchr(start, '\n'))) {
			*nl = 0;
			if (nl > start && nl[-1] == '\r')
				nl[-1] = 0;
			got |= sf_line(s, start);
			start = nl + 1;
		}
		s->len -= (int)(start - s->line);
		memmove(s->line, start, (size_t)s->len);
		if (s->len >= (int)sizeof(s->line) - 1)
			s->len = 0; /* an absurd line: drop it */
	}
	return got;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* luxterm-relay: puts an interactive SSH login on the wall (design 9.6.6).
 *
 * Started by /usr/share/luxterm/login.sh (sourced from /etc/profile) for interactive SSH logins
 * only: a tty and SSH_CONNECTION. It asks luxtermd whether the session can be shown, then runs the
 * login shell on a second pty, copies the pty's output to the SSH channel and to the wall, copies
 * the laptop's keys into the pty (telling the wall only *when* a key was typed, never which) and
 * forwards window sizes: the pty gets the smaller of the laptop window and the wall's pane.
 *
 * SSH is the lifeline to the projector, so:
 *   - anything that fails before the shell runs (no daemon, no answer within 0.7 s, the wall is
 *     full, no pty, fork) exits with 222 and the login continues as a plain shell;
 *   - the wall can never slow or stop the session: the copy to the wall is non-blocking with a
 *     bounded buffer; a wall that does not keep up, closes, or crashes is dropped silently and the
 *     relay goes on as a plain pass-through;
 *   - the laptop's terminal is restored on every exit, also on a crash (and login.sh restores
 *     the saved stty settings once more);
 *   - `nomirror` (luxterm-relay --detach) detaches the session from the wall.
 * Exit status: 222 = not mirrored (continue in the calling shell), 223 = the relay failed after
 * the shell had started (login.sh continues with a plain shell and says so), otherwise the
 * shell's status (0..127; 1 for anything else). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "proto.h"

#define OUTQ	(256 * 1024)		/* what the wall may lag behind before it is dropped */

static struct termios orig;
static int have_orig, master = -1, sock = -1, tty = -1, sigp[2] = { -1, -1 };
static int lap_c, lap_r, wall_c, wall_r, cur_c, cur_r, mirrored;
static pid_t child;
static int shell_status, shell_done;	/* the shell's wait status, once it has been reaped */
static uint8_t keybuf[4096], outbuf[16384], *sq, rx[256];
static size_t keylen, outlen, sqlen, rxlen;

static uint32_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000);	/* 32-bit time_t: no signed overflow */
}

static void restore_tty(void)
{
	if (have_orig)
		tcsetattr(0, TCSANOW, &orig);
}

static void on_fatal(int sig)
{
	restore_tty();
	if (child > 0)
		kill(-child, SIGHUP);
	(void)sig;
	_exit(LT_CRASHED);		/* login.sh: "the relay stopped; this is a plain shell" */
}

static void on_sig(int sig)
{
	uint8_t b = (uint8_t)sig;
	int e = errno;

	(void)!write(sigp[1], &b, 1);
	errno = e;
}

/* ---------------------------------------------------------------- to the wall */
static void detach(void)
{
	if (sock >= 0)
		close(sock);
	sock = -1;
	mirrored = 0;
	sqlen = rxlen = 0;
}

static void apply_size(void);

static void from_wall(void)		/* messages from luxtermd: the wall's size for this session */
{
	ssize_t k = recv(sock, rx + rxlen, sizeof(rx) - rxlen, MSG_DONTWAIT);
	size_t off = 0;

	if (k <= 0) {
		if (k == 0 || (errno != EAGAIN && errno != EINTR))
			detach();		/* the wall went away: carry on without it */
		return;
	}
	rxlen += (size_t)k;
	while (rxlen - off >= 4 && rxlen - off >= 4 + lt_len(rx + off)) {
		size_t len = lt_len(rx + off);
		char t[64];

		if (len >= sizeof(t)) {
			detach();
			return;
		}
		memcpy(t, rx + off + 4, len);
		t[len] = 0;
		if (rx[off] == M_SIZE && sscanf(t, "%d %d", &wall_c, &wall_r) == 2)
			apply_size();
		off += 4 + len;
	}
	if (rxlen - off >= 4 && lt_len(rx + off) > sizeof(rx) - 4) {
		detach();
		return;
	}
	memmove(rx, rx + off, rxlen - off);
	rxlen -= off;
}

static void queue(int type, const void *p, size_t n)
{
	do {
		size_t k = n > LT_MAXMSG ? LT_MAXMSG : n;

		if (!mirrored)
			return;
		if (sqlen + 4 + k > OUTQ) {		/* the wall does not keep up: drop it, not the session */
			detach();
			return;
		}
		lt_hdr(sq + sqlen, type, k);
		if (k)
			memcpy(sq + sqlen + 4, p, k);
		sqlen += 4 + k;
		p = (const uint8_t *)p + k;
		n -= k;
	} while (n);
}

static void queue_text(int type, const char *s) { queue(type, s, strlen(s)); }

static void send_laptop_size(void)	/* M_WINSZ: the laptop window, for the wall's layout */
{
	char t[32];

	snprintf(t, sizeof(t), "%d %d", lap_c, lap_r);
	queue_text(M_WINSZ, t);
}

static void send_applied(void)		/* M_APPLIED: the size the pty has now */
{
	char t[32];

	snprintf(t, sizeof(t), "%d %d", cur_c, cur_r);
	queue_text(M_APPLIED, t);
}

static void flush_sock(void);

/* the last message to the wall, sent at once (the socket is closed right after) */
static void say_bye(void)
{
	if (mirrored) {
		queue(M_BYE, "", 0);
		flush_sock();
	}
}

static void flush_sock(void)
{
	ssize_t n;

	if (!mirrored || !sqlen)
		return;
	n = send(sock, sq, sqlen, MSG_DONTWAIT | MSG_NOSIGNAL);
	if (n < 0) {
		if (errno != EAGAIN && errno != EINTR)
			detach();
		return;
	}
	memmove(sq, sq + n, sqlen - (size_t)n);
	sqlen -= (size_t)n;
}

/* the pty's size: the smaller of the laptop window and the wall's pane while mirrored */
static void apply_size(void)
{
	struct winsize ws;
	int c = lap_c, r = lap_r;

	if (mirrored && wall_c > 0 && wall_r > 0) {
		if (!c || wall_c < c) c = wall_c;
		if (!r || wall_r < r) r = wall_r;
	}
	if (c <= 0 || r <= 0 || (c == cur_c && r == cur_r))
		return;
	memset(&ws, 0, sizeof(ws));
	ws.ws_col = (unsigned short)c;
	ws.ws_row = (unsigned short)r;
	if (ioctl(master, TIOCSWINSZ, &ws))
		return;
	cur_c = c; cur_r = r;
	if (mirrored)
		send_applied();
}

static void laptop_size(void)
{
	struct winsize ws;

	if (!ioctl(0, TIOCGWINSZ, &ws) && ws.ws_col && ws.ws_row) {
		lap_c = ws.ws_col;
		lap_r = ws.ws_row;
	}
}

/* connect and ask; 0 = mirrored with the wall's size, 1 = the wall is full, -1 = no wall */
static int hello(void)
{
	struct sockaddr_un a;
	struct pollfd pf;
	uint8_t buf[128];
	char t[200], from[48] = "", user[24];
	const char *sc = getenv("SSH_CONNECTION"), *u = getenv("USER");
	size_t got = 0;
	uint32_t t0;
	int fl;

	sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (sock < 0)
		return -1;
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", lt_sock_path());
	fl = fcntl(sock, F_GETFL);
	fcntl(sock, F_SETFL, fl | O_NONBLOCK);
	if (connect(sock, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS)
		goto fail;
	if (sc)
		snprintf(from, sizeof(from), "%.*s", (int)strcspn(sc, " "), sc);
	if (!u || !*u)
		u = getenv("LOGNAME");
	snprintf(user, sizeof(user), "%s", u && *u ? u : "root");
	snprintf(t, sizeof(t), "from=%s user=%s cols=%d rows=%d pid=%d", from, user, lap_c, lap_r, (int)getpid());
	lt_hdr(buf, M_HELLO, strlen(t));
	memcpy(buf + 4, t, strlen(t));
	pf.fd = sock; pf.events = POLLOUT;
	if (poll(&pf, 1, 300) <= 0 || send(sock, buf, 4 + strlen(t), MSG_NOSIGNAL) != (ssize_t)(4 + strlen(t)))
		goto fail;
	t0 = now_ms();
	while (got < 4 || got < 4 + lt_len(buf)) {
		int left = 700 - (int)(now_ms() - t0);
		ssize_t n;

		pf.events = POLLIN;
		if (left <= 0 || poll(&pf, 1, left) <= 0)
			goto fail;
		n = recv(sock, buf + got, sizeof(buf) - 1 - got, 0);
		if (n <= 0)
			goto fail;
		got += (size_t)n;
		if (got >= 4 && lt_len(buf) > sizeof(buf) - 5)
			goto fail;
	}
	buf[4 + lt_len(buf)] = 0;
	if (buf[0] == M_FULL) {
		close(sock);
		sock = -1;
		return 1;
	}
	if (buf[0] != M_ACCEPT || sscanf((char *)buf + 4, "%*d %d %d", &wall_c, &wall_r) != 2)
		goto fail;
	return 0;
fail:
	close(sock);
	sock = -1;
	return -1;
}

/* ---------------------------------------------------------------- nomirror */
static int cmd_detach(void)
{
	const char *e = getenv("LUXTERM_RELAY");
	char path[64], comm[32] = "";
	int pid = e ? atoi(e) : 0;
	FILE *f;

	snprintf(path, sizeof(path), "/proc/%d/comm", pid);
	if (pid > 1 && (f = fopen(path, "r"))) {
		if (!fgets(comm, sizeof(comm), f))
			comm[0] = 0;
		fclose(f);
	}
	if (pid <= 1 || strncmp(comm, "luxterm-relay", 13) || kill(pid, SIGUSR1)) {
		printf("nomirror: this session is not shown on the wall.\n");
		return 1;
	}
	usleep(100000);
	printf("This session is no longer shown on the wall.\n");
	return 0;
}

/* ---------------------------------------------------------------- the session */
static int start_shell(void)
{
	struct winsize ws;
	const char *shell = getenv("SHELL"), *slash;
	char *sname, argv0[64], rp[16];
	int slave;

	master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (master < 0 || grantpt(master) || unlockpt(master) || !(sname = ptsname(master)))
		return -1;
	slave = open(sname, O_RDWR | O_NOCTTY);
	if (slave < 0)
		return -1;
	if (have_orig)
		tcsetattr(slave, TCSANOW, &orig);	/* the laptop's settings, as dropbear made them */
	apply_size();
	if (!cur_c) {
		memset(&ws, 0, sizeof(ws));
		ws.ws_col = 80; ws.ws_row = 24;
		ioctl(master, TIOCSWINSZ, &ws);
	}
	if (!shell || access(shell, X_OK))
		shell = "/bin/sh";
	slash = strrchr(shell, '/');
	snprintf(argv0, sizeof(argv0), "-%s", slash ? slash + 1 : shell);
	snprintf(rp, sizeof(rp), "%d", (int)getpid());
	child = fork();
	if (child < 0) {
		close(slave);
		return -1;
	}
	if (!child) {
		sigset_t none;

		setsid();
		ioctl(slave, TIOCSCTTY, 0);
		dup2(slave, 0); dup2(slave, 1); dup2(slave, 2);
		if (slave > 2)
			close(slave);
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		signal(SIGPIPE, SIG_DFL); signal(SIGINT, SIG_DFL); signal(SIGQUIT, SIG_DFL); signal(SIGTSTP, SIG_DFL);
		setenv("LUXTERM_RELAY", rp, 1);	/* login.sh: no second relay, `nomirror` */
		execl(shell, argv0, (char *)NULL);
		_exit(127);
	}
	close(slave);
	return 0;
}

/* ---------------------------------------------------------------- the relay loop */
/* the laptop's terminal becomes the relay's: our own non-blocking descriptor for it, the signal
 * handlers, the notice, and raw mode (the shell's pty does the line editing now) */
static void enter_session(void)
{
	struct termios raw;
	struct sigaction sa;
	char *tn = ttyname(0);
	int fl;

	tty = tn ? open(tn, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC) : -1;	/* our own, non-blocking */
	if (tty < 0)
		tty = 0;
	fl = fcntl(master, F_GETFL);
	fcntl(master, F_SETFL, fl | O_NONBLOCK);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_fatal;
	sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); sigaction(SIGILL, &sa, NULL);
	sigaction(SIGFPE, &sa, NULL); sigaction(SIGABRT, &sa, NULL);
	sa.sa_handler = on_sig;
	sa.sa_flags = SA_RESTART;
	sigaction(SIGWINCH, &sa, NULL); sigaction(SIGCHLD, &sa, NULL); sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
	signal(SIGINT, SIG_IGN); signal(SIGQUIT, SIG_IGN); signal(SIGTSTP, SIG_IGN);
	printf("This session is shown on the wall of luxmips. Type nomirror to stop.\n");
	fflush(stdout);
	if (have_orig) {
		raw = orig;
		cfmakeraw(&raw);
		tcsetattr(0, TCSANOW, &raw);
	}
}

/* the signals on_sig() passed through the pipe; 1 when SIGTERM or SIGHUP ends the relay */
static int handle_signals(void)
{
	uint8_t s[16];
	ssize_t k = read(sigp[0], s, sizeof(s)), j;

	for (j = 0; j < k; j++) {
		if (s[j] == SIGWINCH) {
			laptop_size();
			send_laptop_size();
			apply_size();
		} else if (s[j] == SIGUSR1) {	/* nomirror */
			say_bye();
			detach();
			apply_size();
		} else if (s[j] == SIGCHLD) {
			if (waitpid(child, &shell_status, WNOHANG) == child)
				shell_done = 1;
		} else if (s[j] == SIGTERM || s[j] == SIGHUP) {
			kill(-child, SIGHUP);
			restore_tty();
			return 1;
		}
	}
	return 0;
}

/* the laptop's keys into the pty; the wall learns only when one was typed (at most every
 * 100 ms), never which. -1: the laptop went away (the shell has been sent SIGHUP). */
static int pump_keys(short revents)
{
	static uint32_t last_key;

	if (revents & POLLIN) {
		ssize_t k = read(tty, keybuf + keylen, sizeof(keybuf) - keylen);

		if (k > 0) {
			uint32_t t = now_ms();

			keylen += (size_t)k;
			if (t - last_key >= 100) {	/* when, never which */
				last_key = t;
				queue(M_KEY, "", 0);
			}
		} else if (k == 0 || (errno != EAGAIN && errno != EINTR)) {
			kill(-child, SIGHUP);	/* the laptop went away */
			return -1;
		}
	}
	if (revents & (POLLHUP | POLLERR) && !(revents & POLLIN)) {
		kill(-child, SIGHUP);
		return -1;
	}
	if (keylen) {
		ssize_t k = write(master, keybuf, keylen);

		if (k > 0) {
			memmove(keybuf, keybuf + k, keylen - (size_t)k);
			keylen -= (size_t)k;
		}
	}
	return 0;
}

/* the pty's output to the laptop, and a copy to the wall. The pty is read only once the previous
 * read has reached the laptop, so a slow laptop holds the shell back and loses nothing; the wall
 * never holds anything back (queue() drops it instead). -1: the session is over (the shell has
 * gone, or the laptop's terminal failed). */
static int pump_output(short revents)
{
	if (revents & (POLLIN | POLLHUP | POLLERR) && !outlen) {
		ssize_t k = read(master, outbuf, sizeof(outbuf));

		if (k > 0) {
			outlen = (size_t)k;
			queue(M_OUT, outbuf, outlen);
		} else if (k == 0 || errno == EIO) {
			if (!shell_done && waitpid(child, &shell_status, 0) == child)
				shell_done = 1;
			if (!outlen)
				return -1;
		}
	}
	if (outlen) {
		ssize_t k = write(tty, outbuf, outlen);

		if (k > 0) {
			memmove(outbuf, outbuf + k, outlen - (size_t)k);
			outlen -= (size_t)k;
		} else if (k < 0 && errno != EAGAIN && errno != EINTR) {
			kill(-child, SIGHUP);
			return -1;
		}
	}
	return 0;
}

/* the wall is told, the laptop's terminal restored; the exit status as the header describes */
static int finish(uint32_t t_start)
{
	say_bye();
	restore_tty();
	if (!shell_done && child > 0) {		/* the laptop left: give the shell a moment */
		int i;

		for (i = 0; i < 20 && waitpid(child, &shell_status, WNOHANG) != child; i++)
			usleep(50000);
	}
	if (WIFEXITED(shell_status) && WEXITSTATUS(shell_status) == 127 && now_ms() - t_start < 2000)
		return LT_CRASHED;		/* the shell could not even start: keep the plain login */
	if (WIFEXITED(shell_status) && WEXITSTATUS(shell_status) < 128)
		return WEXITSTATUS(shell_status);
	return 1;
}

int main(int argc, char **argv)
{
	uint32_t t_start;
	int rc;

	if (argc > 1 && !strcmp(argv[1], "--detach"))
		return cmd_detach();
	if (!isatty(0) || !isatty(1) || getenv("LUXTERM_RELAY") || !getenv("SSH_CONNECTION") ||
	    !access("/etc/luxterm.disable", F_OK))
		return LT_FALLBACK;
	signal(SIGPIPE, SIG_IGN);
	laptop_size();
	rc = hello();
	if (rc == 1) {
		printf("The wall is full; this session is not shown.\n");
		return LT_FALLBACK;
	}
	if (rc < 0 || !(sq = malloc(OUTQ)))
		return LT_FALLBACK;
	mirrored = 1;
	if (!tcgetattr(0, &orig))
		have_orig = 1;
	t_start = now_ms();
	if (pipe2(sigp, O_CLOEXEC | O_NONBLOCK) || start_shell()) {
		if (child <= 0) {
			detach();
			return LT_FALLBACK;
		}
	}
	enter_session();
	send_laptop_size();
	send_applied();
	for (;;) {
		struct pollfd pf[4];
		int n = 0, ip_tty = -1, ip_m = -1, ip_s = -1;

		pf[n].fd = sigp[0]; pf[n].events = POLLIN; n++;
		ip_tty = n;
		pf[n].fd = tty;
		pf[n].events = (keylen < sizeof(keybuf) ? POLLIN : 0) | (outlen ? POLLOUT : 0);
		n++;
		ip_m = n;
		pf[n].fd = master;
		pf[n].events = (!outlen ? POLLIN : 0) | (keylen ? POLLOUT : 0);
		n++;
		if (mirrored) {
			ip_s = n;
			pf[n].fd = sock;
			pf[n].events = POLLIN | (sqlen ? POLLOUT : 0);
			n++;
		}
		rc = poll(pf, (nfds_t)n, shell_done ? 200 : -1);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (!rc && shell_done && !outlen)
			break;			/* the shell is gone and nothing more comes */
		if ((pf[0].revents & POLLIN) && handle_signals())
			return 1;
		if (pump_keys(pf[ip_tty].revents) || pump_output(pf[ip_m].revents))
			break;
		if (ip_s >= 0 && mirrored) {
			if (pf[ip_s].revents & POLLIN)
				from_wall();
			else if (pf[ip_s].revents & (POLLHUP | POLLERR))
				detach();
		}
		flush_sock();
	}
	return finish(t_start);
}

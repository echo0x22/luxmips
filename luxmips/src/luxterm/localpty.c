/* SPDX-License-Identifier: GPL-2.0-only */
/* The local shell: /bin/sh as a root login on a pty that luxtermd owns, shown as the wall session
 * "Local terminal". The projector's keyboard types only into this session; the ptys of mirrored
 * SSH logins belong to their relays and never get the projector's keys. */
#define _GNU_SOURCE
#include "lt.h"
#include "localpty.h"
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static int master = -1, session = -1;
int local_fd(void) { return master; }
int local_session(void) { return session; }

void local_close(void)
{
	if (master >= 0) close(master); /* hang up the controlling terminal */
	if (session >= 0) wall_sess_end(session);
	master = session = -1;
}

int local_start(void)
{
	int cols, rows;
	if (master >= 0) return session;
	session = wall_sess_new("projector", "Local terminal", 0, 0, &cols, &rows);
	if (session < 0) return -1;
	struct winsize size = { .ws_col = cols, .ws_row = rows };
	pid_t pid = forkpty(&master, NULL, NULL, &size);
	if (pid < 0) {
		local_close();
		return -1;
	}
	if (!pid) {
		sigset_t unblocked;
		sigemptyset(&unblocked);
		sigprocmask(SIG_SETMASK, &unblocked, NULL);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGCHLD, SIG_DFL);
		setenv("TERM", "xterm", 1);
#ifdef LUXTERM_PTY_TEST
		execl("/bin/cat", "cat", (char *)NULL);
#else
		/* the projector's own shell, whoever started luxtermd: a daemon restarted from an SSH login
		 * inherited SSH_CONNECTION, and the profile then mirrored this shell as a second, SSH, pane */
		unsetenv("SSH_CONNECTION");
		unsetenv("SSH_CLIENT");
		unsetenv("SSH_TTY");
		unsetenv("SSH_AUTH_SOCK");
		unsetenv("LUXTERM_RELAY");
		setenv("USER", "root", 1);
		setenv("LOGNAME", "root", 1);
		setenv("HOME", "/root", 1);
		setenv("PATH", "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin", 1);
		(void)!chdir("/root");
		execl("/bin/sh", "-sh", (char *)NULL);
#endif
		_exit(127);
	}
	if (fcntl(master, F_SETFD, FD_CLOEXEC) < 0 || fcntl(master, F_SETFL, O_NONBLOCK) < 0) {
		local_close();
		return -1;
	}
	return session;
}

int local_private(void)
{
	struct termios mode;
	/* a password prompt (getpass, passwd, ssh): echo off in canonical mode. A line editor (ash,
	 * bash) turns echo off too, but also ICANON, and echoes itself: that is not a secret */
	return master < 0 || tcgetattr(master, &mode) || (!(mode.c_lflag & ECHO) && (mode.c_lflag & ICANON));
}
int local_line(const char *input)
{
	char line[130];
	size_t n = strlen(input);
	if (master < 0 || n > sizeof(line) - 1) return -1;
	memcpy(line, input, n);
	line[n++] = '\r';
	ssize_t sent;
	do { sent = write(master, line, n); } while (sent < 0 && errno == EINTR);
	explicit_bzero(line, sizeof(line));
	if (sent != (ssize_t)n) {
		/* A partial command must never be resent into the same input queue. */
		if (sent > 0) local_close();
		return -1;
	}
	wall_sess_key(session);
	return 0;
}
int local_write(const void *buf, size_t n)
{
	const uint8_t *p = buf;
	if (master < 0 || !n) return -1;
	while (n) {
		ssize_t w = write(master, p, n);
		if (w < 0) {
			if (errno == EINTR) continue;
			if (errno == EAGAIN) break;
			local_close();
			return -1;
		}
		p += w;
		n -= (size_t)w;
	}
	wall_sess_key(session);
	return 0;
}
void local_resize(int cols, int rows)
{
	struct winsize size = { .ws_col = cols, .ws_row = rows };
	if (master >= 0 && !ioctl(master, TIOCSWINSZ, &size)) wall_sess_resized(session, cols, rows);
}
void local_read(void)
{
	uint8_t buf[4096];
	ssize_t n = read(master, buf, sizeof(buf));
	if (n > 0) wall_sess_output(session, buf, n);
	else if (!n || (errno != EINTR && errno != EAGAIN)) local_close();
}

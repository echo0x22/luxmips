/* SPDX-License-Identifier: GPL-2.0-only */
/* luxterm: the Terminal app (Apps > System > Terminal). It asks luxtermd to show the wall and
 * waits until the person leaves it (BACK held 1 s, or INPUT); closing it gives the screen back.
 *   luxterm              show the wall (what the menu runs)
 *   luxterm --for N      show it for N seconds, then leave (testing over SSH)
 *   luxterm --status     sessions and paint statistics */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include "proto.h"

static int dial(void)
{
	struct sockaddr_un a;
	int i, fd;

	for (i = 0; i < 20; i++) {	/* just after boot the daemon may still be starting */
		fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (fd < 0)
			return -1;
		memset(&a, 0, sizeof(a));
		a.sun_family = AF_UNIX;
		snprintf(a.sun_path, sizeof(a.sun_path), "%s", lt_sock_path());
		if (!connect(fd, (struct sockaddr *)&a, sizeof(a)))
			return fd;
		close(fd);
		if (i == 0 && errno == ENOENT && !access("/etc/lux.d/58-luxterm.sh", X_OK))
			(void)!system("/etc/lux.d/58-luxterm.sh >/dev/null 2>&1");
		usleep(150000);
	}
	return -1;
}

static void quit(int s) { (void)s; _exit(0); }

int main(int argc, char **argv)
{
	uint8_t h[4], buf[4096];
	int fd, secs = -1, status = argc > 1 && !strcmp(argv[1], "--status");
	struct pollfd pf[2];
	struct stat st;
	int npf = 1;
	ssize_t n;

	if (argc > 2 && !strcmp(argv[1], "--for"))
		secs = atoi(argv[2]);
	signal(SIGTERM, quit); signal(SIGINT, quit); signal(SIGHUP, quit);
	signal(SIGPIPE, SIG_IGN);
	fd = dial();
	if (fd < 0) {
		fprintf(stderr, "luxterm: the wall is not running (luxtermd, /etc/lux.d/58-luxterm.sh)\n");
		return 1;
	}
	lt_hdr(h, status ? M_STATUS : M_VIEW, 0);
	if (write(fd, h, 4) != 4)
		return 1;
	pf[0].fd = fd;
	pf[0].events = POLLIN;
	/* started over SSH without a tty: when that connection goes, leave too (the menu gives us
	 * /dev/null, which is not watched) */
	if (!status && !fstat(0, &st) && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode))) {
		pf[1].fd = 0;
		pf[1].events = POLLIN;
		npf = 2;
	}
	for (;;) {
		int r = poll(pf, (nfds_t)npf, secs >= 0 ? secs * 1000 : -1);

		if (r == 0)
			return 0;		/* --for: time is up; closing gives the screen back */
		if (npf == 2 && pf[1].revents) {
			char b[256];

			if (pf[1].revents & (POLLHUP | POLLERR) || read(0, b, sizeof(b)) <= 0)
				return 0;	/* the SSH connection that started us is gone */
		}
		if (pf[0].revents)
			break;
	}
	n = read(fd, buf, sizeof(buf) - 1);
	if (n < 4)
		return 0;
	buf[n] = 0;
	if (buf[0] == M_STATUS) {
		size_t want = lt_len(buf), got = (size_t)n - 4;

		fwrite(buf + 4, 1, got, stdout);
		while (got < want && (n = read(fd, buf, sizeof(buf))) > 0) {
			fwrite(buf, 1, (size_t)n, stdout);
			got += (size_t)n;
		}
		return 0;
	}
	if (buf[0] == M_BUSY) {
		fprintf(stderr, "luxterm: %s\n", (char *)buf + 4);
		return 1;
	}
	return 0;				/* M_ENDED: the person left */
}

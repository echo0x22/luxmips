/* SPDX-License-Identifier: GPL-2.0-only */
/* luxtermd: the wall for SSH sessions (design 9.6), started at boot by /etc/lux.d/58-luxterm.sh.
 *
 * Listens on /run/luxterm.sock. Each interactive SSH login connects through luxterm-relay and
 * streams what it prints; luxtermd keeps one emulator per session all the time (parsing only
 * while nothing is shown) and asks the relays for the pty sizes the wall needs. The Terminal app
 * (luxterm, from the menu or by hand) connects with VIEW: the wall takes the screen (a VT of its
 * own, see disp_dev.c), reads the remote (not grabbed: VOL stays with luxvol) and gives the screen
 * back when the person holds BACK or presses INPUT, or when the app's connection closes.
 *
 * Usage: luxtermd [-d /usr/share/luxterm/luxterm.dat] [-s /run/luxterm.sock] */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/input.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lt.h"
#include "proto.h"
#include "localpty.h"

#define MAXCL	24
enum { CL_NEW, CL_RELAY, CL_APP };
struct client {
	int fd, kind, sess;
	uint8_t *buf;
	size_t len;
};
static struct client CL[MAXCL];
static int lfd = -1, sfd = -1, viewer = -1;
static int infd[8], generic_pad[8], is_kbd[8], ninput;
static int mod_shift, mod_ctrl, mod_caps;
static const char *sock_path = LT_SOCK;

/* ---------------------------------------------------------------- facts for the waiting screen */
static char fingerprint[96];

static void read_fingerprint(void)
{
	static const char *const keys[] = { "/etc/dropbear/dropbear_ed25519_host_key", "/etc/dropbear/dropbear_ecdsa_host_key", "/etc/dropbear/dropbear_rsa_host_key" };
	char cmd[160], line[256];
	unsigned i;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]) && !fingerprint[0]; i++) {
		FILE *p;

		if (access(keys[i], R_OK))
			continue;
		snprintf(cmd, sizeof(cmd), "dropbearkey -y -f %s 2>/dev/null", keys[i]);
		p = popen(cmd, "r");
		if (!p)
			continue;
		while (fgets(line, sizeof(line), p))
			if (!strncmp(line, "Fingerprint: ", 13)) {
				line[strcspn(line, "\r\n")] = 0;
				snprintf(fingerprint, sizeof(fingerprint), "%s", line + 13);
			}
		pclose(p);
	}
}

static void wifi_ssid(char *out, size_t cap)
{
	struct sockaddr_un a, me;
	char buf[1024], *p;
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	ssize_t n;
	struct pollfd pf;

	out[0] = 0;
	if (fd < 0)
		return;
	memset(&me, 0, sizeof(me));
	me.sun_family = AF_UNIX;
	snprintf(me.sun_path, sizeof(me.sun_path), "/run/luxterm-wpa-%d", (int)getpid());
	unlink(me.sun_path);
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	snprintf(a.sun_path, sizeof(a.sun_path), "/run/wpa_supplicant/wlan0");
	if (bind(fd, (struct sockaddr *)&me, sizeof(me)) || connect(fd, (struct sockaddr *)&a, sizeof(a)) ||
	    send(fd, "STATUS", 6, 0) != 6)
		goto out;
	pf.fd = fd; pf.events = POLLIN;
	if (poll(&pf, 1, 100) <= 0)
		goto out;
	n = recv(fd, buf, sizeof(buf) - 1, 0);
	if (n <= 0)
		goto out;
	buf[n] = 0;
	for (p = buf; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL)
		if (!strncmp(p, "ssid=", 5)) {
			size_t k = strcspn(p + 5, "\n");

			snprintf(out, cap, "%.*s", (int)(k < cap - 1 ? k : cap - 1), p + 5);
			break;
		}
out:
	close(fd);
	unlink(me.sun_path);
}

static void local_ip(char *out, size_t cap)
{
	struct ifaddrs *ifa, *i;

	out[0] = 0;
	if (getifaddrs(&ifa))
		return;
	for (i = ifa; i; i = i->ifa_next)		/* wlan0 first, then any other non-loopback IPv4 */
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, "wlan0"))
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, (socklen_t)cap);
	for (i = ifa; i && !out[0]; i = i->ifa_next)
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && strcmp(i->ifa_name, "lo"))
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, (socklen_t)cap);
	freeifaddrs(ifa);
}

/* local time for the clock: the menu's tz= (a POSIX TZ string), else /etc/TZ when it holds a POSIX
 * string; otherwise TZ stays unset and glibc reads /etc/localtime (UTC without it). A zone name
 * such as "Area/City" is not used: it would need zoneinfo files. */
static void timezone_once(void)
{
	static int done;
	char line[160];
	FILE *f;

	if (done++ || getenv("TZ"))
		return;
	if ((f = fopen("/etc/luxmenu.conf", "r"))) {	/* the menu's setting, read only */
		while (fgets(line, sizeof(line), f))
			if (!strncmp(line, "tz=", 3)) {
				line[strcspn(line, "\r\n")] = 0;
				if (line[3] && !strchr(line + 3, '/'))
					setenv("TZ", line + 3, 1);
			}
		fclose(f);
	}
	if (!getenv("TZ") && (f = fopen("/etc/TZ", "r"))) {
		if (fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\r\n")] = 0;
			if (line[0] && !strchr(line, '/'))
				setenv("TZ", line, 1);
		}
		fclose(f);
	}
	tzset();
}

void facts_refresh(struct facts *f)
{
	time_t t = time(NULL);
	struct tm tm;
	char ssid[64];

	timezone_once();
	local_ip(f->ip, sizeof(f->ip));
	wifi_ssid(ssid, sizeof(ssid));
	if (ssid[0] || !f->ip[0])	/* a query that did not answer keeps the last name */
		snprintf(f->ssid, sizeof(f->ssid), "%s", ssid);
	if (gethostname(f->host, sizeof(f->host)))
		snprintf(f->host, sizeof(f->host), "luxmips");
	if (!fingerprint[0])
		read_fingerprint();
	snprintf(f->fp, sizeof(f->fp), "%s", fingerprint);
	f->clock[0] = 0;
	if (localtime_r(&t, &tm) && tm.tm_year + 1900 >= 2025)	/* only once the clock has been set */
		snprintf(f->clock, sizeof(f->clock), "%02d:%02d", tm.tm_hour, tm.tm_min);
}

/* ---------------------------------------------------------------- clients */
static int send_msg(int fd, int type, const void *p, size_t n)
{
	uint8_t buf[4 + 256];

	if (n > 256)
		return -1;
	lt_hdr(buf, type, n);
	if (n)
		memcpy(buf + 4, p, n);
	return send(fd, buf, 4 + n, MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)(4 + n) ? 0 : -1;
}

void host_send_size(int id, int cols, int rows)
{
	char t[32];
	int i, n = snprintf(t, sizeof(t), "%d %d", cols, rows);
	if (id == local_session()) { local_resize(cols, rows); return; }

	for (i = 0; i < MAXCL; i++)
		if (CL[i].fd >= 0 && CL[i].kind == CL_RELAY && CL[i].sess == id)
			send_msg(CL[i].fd, M_SIZE, t, (size_t)n);
}

static void hide(int tell)
{
	if (!wall_shown())
		return;
	wall_hide();
	disp_hide();
	while (ninput)
		close(infd[--ninput]);
	if (viewer >= 0) {
		if (tell && CL[viewer].fd >= 0)
			send_msg(CL[viewer].fd, M_ENDED, NULL, 0);
		viewer = -1;
	}
}

static void drop(int i)
{
	if (CL[i].kind == CL_RELAY && CL[i].sess >= 0)
		wall_sess_end(CL[i].sess);
	if (i == viewer)
		hide(0);
	close(CL[i].fd);
	free(CL[i].buf);
	CL[i].fd = -1;
	CL[i].buf = NULL;
	CL[i].len = 0;
}

static int kv(const char *s, const char *key, char *out, size_t cap)
{
	const char *p = strstr(s, key);
	size_t k;

	if (!p)
		return 0;
	p += strlen(key);
	k = strcspn(p, " \n");
	snprintf(out, cap, "%.*s", (int)(k < cap - 1 ? k : cap - 1), p);
	return 1;
}

#define LONG_BITS	(8 * sizeof(unsigned long))
static int has_bit(const unsigned long *bits, int n) { return (bits[n / LONG_BITS] & (1ul << (n % LONG_BITS))) != 0; }

static void open_inputs(void)
{
	DIR *d = opendir("/dev/input");
	struct dirent *e;

	ninput = 0;
	if (!d)
		return;
	while ((e = readdir(d)) && ninput < 8) {
		char path[300];
		unsigned long ev = 0;
		int fd;

		if (strncmp(e->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (ioctl(fd, EVIOCGBIT(0, sizeof(ev)), &ev) < 0 || !(ev & (1ul << EV_KEY))) {
			close(fd);
			continue;
		}
		char driver[256];
		unsigned long keybits[(KEY_MAX + LONG_BITS - 1) / LONG_BITS];
		memset(keybits, 0, sizeof(keybits));
		snprintf(path, sizeof(path), "/sys/class/input/%s/device/device/driver", e->d_name);
		ssize_t len = readlink(path, driver, sizeof(driver) - 1);
		driver[len < 0 ? 0 : len] = 0;
		generic_pad[ninput] = strstr(driver, "hid-generic") != NULL;
		is_kbd[ninput] = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) >= 0 &&	/* letters and a space bar */
			has_bit(keybits, KEY_A) && has_bit(keybits, KEY_Z) && has_bit(keybits, KEY_SPACE);
		infd[ninput++] = fd;		/* not grabbed: VOL keeps working through luxvol */
	}
	closedir(d);
}

static void show(int i)
{
	if (wall_shown()) {
		send_msg(CL[i].fd, M_BUSY, "the wall is shown already", 25);
		return;
	}
	if (disp_show()) {
		fprintf(stderr, "luxtermd: cannot show: %s\n", disp_err);
		send_msg(CL[i].fd, M_BUSY, disp_err, strlen(disp_err));
		return;
	}
	viewer = i;
	open_inputs();
	wall_show();
	wall_paint(1);
}

static void message(int i, int type, const uint8_t *p, size_t n)
{
	struct client *c = &CL[i];
	char t[256], v[64];

	if (type != M_OUT && n < sizeof(t)) {
		memcpy(t, p, n);
		t[n] = 0;
	} else
		t[0] = 0;
	switch (type) {
	case M_HELLO: {
		char from[48] = "", user[24] = "root";
		int lc = 0, lr = 0, cols, rows;

		kv(t, "from=", from, sizeof(from));
		kv(t, "user=", user, sizeof(user));
		if (kv(t, "cols=", v, sizeof(v))) lc = atoi(v);
		if (kv(t, "rows=", v, sizeof(v))) lr = atoi(v);
		c->kind = CL_RELAY;
		c->sess = wall_sess_new(from, user, lc, lr, &cols, &rows);
		if (c->sess < 0) {
			send_msg(c->fd, M_FULL, NULL, 0);
			fprintf(stderr, "luxtermd: %s@%s not shown: the wall is full\n", user, from);
		} else {
			int k = snprintf(t, sizeof(t), "%d %d %d", c->sess, cols, rows);

			send_msg(c->fd, M_ACCEPT, t, (size_t)k);
			fprintf(stderr, "luxtermd: session %d: %s@%s, wall %dx%d, laptop %dx%d\n", c->sess, user, from, cols, rows, lc, lr);
		}
		break;
	}
	case M_OUT: if (c->kind == CL_RELAY) wall_sess_output(c->sess, p, n); break;
	case M_KEY: if (c->kind == CL_RELAY) wall_sess_key(c->sess); break;
	case M_APPLIED:
		if (c->kind == CL_RELAY) {
			int cols = 0, rows = 0;

			if (sscanf(t, "%d %d", &cols, &rows) == 2)
				wall_sess_resized(c->sess, cols, rows);
		}
		break;
	case M_BYE:
		if (c->kind == CL_RELAY && c->sess >= 0) {
			wall_sess_end(c->sess);
			c->sess = -1;
		}
		break;
	case M_VIEW:
		c->kind = CL_APP;
		show(i);
		break;
	case M_STATUS: {
		static char st[2048];

		wall_status(st, sizeof(st));
		{
			uint8_t h[4];

			lt_hdr(h, M_STATUS, strlen(st));
			if (send(c->fd, h, 4, MSG_NOSIGNAL) == 4)
				(void)!send(c->fd, st, strlen(st), MSG_NOSIGNAL);
		}
		break;
	}
	}
}

static void readable(int i)
{
	struct client *c = &CL[i];
	ssize_t n;
	size_t off = 0;

	n = read(c->fd, c->buf + c->len, LT_MAXMSG + 4 - c->len);
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		drop(i);
		return;
	}
	c->len += (size_t)n;
	while (c->len - off >= 4) {
		size_t len = lt_len(c->buf + off);

		if (len > LT_MAXMSG) {
			drop(i);
			return;
		}
		if (c->len - off < 4 + len)
			break;
		message(i, c->buf[off], c->buf + off + 4, len);
		if (CL[i].fd < 0)
			return;
		off += 4 + len;
	}
	memmove(c->buf, c->buf + off, c->len - off);
	c->len -= off;
}

static void accept_client(void)
{
	int fd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC), i;

	if (fd < 0)
		return;
	for (i = 0; i < MAXCL; i++)
		if (CL[i].fd < 0) {
			CL[i].fd = fd;
			CL[i].kind = CL_NEW;
			CL[i].sess = -1;
			CL[i].len = 0;
			CL[i].buf = malloc(LT_MAXMSG + 4);
			if (!CL[i].buf) {
				close(fd);
				CL[i].fd = -1;
			}
			return;
		}
	close(fd);
}

/* ---------------------------------------------------------------- remote */
static int map_key(int code, int generic)
{
	if (code == (generic ? 0x131 : BTN_SOUTH)) return K_OK;
	if (code == (generic ? 0x132 : BTN_EAST)) return K_BACK;
	if (code == (generic ? 0x139 : BTN_START)) return K_MENU;
	if (code == (generic ? 0x13c : BTN_MODE)) return K_HOME;
	switch (code) {
	case KEY_UP: case BTN_DPAD_UP: return K_UP;
	case KEY_DOWN: case BTN_DPAD_DOWN: return K_DOWN;
	case KEY_LEFT: case BTN_DPAD_LEFT: return K_LEFT;
	case KEY_RIGHT: case BTN_DPAD_RIGHT: return K_RIGHT;
	case KEY_OK: case KEY_ENTER: case KEY_KPENTER: case KEY_SELECT: return K_OK;
	case KEY_EXIT: case KEY_BACK: case KEY_ESC: case KEY_BACKSPACE: return K_BACK;
	case KEY_HOME: case KEY_HOMEPAGE: return K_HOME;
	case KEY_PLAY: case KEY_PLAYPAUSE: case KEY_PAUSE: case KEY_SPACE: return K_PLAY;
	case KEY_MENU: case KEY_COMPOSE: return K_MENU;
	case KEY_VOLUMEUP: case KEY_VOLUMEDOWN: case KEY_MUTE: return K_VOL;
	}
	return K_NONE;
}

/* Direct USB/BT keyboard translation into the local root PTY (universal Terminal). */
static int kbd_to_pty(int code, int value)
{
	static const char row1[] = "1234567890-=", row1s[] = "!@#$%^&*()_+";
	static const char row2[] = "qwertyuiop[]", row2s[] = "QWERTYUIOP{}";
	static const char row3[] = "asdfghjkl;'`", row3s[] = "ASDFGHJKL:\"~";
	static const char row4[] = "\\zxcvbnm,./", row4s[] = "|ZXCVBNM<>?";
	if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT) { mod_shift = value != 0; return 1; }
	if (code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL) { mod_ctrl = value != 0; return 1; }
	if (code == KEY_CAPSLOCK) { if (value == 1) mod_caps = !mod_caps; return 1; }
	if (value == 0) return 0;
	if (code == KEY_ESC && mod_ctrl) return 0; /* let Ctrl+Esc or remote Home leave */
	char seq[8];
	size_t n = 0;
	int ch = 0;
	if (code >= KEY_1 && code <= KEY_EQUAL) ch = (mod_shift ? row1s : row1)[code - KEY_1];
	else if (code >= KEY_Q && code <= KEY_RIGHTBRACE) ch = (mod_shift ? row2s : row2)[code - KEY_Q];
	else if (code >= KEY_A && code <= KEY_GRAVE) ch = (mod_shift ? row3s : row3)[code - KEY_A];
	else if (code >= KEY_BACKSLASH && code <= KEY_SLASH) ch = (mod_shift ? row4s : row4)[code - KEY_BACKSLASH];
	else if (code == KEY_SPACE) ch = ' ';
	else if (code == KEY_TAB) ch = '\t';
	else if (code == KEY_ENTER || code == KEY_KPENTER) ch = '\r';
	else if (code == KEY_BACKSPACE) ch = 0x7f;
	else if (code == KEY_ESC) ch = 0x1b;
	else if (code == KEY_UP) { memcpy(seq, "\x1b[A", 3); n = 3; }
	else if (code == KEY_DOWN) { memcpy(seq, "\x1b[B", 3); n = 3; }
	else if (code == KEY_RIGHT) { memcpy(seq, "\x1b[C", 3); n = 3; }
	else if (code == KEY_LEFT) { memcpy(seq, "\x1b[D", 3); n = 3; }
	else if (code == KEY_HOME) { memcpy(seq, "\x1b[H", 3); n = 3; }
	else if (code == KEY_END) { memcpy(seq, "\x1b[F", 3); n = 3; }
	else if (code == KEY_DELETE) { memcpy(seq, "\x1b[3~", 4); n = 4; }
	else if (code == KEY_PAGEUP) { memcpy(seq, "\x1b[5~", 4); n = 4; }
	else if (code == KEY_PAGEDOWN) { memcpy(seq, "\x1b[6~", 4); n = 4; }
	if (ch) {
		if (mod_caps && ch >= 'a' && ch <= 'z') ch -= 32;
		else if (mod_caps && ch >= 'A' && ch <= 'Z') ch += 32;
		if (mod_ctrl) {
			if (ch >= 'a' && ch <= 'z') ch = ch - 'a' + 1;
			else if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 1;
			else if (ch == '[') ch = 0x1b;
			else if (ch == '\\') ch = 0x1c;
			else if (ch == ']') ch = 0x1d;
		}
		seq[0] = (char)ch;
		n = 1;
	}
	if (!n) return 0;
	if (local_fd() < 0) {
		if (local_start() < 0) return 1;
	}
	local_write(seq, n);
	return 1;
}

static void read_input(int fd, int generic, int kbd)
{
	struct input_event ev[16];
	ssize_t n;
	int i;

	while ((n = read(fd, ev, sizeof(ev))) > 0)
		for (i = 0; i < n / (ssize_t)sizeof(ev[0]); i++) {
			if (ev[i].type == EV_KEY) {
				if (kbd && ev[i].code != KEY_VOLUMEUP && ev[i].code != KEY_VOLUMEDOWN &&
				    ev[i].code != KEY_MUTE && ev[i].code != KEY_F12) {
					if (ev[i].code == KEY_ESC && local_fd() < 0) {
						wall_key(K_BACK, ev[i].value, now_ms());
						continue;
					}
					if (kbd_to_pty(ev[i].code, ev[i].value))
						continue;
				}
				if (kbd && ev[i].code == KEY_F12 && ev[i].value == 1) {
					wall_key(K_HOME, 1, now_ms());
					continue;
				}
				int k = map_key(ev[i].code, generic);

				if (k != K_NONE)
					wall_key(k, ev[i].value, now_ms());
			} else if (ev[i].type == EV_ABS && (ev[i].code == ABS_HAT0X || ev[i].code == ABS_HAT0Y)) {
				int v = ev[i].value;	/* a pad's D-pad */

				if (v)
					wall_key(ev[i].code == ABS_HAT0X ? (v < 0 ? K_LEFT : K_RIGHT) : (v < 0 ? K_UP : K_DOWN), 1, now_ms());
			}
		}
}

/* ---------------------------------------------------------------- main */
int main(int argc, char **argv)
{
	const char *dat = "/usr/share/luxterm/luxterm.dat";
	struct sockaddr_un a;
	sigset_t ss;
	int o, i;

	while ((o = getopt(argc, argv, "d:s:")) != -1) {
		if (o == 'd') dat = optarg;
		else if (o == 's') sock_path = optarg;
		else {
			fprintf(stderr, "usage: luxtermd [-d luxterm.dat] [-s socket]\n");
			return 2;
		}
	}
	signal(SIGPIPE, SIG_IGN);
	if (nice(5) < 0)		/* the sessions come first: the wall never slows them */
		perror("luxtermd: nice");
	if (assets_load(dat))
		return 1;
	disp_fatal_handlers();
	for (i = 0; i < MAXCL; i++)
		CL[i].fd = -1;
	wall_init();
	sigemptyset(&ss);
	sigaddset(&ss, SIGTERM); sigaddset(&ss, SIGINT); sigaddset(&ss, SIGHUP);
	sigaddset(&ss, SIGCHLD); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2);
	sigprocmask(SIG_BLOCK, &ss, NULL);
	sfd = signalfd(-1, &ss, SFD_NONBLOCK | SFD_CLOEXEC);
	lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", sock_path);
	unlink(sock_path);
	if (lfd < 0 || sfd < 0 || bind(lfd, (struct sockaddr *)&a, sizeof(a)) || listen(lfd, 16)) {
		perror("luxtermd: socket");
		return 1;
	}
	chmod(sock_path, 0600);
	read_fingerprint();
	fprintf(stderr, "luxtermd: listening on %s\n", sock_path);
	for (;;) {
		struct pollfd pf[3 + MAXCL + 8];
		int idx[3 + MAXCL + 8], n = 0, t, base_in, pty_index = -1;

		pf[n].fd = sfd; pf[n].events = POLLIN; idx[n++] = -1;
		pf[n].fd = lfd; pf[n].events = POLLIN; idx[n++] = -2;
		for (i = 0; i < MAXCL; i++)
			if (CL[i].fd >= 0) { pf[n].fd = CL[i].fd; pf[n].events = POLLIN; idx[n++] = i; }
		if (local_fd() >= 0) {
			pty_index = n;
			pf[n].fd = local_fd(); pf[n].events = POLLIN; idx[n++] = -4;
		}
		base_in = n;
		for (i = 0; i < ninput; i++) { pf[n].fd = infd[i]; pf[n].events = POLLIN; idx[n++] = -3; }
		t = wall_tick(now_ms());
		if (poll(pf, (nfds_t)n, t) < 0 && errno != EINTR)
			break;
		if (pf[0].revents & POLLIN) {
			struct signalfd_siginfo si;

			while (read(sfd, &si, sizeof(si)) == sizeof(si)) {
				if (si.ssi_signo == SIGCHLD) {
					while (waitpid(-1, NULL, WNOHANG) > 0) {}
					continue;
				}
				if (si.ssi_signo == SIGUSR1 || si.ssi_signo == SIGUSR2) {
					if (disp_vt_signal((int)si.ssi_signo))
						wall_paint(1);
					continue;
				}
				fprintf(stderr, "luxtermd: signal %u, giving the screen back\n", si.ssi_signo);
				hide(1);
				for (i = 0; i < MAXCL; i++)
					if (CL[i].fd >= 0)
						close(CL[i].fd);
				unlink(sock_path);
				return 0;
			}
		}
		if (pf[1].revents & POLLIN)
			accept_client();
		for (i = 2; i < (pty_index >= 0 ? pty_index : base_in); i++)
			if (pf[i].revents & (POLLIN | POLLHUP | POLLERR) && CL[idx[i]].fd == pf[i].fd)
				readable(idx[i]);
		if (pty_index >= 0 && pf[pty_index].revents && local_fd() == pf[pty_index].fd) local_read();
		for (i = base_in; i < n; i++)
			if (pf[i].revents & POLLIN && wall_shown())
				read_input(pf[i].fd, generic_pad[i - base_in], is_kbd[i - base_in]);
		if (wall_leave_requested())
			hide(1);
	}
	return 1;
}

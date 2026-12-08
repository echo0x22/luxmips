/* SPDX-License-Identifier: GPL-2.0-only */
/* luxremote: the phone remote of LuxMIPS. A small HTTP + WebSocket server (one process, one
 * poll loop, no threads) that serves one page and turns what the phone does into evdev events
 * (uin.c), volume (luxvol.h), uploads, apps and videos (screen.c).
 *
 *   luxremote --daemon [-p PORT] [-v]   the server (/etc/lux.d/59-luxremote.sh)
 *   luxremote --qr                      the pairing URL and its QR code as text (the console)
 *   luxremote --url                     the pairing URL
 *   luxremote --rotate                  new token: every paired phone has to scan again
 *   luxremote --evtest SECONDS          print input events with monotonic times (latency checks)
 *
 * Pairing (README "Security"): the token (16 random bytes, /var/lib/luxmips/remote.token, 0600)
 * reaches the phone only through the QR code on the wall, in the URL's fragment (never sent
 * over the network). The Wi-Fi is open and the page is plain HTTP, so the token itself never
 * crosses the air either: the WebSocket starts with a challenge (server nonce, phone nonce,
 * HMAC-SHA256 with the token), both sides derive a session key, and every command carries a
 * sequence number and a MAC under that key. A listener sees commands but cannot make new ones,
 * replay old ones or learn the token. Uploads use one-time tickets asked for over that channel. */
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include "../luxnet.h"
#include <linux/input.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lr.h"
#include "web.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"
#include "../luxterm/qrcodegen.h"
#ifndef LR_HOST
#include "../luxvol/luxvol.h"
#else
/* the laptop has no snd-vf320: keep the level in memory */
#define LUXVOL_MAX 30
static int host_vol = 16, host_mute = 1;
static void luxvol_load(int *l, int *m) { *l = host_vol; *m = host_mute; }
static int luxvol_set(int l, int m) { host_vol = l < 0 ? 0 : l > LUXVOL_MAX ? LUXVOL_MAX : l; host_mute = m; return 0; }
#endif

#define MAXC		16		/* connections */
#define MAX_PER_IP	8		/* of them from one address: a browser's 6 parallel fetches, its WebSocket, one spare */
#define MAX_UNAUTH	6		/* WebSockets that have not paired yet */
#define INBUF		16384
#define MAX_FRAME	8192		/* commands are short */
#define OUT_MAX		(1 << 20)
#define HOLD_MS		1500		/* a held key without a heartbeat is released after this */
#define HEAD_MS		10000		/* a request's head has to be complete this long after the connection opened */
#define TYPEQ		4096
#define FRAME_BYTES	(SW * SH * 3)

const char *p_apps = LR_APPS, *p_media = LR_MEDIA, *p_token = LR_TOKEN_FILE, *p_url = LR_URL_FILE, *p_pid = LR_PID_FILE;
int opt_verbose;
static int port = LR_PORT;
static long long max_upload = 4096LL << 20;
static char token[LR_TOKEN_LEN + 1];
static char url[160], ip_now[INET_ADDRSTRLEN];
static volatile sig_atomic_t sig_chld, sig_hup, sig_usr1, sig_usr2, sig_quit;

/* milliseconds, wrapping every 49.7 days: compare differences only. Unsigned arithmetic: the
 * device's time_t is 32 bits, and tv_sec * 1000 in it overflowed (undefined) after 24.8 days. */
uint32_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000);
}

/* The projector's language (LuxMenu's choice, through luxi18n.h; read again at most every 2 s, so a
 * change in the menu is seen): the words of the code screen, and the page's language when the
 * phone's own is not one of LuxMenu's (the "hello" message carries it). */
static const char *ui_lang(void)
{
	static uint32_t read_at;

	if (!read_at || now_ms() - read_at > 2000) {
		lx_i18n_open("luxremote");
		read_at = now_ms() | 1;
	}
	return lx_lang();
}

void logf_(const char *fmt, ...)
{
	va_list ap;
	time_t t = time(NULL);
	struct tm tm;
	char ts[16];

	localtime_r(&t, &tm);
	strftime(ts, sizeof(ts), "%H:%M:%S", &tm);
	fprintf(stderr, "%s luxremote: ", ts);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

/* ---------------------------------------------------------------- token, address, URL */
static int token_valid(const char *t)
{
	int i;

	for (i = 0; i < LR_TOKEN_LEN; i++)
		if (!isalnum((unsigned char)t[i]) && t[i] != '-' && t[i] != '_')
			return 0;
	return !t[LR_TOKEN_LEN] || t[LR_TOKEN_LEN] == '\n';
}

static int token_load(void)
{
	char buf[64] = "";
	FILE *f = fopen(p_token, "r");

	if (f) {
		if (!fgets(buf, sizeof(buf), f))
			buf[0] = 0;
		fclose(f);
	}
	if (!token_valid(buf))
		return -1;
	memcpy(token, buf, LR_TOKEN_LEN);
	token[LR_TOKEN_LEN] = 0;
	return 0;
}

static int token_new(void)
{
	uint8_t r[16];
	char tmp[300], *slash;
	FILE *f;
	int fd;

	rnd(r, sizeof(r));
	b64(r, sizeof(r), token, 1);
	snprintf(tmp, sizeof(tmp), "%s", p_token);
	if ((slash = strrchr(tmp, '/'))) {
		*slash = 0;
		mkdir(tmp, 0755);
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", p_token);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (!(f = fdopen(fd, "w"))) {
		close(fd);
		return -1;
	}
	fprintf(f, "%s\n", token);
	fflush(f);
	fsync(fd);
	if (fclose(f) || rename(tmp, p_token))
		return -1;
	return 0;
}

static void mdns_host(char *out, size_t cap)
{
	char host[64] = "luxmips", *dot;

	if (gethostname(host, sizeof(host) - 1) || !host[0])
		snprintf(host, sizeof(host), "luxmips");
	host[sizeof(host) - 1] = 0;
	if ((dot = strchr(host, '.')))
		*dot = 0;
	snprintf(out, cap, "%s.local", host[0] ? host : "luxmips");
}

static void make_url(void)
{
	if (ip_now[0]) {
		char mdns[80];

		mdns_host(mdns, sizeof(mdns));
		snprintf(url, sizeof(url), "http://%s:%d/#t=%s", mdns, port, token);
	} else {
		url[0] = 0;
	}
}

static void write_url(void)
{
	char tmp[300];
	int fd;

	make_url();
	if (!url[0]) {
		unlink(p_url);
		return;
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", p_url);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	if (dprintf(fd, "%s\n", url) < 0 || close(fd) || rename(tmp, p_url))
		unlink(tmp);
}

/* ---------------------------------------------------------------- connections */
enum { C_FREE, C_HTTP, C_WS, C_UPLOAD };
#define MAX_HELD	16		/* keys one phone can hold down at once */
struct held { uint8_t dev; uint16_t code; uint32_t t; };
struct conn {				/* accept_one() clears everything before row[] */
	int fd, state, close_after, authed, asked;
	uint32_t ip, t0, t_last, serial, n_msgs, msg_window;
	size_t inlen;
	uint8_t *out;
	size_t outlen, outcap;
	char sn[33];			/* server nonce, hex */
	uint8_t key[32];		/* session key */
	unsigned long long seq;
	struct held held[MAX_HELD];
	int nheld;
	/* upload */
	int up_fd, up_kind, up_play;
	long long up_left, up_total, up_synced;
	uint32_t up_owner;		/* serial of the WebSocket that asked */
	char up_part[300], up_name[128];
	size_t rowlen;
	int row_y;
	uint8_t row[SW * 3];
	uint8_t in[INBUF];
};
static struct conn C[MAXC];
static uint32_t serial_next = 1;
static int code_on;			/* the pairing code is on the wall */
static int lfd = -1;

/* a peer's address (network byte order) for the log: inet_ntoa()'s static buffer, so at most one
 * per format string */
static const char *ipstr(uint32_t ip)
{
	return inet_ntoa((struct in_addr){ ip });
}

#define NFAIL	32		/* addresses whose wrong answers are counted */
static struct { uint32_t ip, first, until; int fails; } fails[NFAIL];

static int ip_blocked(uint32_t ip)
{
	int i;

	for (i = 0; i < NFAIL; i++)
		if (fails[i].ip == ip && fails[i].until && (int32_t)(fails[i].until - now_ms()) > 0)
			return 1;
	return 0;
}

static void ip_fail(uint32_t ip)
{
	int i, slot = 0;
	uint32_t t = now_ms();

	for (i = 0; i < NFAIL; i++) {
		if (fails[i].ip == ip) {
			slot = i;
			break;
		}
		if (t - fails[i].first > t - fails[slot].first)
			slot = i;			/* else the oldest entry */
	}
	if (fails[slot].ip != ip || t - fails[slot].first > 600000) {
		fails[slot].ip = ip;
		fails[slot].first = t;
		fails[slot].fails = 0;
		fails[slot].until = 0;
	}
	if (++fails[slot].fails >= 5) {
		fails[slot].until = t + 600000;	/* 5 wrong answers in 10 min: 10 min off */
		logf_("pairing: %s blocked for 10 min", ipstr(ip));
	}
}

static void out_add(struct conn *c, const void *p, size_t n)
{
	if (c->outlen + n > OUT_MAX) {		/* a client that does not read */
		c->close_after = 2;
		return;
	}
	if (c->outlen + n > c->outcap) {
		size_t cap = c->outcap ? c->outcap : 4096;
		uint8_t *o;

		while (cap < c->outlen + n)
			cap *= 2;
		o = realloc(c->out, cap);
		if (!o) {
			c->close_after = 2;
			return;
		}
		c->out = o;
		c->outcap = cap;
	}
	memcpy(c->out + c->outlen, p, n);
	c->outlen += n;
}

static void out_str(struct conn *c, const char *s) { out_add(c, s, strlen(s)); }

static void out_flush(struct conn *c)
{
	while (c->outlen) {
		ssize_t n = send(c->fd, c->out, c->outlen, MSG_NOSIGNAL | MSG_DONTWAIT);

		if (n <= 0) {
			if (n < 0 && (errno == EAGAIN || errno == EINTR))
				return;
			c->close_after = 2;
			c->outlen = 0;
			return;
		}
		memmove(c->out, c->out + n, c->outlen - (size_t)n);
		c->outlen -= (size_t)n;
	}
	if (c->outcap > 65536) {			/* the page went out: give the memory back */
		free(c->out);
		c->out = NULL;
		c->outcap = 0;
	}
}

static void keys_release(struct conn *c)
{
	while (c->nheld > 0) {
		c->nheld--;
		uin_key(c->held[c->nheld].dev, c->held[c->nheld].code, 0);
	}
}

static void upload_abort(struct conn *c, const char *why);
static void laser_left(struct conn *c);

static void conn_close(struct conn *c)
{
	if (c->state == C_FREE)
		return;
	if (c->state == C_UPLOAD)
		upload_abort(c, "connection closed");
	keys_release(c);
	laser_left(c);
	close(c->fd);
	free(c->out);
	c->out = NULL;
	c->outcap = c->outlen = 0;
	if (c->state == C_WS && c->authed && opt_verbose)
		logf_("phone %s left", ipstr(c->ip));
	c->state = C_FREE;
}

/* ---------------------------------------------------------------- JSON out */
/* The text is in b, or in p (cap bytes) when a message needs more room: send_apps(), whose names
 * and comments in every language can pass 64 KB. */
struct jb { char b[16384]; size_t n; char *p; size_t cap; };

static char *jbuf(struct jb *j) { return j->p ? j->p : j->b; }
static size_t jcap(const struct jb *j) { return j->p ? j->cap : sizeof(j->b); }

static void jraw(struct jb *j, const char *s)
{
	size_t k = strlen(s);

	if (j->n + k < jcap(j)) {
		memcpy(jbuf(j) + j->n, s, k);
		j->n += k;
		jbuf(j)[j->n] = 0;
	}
}

static void jf(struct jb *j, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jf(struct jb *j, const char *fmt, ...)
{
	va_list ap;
	int k;

	va_start(ap, fmt);
	k = vsnprintf(jbuf(j) + j->n, jcap(j) - j->n, fmt, ap);
	va_end(ap);
	if (k > 0 && j->n + (size_t)k < jcap(j))
		j->n += (size_t)k;
	jbuf(j)[j->n < jcap(j) ? j->n : jcap(j) - 1] = 0;
}

/* bytes of the well-formed UTF-8 character at s (not ASCII), 0 if there is none */
static int utf8_len(const unsigned char *s)
{
	int n = s[0] >= 0xc2 && s[0] < 0xe0 ? 2 : (s[0] & 0xf0) == 0xe0 ? 3 : s[0] >= 0xf0 && s[0] <= 0xf4 ? 4 : 0, i;

	for (i = 1; i < n; i++)
		if ((s[i] & 0xc0) != 0x80)
			return 0;
	if ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] >= 0xa0) ||	/* overlong, surrogate */
	    (s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] >= 0x90))
		return 0;
	return n;
}

/* A browser ends the WebSocket on a text frame that is not UTF-8, and these strings come from
 * files and file names (a name cut in the middle of a character, a stick with CP1251 names):
 * such bytes go out as '?'. */
static void jstr(struct jb *j, const char *s)
{
	char e[8];

	jraw(j, "\"");
	for (; *s; s++) {
		unsigned char ch = (unsigned char)*s;

		if (ch == '"' || ch == '\\') {
			e[0] = '\\'; e[1] = (char)ch; e[2] = 0;
			jraw(j, e);
		} else if (ch < 0x20) {
			snprintf(e, sizeof(e), "\\u%04x", ch);
			jraw(j, e);
		} else if (ch < 0x80) {
			e[0] = (char)ch; e[1] = 0;
			jraw(j, e);
		} else {
			int k = utf8_len((const unsigned char *)s);

			if (!k) {
				jraw(j, "?");
				continue;
			}
			memcpy(e, s, (size_t)k);
			e[k] = 0;
			jraw(j, e);
			s += k - 1;
		}
	}
	jraw(j, "\"");
}

/* ---------------------------------------------------------------- WebSocket out */
static void ws_send(struct conn *c, const char *s, size_t n)
{
	uint8_t h[10];
	int i;

	if (c->state != C_WS)
		return;
	h[0] = 0x81;
	if (n < 126) {
		h[1] = (uint8_t)n;
		out_add(c, h, 2);
	} else if (n < 65536) {
		h[1] = 126; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n;
		out_add(c, h, 4);
	} else {				/* 64-bit length (the app list in every language) */
		h[1] = 127;
		for (i = 0; i < 8; i++)
			h[2 + i] = i < 4 ? 0 : (uint8_t)((uint32_t)n >> (8 * (7 - i)));
		out_add(c, h, 10);
	}
	out_add(c, s, n);
}

static void ws_json(struct conn *c, struct jb *j) { ws_send(c, jbuf(j), j->n); }

static void ws_msg(struct conn *c, const char *type, const char *text)
{
	struct jb j = { .n = 0 };

	jf(&j, "{\"t\":\"%s\",\"text\":", type);
	jstr(&j, text);
	jraw(&j, "}");
	ws_json(c, &j);
}

static struct conn *by_serial(uint32_t s)
{
	int i;

	for (i = 0; i < MAXC; i++)
		if (C[i].state == C_WS && C[i].serial == s)
			return &C[i];
	return NULL;
}

/* ---------------------------------------------------------------- the menu: what is in front, and its control FIFO */
/* /run/luxmenu.front (the menu's, key=value: state=menu|app|console, name=, id=, pid=, since=) and
 * /run/luxmenu.ctl (a FIFO: "launch <id>" with id = the .app basename without ".app", "close",
 * "home"; close and home both end the app's process group and go Home). state=other: another
 * program's VT has the screen (e.g. our own photo/video). Apps are launched through the menu,
 * so it supervises them as if they were started from its own screen. While the menu side is not
 * there, the phone still gets a way out: our own child is closed, else the menu's app is ended. */
#define FRONT_FILE (getenv("LR_FRONT") ? getenv("LR_FRONT") : "/run/luxmenu.front")	/* env: host tests */
#define CTL_FIFO (getenv("LR_CTL") ? getenv("LR_CTL") : "/run/luxmenu.ctl")
#define SURF_CTL (getenv("LR_SURF_CTL") ? getenv("LR_SURF_CTL") : "/run/luxsurf.ctl")
#define SURF_URL_MAX 2048
struct front { char state[16], name[64], id[64]; int pid, guess; };
static uint32_t home_at;		/* a HOME tap after a close (fallback for "home") */

static void front_get(struct front *f)
{
	FILE *fp = fopen(FRONT_FILE, "r");
	char line[160];

	memset(f, 0, sizeof(*f));
	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			char *eq = strchr(line, '='), *nl = strchr(line, '\n');

			if (nl)
				*nl = 0;
			if (!eq)
				continue;
			*eq++ = 0;
			if (!strcmp(line, "state")) snprintf(f->state, sizeof(f->state), "%s", eq);
			else if (!strcmp(line, "name")) lr_field(f->name, sizeof(f->name), eq);
			else if (!strcmp(line, "id")) snprintf(f->id, sizeof(f->id), "%s", eq);
			else if (!strcmp(line, "pid")) f->pid = atoi(eq);
		}
		fclose(fp);
		return;
	}
	/* no file yet: guess from /proc and the VT in front */
	{
		char comm[32];
		pid_t p = scr_menu_app(comm, sizeof(comm));

		f->guess = 1;
		if (p) {
			snprintf(f->state, sizeof(f->state), "app");
			snprintf(f->name, sizeof(f->name), "%s", comm);
			f->pid = (int)p;
		} else if (scr_active_vt() == 1) {
			snprintf(f->state, sizeof(f->state), "console");
			snprintf(f->name, sizeof(f->name), "Console");
		} else {
			snprintf(f->state, sizeof(f->state), "menu");
		}
	}
}

/* one line into the menu's FIFO; -1 when there is no FIFO or nobody reads it */
static int menu_ctl(const char *cmd)
{
	struct stat st;
	char line[96];
	int fd, n, rc;

	if (stat(CTL_FIFO, &st) || !S_ISFIFO(st.st_mode))
		return -1;
	/* no reader for a moment (it reopens after EOF): ENXIO; try a few times, never block */
	for (n = 0; (fd = open(CTL_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC)) < 0 && errno == ENXIO && n < 3; n++)
		usleep(30000);
	if (fd < 0)
		return -1;
	n = snprintf(line, sizeof(line), "%s\n", cmd);
	rc = write(fd, line, (size_t)n) == n ? 0 : -1;
	close(fd);
	if (!rc)
		logf_("menu: %s", cmd);
	return rc;
}

/* the phone's way out of whatever is in front; home: and then the menu's Home */
static void close_front(struct conn *c, int home)
{
	struct front f;

	if (scr_state() != S_NONE) {			/* our photo, video or app */
		scr_close();
		if (home && menu_ctl("home"))
			home_at = now_ms() + 900;
		return;
	}
	front_get(&f);
	if (!strcmp(f.state, "menu") || !strcmp(f.state, "other")) {
		if (home)
			uin_tap(D_REMOTE, KEY_HOME);	/* the menu: INPUT is Home */
		else if (c)
			ws_msg(c, "info", "Nothing is open.");
		return;
	}
	if (!f.guess && !menu_ctl(home ? "home" : "close"))
		return;
	if (!strcmp(f.state, "console")) {		/* INPUT from a remote brings the menu back */
		uin_tap(D_REMOTE, KEY_HOME);
		return;
	}
	if (f.pid > 0 && scr_menu_owns(f.pid)) {	/* the menu's app: end its session, the menu takes over */
		logf_("closing %s (pid %d) for a phone", f.name, f.pid);
		kill(-f.pid, SIGTERM);
		kill(f.pid, SIGTERM);
		if (home)
			home_at = now_ms() + 1500;
		return;
	}
	if (c)
		ws_msg(c, "error", "Nothing to close.");
}

/* ---------------------------------------------------------------- open URL in LuxSurf */
/* Authenticated "open URL" over the paired WebSocket: strict http/https validation, zero shell
 * invocation. Writes "open URL\n" directly to /run/luxsurf.ctl; if LuxSurf is not open yet, asks
 * LuxMenu to launch it and delivers the URL once the control FIFO appears (non-blocking). */
static struct {
	int active;
	uint32_t owner, next_try, deadline;
	char url[SURF_URL_MAX + 1];
} surf_pend;

static int url_valid(const char *u)
{
	size_t n = strlen(u), slen, i;
	const char *host, *hend;

	if (n < 10 || n > SURF_URL_MAX)
		return 0;
	if (!strncasecmp(u, "http://", 7))
		slen = 7;
	else if (!strncasecmp(u, "https://", 8))
		slen = 8;
	else
		return 0;
	host = u + slen;
	hend = host;
	while (*hend && *hend != '/' && *hend != '?' && *hend != '#')
		hend++;
	if (hend == host || *host == ':' || *host == '@')
		return 0;
	for (const char *p = host; p < hend; p++) {
		unsigned char ch = (unsigned char)*p;

		if (!(isalnum(ch) || ch == '.' || ch == '-' || ch == ':' || ch == '[' || ch == ']'))
			return 0;
	}
	for (i = 0; i < n; i++) {
		unsigned char ch = (unsigned char)u[i];

		if (ch <= 0x20 || ch >= 0x7f)	/* printable non-space ASCII only: no CR/LF/control/spaces */
			return 0;
	}
	return 1;
}

static int surf_send(const char *u)
{
	struct stat st;
	char line[SURF_URL_MAX + 8];
	int fd, n, rc;

	if (stat(SURF_CTL, &st) || !S_ISFIFO(st.st_mode))
		return -1;
	fd = open(SURF_CTL, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;
	n = snprintf(line, sizeof(line), "open %s\n", u);
	rc = n > 0 && (size_t)n < sizeof(line) && write(fd, line, (size_t)n) == n ? 0 : -1;
	close(fd);
	if (!rc)
		logf_("luxsurf: open %.120s%s", u, strlen(u) > 120 ? "..." : "");
	return rc;
}

static void surf_reply_opened(struct conn *c, const char *u)
{
	struct jb j = { .n = 0 };

	if (!c)
		return;
	jraw(&j, "{\"t\":\"opened\",\"target\":\"browser\",\"url\":");
	jstr(&j, u);
	jraw(&j, "}");
	ws_json(c, &j);
}

static void cmd_open_url(struct conn *c, const char *u)
{
	if (!url_valid(u))
		return ws_msg(c, "error", "Only http:// and https:// links can be opened.");
	if (!surf_send(u)) {
		surf_pend.active = 0;
		surf_reply_opened(c, u);
		return;
	}
	if (scr_state() != S_NONE)
		scr_close();
	if (menu_ctl("launch luxsurf"))
		return ws_msg(c, "error", "Could not start the browser.");
	snprintf(surf_pend.url, sizeof(surf_pend.url), "%s", u);
	surf_pend.owner = c->serial;
	surf_pend.next_try = now_ms() + 150;
	surf_pend.deadline = now_ms() + 8000;
	surf_pend.active = 1;
}

static void surf_tick(void)
{
	uint32_t t;

	if (!surf_pend.active)
		return;
	t = now_ms();
	if ((int32_t)(t - surf_pend.next_try) < 0)
		return;
	if (!surf_send(surf_pend.url)) {
		struct conn *o = by_serial(surf_pend.owner);

		surf_pend.active = 0;
		surf_reply_opened(o, surf_pend.url);
		return;
	}
	if ((int32_t)(t - surf_pend.deadline) >= 0) {
		struct conn *o = by_serial(surf_pend.owner);

		surf_pend.active = 0;
		logf_("luxsurf: timed out waiting for %s", SURF_CTL);
		if (o)
			ws_msg(o, "error", "The browser did not start in time.");
		return;
	}
	surf_pend.next_try = t + 150;
}

/* ---------------------------------------------------------------- the laser dot
 * "laser X Y" (X and Y 0..10000 of the 16:9 picture) from a phone's air mouse in Laser mode: a red
 * dot that the projector draws and owns. It is never the mouse (no input event), as KDE Connect's
 * Presenter keeps its dot apart from the pointer. The phone that sent the last position owns it;
 * it goes off on that phone's "laser off", when its connection closes, or LASER_MS after its last
 * line (the page sends one at least every 150 ms while held). Where it shows: over the menu (the
 * menu draws it, from "laser X Y" / "laser off" in its FIFO), over our own photo (screen.c draws
 * it), nowhere else yet; the owner is told where ({"t":"laser","where":...}).
 * The menu gets at most one line per LASER_GAP ms, the newest, through one descriptor that stays
 * open: a 60 Hz stream must not cost an open() and a log line each (menu_ctl()), and the menu
 * hands these lines to its dot before its ui_ctl() (main.c). */
#define LASER_MS	500		/* off this long after the owner's last line */
#define LASER_GAP	16		/* at most one line a frame into the menu's FIFO */
enum { W_NONE, W_MENU, W_PHOTO };
static const char *const where_name[] = { "none", "menu", "photo" };
static struct { int on, x, y, where, told, menu; uint32_t owner, t, t_front; } lz = { .told = -1 };
static int lz_fd = -1;			/* the menu's FIFO, kept open */
static uint32_t lz_open_t, lz_out_t, lz_line_t;	/* a failed open (no reader: one try a second), the last line out, the pending one */
static char lz_line[32];		/* the newest line for the menu, not written yet */

static void lz_flush(void)
{
	uint32_t t = now_ms();
	size_t n = strlen(lz_line);
	ssize_t w;

	if (!n || t - lz_out_t < LASER_GAP)
		return;
	if (t - lz_line_t > 600) {		/* stale: the menu has let the dot go by itself */
		lz_line[0] = 0;
		return;
	}
	if (lz_fd < 0) {
		struct stat st;

		if (lz_open_t && t - lz_open_t < 1000)
			return;
		lz_fd = open(CTL_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);	/* no reader: ENXIO */
		if (lz_fd >= 0 && (fstat(lz_fd, &st) || !S_ISFIFO(st.st_mode))) {
			close(lz_fd);
			lz_fd = -1;
		}
		if (lz_fd < 0) {
			lz_open_t = t;
			return;
		}
		lz_open_t = 0;
	}
	w = write(lz_fd, lz_line, n);
	if (w < 0 && errno == EPIPE) {		/* the menu went away: open again (its next start makes a new reader) */
		close(lz_fd);
		lz_fd = -1;
		return;
	}
	lz_line[0] = 0;				/* written, or EAGAIN (the FIFO is full): the next line is newer anyway */
	lz_out_t = t;
}

static void lz_send(const char *line)
{
	snprintf(lz_line, sizeof(lz_line), "%s\n", line);
	lz_line_t = now_ms();
	lz_flush();
}

static void laser_tell(void)
{
	struct conn *o = by_serial(lz.owner);
	char m[48];

	if (!o || lz.told == lz.where)
		return;
	lz.told = lz.where;
	snprintf(m, sizeof(m), "{\"t\":\"laser\",\"where\":\"%s\"}", where_name[lz.where]);
	ws_send(o, m, strlen(m));
}

/* where the dot can show now (the menu's front file at most every 500 ms); it moves there, and
 * leaves where it was. moved: a new position to pass on. */
static void laser_place(int fresh, int moved)
{
	uint32_t t = now_ms();
	int w;

	if (fresh || t - lz.t_front >= 500) {
		struct front f;

		front_get(&f);
		lz.menu = !f.guess && !strcmp(f.state, "menu");
		lz.t_front = t;
	}
	w = !lz.on ? W_NONE : scr_state() == S_PHOTO ? W_PHOTO : scr_state() == S_NONE && lz.menu ? W_MENU : W_NONE;
	if (w != lz.where) {
		if (lz.where == W_MENU)
			lz_send("laser off");
		else if (lz.where == W_PHOTO)
			scr_dot(0, 0, 0);
		lz.where = w;
		moved = 1;
	}
	if (moved && w == W_MENU) {
		char l[32];

		snprintf(l, sizeof(l), "laser %d %d", lz.x, lz.y);
		lz_send(l);
	} else if (moved && w == W_PHOTO) {
		scr_dot(1, lz.x, lz.y);
	}
	if (lz.on)
		laser_tell();
}

static void laser_off(const char *why)
{
	if (!lz.on)
		return;
	lz.on = 0;
	laser_place(0, 0);
	lz.told = -1;
	if (opt_verbose)
		logf_("laser off (%s)", why);
}

/* "laser X Y" | "laser off": two decimal integers, each clamped to 0..10000; anything else is ignored */
static void laser_cmd(struct conn *c, const char *a)
{
	long v[2];
	char *e;
	int i;

	if (!strcmp(a, "off")) {
		if (lz.on && lz.owner == c->serial)
			laser_off("off");
		return;
	}
	for (i = 0; i < 2; i++) {
		if (*a != '-' && !isdigit((unsigned char)*a))
			return;
		v[i] = strtol(a, &e, 10);
		if (e == a || *e != (i ? 0 : ' '))
			return;
		a = e + 1;
	}
	if (lz.owner != c->serial) {		/* another phone takes the dot over */
		lz.owner = c->serial;
		lz.told = -1;
	}
	lz.x = v[0] < 0 ? 0 : v[0] > 10000 ? 10000 : (int)v[0];
	lz.y = v[1] < 0 ? 0 : v[1] > 10000 ? 10000 : (int)v[1];
	lz.t = now_ms();
	if (!lz.on) {
		lz.on = 1;
		if (opt_verbose)
			logf_("laser on (%s)", ipstr(c->ip));
		laser_place(1, 1);
		return;
	}
	laser_place(0, 1);
}

static void laser_left(struct conn *c)		/* a connection closes: the dot goes with its owner */
{
	if (lz.on && lz.owner == c->serial)
		laser_off("phone left");
}

static void laser_tick(void)
{
	if (lz.on && (int32_t)(now_ms() - lz.t) >= LASER_MS)
		laser_off("quiet");
	else if (lz.on)
		laser_place(0, 0);
	lz_flush();
}

static int laser_wait(void)			/* ms until laser_tick() has something to do */
{
	uint32_t t = now_ms();
	int w = 1000;

	if (lz_line[0])
		w = lz_fd < 0 && lz_open_t ? (int)(lz_open_t + 1000 - t) : (int)(lz_out_t + LASER_GAP - t);
	if (lz.on) {
		int d = (int)(lz.t + LASER_MS - t), f = (int)(lz.t_front + 500 - t);

		if (d < w) w = d;
		if (f < w) w = f;
	}
	return w < 1 ? 1 : w;
}

/* ---------------------------------------------------------------- state for the phones */
static int vol_level = -1, vol_muted;
static char front_seen[140];		/* what the phones were last told is in front (front_key) */

static void front_key(const struct front *f, char *out, size_t cap)
{
	snprintf(out, cap, "%s/%s/%d", f->state, f->name, f->pid);
}

static void state_json(struct jb *j)
{
	struct np np;
	int l, m;

	luxvol_load(&l, &m);
	vol_level = l;
	vol_muted = m;
	np_get(&np);
	jf(j, "{\"t\":\"state\",\"vol\":%d,\"muted\":%d,\"volmax\":%d,\"screen\":", l, m, LUXVOL_MAX);
	jstr(j, scr_what());
	{
		struct front f;

		front_get(&f);
		jraw(j, ",\"front\":{\"state\":");
		jstr(j, f.state);
		jraw(j, ",\"name\":");
		jstr(j, f.name);
		jf(j, ",\"pid\":%d}", f.pid);
		front_key(&f, front_seen, sizeof(front_seen));
	}
	if (np.on) {
		const char *b = strrchr(np.file, '/');

		jf(j, ",\"np\":{\"file\":");
		jstr(j, b ? b + 1 : np.file);
		jf(j, ",\"dur\":%d,\"pos\":%d,\"paused\":%d,\"ours\":%d}", np.dur_s, (int)np.pos_ms, np.paused, np.ours);
	} else {
		jraw(j, ",\"np\":null");
	}
	jraw(j, "}");
}

static void broadcast_state(void)
{
	struct jb j = { .n = 0 };
	int i;

	state_json(&j);
	for (i = 0; i < MAXC; i++)
		if (C[i].state == C_WS && C[i].authed)
			ws_json(&C[i], &j);
}

static int n_phones(void)
{
	int i, n = 0;

	for (i = 0; i < MAXC; i++)
		n += C[i].state == C_WS && C[i].authed;
	return n;
}

/* ---------------------------------------------------------------- typing and seeking queues */
#define TQ_KEY 0x80000000u		/* a queued entry that is a key code, not a character */
static uint32_t typeq[TYPEQ];
static unsigned tq_r, tq_w;
static int seekq;			/* pending 10 s steps for luxplay, signed */
static uint32_t seek_next;

static void type_text(struct conn *c, const char *s, size_t n)
{
	char bad[64];
	size_t i = 0, nb = 0;

	while (i < n) {
		uint32_t cp;
		unsigned char ch = (unsigned char)s[i];
		int len = ch < 0x80 ? 1 : (ch >> 5) == 6 ? 2 : (ch >> 4) == 14 ? 3 : (ch >> 3) == 30 ? 4 : 1;

		if (i + (size_t)len > n)		/* the text ends in the middle of a character */
			break;
		cp = len == 1 ? ch : len == 2 ? ch & 0x1f : len == 3 ? ch & 0x0f : ch & 0x07;
		for (int k = 1; k < len && i + (size_t)k < n; k++)
			cp = cp << 6 | ((unsigned char)s[i + (size_t)k] & 0x3f);
		if (cp == '\n' || cp == '\r' || cp == '\t' || cp == 8 || (cp >= 0x20 && cp < 0x7f)) {
			if (tq_w - tq_r < TYPEQ)
				typeq[tq_w++ % TYPEQ] = cp;
		} else if (nb + (size_t)len < sizeof(bad) - 1) {
			memcpy(bad + nb, s + i, (size_t)len);
			nb += (size_t)len;
		}
		i += (size_t)len;
	}
	if (nb) {
		bad[nb] = 0;
		ws_msg(c, "untyped", bad);
	}
}

/* at most a few characters per pass, so that an evdev reader's buffer (64 events) never
 * overflows; the text console takes them at once anyway */
static void type_pump(void)
{
	int k;

	for (k = 0; k < 6 && tq_r != tq_w; k++) {
		uint32_t v = typeq[tq_r++ % TYPEQ];

		if (v & TQ_KEY)
			uin_tap(D_KBD, (int)(v & 0xffff));
		else
			uin_type_char(v);
	}
}

static void seek_pump(void)
{
	if (!seekq || (int32_t)(now_ms() - seek_next) < 0)
		return;
	uin_tap(D_REMOTE, seekq > 0 ? KEY_RIGHT : KEY_LEFT);
	seekq += seekq > 0 ? -1 : 1;
	seek_next = now_ms() + 450;		/* luxplay takes one seek per pass of its loop */
}

/* ---------------------------------------------------------------- uploads */
#define NTICKET 2
static struct ticket { char id[33]; int kind, play, used; long long size; char name[128]; uint32_t owner, until; } tickets[NTICKET];
#define UP_PER_HOUR 40
static uint32_t up_times[UP_PER_HOUR];	/* when the last tickets were given (rate limit) */
static uint8_t upbuf[65536];

enum { K_FRAME, K_VIDEO, K_PHOTO, K_MUSIC };

static int ext_kind(const char *name)
{
	static const char *const vid[] = { "mp4", "m4v", "mov", "mkv", "webm", "avi", "3gp", "ts", NULL };
	static const char *const pho[] = { "jpg", "jpeg", "png", "gif", "webp", "heic", "heif", "bmp", NULL };
	static const char *const mus[] = { "mp3", "m4a", "aac", "flac", "ogg", "opus", "wav", NULL };
	const char *e = strrchr(name, '.');
	int i;

	if (!e || e == name)
		return -1;
	e++;
	for (i = 0; vid[i]; i++) if (!strcasecmp(e, vid[i])) return K_VIDEO;
	for (i = 0; pho[i]; i++) if (!strcasecmp(e, pho[i])) return K_PHOTO;
	for (i = 0; mus[i]; i++) if (!strcasecmp(e, mus[i])) return K_MUSIC;
	return -1;
}

static int playable(const char *name)
{
	const char *e = strrchr(name, '.');

	return e && (!strcasecmp(e, ".mp4") || !strcasecmp(e, ".m4v") || !strcasecmp(e, ".mov"));
}

/* a file name that is safe everywhere: no path, no shell or quote characters, no leading dot */
static int clean_name(const char *in, char *out, size_t cap)
{
	const char *b = in, *p, *ext;
	size_t n = 0, stem = 100;
	int cut = 0;

	for (p = in; *p; p++)
		if (*p == '/' || *p == '\\')
			b = p + 1;
	ext = strrchr(b, '.');
	if (ext && ext != b && strlen(ext) <= 8)
		stem -= strlen(ext);
	else
		ext = NULL;
	for (p = b; *p && n < cap - 1 && n < 100; p++) {
		unsigned char ch = (unsigned char)*p;

		if (ext && p < ext && n >= stem) {	/* a long name: shorten it, keep the extension */
			if (!cut && (ch & 0xc0) == 0x80) {	/* and never half of a character */
				while (n && ((unsigned char)out[n - 1] & 0xc0) == 0x80)
					n--;
				if (n && (unsigned char)out[n - 1] >= 0xc0)
					n--;
			}
			cut = 1;
			continue;
		}
		if (ch >= 0x80 || isalnum(ch) || strchr(" ._-()[]+,&!#=@", ch))
			out[n++] = (char)ch;
		else if (ch >= 0x20)
			out[n++] = '_';
	}
	out[n] = 0;
	while (out[0] == '.' || out[0] == '-' || out[0] == ' ')
		out[0] = '_';
	return n && ext_kind(out) >= 0 ? 0 : -1;
}

static void unique_path(const char *name, char *out, size_t cap)
{
	struct stat st;
	const char *e = strrchr(name, '.');
	int base = e ? (int)(e - name) : (int)strlen(name), i;

	snprintf(out, cap, "%s/%s", p_media, name);
	for (i = 2; !stat(out, &st) && i < 1000; i++)
		snprintf(out, cap, "%s/%.*s-%d%s", p_media, base, name, i, e ? e : "");
}

/* A power cut in the middle of an upload leaves its .part file (hidden, up to 4 GiB of the
 * stick) and nothing else would ever remove it. At start none of them is in use. */
static void parts_sweep(void)
{
	DIR *d = opendir(p_media);
	struct dirent *de;
	char path[400];

	while (d && (de = readdir(d))) {
		size_t n = strlen(de->d_name);

		if (strncmp(de->d_name, ".luxremote-", 11) || n < 16 || strcmp(de->d_name + n - 5, ".part"))
			continue;
		snprintf(path, sizeof(path), "%s/%s", p_media, de->d_name);
		if (!unlink(path))
			logf_("removed an unfinished upload: %s", de->d_name);
	}
	if (d)
		closedir(d);
}

static void cmd_ticket(struct conn *c, char *args)
{
	char kind[8] = "", nm[128], *name;
	long long size = 0, freeb;
	int play = 0, i, slot = -1, recent = 0, k;
	struct statvfs vs;
	struct ticket *t;
	uint8_t r[16];
	struct jb j = { .n = 0 };

	if (sscanf(args, "%7s %lld %d", kind, &size, &play) != 3 || !(name = strchr(args, ' ')) ||
	    !(name = strchr(name + 1, ' ')) || !(name = strchr(name + 1, ' ')))
		return ws_msg(c, "error", "upload: bad request");
	name++;
	for (i = 0; i < UP_PER_HOUR; i++)
		recent += up_times[i] && now_ms() - up_times[i] < 3600000;
	if (recent >= UP_PER_HOUR)
		return ws_msg(c, "error", "Too many uploads this hour; try again later.");
	for (i = 0; i < MAXC; i++)
		if (C[i].state == C_UPLOAD)
			return ws_msg(c, "error", "Another upload is running.");
	if (!strcmp(kind, "frame")) {
		if (size != FRAME_BYTES)
			return ws_msg(c, "error", "upload: bad frame size");
		k = K_FRAME;
		snprintf(nm, sizeof(nm), "frame");
	} else {
		if (clean_name(name, nm, sizeof(nm)))
			return ws_msg(c, "error", "Only videos, photos and music can be sent.");
		k = ext_kind(nm);
		mkdir(p_media, 0755);
		if (size <= 0 || size > max_upload)
			return ws_msg(c, "error", "The file is too large.");
		if (!statvfs(p_media, &vs)) {
			freeb = (long long)vs.f_bavail * (long long)vs.f_frsize;
			if (size > freeb - (256LL << 20))
				return ws_msg(c, "error", "Not enough free space on the projector.");
		}
	}
	for (i = 0; i < NTICKET; i++)
		if (!tickets[i].id[0] || tickets[i].used || (int32_t)(now_ms() - tickets[i].until) > 0)
			slot = i;
	if (slot < 0)
		slot = 0;
	t = &tickets[slot];
	memset(t, 0, sizeof(*t));
	rnd(r, sizeof(r));
	hexs(r, sizeof(r), t->id);
	t->kind = k;
	t->size = size;
	t->play = play && k == K_VIDEO && playable(nm);
	snprintf(t->name, sizeof(t->name), "%s", nm);
	t->owner = c->serial;
	t->until = now_ms() + 60000;
	memmove(up_times + 1, up_times, sizeof(up_times) - sizeof(up_times[0]));
	up_times[0] = now_ms();
	jf(&j, "{\"t\":\"ticket\",\"k\":\"%s\",\"kind\":", t->id);
	jstr(&j, kind);
	jraw(&j, ",\"name\":");
	jstr(&j, nm);
	jraw(&j, "}");
	ws_json(c, &j);
}

static void http_reply(struct conn *c, int code, const char *status, const char *json)
{
	char h[512];

	snprintf(h, sizeof(h), "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
		 "Cache-Control: no-store\r\nConnection: close\r\n\r\n", code, status, strlen(json));
	out_str(c, h);
	out_str(c, json);
	c->close_after = 1;
}

/* the reply to /whoami: a page of this same host on another port (the connect page on port 80
 * asks for the language) may read it; other sites may not */
static int same_host(const char *a, const char *b)
{
	size_t n = strcspn(a, ":/"), m = strcspn(b, ":/");

	return n && n == m && !strncasecmp(a, b, n);
}

static const char *hdr(char *req, const char *name);

static void whoami_reply(struct conn *c, const char *json)
{
	const char *v = hdr((char *)c->in, "Origin"), *p;
	char h[640], allow[300] = "", o[200] = "";

	if (v && strlen(v) < sizeof(o))		/* (hdr() has one buffer: the Origin is copied first) */
		snprintf(o, sizeof(o), "%s", v);
	if (o[0] && (v = hdr((char *)c->in, "Host")) && (p = strstr(o, "://")) && same_host(p + 3, v))
		snprintf(allow, sizeof(allow), "Access-Control-Allow-Origin: %s\r\nVary: Origin\r\n", o);
	snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\n"
		 "Cache-Control: no-store\r\n%sConnection: close\r\n\r\n", strlen(json), allow);
	out_str(c, h);
	out_str(c, json);
	c->close_after = 1;
}

static void upload_abort(struct conn *c, const char *why)
{
	struct conn *o = by_serial(c->up_owner);

	if (c->up_kind == K_FRAME)
		scr_photo_end(0);
	if (c->up_fd >= 0) {
		close(c->up_fd);
		unlink(c->up_part);
	}
	c->up_fd = -1;
	logf_("upload of %s failed: %s", c->up_name, why);
	if (o)
		ws_msg(o, "error", "The upload did not finish.");
	c->state = C_HTTP;
}

static void upload_data(struct conn *c, const uint8_t *p, size_t n)
{
	if ((long long)n > c->up_left)
		n = (size_t)c->up_left;
	c->up_left -= (long long)n;
	if (c->up_kind == K_FRAME) {
		while (n) {
			size_t k = sizeof(c->row) - c->rowlen < n ? sizeof(c->row) - c->rowlen : n;

			memcpy(c->row + c->rowlen, p, k);
			c->rowlen += k; p += k; n -= k;
			if (c->rowlen == sizeof(c->row)) {
				scr_photo_rows(c->row, c->row_y++, 1);
				c->rowlen = 0;
			}
		}
		return;
	}
	while (n) {
		ssize_t w = write(c->up_fd, p, n);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			upload_abort(c, strerror(errno));
			http_reply(c, 507, "Insufficient Storage", "{\"ok\":0,\"error\":\"write failed\"}");
			return;
		}
		p += w;
		n -= (size_t)w;
	}
	/* keep the page cache small: start writing every 4 MiB, and drop what is on the stick */
	{
		long long done = c->up_total - c->up_left;

		if (done - c->up_synced >= (4 << 20)) {
			sync_file_range(c->up_fd, c->up_synced, done - c->up_synced, SYNC_FILE_RANGE_WRITE);
			if (c->up_synced >= (4 << 20)) {
				sync_file_range(c->up_fd, 0, c->up_synced - (4 << 20),
						SYNC_FILE_RANGE_WAIT_BEFORE | SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
				posix_fadvise(c->up_fd, 0, c->up_synced - (4 << 20), POSIX_FADV_DONTNEED);
			}
			c->up_synced = done;
		}
	}
}

static void upload_done(struct conn *c)
{
	struct conn *o = by_serial(c->up_owner);
	struct jb j = { .n = 0 };
	char final[400], err[160] = "";
	const char *b;
	int played = 0;

	if (c->up_kind == K_FRAME) {
		scr_photo_end(1);
		c->state = C_HTTP;
		http_reply(c, 200, "OK", "{\"ok\":1}");
		if (o)
			ws_msg(o, "shown", "photo");
		return;
	}
	fdatasync(c->up_fd);
	posix_fadvise(c->up_fd, 0, 0, POSIX_FADV_DONTNEED);
	close(c->up_fd);
	c->up_fd = -1;
	unique_path(c->up_name, final, sizeof(final));
	if (rename(c->up_part, final)) {
		unlink(c->up_part);
		c->state = C_HTTP;
		http_reply(c, 500, "Internal Server Error", "{\"ok\":0,\"error\":\"rename failed\"}");
		return;
	}
	c->state = C_HTTP;
	b = strrchr(final, '/') + 1;
	logf_("upload: %s (%lld bytes)", final, c->up_total);
	if (c->up_play)
		played = !scr_launch(final, b, 1, err, sizeof(err));
	jf(&j, "{\"ok\":1,\"name\":");
	jstr(&j, b);
	jf(&j, ",\"played\":%d,\"why\":", played);
	jstr(&j, err);
	jraw(&j, "}");
	http_reply(c, 200, "OK", j.b);
	if (o) {
		struct jb m = { .n = 0 };

		jf(&m, "{\"t\":\"uploaded\",\"name\":");
		jstr(&m, b);
		jf(&m, ",\"kind\":\"%s\",\"size\":%lld,\"played\":%d,\"why\":", c->up_kind == K_VIDEO ? "video" :
		   c->up_kind == K_PHOTO ? "photo" : "music", c->up_total, played);
		jstr(&m, err);
		jraw(&m, "}");
		ws_json(o, &m);
	}
}

static void upload_start(struct conn *c, const char *query, long long clen, size_t body_off)
{
	const char *k = strstr(query, "k=");
	struct ticket *t = NULL;
	char err[160];
	int i;

	if (ip_blocked(c->ip))
		return http_reply(c, 429, "Too Many Requests", "{\"ok\":0}");
	for (i = 0; k && strlen(k + 2) >= 32 && i < NTICKET; i++)
		if (tickets[i].id[0] && !tickets[i].used && ct_eq(k + 2, tickets[i].id, 32) &&
		    (int32_t)(now_ms() - tickets[i].until) <= 0)
			t = &tickets[i];
	if (!t) {
		ip_fail(c->ip);
		return http_reply(c, 403, "Forbidden", "{\"ok\":0,\"error\":\"no ticket\"}");
	}
	if (clen != t->size)
		return http_reply(c, 400, "Bad Request", "{\"ok\":0,\"error\":\"size\"}");
	t->used = 1;
	c->up_kind = t->kind;
	c->up_play = t->play;
	c->up_owner = t->owner;
	c->up_left = c->up_total = t->size;
	c->up_synced = 0;
	c->up_fd = -1;
	c->rowlen = 0;
	c->row_y = 0;
	snprintf(c->up_name, sizeof(c->up_name), "%s", t->name);
	if (t->kind == K_FRAME) {
		code_on = 0;				/* a real photo: pairing must not close it */
		if (scr_photo_begin(err, sizeof(err))) {
			struct conn *o = by_serial(t->owner);

			if (o)
				ws_msg(o, "error", err);
			return http_reply(c, 409, "Conflict", "{\"ok\":0,\"error\":\"screen busy\"}");
		}
	} else {
		snprintf(c->up_part, sizeof(c->up_part), "%s/.luxremote-%s.part", p_media, t->id);
		c->up_fd = open(c->up_part, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (c->up_fd < 0)
			return http_reply(c, 500, "Internal Server Error", "{\"ok\":0,\"error\":\"cannot create the file\"}");
	}
	c->state = C_UPLOAD;
	c->t_last = now_ms();
	logf_("upload: %s, %lld bytes, from %s", t->name, t->size, ipstr(c->ip));
	if (c->inlen > body_off) {
		upload_data(c, c->in + body_off, c->inlen - body_off);
		c->inlen = 0;
		if (c->state == C_UPLOAD && !c->up_left)
			upload_done(c);
	} else {
		c->inlen = 0;
	}
}

/* ---------------------------------------------------------------- commands */
#define MAX_APPS 24
static struct lapp apps_buf[MAX_APPS];	/* send_apps() and launch(): one list at a time */

/* one "code":"text" member of an app's "names" or "comments" (apps_texts()) */
static void app_text(void *ctx, const char *code, const char *text)
{
	struct jb *j = ctx;

	if (jbuf(j)[j->n - 1] != '{')
		jraw(j, ",");
	jstr(j, code);
	jraw(j, ":");
	jstr(j, text);
}

/* Each app: "name"/"comment" (English) and "name_ru"/"comment_ru" for older pages, and "names"/
 * "comments", {LuxMenu language code: text} with every language its .app file has. */
#define APPS_JSON (MAX_APPS * 9 << 10)
static void send_apps(struct conn *c)
{
	struct lapp *a = apps_buf;
	struct jb *j = malloc(sizeof(*j));
	int n = apps_list(a, MAX_APPS), i;

	if (!j || !(j->p = malloc(APPS_JSON))) {
		free(j);
		return;
	}
	j->n = 0;
	j->cap = APPS_JSON;
	jraw(j, "{\"t\":\"apps\",\"apps\":[");
	for (i = 0; i < n; i++) {
		jraw(j, i ? ",{\"f\":" : "{\"f\":");
		jstr(j, a[i].file);
		jraw(j, ",\"name\":"); jstr(j, a[i].name);
		jraw(j, ",\"name_ru\":"); jstr(j, a[i].name_ru);
		jraw(j, ",\"comment\":"); jstr(j, a[i].comment);
		jraw(j, ",\"comment_ru\":"); jstr(j, a[i].comment_ru);
		jraw(j, ",\"names\":{");
		apps_texts(&a[i], 0, app_text, j);
		jraw(j, "},\"comments\":{");
		apps_texts(&a[i], 1, app_text, j);
		jraw(j, "},\"cat\":"); jstr(j, a[i].cat);
		jraw(j, ",\"icon\":"); jstr(j, a[i].icon);
		jf(j, ",\"ok\":%d,\"remote\":%d%s}", a[i].ok, a[i].remote, a[i].builtin ? ",\"builtin\":1" : "");
	}
	jraw(j, "]}");
	ws_json(c, j);
	free(j->p);
	free(j);
}

static void launch(struct conn *c, const char *file)
{
	struct lapp *a = apps_buf;
	char err[160];
	int n = apps_list(a, MAX_APPS), i;

	for (i = 0; i < n; i++) {
		if (strcmp(a[i].file, file))
			continue;
		if (!a[i].ok)
			return ws_msg(c, "error", "That app is not installed.");
		{						/* the menu launches it and supervises it */
			char cmd[96];

			if (scr_state() != S_NONE)
				scr_close();
			const char *dot = strrchr(a[i].file, '.');	/* the menu's id: the .app basename without ".app" */

			snprintf(cmd, sizeof(cmd), "launch %.*s", dot ? (int)(dot - a[i].file) : (int)strlen(a[i].file), a[i].file);
			if (!menu_ctl(cmd))
				return;
		}
		if (!strcmp(a[i].exec, "@console")) {		/* no menu FIFO: we switch to the console or start the app ourselves */
			scr_console();
			return ws_msg(c, "info", "Console");
		}
		if (scr_launch(a[i].exec, a[i].name, 0, err, sizeof(err)))
			return ws_msg(c, "error", err);
		return;
	}
	ws_msg(c, "error", "No such app.");
}

static void hold_add(struct conn *c, int dev, int code)
{
	int i;

	for (i = 0; i < c->nheld; i++)
		if (c->held[i].dev == dev && c->held[i].code == code) {
			c->held[i].t = now_ms();
			return;
		}
	if (c->nheld == MAX_HELD) {			/* sixteen fingers: let the oldest go */
		uin_key(c->held[0].dev, c->held[0].code, 0);
		memmove(c->held, c->held + 1, sizeof(c->held[0]) * (MAX_HELD - 1));
		c->nheld--;
	}
	c->held[c->nheld].dev = (uint8_t)dev;
	c->held[c->nheld].code = (uint16_t)code;
	c->held[c->nheld].t = now_ms();
	c->nheld++;
}

static int hold_del(struct conn *c, int dev, int code)
{
	int i;

	for (i = 0; i < c->nheld; i++)
		if (c->held[i].dev == dev && c->held[i].code == code) {
			c->held[i] = c->held[--c->nheld];
			return 1;
		}
	return 0;
}

static int devno(char ch)
{
	return ch == 'r' ? D_REMOTE : ch == 'k' ? D_KBD : ch == 'm' ? D_MOUSE : -1;
}

static void do_volume(struct conn *c, const char *a)
{
	int l, m;

	luxvol_load(&l, &m);
	if (!strncmp(a, "mute", 4))
		m = a[4] == ' ' ? atoi(a + 5) != 0 : !m;
	else if (a[0] == '+' || a[0] == '-')
		l += atoi(a), m = 0;
	else
		l = atoi(a), m = 0;
	if (l < 0) l = 0;
	if (l > LUXVOL_MAX) l = LUXVOL_MAX;
	if (luxvol_set(l, m))
		ws_msg(c, "error", "The sound driver did not take it.");
	broadcast_state();
}

/* the token changed: every phone but keep (NULL: every phone) has to pair again */
static void unpair_all(const struct conn *keep)
{
	int i;

	for (i = 0; i < MAXC; i++)
		if (C[i].state == C_WS && &C[i] != keep) {
			ws_send(&C[i], "{\"t\":\"unpaired\"}", 16);
			out_flush(&C[i]);
			conn_close(&C[i]);
		}
}

static void rotate_token(struct conn *by)
{
	uint8_t pad[32], enc[LR_TOKEN_LEN];
	char hx[2 * LR_TOKEN_LEN + 1];
	struct jb j = { .n = 0 };
	int i;

	if (token_new()) {
		if (by)
			ws_msg(by, "error", "Could not save a new token.");
		return;
	}
	write_url();
	logf_("token rotated%s", by ? " from a phone" : "");
	unpair_all(by);
	if (by) {					/* the new token, readable only with this session's key */
		hmac256(by->key, 32, "rotate", 6, NULL, 0, NULL, 0, pad);
		for (i = 0; i < LR_TOKEN_LEN; i++)
			enc[i] = (uint8_t)token[i] ^ pad[i];
		hexs(enc, LR_TOKEN_LEN, hx);
		jf(&j, "{\"t\":\"rotated\",\"enc\":\"%s\"}", hx);
		ws_json(by, &j);
	}
}

static void command(struct conn *c, char *s, size_t n)
{
	char *a = s + 1;

	(void)n;
	if (!strcmp(s, "h")) {				/* heartbeat: held keys stay down */
		for (int i = 0; i < c->nheld; i++)
			c->held[i].t = now_ms();
	} else if (s[0] == 'k' && s[1] == ' ') {	/* k DEV CODE 0|1 */
		int dev = devno(s[2]), code = 0, v = -1;

		if (sscanf(s + 3, "%d %d", &code, &v) != 2 || dev < 0 || (v != 0 && v != 1))
			return;
		if (v) {
			if (hold_del(c, dev, code))	/* already down: no second press */
				uin_key(dev, code, 0);
			if (!uin_key(dev, code, 1))
				hold_add(c, dev, code);
		} else if (hold_del(c, dev, code)) {
			uin_key(dev, code, 0);
		}
	} else if (!strncmp(s, "tap ", 4)) {		/* tap DEV CODE */
		int dev = devno(s[4]), code = 0, i, mod = 0;

		if (dev < 0 || sscanf(s + 5, "%d", &code) != 1)
			return;
		for (i = 0; i < c->nheld; i++)
			mod |= c->held[i].dev == D_KBD;
		/* The page edits in the middle of a line as LEFT taps, text, RIGHT taps. Text is
		 * typed from a queue, so a keyboard tap waits behind what is still in it (not while
		 * this phone holds a key down: Ctrl+C stays one chord). */
		if (dev == D_KBD && tq_r != tq_w && !mod && uin_allowed(dev, code)) {
			if (tq_w - tq_r < TYPEQ)
				typeq[tq_w++ % TYPEQ] = TQ_KEY | (uint32_t)code;
		} else {
			uin_tap(dev, code);
		}
	} else if (s[0] == 'm' && s[1] == ' ') {	/* m DX DY */
		int dx = 0, dy = 0;

		if (sscanf(a, "%d %d", &dx, &dy) == 2)
			uin_rel(dx < -4000 ? -4000 : dx > 4000 ? 4000 : dx, dy < -4000 ? -4000 : dy > 4000 ? 4000 : dy, 0, 0);
	} else if (!strncmp(s, "laser ", 6)) {		/* the air mouse's laser dot: never the mouse */
		laser_cmd(c, s + 6);
	} else if (!strcmp(s, "center")) {		/* Pointer mode's Center: the menu's pointer to the middle */
		struct front f;

		front_get(&f);
		if (scr_state() == S_NONE && !f.guess && !strcmp(f.state, "menu"))
			menu_ctl("pointer center");
	} else if (s[0] == 'w' && s[1] == ' ') {	/* w V H */
		int v = 0, h = 0;

		sscanf(a, "%d %d", &v, &h);
		uin_rel(0, 0, v < -20 ? -20 : v > 20 ? 20 : v, h < -20 ? -20 : h > 20 ? 20 : h);
	} else if (s[0] == 't' && s[1] == ' ') {
		type_text(c, s + 2, strlen(s + 2));
	} else if (s[0] == 'p' && s[1] == ' ') {	/* ping: round trip on the phone */
		struct jb j = { .n = 0 };

		jf(&j, "{\"t\":\"pong\",\"n\":%ld}", strtol(a, NULL, 10));
		ws_json(c, &j);
	} else if (!strncmp(s, "vol ", 4)) {
		do_volume(c, s + 4);
	} else if (!strcmp(s, "apps")) {
		send_apps(c);
	} else if (!strncmp(s, "launch ", 7)) {
		launch(c, s + 7);
	} else if (!strncmp(s, "open ", 5)) {
		cmd_open_url(c, s + 5);
	} else if (!strcmp(s, "stop")) {
		struct np np;

		np_get(&np);
		if (scr_state() != S_NONE)
			scr_close();
		else if (np.on)
			uin_tap(D_REMOTE, KEY_EXIT);	/* the menu's video: BACK stops it */
	} else if (!strcmp(s, "close") || !strcmp(s, "home")) {
		close_front(c, s[0] == 'h');
	} else if (!strcmp(s, "pause")) {
		uin_tap(D_REMOTE, KEY_PLAY);
	} else if (!strncmp(s, "seek ", 5)) {
		int k = atoi(s + 5);

		if (k >= -60 && k <= 60) {
			if ((seekq > 0) != (k > 0))
				seekq = 0;
			seekq += k;
		}
	} else if (!strncmp(s, "up ", 3)) {
		cmd_ticket(c, s + 3);
	} else if (!strcmp(s, "state")) {
		struct jb j = { .n = 0 };

		state_json(&j);
		ws_json(c, &j);
	} else if (!strcmp(s, "rotate")) {
		rotate_token(c);
	}
}

/* ---------------------------------------------------------------- the code on the wall */
/* A phone that is not paired may ask the projector to show the pairing QR on the wall: only the
 * people in the room can read it, and no secret crosses the network (a short PIN typed on the
 * phone could be brute-forced from a recording of the open Wi-Fi). It never interrupts a film,
 * a game or a photo, at most once in 30 s; it goes away after 90 s, on any key, or when a phone
 * pairs. Drawn in the design's terms (LUXMENU_DESIGN.md 6.4): the light card #C4BAAA, modules
 * #0A0908, a beam into a lens on the left, words pre-rendered by mkweb.py from the lang/ catalogs (web.h):
 * the main line in the projector's language, the same in English under it (when the language is
 * another), the BACK hint, the address. */
static uint32_t code_last;

static void put_px(uint8_t *row, int x, uint32_t rgb, int a)
{
	uint8_t *p;

	if (x < 0 || x >= SW)
		return;
	p = row + x * 3;
	p[0] = (uint8_t)((p[0] * (255 - a) + (int)(rgb >> 16 & 255) * a) / 255);
	p[1] = (uint8_t)((p[1] * (255 - a) + (int)(rgb >> 8 & 255) * a) / 255);
	p[2] = (uint8_t)((p[2] * (255 - a) + (int)(rgb & 255) * a) / 255);
}

/* row y of a pre-rendered line (struct cap, run-length coded: see mkweb.py rle()) whose top-left
 * corner is at left, top */
static void cap_row(uint8_t *row, int y, const struct cap *m, int left, int top, uint32_t rgb)
{
	const unsigned char *p;
	int x = 0, b;

	if (!m || y < top || y >= top + m->h)
		return;
	for (p = m->rle + m->row[y - top]; x < m->w;) {
		b = *p++;
		if (b < 128) {
			x += b + 1;
			continue;
		}
		for (b -= 127; b > 0; b--, x++)
			put_px(row, left + x, rgb, *p++);
	}
}

/* one row of the code screen: rows are built and sent one at a time, no frame buffer of our own;
 * li is the language (an index into cap_lang[]) */
static void code_row(uint8_t *row, int y, const uint8_t *qr, int size, int li)
{
	const int cx = 300, cy = 330, R = 44, cs = 436, x0 = 540, y0 = 112, q = 4;
	int x, mod = (cs - 24) / (size + 2 * q), qoff = (cs - mod * (size + 2 * q)) / 2;
	unsigned i;

	for (x = 0; x < SW; x++) {
		uint8_t *p = row + x * 3;

		p[0] = 12; p[1] = 14; p[2] = 16;
	}
	/* the cone of light from the lens to the card, very faint */
	if (y >= cy - 150 && y < cy + 150)
		for (x = cx + R; x < x0; x++) {
			int half = 8 + (x - cx - R) * 200 / (x0 - cx - R), d = y - cy;

			if (d > -half && d < half)
				put_px(row, x, 0xffd696, 9 - 9 * (d < 0 ? -d : d) / half);
		}
	/* the beam from the screen edge */
	for (x = 0; x < cx - R; x++) {
		int d = y - cy, a = d == 0 || d == 1 ? 235 : d >= -3 && d <= 4 ? 40 : 0;

		if (a)
			put_px(row, x, 0xfff4e4, a * (x < 80 ? x : 80) / 80);
	}
	/* the lens: ring and inner ring (anti-aliased by distance) */
	{
		int dy = y - cy;

		for (x = cx - R - 4; x <= cx + R + 4; x++) {
			int dx = x - cx, r16 = lr_isqrt((uint32_t)((dx * dx + dy * dy) * 256)), a;

			a = 255 - (r16 > R * 16 ? r16 - R * 16 : R * 16 - r16) * 255 / 40;	/* 2.5 px ring */
			if (a > 0) put_px(row, x, 0xffd696, a);
			a = 255 - (r16 > 18 * 16 ? r16 - 18 * 16 : 18 * 16 - r16) * 255 / 24;
			if (a > 0) put_px(row, x, 0xf5a63c, a);
		}
	}
	/* the card and the code */
	if (y >= y0 && y < y0 + cs) {
		int ry = y - y0, rad = 18;

		for (x = x0; x < x0 + cs; x++) {
			int rx = x - x0, ex = rx < rad ? rad - rx : rx >= cs - rad ? rx - (cs - rad - 1) : 0;
			int ey = ry < rad ? rad - ry : ry >= cs - rad ? ry - (cs - rad - 1) : 0;
			int mx = (rx - qoff) / mod - q, my = (ry - qoff) / mod - q, dark;

			if (ex * ex + ey * ey > rad * rad)
				continue;
			dark = rx >= qoff && ry >= qoff && mx >= 0 && my >= 0 && mx < size && my < size && qrcodegen_getModule(qr, mx, my);
			put_px(row, x, dark ? 0x0a0908 : 0xc4baaa, 255);
		}
	}
	/* the words: the main line, English under it, the hint (one line up when there is no English
	 * line), the address at the top right */
	{
		static const int ys[] = { 576, 626, 676, 30 };
		static const uint32_t col[] = { 0xfff0da, 0xbeac94, 0x948572, 0x948572 };
		const struct cap *m[4] = { &cap_scan[li], li ? &cap_en2 : NULL, &cap_back[li], &cap_addr };

		for (i = 0; i < 4; i++)
			if (m[i])
				cap_row(row, y, m[i], i == 3 ? SW - 40 - m[i]->w : x0 + cs / 2 - m[i]->w / 2,
					i == 2 && !li ? ys[1] : ys[i], col[i]);
	}
}

static void show_code(struct conn *c)
{
	static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
	uint8_t *row;
	char err[160];
	const char *lang = ui_lang();
	int size, y, li;

	make_url();
	for (li = CAP_NLANG - 1; li > 0 && strcmp(cap_lang[li], lang); li--)
		;				/* (not found: 0, English) */
	if (code_last && now_ms() - code_last < 30000)
		return ws_msg(c, "codebusy", "wait");
	if (!url[0] || !scr_idle())
		return ws_msg(c, "codebusy", "busy");
	if (!qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, true) || !(row = malloc(SW * 3)))
		return ws_msg(c, "codebusy", "busy");
	if (scr_photo_begin(err, sizeof(err))) {
		free(row);
		return ws_msg(c, "codebusy", "busy");
	}
	size = qrcodegen_getSize(qr);
	for (y = 0; y < SH; y++) {
		code_row(row, y, qr, size, li);
		scr_photo_rows(row, y, 1);
	}
	free(row);
	scr_photo_end(1);
	scr_photo_ttl(90000);
	code_on = 1;
	code_last = now_ms();
	logf_("pairing code shown on the wall (asked by %s)", ipstr(c->ip));
	ws_msg(c, "codeshown", "");
}

/* A WebSocket that has not paired: "showcode", or its answer to the challenge, "auth CNONCE
 * MAC". A right answer gives the session key; the phone gets the server's proof, the names and
 * address it can come back by, and the state. */
static void ws_pair(struct conn *c, const char *s, size_t n)
{
	uint8_t mac[32], want[32];
	char m[128], cn[33];

	if (!strcmp(s, "showcode")) {
		if (!c->asked++)
			show_code(c);
		return;
	}
	if (strncmp(s, "auth ", 5) || n != 5 + 32 + 1 + 64 || s[37] != ' ' ||
	    unhex(s + 5, 32, (uint8_t *)m, 16) || unhex(s + 38, 64, mac, 32)) {
		ip_fail(c->ip);
		c->close_after = 1;
		return;
	}
	memcpy(cn, s + 5, 32);
	cn[32] = 0;
	snprintf(m, sizeof(m), "auth:%s:%s", c->sn, cn);
	hmac256(token, LR_TOKEN_LEN, m, strlen(m), NULL, 0, NULL, 0, want);
	if (!ct_eq(mac, want, 32)) {
		ip_fail(c->ip);
		ws_send(c, "{\"t\":\"denied\"}", 14);
		c->close_after = 1;
		logf_("pairing: wrong answer from %s", ipstr(c->ip));
		return;
	}
	snprintf(m, sizeof(m), "sess:%s:%s", c->sn, cn);
	hmac256(token, LR_TOKEN_LEN, m, strlen(m), NULL, 0, NULL, 0, c->key);
	snprintf(m, sizeof(m), "srv:%s:%s", c->sn, cn);
	hmac256(token, LR_TOKEN_LEN, m, strlen(m), NULL, 0, NULL, 0, want);
	c->authed = 1;
	c->seq = 0;
	if (code_on && scr_state() == S_PHOTO) {	/* paired: the code can go */
		scr_close();
	}
	code_on = 0;
	{
		struct jb j = { .n = 0 };
		char hx[33], host[64] = "luxmips", mdns[80];

		hexs(want, 16, hx);
		gethostname(host, sizeof(host) - 1);
		mdns_host(mdns, sizeof(mdns));
		jf(&j, "{\"t\":\"ok\",\"proof\":\"%s\",\"host\":", hx);
		jstr(&j, host);
		jraw(&j, ",\"mdns\":");
		jstr(&j, mdns);
		jraw(&j, ",\"ip\":");
		jstr(&j, ip_now);
		jf(&j, ",\"port\":%d}", port);
		ws_json(c, &j);
		j.n = 0;
		state_json(&j);
		ws_json(c, &j);
	}
	logf_("phone %s paired (%d connected)", ipstr(c->ip), n_phones());
}

/* "auth CNONCE MAC" (unpaired, ws_pair), else "SEQ MAC COMMAND" */
static void ws_text(struct conn *c, char *s, size_t n)
{
	char *sp1, *sp2;

	s[n] = 0;
	if (!c->authed) {
		ws_pair(c, s, n);
		return;
	}
	if (!(sp1 = strchr(s, ' ')) || !(sp2 = strchr(sp1 + 1, ' ')) || sp2 - sp1 != 17 || sp1 - s > 15)
		return;
	{
		unsigned long long seq = strtoull(s, NULL, 10);
		uint8_t mac[8], want[32];

		if (seq <= c->seq || unhex(sp1 + 1, 16, mac, 8))
			return;
		hmac256(c->key, 32, s, (size_t)(sp1 - s), " ", 1, sp2 + 1, n - (size_t)(sp2 + 1 - s), want);
		if (!ct_eq(mac, want, 8)) {
			if (opt_verbose)
				logf_("bad MAC from %s", ipstr(c->ip));
			return;
		}
		c->seq = seq;
	}
	if (opt_verbose > 1) {				/* monotonic, to compare with --evtest */
		struct timespec ts;

		clock_gettime(CLOCK_MONOTONIC, &ts);
		logf_("cmd @%ld.%06ld %s", (long)ts.tv_sec, ts.tv_nsec / 1000, sp2 + 1);
	}
	command(c, sp2 + 1, n - (size_t)(sp2 + 1 - s));
}

/* frames from the phone (masked, RFC 6455) */
static void ws_input(struct conn *c)
{
	size_t off = 0;

	while (c->state == C_WS && !c->close_after) {
		uint8_t *f = c->in + off, mask[4];
		size_t avail = c->inlen - off, hl = 2, len, i;
		int op;

		if (avail < 2)
			break;
		op = f[0] & 15;
		len = f[1] & 127;
		if (!(f[1] & 0x80) || !(f[0] & 0x80)) {	/* unmasked or fragmented: not a browser */
			c->close_after = 1;
			break;
		}
		if (len == 126) {
			if (avail < 4)
				break;
			len = (size_t)f[2] << 8 | f[3];
			hl = 4;
		} else if (len == 127) {
			c->close_after = 1;
			break;
		}
		if (len > MAX_FRAME) {
			c->close_after = 1;
			break;
		}
		if (avail < hl + 4 + len)
			break;
		memcpy(mask, f + hl, 4);
		for (i = 0; i < len; i++)
			f[hl + 4 + i] ^= mask[i & 3];
		if (now_ms() - c->msg_window > 1000) {
			c->msg_window = now_ms();
			c->n_msgs = 0;
		}
		if (++c->n_msgs > 600) {		/* a flood, not a thumb */
			c->close_after = 1;
			break;
		}
		if (op == 1) {
			char tmp[MAX_FRAME + 1];

			memcpy(tmp, f + hl + 4, len);
			ws_text(c, tmp, len);
		} else if (op == 8) {
			uint8_t h[2] = { 0x88, 0 };

			out_add(c, h, 2);
			c->close_after = 1;
		} else if (op == 9) {			/* ping -> pong */
			uint8_t h[2] = { 0x8a, (uint8_t)(len < 126 ? len : 0) };

			out_add(c, h, 2);
			if (len < 126)
				out_add(c, f + hl + 4, len);
		}
		off += hl + 4 + len;
		c->t_last = now_ms();
	}
	if (off) {
		memmove(c->in, c->in + off, c->inlen - off);
		c->inlen -= off;
	}
}

/* ---------------------------------------------------------------- HTTP */
static const char *hdr(char *req, const char *name)
{
	static char val[256];
	size_t k = strlen(name);
	char *p = strstr(req, "\r\n");

	while (p && p[2] != '\r') {
		p += 2;
		if (!strncasecmp(p, name, k) && p[k] == ':') {
			char *v = p + k + 1, *e = strstr(v, "\r\n");

			while (*v == ' ' || *v == '\t')
				v++;
			snprintf(val, sizeof(val), "%.*s", e ? (int)(e - v) : 0, v);
			return val;
		}
		p = strstr(p, "\r\n");
	}
	return NULL;
}

static void serve_asset(struct conn *c, const struct asset *a, int gz_ok, int head, const char *range)
{
	char h[768], cr[96] = "";
	const unsigned char *d = a->data;
	unsigned len = a->len, r0 = 0, r1 = 0;
	int gz = 0;

	if (a->gz_data && gz_ok) {
		d = a->gz_data;
		len = a->gz_len;
		gz = 1;
	} else if (range && sscanf(range, "bytes=%u-%u", &r0, &r1) >= 1 && r0 < len) {
		/* iOS Safari plays a video only from a server that answers ranges */
		if (!r1 || r1 >= len)
			r1 = len - 1;
		if (r1 >= r0) {
			snprintf(cr, sizeof(cr), "Content-Range: bytes %u-%u/%u\r\n", r0, r1, a->len);
			d += r0;
			len = r1 - r0 + 1;
		}
	}
	snprintf(h, sizeof(h), "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n%s%sAccept-Ranges: %s\r\n"
		 "Cache-Control: %s\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
		 "X-Frame-Options: DENY\r\nContent-Security-Policy: frame-ancestors 'none'\r\n"
		 "Vary: Accept-Encoding\r\nConnection: close\r\n\r\n",
		 cr[0] ? "206 Partial Content" : "200 OK", a->type, len, cr, gz ? "Content-Encoding: gzip\r\n" : "",
		 a->gz_data ? "none" : "bytes", a->cache);
	out_str(c, h);
	if (!head)
		out_add(c, d, len);
	c->close_after = 1;
}

static void ws_accept(struct conn *c, const char *key)
{
	char buf[128], acc[32], h[256];
	uint8_t d[20], sn[16];
	struct jb j = { .n = 0 };
	int i, unauth = 0;

	for (i = 0; i < MAXC; i++)
		unauth += C[i].state == C_WS && !C[i].authed;
	if (unauth >= MAX_UNAUTH || ip_blocked(c->ip))
		return http_reply(c, 429, "Too Many Requests", "{\"ok\":0}");
	snprintf(buf, sizeof(buf), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
	sha1(buf, strlen(buf), d);
	b64(d, 20, acc, 0);
	snprintf(h, sizeof(h), "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
		 "Sec-WebSocket-Accept: %s\r\n\r\n", acc);
	out_str(c, h);
	c->state = C_WS;
	c->authed = 0;
	c->nheld = 0;
	rnd(sn, sizeof(sn));
	hexs(sn, sizeof(sn), c->sn);
	{
		int one = 1;

		setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	}
	jf(&j, "{\"t\":\"hello\",\"n\":\"%s\",\"v\":1,\"lang\":\"%s\"}", c->sn, ui_lang());
	ws_json(c, &j);
}

static void http_input(struct conn *c)
{
	char *end, *q, method[8], path[256];
	const char *v;
	size_t hl;

	c->in[c->inlen < INBUF ? c->inlen : INBUF - 1] = 0;
	end = strstr((char *)c->in, "\r\n\r\n");
	if (!end) {
		if (c->inlen >= 8192)
			http_reply(c, 431, "Request Header Fields Too Large", "{\"ok\":0}");
		return;
	}
	hl = (size_t)(end + 4 - (char *)c->in);
	end[2] = 0;				/* headers end with one "\r\n" now */
	if (sscanf((char *)c->in, "%7s %255s", method, path) != 2)
		return http_reply(c, 400, "Bad Request", "{\"ok\":0}");
	q = strchr(path, '?');
	if (q)
		*q++ = 0;
	if (!strcmp(method, "GET") && !strcmp(path, "/ws")) {
		const char *up = hdr((char *)c->in, "Upgrade"), *key;
		char k[64], host[128];

		if (!up || strcasecmp(up, "websocket") || !(key = hdr((char *)c->in, "Sec-WebSocket-Key")) || strlen(key) > 40)
			return http_reply(c, 400, "Bad Request", "{\"ok\":0}");
		snprintf(k, sizeof(k), "%s", key);
		/* A browser names the page that opens the socket. Only our own page may: another site
		 * open on a phone could ask for the code on the wall, or get the phone's address
		 * blocked with wrong answers. Programs send no Origin (the tests, lrclient.py). */
		snprintf(host, sizeof(host), "%s", (v = hdr((char *)c->in, "Host")) ? v : "");
		if ((v = hdr((char *)c->in, "Origin")) && (!(v = strstr(v, "://")) || !host[0] || strcasecmp(v + 3, host)))
			return http_reply(c, 403, "Forbidden", "{\"ok\":0}");
		c->inlen -= hl;
		memmove(c->in, c->in + hl, c->inlen);
		ws_accept(c, k);
		return;
	}
	if (!strcmp(method, "POST") && !strcmp(path, "/upload")) {
		long long clen = (v = hdr((char *)c->in, "Content-Length")) ? atoll(v) : -1;

		if (clen <= 0)
			return http_reply(c, 411, "Length Required", "{\"ok\":0}");
		upload_start(c, q ? q : "", clen, hl);
		return;
	}
	if (!strcmp(method, "GET") || !strcmp(method, "HEAD")) {
		const struct asset *a;
		int gz = (v = hdr((char *)c->in, "Accept-Encoding")) && strstr(v, "gzip");

		if (!strcmp(path, "/whoami")) {		/* the name that stays when DHCP moves the address, and the
							 * projector's language (the pairing screen's); public (mDNS) */
			struct jb j = { .n = 0 };
			char mdns[80];

			mdns_host(mdns, sizeof(mdns));
			jraw(&j, "{\"mdns\":");
			jstr(&j, mdns);
			jf(&j, ",\"port\":%d,\"lang\":\"%s\"}", port, ui_lang());
			return whoami_reply(c, j.b);
		}
		if (!strcmp(path, "/"))
			snprintf(path, sizeof(path), "/index.html");
		for (a = assets; a->path; a++)
			if (!strcmp(a->path, path))
				return serve_asset(c, a, gz, method[0] == 'H', hdr((char *)c->in, "Range"));
		return http_reply(c, 404, "Not Found", "{\"ok\":0}");
	}
	http_reply(c, 405, "Method Not Allowed", "{\"ok\":0}");
}

static void readable(struct conn *c)
{
	ssize_t n;

	if (c->state == C_UPLOAD) {
		long long want = c->up_left < (long long)sizeof(upbuf) ? c->up_left : (long long)sizeof(upbuf);

		n = recv(c->fd, upbuf, (size_t)want, MSG_DONTWAIT);
		if (n <= 0) {
			if (n < 0 && (errno == EAGAIN || errno == EINTR))
				return;
			conn_close(c);
			return;
		}
		c->t_last = now_ms();
		upload_data(c, upbuf, (size_t)n);
		if (c->state == C_UPLOAD && !c->up_left)
			upload_done(c);
		return;
	}
	if (c->inlen >= INBUF - 1) {
		c->close_after = 1;
		return;
	}
	n = recv(c->fd, c->in + c->inlen, INBUF - 1 - c->inlen, MSG_DONTWAIT);
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR))
			return;
		conn_close(c);
		return;
	}
	c->inlen += (size_t)n;
	c->t_last = now_ms();
	if (c->state == C_HTTP && !c->close_after)
		http_input(c);
	if (c->state == C_WS)
		ws_input(c);
}

static void accept_one(void)
{
	struct sockaddr_in a;
	socklen_t al = sizeof(a);
	int fd = accept4(lfd, (struct sockaddr *)&a, &al, SOCK_NONBLOCK | SOCK_CLOEXEC), i, same = 0;

	if (fd < 0)
		return;
	for (i = 0; i < MAXC; i++)			/* one host must not hold every slot */
		same += C[i].state != C_FREE && C[i].ip == a.sin_addr.s_addr;
	for (i = 0; i < MAXC; i++)
		if (C[i].state == C_FREE)
			break;
	if (i == MAXC || same >= MAX_PER_IP) {
		close(fd);
		return;
	}
	memset(&C[i], 0, offsetof(struct conn, row));
	C[i].fd = fd;
	C[i].state = C_HTTP;
	C[i].ip = a.sin_addr.s_addr;
	C[i].t0 = C[i].t_last = now_ms();
	C[i].serial = serial_next++;
	C[i].inlen = 0;
	C[i].up_fd = -1;
}

/* ---------------------------------------------------------------- timers */
static void timers(void)
{
	uint32_t t = now_ms();
	int i, k;

	for (i = 0; i < MAXC; i++) {
		struct conn *c = &C[i];

		if (c->state == C_FREE)
			continue;
		for (k = 0; k < c->nheld; k++)
			if (t - c->held[k].t > HOLD_MS) {	/* the phone went quiet: let go */
				uin_key(c->held[k].dev, c->held[k].code, 0);
				c->held[k--] = c->held[--c->nheld];
			}
		/* HEAD_MS from the start, however the bytes trickle in: no slot is held by a slow request */
		if ((c->state == C_HTTP && (t - c->t_last > 15000 || (!c->close_after && t - c->t0 > HEAD_MS))) ||
		    (c->state == C_WS && !c->authed && t - c->t0 > 10000) ||
		    (c->state == C_WS && t - c->t_last > 60000)) {
			conn_close(c);
		} else if (c->state == C_UPLOAD && t - c->t_last > 30000) {
			upload_abort(c, "no data for 30 s");
			conn_close(c);
		}
	}
}

/* ---------------------------------------------------------------- signals */
static void on_sig(int s)
{
	if (s == SIGCHLD) sig_chld = 1;
	else if (s == SIGHUP) sig_hup = 1;
	else if (s == SIGUSR1) sig_usr1 = 1;
	else if (s == SIGUSR2) sig_usr2 = 1;
	else sig_quit = 1;
}

static void signals(void)
{
	struct sigaction sa;
	int s[] = { SIGCHLD, SIGHUP, SIGUSR1, SIGUSR2, SIGTERM, SIGINT };
	unsigned i;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;
	sigemptyset(&sa.sa_mask);
	for (i = 0; i < sizeof(s) / sizeof(s[0]); i++)
		sigaction(s[i], &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
}

/* ---------------------------------------------------------------- the daemon */
static void key_hook(int dev, int code, int value)
{
	(void)dev;
	scr_key_seen(code, value);
}

static void on_screen_change(void)
{
	if (scr_state() != S_PHOTO)
		code_on = 0;
	if (lz.on)				/* a photo came or went: the dot follows at once */
		laser_place(0, 0);
	broadcast_state();
}

/* what on_sig() noted since the last pass */
static void handle_signals(void)
{
	if (sig_chld) {
		int status;
		pid_t p;

		sig_chld = 0;
		while ((p = waitpid(-1, &status, WNOHANG)) > 0)
			scr_child_exit(p, status);
	}
	if (sig_usr1) { sig_usr1 = 0; scr_signal(SIGUSR1); }
	if (sig_usr2) { sig_usr2 = 0; scr_signal(SIGUSR2); }
	if (sig_hup) {				/* luxremote --rotate wrote a new token */
		sig_hup = 0;
		if (!token_load()) {
			unpair_all(NULL);
			write_url();
			logf_("token reloaded: every phone has to pair again");
		}
	}
}

/* the slow checks, each at its own pace: the address, now playing, the volume and what is in
 * front, the size of the log */
static void periodic(uint32_t t)
{
	static uint32_t t_np, t_ip, t_vol, t_log;

	if (t - t_ip > 3000) {			/* DHCP may move us */
		char ip[INET_ADDRSTRLEN];

		t_ip = t;
		lux_lan_ipv4(ip, sizeof(ip));
		if (strcmp(ip, ip_now)) {
			snprintf(ip_now, sizeof(ip_now), "%s", ip);
			write_url();
			logf_("address %s", ip[0] ? ip : "(none)");
		}
	}
	if (t - t_np > 1000 && (n_phones() || scr_state() != S_NONE)) {
		t_np = t;
		np_poll();
	}
	if (t - t_vol > 1000 && n_phones()) {	/* the remote or the menu changed the volume */
		struct front f;
		char cur[140];
		int l, m;

		t_vol = t;
		luxvol_load(&l, &m);
		front_get(&f);
		front_key(&f, cur, sizeof(cur));
		if (l != vol_level || m != vol_muted || strcmp(cur, front_seen))
			broadcast_state();
	}
	if (t - t_log > 60000) {		/* /run is a 4 MB tmpfs */
		t_log = t;
		if (lseek(2, 0, SEEK_END) > 256 * 1024 && ftruncate(2, 0) == 0)
			logf_("log truncated");
	}
}

/* the descriptors of one pass: the listener, the connections (written out first, and closed
 * when they are done), our child's output, the input devices watched for luxplay; pc[i] is the
 * connection behind pf[i], NULL for the others. Returns the count. */
static int poll_set(struct pollfd *pf, struct conn **pc, int *cfd)
{
	int n = 0, i, wf[8], nwf;

	pf[n].fd = lfd; pf[n].events = POLLIN; pc[n++] = NULL;
	for (i = 0; i < MAXC; i++) {
		struct conn *c = &C[i];

		if (c->state == C_FREE)
			continue;
		if (c->outlen)
			out_flush(c);
		if (c->close_after && !c->outlen) {
			conn_close(c);
			continue;
		}
		if (c->close_after == 2) {
			conn_close(c);
			continue;
		}
		pf[n].fd = c->fd;
		pf[n].events = (short)((c->close_after ? 0 : POLLIN) | (c->outlen ? POLLOUT : 0));
		pc[n++] = c;
	}
	*cfd = scr_child_fd();
	if (*cfd >= 0) {
		pf[n].fd = *cfd; pf[n].events = POLLIN; pc[n++] = NULL;
	}
	nwf = scr_watch_fds(wf, 8);
	for (i = 0; i < nwf; i++) {
		pf[n].fd = wf[i]; pf[n].events = POLLIN; pc[n++] = NULL;
	}
	return n;
}

/* how long poll() may sleep: queued text, seek steps, a URL waiting for the browser, held keys
 * and the laser dot want to be looked after sooner */
static int poll_timeout(void)
{
	int i, wait = tq_r != tq_w ? 8 : seekq ? 100 : surf_pend.active ? 150 : 1000;

	for (i = 0; i < MAXC && wait > 100; i++)
		if (C[i].state != C_FREE && C[i].nheld)
			wait = 100;
	if (lz.on || lz_line[0]) {
		int lw = laser_wait();

		if (lw < wait)
			wait = lw;
	}
	return wait;
}

static void poll_dispatch(const struct pollfd *pf, struct conn *const *pc, int n, int cfd)
{
	int i;

	for (i = 0; i < n; i++) {
		if (!pf[i].revents)
			continue;
		if (pf[i].fd == lfd) {
			accept_one();
		} else if (pc[i]) {
			if (pc[i]->state == C_FREE)
				continue;
			if (pf[i].revents & POLLOUT)
				out_flush(pc[i]);
			if (pf[i].revents & (POLLIN | POLLHUP | POLLERR))
				readable(pc[i]);
		} else if (pf[i].fd == cfd) {
			scr_child_read();
		} else {
			scr_watch_read(pf[i].fd);
		}
	}
}

static int daemon_main(void)
{
	struct sockaddr_in a;
	int one = 1;
	FILE *pidf;

	if (token_load() && token_new())
		return fprintf(stderr, "luxremote: cannot write %s\n", p_token), 1;
	if (uin_open())
		logf_("input devices: %s (remote, keyboard and touchpad are off)", uin_err);
	uin_hook = key_hook;
	scr_changed = on_screen_change;
	lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	if (lfd < 0 || bind(lfd, (struct sockaddr *)&a, sizeof(a)) || listen(lfd, 16))
		return fprintf(stderr, "luxremote: port %d: %s\n", port, strerror(errno)), 1;
	signals();
	parts_sweep();
	if ((pidf = fopen(p_pid, "w"))) {
		fprintf(pidf, "%d\n", (int)getpid());
		fclose(pidf);
	}
	lux_lan_ipv4(ip_now, sizeof(ip_now));
	write_url();
	logf_("listening on port %d%s%s", port, url[0] ? ", " : " (no address yet)", url[0] ? "pairing URL in " LR_URL_FILE : "");
	while (!sig_quit) {
		struct pollfd pf[MAXC + 16];	/* the listener, MAXC connections, the child, 8 watched */
		struct conn *pc[MAXC + 16];
		int n, cfd;
		uint32_t t = now_ms();

		handle_signals();
		timers();
		if (home_at && (int32_t)(t - home_at) >= 0) {	/* the app is gone: now Home */
			home_at = 0;
			if (scr_state() == S_NONE)
				uin_tap(D_REMOTE, KEY_HOME);
		}
		type_pump();
		seek_pump();
		surf_tick();
		laser_tick();
		scr_tick();
		periodic(t);
		n = poll_set(pf, pc, &cfd);
		if (poll(pf, (nfds_t)n, poll_timeout()) < 0) {
			if (errno != EINTR)
				usleep(10000);
			continue;
		}
		poll_dispatch(pf, pc, n, cfd);
	}
	logf_("leaving");
	for (int i = 0; i < MAXC; i++)
		conn_close(&C[i]);
	scr_shutdown();
	uin_close();
	unlink(p_url);
	unlink(p_pid);
	return 0;
}

/* ---------------------------------------------------------------- command line */
static int print_qr(int plain)
{
	uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
	int size, x, y, q = 2, color = !plain && isatty(1);

	if (token_load())
		return fprintf(stderr, "luxremote: no token yet (%s): is the daemon running?\n", p_token), 1;
	lux_lan_ipv4(ip_now, sizeof(ip_now));
	make_url();
	if (!url[0])
		return fprintf(stderr, "luxremote: no network address\n"), 1;
	if (!qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_LOW, 1, 10, qrcodegen_Mask_AUTO, true))
		return fprintf(stderr, "luxremote: QR encoding failed\n"), 1;
	size = qrcodegen_getSize(qr);
	/* two module rows per text line; light modules are drawn (a dark background around is fine,
	 * the quiet zone is drawn light). With a terminal: explicit colours, so it scans anywhere. */
	for (y = -q; y < size + q; y += 2) {
		if (color)
			fputs("\033[37;40m", stdout);
		for (x = -q; x < size + q; x++) {
			int top = !(x >= 0 && y >= 0 && x < size && y < size && qrcodegen_getModule(qr, x, y));
			int bot = y + 1 >= size + q ? 0 : !(x >= 0 && y + 1 >= 0 && x < size && y + 1 < size && qrcodegen_getModule(qr, x, y + 1));

			fputs(top && bot ? "\xe2\x96\x88" : top ? "\xe2\x96\x80" : bot ? "\xe2\x96\x84" : " ", stdout);
		}
		if (color)
			fputs("\033[0m", stdout);
		fputc('\n', stdout);
	}
	printf("Phone remote: scan the code, or open\n%s\n", url);
	return 0;
}

static int evtest(int secs)
{
	struct pollfd p[16];
	char names[16][64];
	int n = 0, i;
	uint32_t t0 = now_ms();
	char path[300];

	for (i = 0; i < 32 && n < 16; i++) {
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		p[n].fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (p[n].fd < 0)
			continue;
		{
			int clk = CLOCK_MONOTONIC;

			ioctl(p[n].fd, EVIOCSCLOCKID, &clk);
		}
		names[n][0] = 0;
		ioctl(p[n].fd, EVIOCGNAME(sizeof(names[n])), names[n]);
		printf("event%d \"%s\"\n", i, names[n]);
		p[n++].events = POLLIN;
	}
	fflush(stdout);
	while ((int)(now_ms() - t0) < secs * 1000) {
		if (poll(p, (nfds_t)n, 200) <= 0)
			continue;
		for (i = 0; i < n; i++) {
			struct input_event ev;

			while (read(p[i].fd, &ev, sizeof(ev)) == sizeof(ev))
				if (ev.type != EV_SYN && ev.type != EV_MSC)
					printf("%ld.%06ld %s type %d code %d value %d\n", (long)ev.input_event_sec, (long)ev.input_event_usec,
					       names[i], ev.type, ev.code, ev.value);
		}
		fflush(stdout);
	}
	return 0;
}

static int rotate_cli(void)
{
	FILE *f;
	int pid = 0;

	if (token_new())
		return fprintf(stderr, "luxremote: cannot write %s\n", p_token), 1;
	if ((f = fopen(p_pid, "r"))) {
		if (fscanf(f, "%d", &pid) != 1)
			pid = 0;
		fclose(f);
	}
	if (pid > 0 && !kill(pid, SIGHUP))
		printf("New token; the paired phones were disconnected. Scan the new code (luxremote --qr).\n");
	else
		printf("New token written (the daemon is not running).\n");
	return 0;
}

static void usage(void)
{
	fprintf(stderr, "usage: luxremote --daemon [-p PORT] [-v] [--max-upload MB]\n"
		"       luxremote --qr [--plain] | --url | --rotate | --evtest SECONDS\n"
		"  test paths: --token FILE --url-file FILE --pid FILE --media DIR --apps DIR\n");
}

int main(int argc, char **argv)
{
	int i, mode = 0, plain = 0, secs = 10;

	for (i = 1; i < argc; i++) {
		const char *o = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;

		if (!strcmp(o, "--daemon")) mode = 1;
		else if (!strcmp(o, "--qr")) mode = 2;
		else if (!strcmp(o, "--url")) mode = 3;
		else if (!strcmp(o, "--rotate")) mode = 4;
		else if (!strcmp(o, "--evtest") && v) mode = 5, secs = atoi(v), i++;
		else if (!strcmp(o, "--plain")) plain = 1;
		else if (!strcmp(o, "-v")) opt_verbose++;
		else if (!strcmp(o, "-p") && v) port = atoi(v), i++;
		else if (!strcmp(o, "--max-upload") && v) max_upload = atoll(v) << 20, i++;
		else if (!strcmp(o, "--token") && v) p_token = v, i++;
		else if (!strcmp(o, "--url-file") && v) p_url = v, i++;
		else if (!strcmp(o, "--pid") && v) p_pid = v, i++;
		else if (!strcmp(o, "--media") && v) p_media = v, i++;
		else if (!strcmp(o, "--apps") && v) p_apps = v, i++;
		else return usage(), 2;
	}
	switch (mode) {
	case 1: return daemon_main();
	case 2: return print_qr(plain);
	case 3:
		if (token_load())
			return fprintf(stderr, "luxremote: no token yet\n"), 1;
		lux_lan_ipv4(ip_now, sizeof(ip_now));
		make_url();
		return url[0] ? printf("%s\n", url) < 0 : 1;
	case 4: return rotate_cli();
	case 5: return evtest(secs);
	}
	usage();
	return 2;
}

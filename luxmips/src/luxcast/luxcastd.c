/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcastd: the LuxMIPS cast receiver daemon.
 *
 * Listens on TCP 7330 (LXC2 casts from scripts/luxcast and the Android app), UDP 7330 (discovery:
 * "LXC2?" -> "LXC2 1 TCPPORT WEBPORT SIDHEX NAME") and TCP 7380 (the phone-browser page that
 * starts a ScreenStream pull). Each connection runs in a child (lxsess.c); this process keeps the
 * global state: who may pair now (one PIN at a time, rate limits per address, only while the
 * screen is idle unless pairing=always), the pair keys (/var/lib/luxcast/clients), which cast
 * owns the screen (a new authenticated cast replaces the running one), and /run/luxcast.state
 * for the home menu's Cast screen (README.md "Menu integration").
 *
 *   luxcastd [-f] [-c /etc/luxcast.conf]      (-f: stay in the foreground, log to stderr)
 *   luxcastd --forget-all                     (drop every pair key)
 * Config (key=value): name=  pairing=idle|always|off  latency=auto|MS  sync=1|0  audio_offset=MS */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include "../luxnet.h"
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "luxcastd.h"
#include "lxlatency.h"
#include "lxcrypto.h"
#include "lxproto.h"

struct ld_conf CONF = { "", "idle", -1, 1, 0 };
uint8_t SID[16];
char ld_ip[48];
static const char *ROOT = "";		/* LUXCAST_ROOT: host tests keep their files elsewhere */
static char state_path[256], store_path[256], id_path[256], ui_path[256], conf_path[256] = "/etc/luxcast.conf";
const char *STORE_PATH = store_path;

/* ---------------------------------------------------------------- helpers shared with lxsess.c */
int ipc_send(int fd, const char *fmt, ...)
{
	char b[600];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	if (n < 0 || n >= (int)sizeof(b))
		n = (int)sizeof(b) - 1;
	return send(fd, b, (size_t)n, MSG_NOSIGNAL) == n ? 0 : -1;
}

int ipc_recv(int fd, char *buf, size_t n, int timeout_ms)
{
	struct pollfd p = { fd, POLLIN, 0 };
	ssize_t r;

	if (poll(&p, 1, timeout_ms) <= 0)
		return 0;
	r = recv(fd, buf, n - 1, 0);
	if (r <= 0)
		return -1;
	buf[r] = 0;
	return (int)r;
}

void hex(char *out, const uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		sprintf(out + 2 * i, "%02x", p[i]);
	out[2 * n] = 0;
}

int unhex(uint8_t *out, const char *s, size_t n)
{
	size_t i;

	if (strlen(s) < 2 * n)
		return -1;
	for (i = 0; i < n; i++) {
		unsigned v;

		if (sscanf(s + 2 * i, "%2x", &v) != 1)
			return -1;
		out[i] = (uint8_t)v;
	}
	return 0;
}

static int64_t now_s(void) { return (int64_t)time(NULL); }
static int64_t mono_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

/* ---------------------------------------------------------------- state */
enum { K_CONN, K_WEB, K_PAIR, K_CODE, K_CAST };
struct child {
	pid_t pid;
	int ipc, kind, dead;		/* dead: the child closed its end and is exiting */
	char ip[48], name[80], who[160], stats[400];
	int64_t since;
};
#define MAXC 16
static struct child ch[MAXC];

static struct { int on; char pin[8], ip[48], name[80]; int64_t until; int fails; pid_t pid; } pairing;
static struct { int on; char code[8], ip[48]; int64_t until; int fails; pid_t pid; } webcode;
static struct { char tok[33], authed_ip[48]; int64_t until, authed_until; } qr;
struct block { char ip[48]; int64_t until; int fails; };
static struct block blocks[32];
static int64_t prompt_times[6];			/* the last six pairing prompts: at most 6 per 10 min */
static char last_error[160];
static int64_t last_error_t;
static volatile sig_atomic_t quit, chld;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...)
{
	va_list ap;
	char t[32];
	time_t now = time(NULL);

	strftime(t, sizeof(t), "%H:%M:%S", localtime(&now));
	fprintf(stderr, "%s luxcastd: ", t);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static struct block *block_of(const char *ip, int create)
{
	struct block *b = NULL;
	int i;

	for (i = 0; i < 32; i++)
		if (!strcmp(blocks[i].ip, ip))
			return &blocks[i];
	if (!create)
		return NULL;
	for (i = 0; i < 32; i++)
		if (!b || blocks[i].until < b->until)
			b = &blocks[i];
	memset(b, 0, sizeof(*b));
	snprintf(b->ip, sizeof(b->ip), "%s", ip);
	return b;
}

static int blocked(const char *ip)
{
	struct block *b = block_of(ip, 0);

	return b && b->until > now_s();
}

static void block_ip(const char *ip, int seconds)
{
	struct block *b = block_of(ip, 1);

	b->until = now_s() + seconds;
	logf_("blocking %s for %d s", ip, seconds);
}

static void gen_digits(char *out)
{
	uint32_t v;

	do {	/* 4294000000 is a multiple of 10^6: rejecting the rest keeps all codes equally likely */
		lx_random(&v, sizeof(v));
	} while (v >= 4294000000u);
	snprintf(out, 7, "%06u", v % 1000000u);
}

static void gen_token(void)
{
	uint8_t b[16];

	lx_random(b, 16);
	hex(qr.tok, b, 16);
	qr.until = now_s() + 600;
}

/* /run/luxcast.ui: the menu writes its pid there while its Cast screen is visible and touches it
 * every second; then the menu shows PINs and codes itself and we do not take the screen for them */
static int menu_shows_ui(void)
{
	struct stat st;
	char b[32] = "", path[64], comm[32] = "";
	FILE *f;
	int pid = 0;

	if (stat(ui_path, &st) || now_s() - st.st_mtime > 5 || !(f = fopen(ui_path, "r")))
		return 0;
	if (fgets(b, sizeof(b), f))
		pid = atoi(b);
	fclose(f);
	snprintf(path, sizeof(path), "/proc/%d/comm", pid);
	if (pid <= 0 || !(f = fopen(path, "r")))
		return 0;
	if (fgets(comm, sizeof(comm), f))
		comm[strcspn(comm, "\n")] = 0;
	fclose(f);
	return !strcmp(comm, "luxmenud");
}

/* AirPlay switched on in the menu is "luxairplay --headless": sound only, it never takes the
 * screen. It is in the way only while a phone plays through it (the sound output is one). */
static int airplay_background(int pid, int *playing)
{
	char path[300], b[256];
	size_t len, o;
	FILE *f;
	int headless = 0;

	snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
	if (!(f = fopen(path, "r")))
		return 0;
	len = fread(b, 1, sizeof(b) - 1, f);
	fclose(f);
	b[len] = 0;
	for (o = 0; o < len; o += strlen(b + o) + 1)	/* arguments are NUL-separated */
		headless |= !strcmp(b + o, "--headless");
	*playing = 0;
	snprintf(path, sizeof(path), "%s/run/luxairplay.state", ROOT);
	if (headless && (f = fopen(path, "r"))) {
		while (fgets(b, sizeof(b), f))
			*playing |= !strncmp(b, "state=playing", 13);
		fclose(f);
	}
	return headless;
}

/* Is something on screen that must not be interrupted? A full-screen app started from the menu
 * (any child of luxmenud except the Terminal and a background AirPlay receiver), or a known
 * player/game started by hand. */
static int screen_busy(char *why, size_t n)
{
	static const char *const apps[] = { "luxplay", "luxcast-rx", "luxdoom", "doom2", "luxcube", "luxanti", "luxspd", "luxspd-bin", "psx-spike-unai", "luxmiracast", "luxdlna",
					    "luxpad", "ClassiCube", NULL };
	struct { int pid, ppid; char comm[20]; } *ps = malloc(sizeof(*ps) * 400);
	DIR *d = opendir("/proc");
	struct dirent *de;
	int np = 0, menu = 0, i, j, busy = 0;

	while (ps && d && (de = readdir(d)) && np < 400) {
		char path[64], b[256], *c;
		FILE *f;

		if (de->d_name[0] < '1' || de->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/stat", de->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		if (fgets(b, sizeof(b), f) && (c = strrchr(b, ')'))) {
			char *o = strchr(b, '(');

			*c = 0;
			ps[np].pid = atoi(b);
			snprintf(ps[np].comm, sizeof(ps[np].comm), "%s", o ? o + 1 : "");
			ps[np].ppid = atoi(c + 4);
			if (!strcmp(ps[np].comm, "luxmenud"))
				menu = ps[np].pid;
			np++;
		}
		fclose(f);
	}
	if (d)
		closedir(d);
	for (i = 0; i < np && !busy; i++) {
		for (j = 0; apps[j]; j++)
			if (!strcmp(ps[i].comm, apps[j])) {
				snprintf(why, n, "%s is running", apps[j]);
				busy = 1;
			}
		if (!busy && menu && ps[i].ppid == menu && strcmp(ps[i].comm, "luxterm")) {
			const char *name = ps[i].comm;
			int k, playing;

			for (k = 0; k < np; k++)		/* sh -c Exec: name the program under it */
				if (ps[k].ppid == ps[i].pid)
					name = ps[k].comm;
			if (!strcmp(ps[i].comm, "luxairplay") && airplay_background(ps[i].pid, &playing)) {
				if (playing) {
					snprintf(why, n, "AirPlay is playing on the projector");
					busy = 1;
				}
			} else if (strcmp(name, "luxterm")) {
				snprintf(why, n, "%s is open on the projector", name);
				busy = 1;
			}
		}
	}
	free(ps);
	return busy;
}

static struct child *cast_child(void)
{
	int i;

	for (i = 0; i < MAXC; i++)
		if (ch[i].pid && ch[i].kind == K_CAST)
			return &ch[i];
	return NULL;
}

static int count_paired(void)
{
	FILE *f = fopen(store_path, "r");
	char l[256];
	int n = 0;

	while (f && fgets(l, sizeof(l), f))
		n += l[0] != '\n' && l[0] != '#';
	if (f)
		fclose(f);
	return n;
}

static void write_state(void)
{
	char tmp[300];
	FILE *f;
	struct child *c = cast_child();
	int64_t t = now_s();

	snprintf(tmp, sizeof(tmp), "%s.tmp", state_path);
	if (!(f = fopen(tmp, "w")))
		return;
	if (qr.until <= t)
		gen_token();
	fprintf(f, "state=%s\n", c ? "casting" : pairing.on ? "pairing" : webcode.on ? "code" : "waiting");
	fprintf(f, "name=%s\nip=%s\nport=%d\n", CONF.name, ld_ip, LXC2_PORT);
	if (ld_ip[0]) {
#ifdef LXRX_SIM
		fprintf(f, "web=http://%s:%d/\nqr=http://%s:%d/c/%s\n", ld_ip, LXC2_WEB_PORT, ld_ip, LXC2_WEB_PORT, qr.tok);
#else
		char host[64] = "luxmips", *dot;

		if (gethostname(host, sizeof(host) - 1) || !host[0])
			snprintf(host, sizeof(host), "luxmips");
		host[sizeof(host) - 1] = 0;
		if ((dot = strchr(host, '.')))
			*dot = 0;
		fprintf(f, "web=http://%s.local:%d/\nqr=http://%s.local:%d/c/%s\n",
			host[0] ? host : "luxmips", LXC2_WEB_PORT,
			host[0] ? host : "luxmips", LXC2_WEB_PORT, qr.tok);
#endif
	}
	fprintf(f, "pairing=%s\npaired=%d\n", CONF.pairing, count_paired());
	if (pairing.on)
		fprintf(f, "pin=%s\npin_for=%s\npin_ip=%s\npin_left=%lld\n", pairing.pin, pairing.name, pairing.ip, (long long)(pairing.until - t));
	if (webcode.on)
		fprintf(f, "code=%s\ncode_ip=%s\ncode_left=%lld\n", webcode.code, webcode.ip, (long long)(webcode.until - t));
	if (c) {
		char kind[16] = "", ip[48] = "";

		sscanf(c->who, "%15s %47s", kind, ip);
		fprintf(f, "client=%s\nclient_ip=%s\nkind=%s\nsince=%lld\n", c->name, ip, kind, (long long)c->since);
		if (c->stats[0]) {			/* "a=1 b=2" -> lines */
			char s[400], *tok, *sv;

			snprintf(s, sizeof(s), "%s", c->stats);
			for (tok = strtok_r(s, " ", &sv); tok; tok = strtok_r(NULL, " ", &sv))
				if (strchr(tok, '='))
					fprintf(f, "%s\n", tok);
		}
	}
	if (last_error[0] && t - last_error_t < 30)
		fprintf(f, "error=%s\n", last_error);
	fprintf(f, "updated=%lld\n", (long long)t);
	fclose(f);
	rename(tmp, state_path);
}

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(last_error, sizeof(last_error), fmt, ap);
	va_end(ap);
	last_error_t = now_s();
	logf_("%s", last_error);
}

static void store_add(const char *cid, const char *key, const char *name)
{
	FILE *in = fopen(store_path, "r"), *out;
	char tmp[300], l[256];

	snprintf(tmp, sizeof(tmp), "%s.tmp", store_path);
	out = fopen(tmp, "w");
	if (!out) {
		if (in)
			fclose(in);
		return;
	}
	fchmod(fileno(out), 0600);
	while (in && fgets(l, sizeof(l), in))
		if (strncmp(l, cid, 32))			/* a re-pairing replaces the old key */
			fputs(l, out);
	if (in)
		fclose(in);
	fprintf(out, "%s %s %lld %s\n", cid, key, (long long)now_s(), name);
	fclose(out);
	rename(tmp, store_path);
}

/* the child has been waited for: free its slot */
static void forget_child(struct child *c)
{
	close(c->ipc);
	memset(c, 0, sizeof(*c));
}

/* stop a child and wait for it (it gives the screen back on SIGTERM) */
static void stop_child(struct child *c, int wait_ms)
{
	int64_t t0 = mono_ms();

	if (!c->pid)
		return;
	ipc_send(c->ipc, "stop");
	kill(c->pid, SIGTERM);
	while (mono_ms() - t0 < wait_ms) {
		if (waitpid(c->pid, NULL, WNOHANG) == c->pid) {
			forget_child(c);
			return;
		}
		usleep(10000);
	}
	kill(c->pid, SIGKILL);
	waitpid(c->pid, NULL, 0);
	forget_child(c);
}

static int may_prompt(const char *ip, char *why, size_t n)
{
	int64_t t = now_s();
	int i, recent = 0;

	if (!strcmp(CONF.pairing, "off")) {
		snprintf(why, n, "%d pairing is switched off on the projector", LXS_OFF);
		return 0;
	}
	if (blocked(ip)) {
		snprintf(why, n, "%d too many attempts: wait a few minutes", LXS_BLOCKED);
		return 0;
	}
	for (i = 0; i < 6; i++)
		recent += t - prompt_times[i] < 600;
	if (recent >= 6) {
		snprintf(why, n, "%d too many requests: wait a few minutes", LXS_BLOCKED);
		return 0;
	}
	if (cast_child()) {
		snprintf(why, n, "%d a cast is running: stop it first", LXS_BUSY);
		return 0;
	}
	if (!strcmp(CONF.pairing, "idle") && screen_busy(why + 2, n - 2)) {
		why[0] = '0' + LXS_BUSY;
		why[1] = ' ';
		return 0;
	}
	return 1;
}

static void note_prompt(void)
{
	memmove(prompt_times, prompt_times + 1, sizeof(prompt_times) - sizeof(prompt_times[0]));
	prompt_times[5] = now_s();
}

/* ---------------------------------------------------------------- messages from the children */
/* stop the child with this pid (the PIN or code screen it shows goes down), unless it is c */
static void stop_pid(pid_t pid, const struct child *c, int wait_ms)
{
	int i;

	for (i = 0; i < MAXC; i++)
		if (ch[i].pid == pid && &ch[i] != c)
			stop_child(&ch[i], wait_ms);
}

/* "hello pair|session IP CIDHEX KIND NAME" */
static void msg_hello(struct child *c, const char *args)
{
	char a[64] = "", b[64] = "", why[160];
	int kind = 0, off = 0;

	if (sscanf(args, "%63s %47s %63s %d %n", a, c->ip, b, &kind, &off) < 4)
		return;
	snprintf(c->name, sizeof(c->name), "%s", args + off);
	/* Blocks only gate PIN prompts: the shared network AP NATs clients behind its own address, so a
	 * stranger's failures must not lock out paired devices (they prove a key, not an address). */
	if (!strcmp(a, "session")) {
		if (!cast_child() && screen_busy(why, sizeof(why))) {
			set_error("cast from %s refused: %s", c->name, why);
			ipc_send(c->ipc, "deny %d %s", LXS_BUSY, why);
			return;
		}
		ipc_send(c->ipc, "ok");
		return;
	}
	if (blocked(c->ip)) {
		ipc_send(c->ipc, "deny %d too many attempts", LXS_BLOCKED);
		return;
	}
	/* pairing: one PIN screen at a time; the same address may retry the same PIN after the
	 * previous attempt ended (3 tries, 2 minutes) */
	if (pairing.on && (strcmp(pairing.ip, c->ip) || (pairing.pid && pairing.pid != c->pid && !kill(pairing.pid, 0)))) {
		ipc_send(c->ipc, "deny %d another device is pairing", LXS_BUSY);
		return;
	}
	if (!pairing.on) {
		if (!may_prompt(c->ip, why, sizeof(why))) {
			ipc_send(c->ipc, "deny %s", why);
			set_error("pairing from %s refused: %s", c->ip, why + 2);
			return;
		}
		note_prompt();
		memset(&pairing, 0, sizeof(pairing));
		pairing.on = 1;
		gen_digits(pairing.pin);
		snprintf(pairing.ip, sizeof(pairing.ip), "%s", c->ip);
		pairing.until = now_s() + 120;
	}
	snprintf(pairing.name, sizeof(pairing.name), "%s", c->name);
	pairing.pid = c->pid;
	c->kind = K_PAIR;
	ipc_send(c->ipc, "ok %s %d", pairing.pin, !menu_shows_ui());
	logf_("pairing %s (%s): PIN on screen", c->name, c->ip);
	write_state();
}

/* "pairfail": a wrong PIN or key */
static void msg_pairfail(struct child *c)
{
	struct block *bl = block_of(c->ip, 1);

	if (pairing.on && !strcmp(pairing.ip, c->ip) && ++pairing.fails >= 3) {
		pairing.on = 0;
		block_ip(c->ip, 600);
	}
	if (++bl->fails >= 8)
		block_ip(c->ip, 600);
	set_error("wrong PIN or key from %s", c->ip);
	write_state();
}

/* "paired CIDHEX KEYHEX NAME" */
static void msg_paired(struct child *c, const char *args)
{
	char a[64] = "", d[80] = "";
	int off = 0;

	if (sscanf(args, "%63s %79s %n", a, d, &off) >= 2 && strlen(a) == 32 && strlen(d) == 64) {
		store_add(a, d, args + off);
		logf_("paired %s (%s)", args + off, c->ip);
	}
	pairing.on = 0;
	write_state();
}

/* "refused": BACK on the projector */
static void msg_refused(struct child *c)
{
	block_ip(c->ip, 1800);
	if (pairing.on && !strcmp(pairing.ip, c->ip))
		pairing.on = 0;
	if (webcode.on && !strcmp(webcode.ip, c->ip))
		webcode.on = 0;
	write_state();
}

/* "start KIND IP NAME": c becomes the cast (it replaces the running one) */
static void msg_start(struct child *c, const char *args)
{
	char a[64] = "", b[64] = "";
	struct child *old = cast_child();
	int i, off = 0;

	if (sscanf(args, "%63s %47s %n", a, b, &off) < 2)
		return;
	snprintf(c->who, sizeof(c->who), "%s", args);
	snprintf(c->name, sizeof(c->name), "%s", args + off);
	if (old && old != c) {
		logf_("%s replaces %s", c->name, old->name);
		stop_child(old, 3000);
	}
	for (i = 0; i < MAXC; i++)		/* a PIN or code screen still up */
		if (ch[i].pid && &ch[i] != c && (ch[i].kind == K_CODE || ch[i].kind == K_PAIR))
			stop_child(&ch[i], 2000);
	webcode.on = 0;
	c->kind = K_CAST;
	c->since = now_s();
	c->stats[0] = 0;
	ipc_send(c->ipc, "go");
	logf_("casting: %s", c->who);
	write_state();
}

/* "stats TEXT" */
static void msg_stats(struct child *c, const char *args)
{
	snprintf(c->stats, sizeof(c->stats), "%s", args);
	if (strstr(args, "error="))
		set_error("%s", strstr(args, "error=") + 6);
}

/* "code IP": a phone browser asks for a code on the screen */
static void msg_code(struct child *c, const char *args)
{
	char why[160];

	snprintf(c->ip, sizeof(c->ip), "%s", args);
	if (webcode.on && strcmp(webcode.ip, c->ip)) {
		ipc_send(c->ipc, "deny another phone is asking right now");
		return;
	}
	if (!may_prompt(c->ip, why, sizeof(why))) {
		ipc_send(c->ipc, "deny %s", why + 2);
		return;
	}
	note_prompt();
	if (webcode.on && webcode.pid)
		stop_pid(webcode.pid, c, 2000);
	memset(&webcode, 0, sizeof(webcode));
	webcode.on = 1;
	gen_digits(webcode.code);
	snprintf(webcode.ip, sizeof(webcode.ip), "%s", c->ip);
	webcode.until = now_s() + 120;
	webcode.pid = c->pid;
	c->kind = K_CODE;
	ipc_send(c->ipc, "ok %s %d", webcode.code, !menu_shows_ui());
	write_state();
}

/* "token IP TOKEN": the QR one-time link was opened */
static void msg_token(struct child *c, const char *args)
{
	char a[64] = "";

	if (sscanf(args, "%47s %63s", c->ip, a) == 2 && qr.until > now_s() && lx_ct_equal(a, qr.tok, 32) && strlen(a) == 32) {
		snprintf(qr.authed_ip, sizeof(qr.authed_ip), "%s", c->ip);
		qr.authed_until = now_s() + 300;
		ipc_send(c->ipc, "ok");
	} else {
		ipc_send(c->ipc, "deny expired");
	}
}

/* "cast IP CODE|TOKEN": the phone page starts a pull cast */
static void msg_cast(struct child *c, const char *args)
{
	char a[64] = "", why[160];
	int ok = 0;

	if (!cast_child() && screen_busy(why, sizeof(why))) {
		ipc_send(c->ipc, "deny %s", why);
		return;
	}
	if (sscanf(args, "%47s %63s", c->ip, a) < 2)
		a[0] = 0;
	if (strlen(a) == 32 && qr.authed_until > now_s() && !strcmp(qr.authed_ip, c->ip) && lx_ct_equal(a, qr.tok, 32)) {
		ok = 1;
		gen_token();			/* one use */
		qr.authed_until = 0;
	} else if (webcode.on && strlen(a) == 6 && !strcmp(webcode.ip, c->ip) && webcode.until > now_s()) {
		if (lx_ct_equal(a, webcode.code, 6)) {
			ok = 1;
		} else if (++webcode.fails >= 3) {
			webcode.on = 0;
			block_ip(c->ip, 600);
		}
	}
	if (!ok) {
		ipc_send(c->ipc, "deny wrong or expired code");
		set_error("wrong browser code from %s", c->ip);
		write_state();
		return;
	}
	if (webcode.pid)			/* the code screen: down now */
		stop_pid(webcode.pid, c, 2000);
	webcode.on = 0;
	ipc_send(c->ipc, "ok");
	write_state();
}

/* "stopreq IP": the phone page's Stop button */
static void msg_stopreq(struct child *c, const char *phone_ip)
{
	struct child *k = cast_child();

	if (k) {
		char ip[48] = "";

		sscanf(k->who, "%*s %47s", ip);
		if (!strcmp(ip, phone_ip) || !strcmp(k->ip, phone_ip)) {	/* the phone, or whoever started it (NAT) */
			stop_child(k, 3000);
			ipc_send(c->ipc, "ok");
			write_state();
			return;
		}
	}
	ipc_send(c->ipc, "deny");
}

/* one message from child c (the requests in luxcastd.h) */
static void handle(struct child *c, char *m)
{
	if (!strncmp(m, "hello ", 6))
		msg_hello(c, m + 6);
	else if (!strcmp(m, "pairfail"))
		msg_pairfail(c);
	else if (!strncmp(m, "paired ", 7))
		msg_paired(c, m + 7);
	else if (!strcmp(m, "refused"))
		msg_refused(c);
	else if (!strncmp(m, "start ", 6))
		msg_start(c, m + 6);
	else if (!strncmp(m, "stats ", 6))
		msg_stats(c, m + 6);
	else if (!strncmp(m, "code ", 5))
		msg_code(c, m + 5);
	else if (!strncmp(m, "token ", 6))
		msg_token(c, m + 6);
	else if (!strncmp(m, "cast ", 5))
		msg_cast(c, m + 5);
	else if (!strncmp(m, "stopreq ", 8))
		msg_stopreq(c, m + 8);
}

static int listen_tcp(int port)
{
	struct sockaddr_in a;
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;

	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 8))
		return -1;
	return fd;
}

static int listen_udp(int port)
{
	struct sockaddr_in a;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), one = 1;

	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)))
		return -1;
	return fd;
}

static void spawn(int lfd, int kind)
{
	struct sockaddr_in a;
	socklen_t al = sizeof(a);
	int fd = accept4(lfd, (struct sockaddr *)&a, &al, SOCK_CLOEXEC), sp[2], i, slot = -1, n = 0;
	char ip[48];
	pid_t pid;

	if (fd < 0)
		return;
	inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
	for (i = 0; i < MAXC; i++) {
		if (!ch[i].pid && slot < 0)
			slot = i;
		n += ch[i].pid && (ch[i].kind == K_CONN || ch[i].kind == K_WEB);
	}
	if (slot < 0 || n >= 6 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sp)) {
		close(fd);
		return;
	}
	pid = fork();
	if (pid == 0) {
		int j;

		close(sp[0]);
		for (j = 0; j < MAXC; j++)
			if (ch[j].pid)
				close(ch[j].ipc);
		signal(SIGCHLD, SIG_DFL);
		char latency_path[512];
		snprintf(latency_path, sizeof(latency_path), "%s%s", ROOT, LX_LATENCY_FILE);
		unsigned preset = lx_latency_read(latency_path);
		if (preset)
			CONF.latency_ms = lx_latency_ms[preset];
		if (kind == K_CONN)
			sess_lxc2(fd, sp[1], ip);
		else
			sess_web(fd, sp[1], ip);
		_exit(0);
	}
	close(fd);
	close(sp[1]);
	if (pid < 0) {
		close(sp[0]);
		return;
	}
	memset(&ch[slot], 0, sizeof(ch[slot]));
	ch[slot].pid = pid;
	ch[slot].ipc = sp[0];
	ch[slot].kind = kind;
	snprintf(ch[slot].ip, sizeof(ch[slot].ip), "%s", ip);
}

static void reap(void)
{
	pid_t pid;
	int i, changed = 0;

	while ((pid = waitpid(-1, NULL, WNOHANG)) > 0)
		for (i = 0; i < MAXC; i++)
			if (ch[i].pid == pid) {
				if (ch[i].kind == K_CAST)
					logf_("cast from %s ended", ch[i].name);
				if (pairing.on && pairing.pid == pid)
					pairing.pid = 0;
				if (webcode.on && webcode.pid == pid)
					webcode.pid = 0;
				changed |= ch[i].kind == K_CAST || ch[i].kind == K_PAIR || ch[i].kind == K_CODE;
				forget_child(&ch[i]);
			}
	if (changed)
		write_state();
}

static void load_conf(void)
{
	FILE *f = fopen(conf_path, "r");
	char l[200];

	gethostname(CONF.name, sizeof(CONF.name) - 1);
	while (f && fgets(l, sizeof(l), f)) {
		char k[32], v[100] = "";

		if (l[0] == '#' || sscanf(l, "%31[^=]=%99[^\n]", k, v) < 1)
			continue;
		if (!strcmp(k, "name") && v[0])
			snprintf(CONF.name, sizeof(CONF.name), "%s", v);
		else if (!strcmp(k, "pairing"))
			snprintf(CONF.pairing, sizeof(CONF.pairing), "%s", v);
		else if (!strcmp(k, "latency"))
			CONF.latency_ms = strcmp(v, "auto") ? atoi(v) : -1;
		else if (!strcmp(k, "sync"))
			CONF.sync = atoi(v);
		else if (!strcmp(k, "audio_offset"))
			CONF.audio_offset_ms = atoi(v);
	}
	if (f)
		fclose(f);
}

static void load_id(void)
{
	FILE *f = fopen(id_path, "r");
	char b[64] = "";

	if (f) {
		if (fgets(b, sizeof(b), f))
			b[strcspn(b, "\n")] = 0;
		fclose(f);
	}
	if (unhex(SID, b, 16)) {
		lx_random(SID, 16);
		hex(b, SID, 16);
		if ((f = fopen(id_path, "w"))) {
			fprintf(f, "%s\n", b);
			fclose(f);
		}
	}
}

/* UDP 7330: "LXC2?" -> v1 answer, "LXC2? addr" -> v2 answer with our address (lxproto.h) */
static void answer_discovery(int ufd)
{
	char b[64], r[200], sid[33];
	struct sockaddr_in a;
	socklen_t al = sizeof(a);
	ssize_t k = recvfrom(ufd, b, sizeof(b) - 1, 0, (struct sockaddr *)&a, &al);

	if (k >= 5 && !memcmp(b, "LXC2?", 5)) {
		hex(sid, SID, 16);
		/* A Wi-Fi broadcast relay may replace the UDP source address with its own. */
		if (k == 10 && !memcmp(b, "LXC2? addr", 10) && ld_ip[0])
			snprintf(r, sizeof(r), "LXC2 2 %d %d %s %s %s", LXC2_PORT, LXC2_WEB_PORT, sid, ld_ip, CONF.name);
		else
			snprintf(r, sizeof(r), "LXC2 1 %d %d %s %s", LXC2_PORT, LXC2_WEB_PORT, sid, CONF.name);
		sendto(ufd, r, strlen(r), 0, (struct sockaddr *)&a, al);
	}
}

static void on_quit(int s) { (void)s; quit = 1; }
static void on_chld(int s) { (void)s; chld = 1; }

int main(int argc, char **argv)
{
	int tfd, ufd, wfd, i, fg = 0;
	int64_t last_tick = 0, ip_due;
	char dir[256];

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-f"))
			fg = 1;
		else if (!strcmp(argv[i], "-c") && i + 1 < argc)
			snprintf(conf_path, sizeof(conf_path), "%s", argv[++i]);
	}
	if (getenv("LUXCAST_ROOT"))
		ROOT = getenv("LUXCAST_ROOT");
	snprintf(dir, sizeof(dir), "%s/var/lib/luxcast", ROOT);
	snprintf(store_path, sizeof(store_path), "%s/clients", dir);
	snprintf(id_path, sizeof(id_path), "%s/id", dir);
	snprintf(state_path, sizeof(state_path), "%s/run/luxcast.state", ROOT);
	snprintf(ui_path, sizeof(ui_path), "%s/run/luxcast.ui", ROOT);
	if (argc > 1 && !strcmp(argv[1], "--forget-all"))
		return unlink(store_path) && errno != ENOENT;
	mkdir(dir, 0700);
	load_conf();
	load_id();
	lux_lan_ipv4(ld_ip, sizeof(ld_ip));
	ip_due = mono_ms() + 10000;
	tfd = listen_tcp(LXC2_PORT);
	ufd = listen_udp(LXC2_PORT);
	wfd = listen_tcp(LXC2_WEB_PORT);
	if (tfd < 0 || ufd < 0 || wfd < 0) {
		perror("luxcastd: ports 7330/7380");
		return 1;
	}
	if (!fg) {
		int nul;

		if (daemon(0, 1))
			return 1;
		nul = open("/dev/null", O_RDWR);	/* keep stderr (the log); an SSH session must not wait on us */
		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 1);
			if (nul > 2)
				close(nul);
		}
	}
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTERM, on_quit);
	signal(SIGINT, on_quit);
	{
		struct sigaction sa;

		memset(&sa, 0, sizeof(sa));
		sa.sa_handler = on_chld;
		sigaction(SIGCHLD, &sa, NULL);
	}
	gen_token();
	logf_("listening: %s:%d (casts, discovery), :%d (phone page); name \"%s\", pairing %s", ld_ip, LXC2_PORT,
	      LXC2_WEB_PORT, CONF.name, CONF.pairing);
	write_state();
	while (!quit) {
		struct pollfd p[3 + MAXC];
		int map[3 + MAXC], n = 3;
		int64_t t;

		p[0] = (struct pollfd){ tfd, POLLIN, 0 };
		p[1] = (struct pollfd){ ufd, POLLIN, 0 };
		p[2] = (struct pollfd){ wfd, POLLIN, 0 };
		for (i = 0; i < MAXC; i++)
			if (ch[i].pid && !ch[i].dead) {
				p[n] = (struct pollfd){ ch[i].ipc, POLLIN, 0 };
				map[n++] = i;
			}
		poll(p, (nfds_t)n, 500);
		if (chld) {
			chld = 0;
			reap();
		}
		if (p[0].revents & POLLIN)
			spawn(tfd, K_CONN);
		if (p[2].revents & POLLIN)
			spawn(wfd, K_WEB);
		if (p[1].revents & POLLIN)
			answer_discovery(ufd);
		for (i = 3; i < n; i++)
			if (p[i].revents & (POLLIN | POLLHUP)) {
				struct child *c = &ch[map[i]];
				char m[640];
				int r = c->pid ? ipc_recv(c->ipc, m, sizeof(m), 0) : 0;

				if (r > 0)
					handle(c, m);
				else if (r < 0 && c->pid)		/* the child closed: it is exiting */
					c->dead = 1;
			}
		t = now_s();
		if (pairing.on && t > pairing.until) {
			pairing.on = 0;
			for (i = 0; i < MAXC; i++)
				if (ch[i].pid && ch[i].pid == pairing.pid)
					ipc_send(ch[i].ipc, "stop");
		}
		if (webcode.on && t > webcode.until)
			webcode.on = 0;
		if (mono_ms() >= ip_due) {
			lux_lan_ipv4(ld_ip, sizeof(ld_ip));	/* DHCP can finish after the daemon starts or change while it runs. */
			ip_due = mono_ms() + 10000;
			last_tick = 0;
		}
		if (t != last_tick && (cast_child() || pairing.on || webcode.on || t < last_tick || t - last_tick >= 10)) {
			write_state();
			last_tick = t;
		}
	}
	for (i = 0; i < MAXC; i++)
		if (ch[i].pid)
			stop_child(&ch[i], 2000);
	unlink(state_path);
	return 0;
}

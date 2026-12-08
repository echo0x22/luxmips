/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu: live facts for the status line, Home, Settings and About.
 * Cheap sources only, read at most every few seconds: the system clock (shown only once it has
 * been set: the board has no RTC and starts in 1970 until 40-time.sh fetches the date),
 * wpa_supplicant's control socket (SSID, signal), getifaddrs (address), /proc (CPU, memory,
 * swap, uptime), /etc/os-release, and `vf-boot status` for the next boot choice (Settings ›
 * System only: it may mount VFBOOT). The host build reads the same files under a simulation
 * root (LUXMENU_ROOT) and takes the time from LUXMENU_TIME. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "../luxcast/lxlatency.h"
#ifndef LUXMENU_SIM
#include "../luxvol/luxvol.h"
#endif

struct sysinfo_lm SI;

const char *sys_path(const char *p)
{
#ifdef LUXMENU_SIM
	static char buf[4][512];
	static int k;
	const char *root = getenv("LUXMENU_ROOT");

	k = (k + 1) & 3;
	snprintf(buf[k], sizeof(buf[k]), "%s%s", root ? root : ".", p);
	return buf[k];
#else
	return p;
#endif
}

static int read_file(const char *path, char *buf, size_t cap)
{
	int fd = open(sys_path(path), O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, cap - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = 0;
	return (int)n;
}

static long kv(const char *text, const char *key)
{
	const char *p = strstr(text, key);

	return p ? strtol(p + strlen(key), NULL, 10) : -1;
}

/* ---------------------------------------------------------------- time */
/* A date in the current language from a catalog pattern (date.home, date.short, ...): {w} the
 * weekday (date.wd.0 = Sunday), {d} the day of the month, {m} the month as it reads in a date
 * (date.mo.0 = January), {M} its short form (date.mon.0), {y} the year; the rest is copied. */
/* append len bytes of s at out[*o], as many as fit (never half a UTF-8 character) */
static void put_text(char *out, size_t *o, size_t cap, const char *s, size_t len)
{
	if (*o + len >= cap) {
		len = cap - 1 - *o;
		while (len && ((unsigned char)s[len] & 0xc0) == 0x80)
			len--;
	}
	memcpy(out + *o, s, len);
	*o += len;
	out[*o] = 0;
}

void date_text(char *out, size_t cap, const char *pat, int wday, int mday, int mon, int year)
{
	size_t o = 0;
	char key[16], num[12];

	if (!cap)
		return;
	out[0] = 0;
	for (const char *p = pat; *p; p++) {
		const char *s = NULL;

		if (p[0] == '{' && p[1] && p[2] == '}') {
			switch (p[1]) {
			case 'w': snprintf(key, sizeof(key), "date.wd.%d", ((wday % 7) + 7) % 7); s = I(key); break;
			case 'm': snprintf(key, sizeof(key), "date.mo.%d", ((mon % 12) + 12) % 12); s = I(key); break;
			case 'M': snprintf(key, sizeof(key), "date.mon.%d", ((mon % 12) + 12) % 12); s = I(key); break;
			case 'd': snprintf(num, sizeof(num), "%d", mday); s = num; break;
			case 'y': snprintf(num, sizeof(num), "%d", year); s = num; break;
			}
		}
		if (s) {
			put_text(out, &o, cap, s, strlen(s));
			p += 2;
		} else {
			put_text(out, &o, cap, p, 1);
		}
	}
}

/* Time zone: tz= in luxmenu.conf wins; otherwise /etc/TZ (a POSIX string), otherwise TZ from the
 * environment, otherwise /etc/localtime. The projector writes /etc/TZ and /etc/localtime from its
 * IP at boot, possibly after the menu has started: they are looked at again with every slow poll
 * (10 s) and applied when they change. */
static char tz_conf[64], tz_env[64];
static long long tz_seen = -1;

static void tz_check(void)
{
	struct stat a, b, c;
	long long sig = 0;
	char line[64] = "";
	FILE *f;

	if (tz_conf[0])
		return;
	if (!stat("/etc/TZ", &a))
		sig ^= (long long)a.st_mtime * 31 + (long long)a.st_size;
	if (!lstat("/etc/localtime", &b))
		sig ^= (long long)b.st_mtime * 7;
	if (!stat("/etc/localtime", &c))
		sig ^= (long long)c.st_ino * 131 + (long long)c.st_mtime;
	if (sig == tz_seen)
		return;
	tz_seen = sig;
	if ((f = fopen("/etc/TZ", "r"))) {
		if (!fgets(line, sizeof(line), f))
			line[0] = 0;
		fclose(f);
		line[strcspn(line, "\r\n")] = 0;
	}
	if (line[0]) {
		setenv("TZ", line, 1);
	} else if (tz_env[0]) {
		setenv("TZ", tz_env, 1);
	} else {			/* /etc/localtime; glibc reloads it only when TZ changed */
		setenv("TZ", "UTC0", 1);
		tzset();
		unsetenv("TZ");
	}
	tzset();
	{
		time_t now = time(NULL);
		struct tm tm;

		localtime_r(&now, &tm);
		fprintf(stderr, "luxmenu: time zone %s (from %s), local time %02d:%02d\n",
			line[0] ? line : tz_env[0] ? tz_env : "/etc/localtime",
			line[0] ? "/etc/TZ" : tz_env[0] ? "the environment" : "/etc/localtime", tm.tm_hour, tm.tm_min);
	}
}

void sys_tz(const char *conf)
{
	const char *e = getenv("TZ");

	snprintf(tz_conf, sizeof(tz_conf), "%s", conf ? conf : "");
	snprintf(tz_env, sizeof(tz_env), "%s", e ? e : "");
	if (tz_conf[0]) {
		setenv("TZ", tz_conf, 1);
		tzset();
	} else {
		tz_check();
	}
}

void sys_time(int *wday, int *mday, int *mon, int *year, int *hh, int *mm)
{
#ifdef LUXMENU_SIM
	const char *t = getenv("LUXMENU_TIME");	/* "2026-11-16 21:47" + simulated minutes */
	int Y = 2026, M = 11, D = 16, h = 21, m = 47;
	struct tm tm;
	time_t s;

	if (t)
		sscanf(t, "%d-%d-%d %d:%d", &Y, &M, &D, &h, &m);
	memset(&tm, 0, sizeof(tm));
	tm.tm_year = Y - 1900; tm.tm_mon = M - 1; tm.tm_mday = D; tm.tm_hour = h; tm.tm_min = m;
	s = timegm(&tm) + (now_ms() - 1000) / 1000;
	gmtime_r(&s, &tm);
#else
	struct tm tm;
	time_t s = time(NULL);

	localtime_r(&s, &tm);
#endif
	*wday = tm.tm_wday; *mday = tm.tm_mday; *mon = tm.tm_mon; *year = tm.tm_year + 1900;
	*hh = tm.tm_hour; *mm = tm.tm_min;
}

static void poll_time(void)
{
	int wd, md, mo, yr, h, m;

	sys_time(&wd, &md, &mo, &yr, &h, &m);
	SI.clock_ok = yr >= 2024;
	SI.hh = h; SI.mm = m;
	snprintf(SI.clock, sizeof(SI.clock), "%02d:%02d", h, m);
	date_text(SI.date, sizeof(SI.date), I("date.home"), wd, md, mo, yr);
}

/* ---------------------------------------------------------------- network */
#ifndef LUXMENU_SIM
static int wpa_cmd(const char *cmd, const char *ifname, char *out, size_t cap)
{
	struct sockaddr_un local, dest;
	struct pollfd pf;
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0), n = -1;

	if (s < 0)
		return -1;
	memset(&local, 0, sizeof(local));
	local.sun_family = AF_UNIX;
	snprintf(local.sun_path, sizeof(local.sun_path), "/run/luxmenu-wpa-%d-%u", (int)getpid(), (unsigned)pthread_self());
	unlink(local.sun_path);
	memset(&dest, 0, sizeof(dest));
	dest.sun_family = AF_UNIX;
	snprintf(dest.sun_path, sizeof(dest.sun_path), "/run/wpa_supplicant/%s", ifname && ifname[0] ? ifname : "wlan0");
	if (!bind(s, (struct sockaddr *)&local, sizeof(local)) &&
	    !connect(s, (struct sockaddr *)&dest, sizeof(dest)) && send(s, cmd, strlen(cmd), 0) >= 0) {
		pf.fd = s; pf.events = POLLIN;
		if (poll(&pf, 1, 100) == 1)
			n = (int)recv(s, out, cap - 1, 0);
	}
	if (n >= 0)
		out[n] = 0;
	close(s);
	unlink(local.sun_path);
	return n;
}

struct net_snap {
	char ssid[40], ip[20], gateway[20], ifname[16], signal[24];
	int have_wifi, have_ip, rssi;
};

static void probe_net_into(struct net_snap *o)
{
	char buf[2048], *p;
	struct ifaddrs *ifa, *i;

	memset(o, 0, sizeof(*o));
	if (!getifaddrs(&ifa)) {
		for (i = ifa; i; i = i->ifa_next) {
			if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK))
				continue;
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, o->ip, sizeof(o->ip));
			snprintf(o->ifname, sizeof(o->ifname), "%s", i->ifa_name);
			o->have_ip = 1;
			if (!strncmp(i->ifa_name, "wlan", 4))
				break;
		}
		freeifaddrs(ifa);
	}
	if (wpa_cmd("STATUS", o->ifname, buf, sizeof(buf)) > 0) {
		if (strstr(buf, "wpa_state=COMPLETED") && (p = strstr(buf, "\nssid="))) {
			char *e = strchr(p + 6, '\n');

			if (e) *e = 0;
			snprintf(o->ssid, sizeof(o->ssid), "%s", p + 6);
			o->have_wifi = 1;
		}
		if (o->have_wifi && wpa_cmd("SIGNAL_POLL", o->ifname, buf, sizeof(buf)) > 0)
			o->rssi = (int)kv(buf, "RSSI=");
	}
	if (o->have_wifi && o->rssi)
		snprintf(o->signal, sizeof(o->signal), "%d dBm", o->rssi);
	if (read_file("/proc/net/route", buf, sizeof(buf)) > 0) {
		char *save = NULL;
		for (p = strtok_r(buf, "\n", &save); p; p = strtok_r(NULL, "\n", &save)) {
			char ifn[16];
			unsigned dst, gw;

			if (sscanf(p, "%15s %x %x", ifn, &dst, &gw) == 3 && !dst && gw) {
				struct in_addr a = { gw };

				inet_ntop(AF_INET, &a, o->gateway, sizeof(o->gateway));
				break;
			}
		}
	}
}

static void apply_net_snap(const struct net_snap *o)
{
	SI.have_ip = o->have_ip;
	SI.have_wifi = o->have_wifi;
	SI.rssi = o->rssi;
	memcpy(SI.ip, o->ip, sizeof(SI.ip));
	memcpy(SI.ssid, o->ssid, sizeof(SI.ssid));
	memcpy(SI.gateway, o->gateway, sizeof(SI.gateway));
	if (o->ifname[0])
		memcpy(SI.ifname, o->ifname, sizeof(SI.ifname));
	memcpy(SI.signal, o->signal, sizeof(SI.signal));
}

static struct {
	pthread_t thread;
	int running;
	atomic_int done;
	struct net_snap result;
} net_query;

static void *net_worker(void *unused)
{
	(void)unused;
	probe_net_into(&net_query.result);
	atomic_store(&net_query.done, 1);
	return NULL;
}

static void net_join_exit(void)
{
	if (net_query.running) {
		pthread_join(net_query.thread, NULL);
		net_query.running = 0;
	}
}

static int net_collect(void)
{
	if (!net_query.running || !atomic_load(&net_query.done))
		return 0;
	pthread_join(net_query.thread, NULL);
	net_query.running = 0;
	apply_net_snap(&net_query.result);
	return 1;
}

static void poll_net_async(int sync_first)
{
	static int cleanup_registered;

	if (sync_first) {
		struct net_snap snap;
		probe_net_into(&snap);
		apply_net_snap(&snap);
		return;
	}
	net_collect();
	if (net_query.running)
		return;
	if (!cleanup_registered) {
		atexit(net_join_exit);
		cleanup_registered = 1;
	}
	atomic_store(&net_query.done, 0);
	if (!pthread_create(&net_query.thread, NULL, net_worker, NULL))
		net_query.running = 1;
}
#endif

static void poll_net(int sync_first)
{
#ifdef LUXMENU_SIM
	char buf[2048], *p;

	(void)sync_first;
	SI.have_ip = 0;
	SI.ip[0] = 0;
	if (read_file("/run/sim-ip", buf, sizeof(buf)) > 0 && (p = strtok(buf, " \n"))) {
		snprintf(SI.ip, sizeof(SI.ip), "%s", p);
		SI.have_ip = 1;
		snprintf(SI.ifname, sizeof(SI.ifname), "wlan0");
	}
	SI.have_wifi = 0;
	if (read_file("/run/sim-wifi", buf, sizeof(buf)) > 0) {
		char *nl = strchr(buf, '\n');

		if (nl) { *nl = 0; SI.rssi = atoi(nl + 1); }
		snprintf(SI.ssid, sizeof(SI.ssid), "%s", buf);
		SI.have_wifi = SI.ssid[0] != 0;
	}
	if (SI.have_wifi && SI.rssi)
		snprintf(SI.signal, sizeof(SI.signal), "%d dBm", SI.rssi);
	else
		SI.signal[0] = 0;
	SI.gateway[0] = 0;
	if (read_file("/proc/net/route", buf, sizeof(buf)) > 0) {
		for (p = strtok(buf, "\n"); p; p = strtok(NULL, "\n")) {
			char ifn[16];
			unsigned dst, gw;

			if (sscanf(p, "%15s %x %x", ifn, &dst, &gw) == 3 && !dst && gw) {
				struct in_addr a = { gw };

				inet_ntop(AF_INET, &a, SI.gateway, sizeof(SI.gateway));
				break;
			}
		}
	}
#else
	poll_net_async(sync_first);
#endif
}

static void poll_cast(void)
{
	char buf[2048], *line, *next;
	time_t updated = 0, now = time(NULL);

	SI.cast_state[0] = SI.cast_web[0] = SI.cast_qr[0] = 0;
	SI.cast_latency = lx_latency_read(sys_path(LX_LATENCY_FILE));
	if (read_file("/run/luxcast.state", buf, sizeof(buf)) < 0)
		return;
	for (line = strtok_r(buf, "\n", &next); line; line = strtok_r(NULL, "\n", &next)) {
		if (!strncmp(line, "state=", 6))
			snprintf(SI.cast_state, sizeof(SI.cast_state), "%s", line + 6);
		else if (!strncmp(line, "web=http://", 11) && strncmp(line + 11, "0.0.0.0:", 8))
			snprintf(SI.cast_web, sizeof(SI.cast_web), "%s", line + 4);
		else if (!strncmp(line, "qr=http://", 10) && strncmp(line + 10, "0.0.0.0:", 8))
			snprintf(SI.cast_qr, sizeof(SI.cast_qr), "%s", line + 3);
		else if (!strncmp(line, "updated=", 8))
			updated = strtoll(line + 8, NULL, 10);
	}
	if (!updated || updated > now || now - updated > 25)
		SI.cast_state[0] = SI.cast_web[0] = SI.cast_qr[0] = 0;
}

int sys_cast_latency(int delta)
{
	unsigned i = (SI.cast_latency + (delta > 0 ? 1 : LX_LATENCY_COUNT - 1)) % LX_LATENCY_COUNT;
	const char *path = sys_path(LX_LATENCY_FILE);
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
	int fd = mkstemp(tmp);
	if (fd < 0)
		return -1;
	int ok = dprintf(fd, "%s\n", lx_latency_labels[i]) > 0 && fsync(fd) == 0;
	if (close(fd) || !ok || rename(tmp, path)) {
		unlink(tmp);
		return -1;
	}
	SI.cast_latency = i;
	return 0;
}

static pid_t sound_children[SOUND_COUNT];

static pid_t timed_out_helper, timed_out_status;

static pid_t reap_finished(pid_t *child)
{
	pid_t pid = *child;
	if (pid > 0) {
		pid_t waited;
		do { waited = waitpid(pid, NULL, WNOHANG); } while (waited < 0 && errno == EINTR);
		if (waited == pid || (waited < 0 && errno == ECHILD))
			*child = 0;
	}
	return *child;
}

void sys_stop_sound(enum menu_sound sound)
{
	pid_t pid = reap_finished(&sound_children[sound]);
	if (pid > 0) kill(pid, SIGTERM);
}

/* quiet: no animation is running. On hardware poll_net runs off the UI thread so USB
 * wpa_supplicant latency never steals a display frame; the first boot poll stays synchronous. */
void sys_poll_fast(int quiet)
{
	static uint32_t net_t;
	for (int i = 0; i < SOUND_COUNT; i++) reap_finished(&sound_children[i]);
	reap_finished(&timed_out_helper);
	if (SI.boot.state != BOOT_READING) reap_finished(&timed_out_status);
#ifndef LUXMENU_SIM
	net_collect();
#endif

	poll_time();
	poll_cast();
	if (!net_t || (quiet && now_ms() - net_t >= 5000) || now_ms() - net_t >= 30000) {
		poll_net(!net_t);
		net_t = now_ms() ? now_ms() : 1;
	}
}

/* ---------------------------------------------------------------- About */
static void fmt_mib(char *o, size_t cap, long used_kb, long total_kb)
{
	snprintf(o, cap, "%ld M of %ld M", (used_kb + 512) / 1024, (total_kb + 512) / 1024);
}

void sys_poll_slow(void)
{
	static int static_done;
	static time_t pkg_mtime = -1;
	char buf[4096], *p;
	long t, a, st, sf, up;
	struct utsname u;

	tz_check();

	if (!static_done) {
		if (read_file("/proc/sys/kernel/osrelease", buf, sizeof(buf)) > 0) {
			buf[strcspn(buf, "\n")] = 0;
			snprintf(SI.kernel, sizeof(SI.kernel), "%s", buf);
		} else if (!uname(&u)) {
			snprintf(SI.kernel, sizeof(SI.kernel), "%s", u.release);
		}
		if (read_file("/proc/cpuinfo", buf, sizeof(buf)) > 0) {
			char model[40] = "MIPS 74Kc";

			if ((p = strstr(buf, "cpu model"))) {
				char a1[20], a2[20];

				p = strchr(p, ':');
				if (p && sscanf(p + 1, "%19s %19s", a1, a2) == 2)
					snprintf(model, sizeof(model), "%s %s", a1, a2);
			}
			SI.mhz = (int)kv(buf, "BogoMIPS\t\t: ");
			if (SI.mhz < 0 && (p = strstr(buf, "BogoMIPS")) && (p = strchr(p, ':')))
				SI.mhz = atoi(p + 1);
			SI.mhz *= 2;			/* 74Kc: BogoMIPS = MHz / 2 (as luxfetch) */
			if (SI.mhz > 0)
				snprintf(SI.cpu, sizeof(SI.cpu), "%s \xc2\xb7 %d MHz", model, SI.mhz);
			else
				snprintf(SI.cpu, sizeof(SI.cpu), "%s", model);
		}
		if (read_file("/etc/os-release", buf, sizeof(buf)) > 0) {
			char ver[32] = "", bid[32] = "";

			if ((p = strstr(buf, "\nVERSION=\"")))
				sscanf(p + 10, "%31[^\"]", ver);
			if ((p = strstr(buf, "BUILD_ID=")))
				sscanf(p + 9, "%31[^\n\"]", bid);
			snprintf(SI.release, sizeof(SI.release), "%s", ver[0] ? ver : "LuxMIPS");
			snprintf(SI.build, sizeof(SI.build), "%s", bid);
		}
		if (read_file("/etc/luxmips/loader", buf, sizeof(buf)) > 0) {
			buf[strcspn(buf, "\n")] = 0;
			snprintf(SI.loader, sizeof(SI.loader), "%s", buf);
		} else {
			SI.loader[0] = 0;
		}
		if (read_file("/etc/hostname", buf, sizeof(buf)) > 0) {
			buf[strcspn(buf, "\n")] = 0;
			snprintf(SI.hostname, sizeof(SI.hostname), "%s", buf);
		} else {
			snprintf(SI.hostname, sizeof(SI.hostname), "luxmips");
		}
		static_done = 1;
	}
	if (read_file("/proc/meminfo", buf, sizeof(buf)) > 0) {
		t = kv(buf, "MemTotal:"); a = kv(buf, "MemAvailable:");
		st = kv(buf, "SwapTotal:"); sf = kv(buf, "SwapFree:");
		if (t > 0)
			fmt_mib(SI.mem, sizeof(SI.mem), t - (a > 0 ? a : 0), t);
		if (st > 0)
			fmt_mib(SI.swap, sizeof(SI.swap), st - sf, st);
		else
			snprintf(SI.swap, sizeof(SI.swap), "none");
	}
	if (read_file("/proc/uptime", buf, sizeof(buf)) > 0) {
		up = atol(buf);
#ifdef LUXMENU_SIM
		up += (now_ms() - 1000) / 1000;
#endif
		if (up >= 86400)
			snprintf(SI.uptime, sizeof(SI.uptime), "%ld d %ld h", up / 86400, up % 86400 / 3600);
		else if (up >= 3600)
			snprintf(SI.uptime, sizeof(SI.uptime), "%ld h %ld min", up / 3600, up % 3600 / 60);
		else
			snprintf(SI.uptime, sizeof(SI.uptime), "%ld min", up / 60);
	}
	{
		struct stat st_pkg;
		const char *pdir = sys_path("/var/lib/prism/installed");
		if (stat(pdir, &st_pkg) != 0) {
			if (pkg_mtime != 0) {
				snprintf(SI.packages, sizeof(SI.packages), "0 (prism)");
				pkg_mtime = 0;
			}
		} else if (st_pkg.st_mtime != pkg_mtime) {
			DIR *d = opendir(pdir);
			struct dirent *de;
			int n = 0;

			while (d && (de = readdir(d)))
				if (de->d_name[0] != '.')
					n++;
			if (d)
				closedir(d);
			snprintf(SI.packages, sizeof(SI.packages), "%d (prism)", n);
			pkg_mtime = st_pkg.st_mtime;
		}
	}
#ifdef LUXMENU_SIM
	if (read_file("/var/lib/luxmips/volume", buf, sizeof(buf)) > 0 && !SI.vol)
		sscanf(buf, "%d %d", &SI.vol, &SI.muted);
#else
	luxvol_load(&SI.vol, &SI.muted);
#endif
}

/* a sound in the background (vf-play follows luxvol: quiet, or nothing when muted); its pid */
int sys_play(enum menu_sound sound, const char *wav)
{
#ifndef LUXMENU_SIM
	pid_t pid;

	if (reap_finished(&sound_children[sound])) return 0;
	if (access("/dev/snd/pcmC0D0p", W_OK) || access("/usr/local/bin/vf-play", X_OK) || access(wav, R_OK))
		return 0;
	/* vfork, not fork: a fork marks all of our ~11 MB copy-on-write, and the next frames then
	 * pay a page fault (or, if the child has not exec'd yet, a copy) for every page they write:
	 * that was the boot intro's first late frame */
	pid = vfork();
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);

		setsid();
		if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); }
		execl("/usr/local/bin/vf-play", "vf-play", wav, (char *)NULL);
		_exit(127);
	}
	if (pid > 0) sound_children[sound] = pid;
	return pid > 0 ? (int)pid : 0;
#else
	(void)sound;
	(void)wav;
	return 0;
#endif
}

int sys_volume_dry;			/* --bench: the volume mark moves, the sound is left alone */

int sys_volume_key(int key)
{
	int level, muted;
#ifndef LUXMENU_SIM
	if (!sys_volume_dry)
		luxvol_load(&SI.vol, &SI.muted);
#endif
	level = SI.vol;
	muted = SI.muted;
	if (key == K_MUTE) {
		SI.muted = !muted;
	} else {
		SI.muted = 0;
		if (key == K_VOLUP && level < 30) SI.vol++;
		if (key == K_VOLDOWN && level > 0) SI.vol--;
	}
	if (SI.vol == level && SI.muted == muted)
		return 0;
#ifndef LUXMENU_SIM
	if (!sys_volume_dry)
		luxvol_set(SI.vol, SI.muted);
#endif
	return 1;
}

/* ---------------------------------------------------------------- running helpers */
/* now_ms() can be frozen while composing a frame. Helpers need elapsed real time. */
static int64_t helper_ms(void)
{
	struct timespec t;
	if (clock_gettime(CLOCK_MONOTONIC, &t) < 0) return -1;
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int run_helper(const char *const argv[], char *out, size_t cap, pid_t *pending, const atomic_int *cancel)
{
	int fds[2], status;
	size_t used = 0;
	int64_t start = helper_ms();
	if (out && cap) out[0] = 0;
	if (start < 0 || reap_finished(pending) || pipe2(fds, O_CLOEXEC)) return -1;

	/* A stalled exec on USB must not suspend the UI thread in vfork. */
	pid_t parent = getpid(), pid = fork();
	if (pid < 0) {
		close(fds[0]); close(fds[1]);
		return -1;
	}
	if (!pid) {
		if (setpgid(0, 0)) _exit(127);
		if (cancel && (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent)) _exit(127);
		close(fds[0]);
		int dn = open("/dev/null", O_RDONLY);
		if (dn < 0 || dup2(dn, STDIN_FILENO) < 0 ||
		    dup2(fds[1], STDOUT_FILENO) < 0 || dup2(fds[1], STDERR_FILENO) < 0)
			_exit(127);
		if (dn > STDERR_FILENO) close(dn);
		if (fds[1] > STDERR_FILENO) close(fds[1]);
		else if (fcntl(fds[1], F_SETFD, 0)) _exit(127);
		signal(SIGPIPE, SIG_DFL);
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(fds[1]);
	(void)setpgid(pid, pid);	/* closes the race with a timeout before the child runs */
	struct pollfd output = { .fd = fds[0], .events = POLLIN };
	for (;;) {
		int64_t now = helper_ms();
		if (now < 0 || now - start >= 10000 || (cancel && atomic_load(cancel))) break;
		int remaining = 10000 - (int)(now - start);
		if (cancel && remaining > 50) remaining = 50;
		if (output.fd < 0) {
			pid_t done = waitpid(pid, &status, WNOHANG);
			if (done == pid) return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
			if (done < 0 && errno != EINTR) return -1;
			if (remaining > 25) remaining = 25;
		}
		int ready = poll(&output, 1, remaining);
		if (ready < 0 && errno == EINTR) continue;
		if (ready < 0) break;
		if (!ready) continue;
		char buf[1024];
		ssize_t n = read(output.fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) break;
		if (!n) {
			close(output.fd);
			output.fd = -1;
		} else if (out && used < cap && cap - used > 1) {
			size_t take = (size_t)n < cap - used - 1 ? (size_t)n : cap - used - 1;
			memcpy(out + used, buf, take);
			used += take;
			out[used] = 0;
		}
	}
	if (output.fd >= 0) close(output.fd);
	/* The leader stays waitable while reading its pipe, even if a descendant
	 * inherits the writer. Its PID and group cannot have been recycled. */
	kill(-pid, SIGKILL);
	*pending = pid;
	reap_finished(pending);
	errno = ETIMEDOUT;
	return -1;
}

int sys_run(const char *const argv[], char *out, size_t cap)
{
	return run_helper(argv, out, cap, &timed_out_helper, NULL);
}

/* What a kernel pair is. The uImage name field only says "vmlinux-..." and the image is gzip
 * compressed, so: a sidecar "<image>.version" (one line, e.g. 7.4.0-rc2-vf320-audio1-uart1) when
 * the deploy wrote one; else uname -r if this pair is the one running; else its install date. */
static void pair_version(const char *dir, const char *img, const char *running_version, char *out, size_t cap)
{
	char path[300], buf[96];
	struct stat st;
	FILE *f;

	out[0] = 0;
	snprintf(path, sizeof(path), "%s/%s.version", dir, img);
	if ((f = fopen(path, "r"))) {
		if (fgets(buf, sizeof(buf), f)) {
			buf[strcspn(buf, "\r\n")] = 0;
			snprintf(out, cap, "%s", buf);
		}
		fclose(f);
		if (out[0])
			return;
	}
	if (running_version) {
		snprintf(out, cap, "%s", running_version);
		return;
	}
	snprintf(path, sizeof(path), "%s/%s", dir, img);
	if (!stat(path, &st)) {
		struct tm tm;
		time_t t = st.st_mtime;

		localtime_r(&t, &tm);
		date_text(out, cap, I("sys.installed_on"), tm.tm_wday, tm.tm_mday, tm.tm_mon, tm.tm_year + 1900);
	}
}

/* The worker may still be reading VFBOOT when the user goes back to Home.
 * Only the UI thread publishes a completed snapshot into SI. */
static struct {
	pthread_t thread;
	atomic_int done, cancel;
	struct boot_info result;
	char helper[512], directory[512], kernel[64];
} boot_query;

static void *read_boot_worker(void *unused)
{
	char buf[1024], *p;
	const char *argv[] = { boot_query.helper, "status", NULL };
	struct boot_info *b = &boot_query.result;
	(void)unused;
	b->state = BOOT_FAILED;
	if (run_helper(argv, buf, sizeof(buf), &timed_out_status, &boot_query.cancel) == 0) {
		if ((p = strstr(buf, "mode="))) sscanf(p + 5, "%23s", b->mode);
		if ((p = strstr(buf, "next_boot="))) sscanf(p + 10, "%23s", b->next);
		b->current_ok = strstr(buf, "current_pair=ok") != NULL;
		b->previous_ok = strstr(buf, "previous_pair=ok") != NULL;
		int prev = !strcmp(b->mode, "previous");
		pair_version(boot_query.directory, "vmlinux.uImage", prev ? NULL : boot_query.kernel,
			     b->current_version, sizeof(b->current_version));
		pair_version(boot_query.directory, "vmlinux.uImage.prev", prev ? boot_query.kernel : NULL,
			     b->previous_version, sizeof(b->previous_version));
		if (b->mode[0] && b->next[0]) b->state = BOOT_READY;
	}
	atomic_store(&boot_query.done, 1);
	return NULL;
}

static void stop_boot_query(void)
{
	if (SI.boot.state != BOOT_READING) return;
	atomic_store(&boot_query.cancel, 1);
	/* A USB filesystem read can remain in the kernel even after a signal.
	 * The menu may still finish shutting down in that case. */
	for (int i = 0; i < 40; i++) {
		if (sys_collect_boot()) return;
		usleep(5000);
	}
}

void sys_read_boot(void)
{
	static int cleanup_registered;
	const char *dir = "/mnt/vfboot";
	if (SI.boot.state == BOOT_READING) return;
	if (!cleanup_registered) {
		if (atexit(stop_boot_query)) { SI.boot.state = BOOT_FAILED; return; }
		cleanup_registered = 1;
	}
#ifdef LUXMENU_SIM
	dir = getenv("VF_BOOT_DIR") ? getenv("VF_BOOT_DIR") : ".";
#endif
	snprintf(boot_query.helper, sizeof(boot_query.helper), "%s", sys_path("/usr/local/bin/vf-boot"));
	snprintf(boot_query.directory, sizeof(boot_query.directory), "%s", dir);
	snprintf(boot_query.kernel, sizeof(boot_query.kernel), "%s", SI.kernel);
	boot_query.result = (struct boot_info){0};
	atomic_store(&boot_query.done, 0);
	atomic_store(&boot_query.cancel, 0);
	SI.boot = (struct boot_info){ .state = BOOT_READING };
	if (pthread_create(&boot_query.thread, NULL, read_boot_worker, NULL))
		SI.boot.state = BOOT_FAILED;
}

int sys_collect_boot(void)
{
	if (SI.boot.state != BOOT_READING || !atomic_load(&boot_query.done)) return 0;
	pthread_join(boot_query.thread, NULL);
	SI.boot = boot_query.result;
	return 1;
}

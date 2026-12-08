/* SPDX-License-Identifier: GPL-2.0-only */
/* luxmiracast: Miracast (Wi-Fi Display) sink for LuxMIPS on the VF320.
 *
 * Sources find the projector two ways:
 *  - Wi-Fi Direct (default on, --no-p2p): a second wpa_supplicant on the driver's P2P interface (p2p0)
 *    advertises a WFD primary sink. A source's PBC request is shown on the screen and needs OK on the
 *    remote; a source that asks for a PIN gets one shown on the screen. We become group owner on the
 *    channel wlan0 already uses (the driver does one channel at a time) and lease the source an address.
 *  - Miracast over Infrastructure (MS-MICE, default on): mDNS `_display._tcp` on the normal network,
 *    TCP 7250 for SOURCE_READY / STOP_PROJECTION. Also needs OK on the remote.
 * Then the WFD session: we connect to the source's RTSP server, M1-M7 capability negotiation
 * (H.264 CBP/CHP, native 1280x720p60 = the panel, nothing above 720p; LPCM 48 kHz stereo and AAC,
 * no HDCP), RTP/MPEG-TS on UDP 1028 (media.c), IDR requests on loss, keep-alive replies,
 * TEARDOWN on BACK.
 *
 * Remote: OK accept, BACK deny / stop casting / leave. State: /run/luxmiracast.status. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "media.h"
#include "lxscreen.h"
#include "lxui.h"
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"

#include "../luxpadmap.h"

#define RUN_DIR		"/run/luxmiracast"
#define STATUS_FILE	"/run/luxmiracast.status"
#define WFD_PORT_DEFAULT 7236
#define MICE_PORT	7250
#define GO_IP		"192.168.173.1"
#define GO_LEASE	"192.168.173.10"
#define ASK_TIMEOUT_MS	30000

/* ---------------------------------------------------------------- options / state ---- */
static char dev_name[64] = "VF320 LuxMIPS";
static char wlan_if[IFNAMSIZ] = "wlan0", p2p_if[IFNAMSIZ] = "p2p0";
static int opt_p2p = 1, opt_mice = 1, opt_ui = 1, opt_auto_accept;
static int native_mode = 6;			/* CEA index: 6 = 1280x720p60 (the panel), 5 = 720p30 */
static char opt_connect[80];			/* --connect IP[:PORT]: test without discovery */
static struct mc_media_cfg mcfg = { .rtp_port = 1028, .sound = 1, .volume = -1, .early_au = 1 };
static volatile sig_atomic_t quit;
static int verbose;

enum { ST_IDLE, ST_ASK, ST_FORMING, ST_RTSP, ST_PLAYING };
static const char *st_name[] = { "idle", "asking", "connecting", "connecting", "playing" };
static int state = ST_IDLE;

static struct req {			/* the pending / current source */
	int kind;			/* 1 = Wi-Fi Direct, 2 = MICE, 3 = --connect */
	char name[80];
	char p2p_addr[18];
	char pin[12];			/* shown on screen when the source asked for a PIN */
	char ip[46];
	char alt_ip[16];		/* MICE: the address the source says it has (LuxLink TLV 0x80) */
	int port;
	int tries;			/* RTSP connect attempts: odd ones go to alt_ip */
	int64_t t0;
} rq;

static void mlog(const char *fmt, ...)
{
	va_list ap;
	struct timespec t;

	clock_gettime(CLOCK_REALTIME, &t);
	fprintf(stderr, "[%02ld:%02ld:%02ld.%03ld] ", (t.tv_sec / 3600) % 24, (t.tv_sec / 60) % 60, t.tv_sec % 60,
		t.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static int iface_ip(const char *ifn, struct in_addr *out)
{
	struct ifreq ifr;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), r;

	if (fd < 0)
		return -1;
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifn);
	r = ioctl(fd, SIOCGIFADDR, &ifr);
	close(fd);
	if (r)
		return -1;
	*out = ((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr;
	return 0;
}

static int iface_mac(const char *ifn, char out[18])
{
	char path[96];
	FILE *f;

	snprintf(path, sizeof(path), "/sys/class/net/%s/address", ifn);
	f = fopen(path, "r");
	if (!f)
		return -1;
	if (!fgets(out, 18, f)) {
		fclose(f);
		return -1;
	}
	fclose(f);
	out[17] = 0;
	return 0;
}

/* ---------------------------------------------------------------- screen ---- */
static int ui_ok;
static int64_t toast_until;

static void ui_idle(void)
{
	struct in_addr a;
	char line1[160], line2[160];

	if (!ui_ok)
		return;
	snprintf(line1, sizeof(line1), "%s", LX("mc.ready.lan"));
	{
		/* One specifier per catalog string: luxi18n.h returns RTL strings in visual order,
		 * so join the pieces here (right-to-left when lx_rtl() is active). */
		char p2p[64], net[64], ip[20] = "";

		snprintf(p2p, sizeof(p2p), LX("mc.p2p_state"), LX(opt_p2p ? "mc.on" : "mc.off"));
		snprintf(net, sizeof(net), LX("mc.net_state"), LX(opt_mice ? "mc.on" : "mc.off"));
		if (!iface_ip(wlan_if, &a))
			snprintf(ip, sizeof(ip), "%s", inet_ntoa(a));
		if (lx_rtl())
			snprintf(line2, sizeof(line2), "%s%s%s  ·  %s", ip, ip[0] ? "  ·  " : "", net, p2p);
		else
			snprintf(line2, sizeof(line2), "%s  ·  %s%s%s", p2p, net, ip[0] ? "  ·  " : "", ip);
	}
	{
		struct lxui_prompt p = {
			.caps = "Wireless Display", .title = dev_name,
			.who = LX("mc.ready.who"),
			.line1 = line1, .line2 = line2
		};
		lxui_prompt(&p);
	}
}

static void ui_ask(void)
{
	if (!ui_ok)
		return;
	{
		struct lxui_prompt p = {
			.caps = "Wireless Display",
			.title = rq.name[0] ? rq.name : LX("mc.ask.title"),
			.who = LX(rq.kind == 1 ? "mc.ask.p2p" : "mc.ask.lan"),
			.code = rq.pin[0] ? rq.pin : NULL,
			.line1 = LX(rq.pin[0] ? "mc.ask.pin" : "mc.ask.ok"),
			.line2 = LX("mc.ask.deny")
		};
		lxui_prompt(&p);
	}
}

static void ui_message(const char *a, const char *b)
{
	if (!ui_ok)
		return;
	{
		struct lxui_prompt p = {
			.caps = "Wireless Display", .title = a ? a : "Wireless Display",
			.who = b, .line1 = LX("mc.msg.back")
		};
		lxui_prompt(&p);
	}
}

static void ui_playing(void)
{
	char line[160];

	if (!ui_ok)
		return;
	for (int y = 0; y < LXS_H; y++)
		memset(lxs_row(y), 0, (size_t)LXS_W * 4);
	lxs_flush(0, LXS_H);
	snprintf(line, sizeof(line), "  ·  %s  ·  %s", rq.name[0] ? rq.name : "Wireless Display", LX("mc.playing"));
	lxui_info(line, -1);
	toast_until = mc_now_ms() + 4000;
}

static void ui_open(void)
{
	if (!opt_ui)
		return;
	lx_i18n_open("luxmiracast");	/* the screen texts in the system language */
	ui_ok = !lxs_take();
	if (!ui_ok)
		mlog("no 1280x720x32 framebuffer: running without screen text (%s)", lxs_err);
}

static void ui_close(void)
{
	if (ui_ok)
		lxs_release();
	ui_ok = 0;
}

static void write_status(void)
{
	struct mc_media_stats s;
	FILE *f = fopen(STATUS_FILE ".tmp", "w");

	if (!f)
		return;
	mc_media_get_stats(&s);
	fprintf(f, "state=%s\nname=%s\np2p=%s\nmice=%s\n", st_name[state], dev_name, opt_p2p ? "on" : "off",
		opt_mice ? "on" : "off");
	if (state != ST_IDLE) {
		fprintf(f, "peer=%s\nvia=%s\n", rq.name, rq.kind == 1 ? "p2p" : rq.kind == 2 ? "mice" : "direct");
		if (rq.pin[0])
			fprintf(f, "pin=%s\n", rq.pin);
	}
	if (state == ST_PLAYING)
		fprintf(f, "video=%ux%u\nfps=%u.%u\naudio=%s\npcm_frames=%llu\nlatency_ms=%u\nlost=%u\n", s.width, s.height,
			s.fps_x10 / 10, s.fps_x10 % 10, s.audio, (unsigned long long)s.pcm_frames, s.lat_us_avg / 1000, s.lost_packets);
	fclose(f);
	rename(STATUS_FILE ".tmp", STATUS_FILE);
}

/* ---------------------------------------------------------------- RTSP sink ---- */
static struct {
	int fd, connecting;
	int64_t t_connect, t_retry, last_rx;
	char rb[32768];
	int rl;
	int cseq;
	int c_m2, c_setup, c_play, c_teardown;
	char session[128];
	char url[256];
	int timeout_s;
	int64_t teardown_at;
} rt = { .fd = -1 };
static int rtcp_fd = -1;

static void rtsp_close(void)
{
	if (rt.fd >= 0)
		close(rt.fd);
	rt.fd = -1;
	rt.connecting = 0;
	rt.rl = 0;
	rt.session[0] = 0;
	rt.teardown_at = 0;
}

static int rtsp_write(const char *buf, size_t n)
{
	if (verbose)
		mlog("-> %.*s", (int)n, buf);
	return send(rt.fd, buf, n, MSG_NOSIGNAL) == (ssize_t)n ? 0 : -1;
}

/* finish a message whose start line and headers are the first n bytes of b[cap]:
 * the optional text/parameters body (or the empty line), then send it */
static void rtsp_send(char *b, size_t cap, int n, const char *body)
{
	if (n < 0 || (size_t)n >= cap)
		return;				/* cannot happen: headers are a few hundred bytes */
	if (body)
		n += snprintf(b + n, cap - (size_t)n, "Content-Type: text/parameters\r\nContent-Length: %zu\r\n\r\n%s",
			      strlen(body), body);
	else
		n += snprintf(b + n, cap - (size_t)n, "\r\n");
	rtsp_write(b, (size_t)n < cap ? (size_t)n : cap - 1);
}

static void rtsp_request(const char *method, const char *url, const char *extra_hdr, const char *body, int *cseq_out)
{
	char b[4096];
	int n, c = rt.cseq++;

	n = snprintf(b, sizeof(b), "%s %s RTSP/1.0\r\nCSeq: %d\r\n%s%s%s%s", method, url, c, extra_hdr ? extra_hdr : "",
		     rt.session[0] ? "Session: " : "", rt.session[0] ? rt.session : "", rt.session[0] ? "\r\n" : "");
	if (cseq_out)
		*cseq_out = c;
	rtsp_send(b, sizeof(b), n, body);
}

static void rtsp_reply(int cseq, const char *extra_hdr, const char *body)
{
	char b[4096];
	int n = snprintf(b, sizeof(b), "RTSP/1.0 200 OK\r\nCSeq: %d\r\n%s", cseq, extra_hdr ? extra_hdr : "");

	rtsp_send(b, sizeof(b), n, body);
}

/* header value (case-insensitive name) inside the header block, copied to out */
static int hdr(const char *h, const char *name, char *out, size_t cap)
{
	size_t nl = strlen(name);
	const char *p = h;

	while ((p = strchr(p, '\n'))) {
		p++;
		if (!strncasecmp(p, name, nl) && p[nl] == ':') {
			const char *v = p + nl + 1, *e;

			while (*v == ' ' || *v == '\t')
				v++;
			e = v;
			while (*e && *e != '\r' && *e != '\n')
				e++;
			snprintf(out, cap, "%.*s", (int)(e - v), v);
			return 0;
		}
	}
	return -1;
}

static const char *video_formats(void)
{
	static char b[256];
	/* The panel is 1280x720: anything larger only costs air time. CEA bits: 0 640x480p60,
	 * 1 720x480p60, 3 720x576p50, 5 720p30, 6 720p60, 10 720p25, 11 720p50, 15 720p24 (no interlaced);
	 * no VESA / handheld modes. Level 3.2 (bit 1) covers 720p60. */
	unsigned cea = 0x00008C6Bu, lvl = 0x02;

	snprintf(b, sizeof(b), "%02x 00 02 %02x %08x 00000000 00000000 00 0000 0000 00 none none, "
		 "01 %02x %08x 00000000 00000000 00 0000 0000 00 none none", (unsigned)native_mode << 3, lvl, cea, lvl, cea);
	return b;
}

static void media_go(void);
static void session_end(const char *why);

/* append one reply line to out[cap], or nothing if it does not fit whole */
__attribute__((format(printf, 3, 4)))
static void add_line(char *out, size_t cap, const char *fmt, ...)
{
	size_t used = strlen(out);
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(out + used, cap - used, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= cap - used)
		out[used] = 0;
}

/* M3: one line per requested parameter. A source may ask for any number of them (and the same
 * one again), so every line is bounded by the reply buffer. */
static void handle_get_parameter(int cseq, const char *body)
{
	char out[2048] = "", line[256];
	const char *p = body;

	while (p && *p) {
		const char *e = strpbrk(p, "\r\n");
		int n = e ? (int)(e - p) : (int)strlen(p);

		snprintf(line, sizeof(line), "%.*s", n, p);
		p = e ? e + 1 : NULL;
		while (p && (*p == '\r' || *p == '\n'))
			p++;
		if (!line[0])
			continue;
		if (!strcmp(line, "wfd_video_formats"))
			add_line(out, sizeof(out), "wfd_video_formats: %s\r\n", video_formats());
		else if (!strcmp(line, "wfd_audio_codecs"))
			add_line(out, sizeof(out), "wfd_audio_codecs: LPCM 00000002 00, AAC 00000001 00\r\n");
		else if (!strcmp(line, "wfd_client_rtp_ports"))
			add_line(out, sizeof(out), "wfd_client_rtp_ports: RTP/AVP/UDP;unicast %d 0 mode=play\r\n", mcfg.rtp_port);
		else if (!strcmp(line, "wfd_idr_request_capability"))
			add_line(out, sizeof(out), "wfd_idr_request_capability: 1\r\n");
		else if (!strncmp(line, "wfd2_", 5) || !strncmp(line, "intel_", 6))
			continue;		/* WFD R1 sink: no R2 / vendor extensions */
		else
			add_line(out, sizeof(out), "%s: none\r\n", line);
	}
	rtsp_reply(cseq, NULL, out[0] ? out : NULL);
}

static void send_setup(void)
{
	char tr[128];

	snprintf(tr, sizeof(tr), "Transport: RTP/AVP/UDP;unicast;client_port=%d-%d\r\n", mcfg.rtp_port, mcfg.rtp_port + 1);
	media_go();				/* listen before the source starts sending */
	rtsp_request("SETUP", rt.url, tr, NULL, &rt.c_setup);
}

static void handle_set_parameter(int cseq, const char *body)
{
	char v[256];
	const char *p;

	if ((p = strstr(body, "wfd_presentation_URL:"))) {
		if (sscanf(p + 21, " %255s", v) == 1 && strncmp(v, "none", 4))
			snprintf(rt.url, sizeof(rt.url), "%s", v);
	}
	if ((p = strstr(body, "wfd_audio_codecs:")))
		if (sscanf(p + 17, " %255[^\r\n]", v) == 1)
			mlog("source audio: %s", v);
	if ((p = strstr(body, "wfd_video_formats:")))
		if (sscanf(p + 18, " %255[^\r\n]", v) == 1)
			mlog("source video: %s", v);
	rtsp_reply(cseq, NULL, NULL);
	if ((p = strstr(body, "wfd_trigger_method:"))) {
		if (sscanf(p + 19, " %31s", v) != 1)
			return;
		mlog("trigger %s", v);
		if (!strcmp(v, "SETUP"))
			send_setup();
		else if (!strcmp(v, "PLAY"))
			rtsp_request("PLAY", rt.url, NULL, NULL, &rt.c_play);
		else if (!strcmp(v, "PAUSE"))
			rtsp_request("PAUSE", rt.url, NULL, NULL, NULL);
		else if (!strcmp(v, "TEARDOWN")) {
			rtsp_request("TEARDOWN", rt.url, NULL, NULL, &rt.c_teardown);
			rt.teardown_at = mc_now_ms();
		}
	}
}

static void handle_message(char *h, const char *body)
{
	char v[256];
	int cseq = -1;

	if (!hdr(h, "CSeq", v, sizeof(v)))
		cseq = atoi(v);
	if (verbose)
		mlog("<- %s%s", h, body);
	if (!strncmp(h, "RTSP/", 5)) {		/* a reply to one of our requests */
		int code = atoi(h + 9);

		if (code != 200)
			mlog("source answered %d to CSeq %d", code, cseq);
		if (cseq == rt.c_setup) {
			if (code != 200) {
				session_end("SETUP refused");
				return;
			}
			if (!hdr(h, "Session", v, sizeof(v))) {
				char *t = strstr(v, ";timeout=");

				rt.timeout_s = t ? atoi(t + 9) : 60;
				if (t)
					*t = 0;
				snprintf(rt.session, sizeof(rt.session), "%.*s", (int)sizeof(rt.session) - 1, v);
			}
			rtsp_request("PLAY", rt.url, NULL, NULL, &rt.c_play);
		} else if (cseq == rt.c_play && code == 200) {
			if (state != ST_PLAYING) {
				state = ST_PLAYING;
				mlog("playing (session %s, timeout %d s)", rt.session, rt.timeout_s);
				ui_playing();
				write_status();
			}
		} else if (cseq == rt.c_teardown) {
			session_end("teardown done");
		}
		return;
	}
	if (!strncmp(h, "OPTIONS", 7)) {		/* M1, then our M2 */
		rtsp_reply(cseq, "Public: org.wfa.wfd1.0, SET_PARAMETER, GET_PARAMETER\r\n", NULL);
		if (!rt.c_m2)
			rtsp_request("OPTIONS", "*", "Require: org.wfa.wfd1.0\r\n", NULL, &rt.c_m2);
	} else if (!strncmp(h, "GET_PARAMETER", 13)) {	/* M3, or a keep-alive (M16) with no body */
		if (body[0])
			handle_get_parameter(cseq, body);
		else
			rtsp_reply(cseq, NULL, NULL);
	} else if (!strncmp(h, "SET_PARAMETER", 13)) {	/* M4, M5 triggers */
		handle_set_parameter(cseq, body);
	} else if (!strncmp(h, "TEARDOWN", 8)) {
		rtsp_reply(cseq, NULL, NULL);
		session_end("source tore down");
	} else {
		rtsp_reply(cseq, NULL, NULL);
	}
}

static void rtsp_read(void)
{
	ssize_t n = recv(rt.fd, rt.rb + rt.rl, sizeof(rt.rb) - 1 - (size_t)rt.rl, 0);

	if (n <= 0) {
		session_end(n == 0 ? "source closed RTSP" : "RTSP error");
		return;
	}
	rt.rl += (int)n;
	rt.rb[rt.rl] = 0;
	rt.last_rx = mc_now_ms();
	for (;;) {
		char *end = strstr(rt.rb, "\r\n\r\n"), v[32], hb[4096], body[4096];
		int hl, cl = 0, total;

		if (!end)
			break;
		hl = (int)(end - rt.rb) + 4;
		if (hl >= (int)sizeof(hb)) {
			session_end("RTSP header too long");
			return;
		}
		memcpy(hb, rt.rb, (size_t)hl - 2);
		hb[hl - 2] = 0;
		if (!hdr(hb, "Content-Length", v, sizeof(v)))
			cl = atoi(v);
		if (cl < 0 || cl >= (int)sizeof(body)) {
			session_end("RTSP body too long");
			return;
		}
		total = hl + cl;
		if (rt.rl < total)
			break;
		memcpy(body, rt.rb + hl, (size_t)cl);
		body[cl] = 0;
		memmove(rt.rb, rt.rb + total, (size_t)(rt.rl - total) + 1);
		rt.rl -= total;
		handle_message(hb, body);
		if (rt.fd < 0)
			return;
	}
	if (rt.rl >= (int)sizeof(rt.rb) - 1)
		session_end("RTSP buffer overflow");
}

static void rtsp_connect_try(void)
{
	struct sockaddr_in a;
	int one = 1;

	rtsp_close();
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)rq.port);
	if (rq.alt_ip[0] && (rq.tries++ & 1)) {
		if (inet_pton(AF_INET, rq.alt_ip, &a.sin_addr) == 1)
			goto have_addr;
	}
	if (inet_pton(AF_INET, rq.ip, &a.sin_addr) != 1) {
		session_end("bad source address");
		return;
	}
have_addr:
	rt.fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	setsockopt(rt.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	rt.connecting = 1;
	rt.t_retry = mc_now_ms();
	if (connect(rt.fd, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS) {
		close(rt.fd);
		rt.fd = -1;
	}
}

static void rtsp_start(void)
{
	memset(&rt, 0, sizeof(rt));
	rt.fd = -1;
	rt.cseq = 1;
	rt.c_m2 = rt.c_setup = rt.c_play = rt.c_teardown = 0;
	rt.timeout_s = 60;
	rt.t_connect = mc_now_ms();
	snprintf(rt.url, sizeof(rt.url), "rtsp://%s/wfd1.0/streamid=0", rq.ip);
	state = ST_RTSP;
	mlog("RTSP to %s:%d", rq.ip, rq.port);
	ui_message(LX("mc.connecting.title"), rq.name);
	rtsp_connect_try();
	write_status();
}

/* ---------------------------------------------------------------- media glue ---- */
static int media_on;
static int64_t cpu0_us, wall0_ms;

/* CPU time of all our threads (scheduler runtime: /proc stat ticks miss short bursts) */
static int64_t proc_cpu_us(void)
{
	DIR *d = opendir("/proc/self/task");
	struct dirent *de;
	int64_t sum = 0;

	while (d && (de = readdir(d))) {
		char path[300], b[4096], *p;
		int fd, n;

		if (de->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/proc/self/task/%s/sched", de->d_name);
		fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		n = (int)read(fd, b, sizeof(b) - 1);
		close(fd);
		b[n > 0 ? n : 0] = 0;
		if ((p = strstr(b, "se.sum_exec_runtime")) && (p = strchr(p, ':'))) {
			long ms = strtol(p + 1, &p, 10), frac = 0;

			if (*p == '.')
				frac = strtol(p + 1, NULL, 10) / 1000;	/* 6 decimals -> us */
			sum += (int64_t)ms * 1000 + frac;
		}
	}
	if (d)
		closedir(d);
	return sum;
}

static void media_go(void)
{
	if (media_on)
		return;
	if (mc_media_start(&mcfg)) {
		mlog("cannot start the media path (UDP %d busy?)", mcfg.rtp_port);
		return;
	}
	media_on = 1;
	cpu0_us = proc_cpu_us();
	wall0_ms = mc_now_ms();
	if (rtcp_fd < 0) {			/* RTCP from the source: accept and drop */
		struct sockaddr_in a;

		rtcp_fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_port = htons((uint16_t)(mcfg.rtp_port + 1));
		if (rtcp_fd >= 0 && bind(rtcp_fd, (struct sockaddr *)&a, sizeof(a))) {
			close(rtcp_fd);
			rtcp_fd = -1;
		}
	}
}

static void media_end(void)
{
	struct mc_media_stats s;

	if (!media_on)
		return;
	mc_media_get_stats(&s);
	{
		int64_t dt = mc_now_ms() - wall0_ms, cpu = proc_cpu_us() - cpu0_us;

		if (dt > 0)
			mlog("media: CPU %lld.%lld %% of one core over %lld s", (long long)(cpu / 10 / dt),
			     (long long)(cpu / dt % 10), (long long)(dt / 1000));
	}
	mc_media_stop();
	media_on = 0;
	mlog("media: %u frames shown, %u dropped, %u decode errors, %u packets, %u lost, %u IDR requests, %llu bytes",
	     s.frames, s.dropped, s.decode_errors, s.packets, s.lost_packets, s.idr_requests, (unsigned long long)s.bytes);
	if (rtcp_fd >= 0)
		close(rtcp_fd);
	rtcp_fd = -1;
}

/* ---------------------------------------------------------------- MICE ---- */
static int mice_lfd = -1, mice_fd = -1;
static uint8_t mice_buf[4096];
static int mice_len;

static void mice_close(void)
{
	if (mice_fd >= 0)
		close(mice_fd);
	mice_fd = -1;
	mice_len = 0;
}

static void utf16_to_ascii(const uint8_t *p, int n, char *out, size_t cap)
{
	size_t k = 0;
	int i = 0;

	if (n >= 2 && p[0] == 0xff && p[1] == 0xfe)	/* BOM */
		i = 2;
	for (; i + 1 < n && k + 1 < cap; i += 2) {
		unsigned c = p[i] | p[i + 1] << 8;

		if (c == 0xfeff || !c)
			continue;
		out[k++] = c >= 32 && c < 127 ? (char)c : '?';
	}
	out[k] = 0;
}

static void ask(int kind);
static void accept_request(void);
static void reject_request(void);
static int p2p_connect(void);

static void mice_message(const uint8_t *m, int n)
{
	int cmd = m[3], i = 4, port = WFD_PORT_DEFAULT;
	char name[80] = "", alt[16] = "";

	if (cmd == 1) {				/* SOURCE_READY */
		while (i + 3 <= n) {
			int t = m[i], l = m[i + 1] << 8 | m[i + 2];

			if (i + 3 + l > n)
				break;
			if (t == 0)
				utf16_to_ascii(m + i + 3, l, name, sizeof(name));
			else if (t == 2 && l == 2)
				port = m[i + 3] << 8 | m[i + 4];
			else if (t == 0x80 && l >= 7 && l < (int)sizeof(alt)) {	/* LuxLink: the source's own IPv4 */
				struct in_addr x;

				memcpy(alt, m + i + 3, (size_t)l);
				alt[l] = 0;
				if (inet_pton(AF_INET, alt, &x) != 1)
					alt[0] = 0;
			}
			i += 3 + l;
		}
		if (state != ST_IDLE) {
			mlog("MICE SOURCE_READY from %s while busy: ignored", name);
			return;
		}
		{
			struct sockaddr_in a;
			socklen_t al = sizeof(a);

			if (getpeername(mice_fd, (struct sockaddr *)&a, &al))
				return;
			memset(&rq, 0, sizeof(rq));
			inet_ntop(AF_INET, &a.sin_addr, rq.ip, sizeof(rq.ip));
		}
		rq.port = port;
		/* Some access points rewrite client-to-client source addresses: the connection then
		 * seems to come from the gateway and connecting back to it fails. A source that tells
		 * its own address is tried on every other attempt (the seen address first). */
		if (alt[0] && strcmp(alt, rq.ip))
			snprintf(rq.alt_ip, sizeof(rq.alt_ip), "%s", alt);
		snprintf(rq.name, sizeof(rq.name), "%s", name[0] ? name : rq.ip);
		mlog("MICE SOURCE_READY: '%s' %s RTSP port %d%s%s", rq.name, rq.ip, port,
		     rq.alt_ip[0] ? ", says it is " : "", rq.alt_ip);
		ask(2);
	} else if (cmd == 2) {			/* STOP_PROJECTION */
		mlog("MICE STOP_PROJECTION");
		if (state != ST_IDLE && rq.kind == 2)
			session_end("source stopped (MICE)");
	} else {
		mlog("MICE command %d not supported", cmd);
	}
}

static void mice_read(void)
{
	ssize_t r = recv(mice_fd, mice_buf + mice_len, sizeof(mice_buf) - (size_t)mice_len, 0);

	if (r <= 0) {
		/* GNOME Network Displays closes the signalling socket once RTSP runs; only a source that
		 * leaves before it was accepted ends anything here (STOP_PROJECTION / RTSP end the rest) */
		mice_close();
		if (state == ST_ASK && rq.kind == 2)
			reject_request();
		return;
	}
	mice_len += (int)r;
	while (mice_len >= 4) {
		int l = mice_buf[0] << 8 | mice_buf[1];

		if (l < 4 || l > (int)sizeof(mice_buf)) {
			mice_close();
			return;
		}
		if (mice_len < l)
			break;
		mice_message(mice_buf, l);
		if (mice_fd < 0)
			return;
		memmove(mice_buf, mice_buf + l, (size_t)(mice_len - l));
		mice_len -= l;
	}
}

static void mice_accept(void)
{
	int fd = accept4(mice_lfd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);

	if (fd < 0)
		return;
	if (mice_fd >= 0 && state != ST_IDLE) {	/* one source at a time */
		close(fd);
		return;
	}
	mice_close();
	mice_fd = fd;
}

static int tcp_listen(int port)
{
	struct sockaddr_in a;
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	if (bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 2)) {
		close(fd);
		return -1;
	}
	return fd;
}

/* ---------------------------------------------------------------- mDNS (_display._tcp) ---- */
static int mdns_fd = -1;
static char host_label[64], p2p_mac[18];

static int dns_put_name(uint8_t *p, const char *const *labels)
{
	int n = 0;

	for (; *labels; labels++) {
		size_t l = strlen(*labels);

		p[n++] = (uint8_t)l;
		memcpy(p + n, *labels, l);
		n += (int)l;
	}
	p[n++] = 0;
	return n;
}

static int dns_rr(uint8_t *p, const char *const *name, int type, int flush, uint32_t ttl, const uint8_t *rd, int rdl)
{
	int n = dns_put_name(p, name);

	p[n++] = (uint8_t)(type >> 8); p[n++] = (uint8_t)type;
	p[n++] = flush ? 0x80 : 0; p[n++] = 1;
	p[n++] = (uint8_t)(ttl >> 24); p[n++] = (uint8_t)(ttl >> 16); p[n++] = (uint8_t)(ttl >> 8); p[n++] = (uint8_t)ttl;
	p[n++] = (uint8_t)(rdl >> 8); p[n++] = (uint8_t)rdl;
	memcpy(p + n, rd, (size_t)rdl);
	return n + rdl;
}

/* full answer: PTR + SRV + TXT + A; ttl 0 = goodbye */
static int mdns_build(uint8_t *p, uint16_t id, int goodbye)
{
	const char *svc[] = { "_display", "_tcp", "local", NULL };
	const char *inst[] = { dev_name, "_display", "_tcp", "local", NULL };
	const char *host[] = { host_label, "local", NULL };
	uint8_t rd[300];
	struct in_addr ip;
	int n = 12, l;
	uint32_t t1 = goodbye ? 0 : 4500, t2 = goodbye ? 0 : 120;

	memset(p, 0, 12);
	p[0] = (uint8_t)(id >> 8); p[1] = (uint8_t)id;
	p[2] = 0x84;				/* response, authoritative */
	/* The hostname also serves the web remote and SSH after this app exits. */
	p[7] = goodbye || iface_ip(wlan_if, &ip) ? 3 : 4;
	l = dns_put_name(rd, inst);
	n += dns_rr(p + n, svc, 12, 0, t1, rd, l);			/* PTR */
	rd[0] = rd[1] = rd[2] = rd[3] = 0;
	rd[4] = MICE_PORT >> 8; rd[5] = MICE_PORT & 0xff;
	l = 6 + dns_put_name(rd + 6, host);
	n += dns_rr(p + n, inst, 33, 1, t2, rd, l);			/* SRV */
	l = 0;
	if (p2p_mac[0]) {
		rd[l] = (uint8_t)snprintf((char *)rd + l + 1, 60, "p2pMAC=%s", p2p_mac);
		l += 1 + rd[l];
	} else {
		rd[l++] = 0;
	}
	n += dns_rr(p + n, inst, 16, 1, t1, rd, l);			/* TXT */
	if (p[7] == 4)
		n += dns_rr(p + n, host, 1, 1, t2, (uint8_t *)&ip, 4);	/* A */
	return n;
}

/* parse a (possibly compressed) name at off into a lower-case dotted string */
static int dns_get_name(const uint8_t *m, int len, int off, char *out, int cap)
{
	int k = 0, jumps = 0, end = -1;

	while (off < len) {
		int l = m[off];

		if (!l) {
			if (end < 0)
				end = off + 1;
			break;
		}
		if ((l & 0xc0) == 0xc0) {
			if (off + 1 >= len || ++jumps > 8)
				return -1;
			if (end < 0)
				end = off + 2;
			off = (l & 0x3f) << 8 | m[off + 1];
			continue;
		}
		if (off + 1 + l > len || k + l + 2 > cap)
			return -1;
		if (k)
			out[k++] = '.';
		for (int i = 0; i < l; i++)
			out[k++] = (char)tolower(m[off + 1 + i]);
		off += 1 + l;
	}
	out[k] = 0;
	return end;
}

static void mdns_send(const uint8_t *p, int n, const struct sockaddr_in *to)
{
	struct sockaddr_in g;

	if (!to) {
		memset(&g, 0, sizeof(g));
		g.sin_family = AF_INET;
		g.sin_port = htons(5353);
		g.sin_addr.s_addr = inet_addr("224.0.0.251");
		to = &g;
	}
	sendto(mdns_fd, p, (size_t)n, 0, (const struct sockaddr *)to, sizeof(*to));
}

static void mdns_announce(int goodbye)
{
	uint8_t p[1500];
	int n;

	if (mdns_fd < 0)
		return;
	n = mdns_build(p, 0, goodbye);
	mdns_send(p, n, NULL);
}

static void mdns_read(void)
{
	uint8_t m[1500], p[1500];
	struct sockaddr_in from;
	socklen_t fl = sizeof(from);
	int n = (int)recvfrom(mdns_fd, m, sizeof(m), 0, (struct sockaddr *)&from, &fl), off = 12, q, match = 0, unicast = 0;
	int legacy;			/* RFC 6762 6.7: one-shot query, answer it directly with its ID */
	char name[256], inst_l[128], host_l[96];

	if (n < 12 || (m[2] & 0x80))
		return;				/* not a query */
	legacy = ntohs(from.sin_port) != 5353;
	snprintf(inst_l, sizeof(inst_l), "%s._display._tcp.local", dev_name);
	for (char *c = inst_l; *c; c++)
		*c = (char)tolower(*c);
	snprintf(host_l, sizeof(host_l), "%s.local", host_label);
	for (q = 0; q < (m[4] << 8 | m[5]) && off < n; q++) {
		int e = dns_get_name(m, n, off, name, sizeof(name)), type;

		if (e < 0 || e + 4 > n)
			return;
		type = m[e] << 8 | m[e + 1];
		if (m[e + 2] & 0x80)
			unicast = 1;		/* QU bit */
		off = e + 4;
		if (!strcmp(name, "_display._tcp.local") && (type == 12 || type == 255))
			match = 1;
		else if (!strcmp(name, inst_l) || !strcmp(name, host_l))
			match = 1;
		else if (!strcmp(name, "_services._dns-sd._udp.local") && type == 12) {
			const char *svc[] = { "_services", "_dns-sd", "_udp", "local", NULL };
			const char *tgt[] = { "_display", "_tcp", "local", NULL };
			uint8_t rd[64];
			int l = dns_put_name(rd, tgt), k = 12;

			memset(p, 0, 12);
			if (legacy) {		/* the querier matches the reply by its ID */
				p[0] = m[0];
				p[1] = m[1];
			}
			p[2] = 0x84;
			p[7] = 1;
			k += dns_rr(p + k, svc, 12, 0, 4500, rd, l);
			mdns_send(p, k, legacy || unicast ? &from : NULL);
		}
	}
	if (match) {
		int k = mdns_build(p, legacy ? (uint16_t)(m[0] << 8 | m[1]) : 0, 0);

		mdns_send(p, k, legacy || unicast ? &from : NULL);
	}
}

static int mdns_open(void)
{
	struct sockaddr_in a;
	struct ip_mreq mr;
	struct in_addr ip;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1, ttl = 255, zero = 0;

	if (fd < 0)
		return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(5353);
	if (bind(fd, (struct sockaddr *)&a, sizeof(a))) {
		close(fd);
		return -1;
	}
	memset(&mr, 0, sizeof(mr));
	mr.imr_multiaddr.s_addr = inet_addr("224.0.0.251");
	mr.imr_interface.s_addr = iface_ip(wlan_if, &ip) ? htonl(INADDR_ANY) : ip.s_addr;
	setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mr, sizeof(mr));
	if (!iface_ip(wlan_if, &ip))
		setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &ip, sizeof(ip));
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
	setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &zero, sizeof(zero));
	return fd;
}

/* ---------------------------------------------------------------- Wi-Fi Direct ---- */
static pid_t wpa_pid = -1;
static int wpa_cmd_fd = -1, wpa_ev_fd = -1, p2p_ready, p2p_go, sta_freq, go_freq;
static char wpa_path[108], go_iface_addr[18];
static int64_t p2p_listen_at;

/* our end of a control socket: RUN_DIR/c_<pid>_<tag>, removed again by wpa_close() */
static void wpa_local_path(char *out, size_t cap, const char *tag)
{
	snprintf(out, cap, RUN_DIR "/c_%d_%s", (int)getpid(), tag);
}

static int wpa_open(const char *path, const char *tag)
{
	struct sockaddr_un l, r;
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (fd < 0)
		return -1;
	memset(&l, 0, sizeof(l));
	l.sun_family = AF_UNIX;
	wpa_local_path(l.sun_path, sizeof(l.sun_path), tag);
	unlink(l.sun_path);
	memset(&r, 0, sizeof(r));
	r.sun_family = AF_UNIX;
	snprintf(r.sun_path, sizeof(r.sun_path), "%s", path);
	if (bind(fd, (struct sockaddr *)&l, sizeof(l)) || connect(fd, (struct sockaddr *)&r, sizeof(r))) {
		close(fd);
		unlink(l.sun_path);
		return -1;
	}
	return fd;
}

static void wpa_close(int *fd, const char *tag)
{
	char l[108];

	if (*fd >= 0)
		close(*fd);
	*fd = -1;
	wpa_local_path(l, sizeof(l), tag);
	unlink(l);
}

/* command -> reply (NUL terminated); -1 on timeout */
static int wpa_request(int fd, const char *cmd, char *reply, size_t cap, int timeout_ms)
{
	struct pollfd p = { fd, POLLIN, 0 };
	int64_t t0 = mc_now_ms();

	if (fd < 0 || send(fd, cmd, strlen(cmd), 0) < 0)
		return -1;
	while (mc_now_ms() - t0 < timeout_ms) {
		ssize_t n;

		if (poll(&p, 1, timeout_ms) <= 0)
			return -1;
		n = recv(fd, reply, cap - 1, 0);
		if (n <= 0)
			return -1;
		reply[n] = 0;
		if (reply[0] == '<')
			continue;		/* unsolicited event on the command socket */
		return (int)n;
	}
	return -1;
}

static int p2p_cmd(const char *fmt, ...)
{
	char cmd[512], rep[2048];
	va_list ap;
	int r;

	va_start(ap, fmt);
	vsnprintf(cmd, sizeof(cmd), fmt, ap);
	va_end(ap);
	r = wpa_request(wpa_cmd_fd, cmd, rep, sizeof(rep), 3000);
	if (verbose || r < 0 || !strncmp(rep, "FAIL", 4))
		mlog("p2p: %s -> %s", cmd, r < 0 ? "(timeout)" : rep);
	return r < 0 || !strncmp(rep, "FAIL", 4) ? -1 : 0;
}

/* frequency of the station link (wlan0's own wpa_supplicant, read only) */
static int sta_frequency(void)
{
	char rep[2048], *p;
	int fd = wpa_open("/run/wpa_supplicant/wlan0", "sta"), f = 0;

	if (fd < 0)
		return 0;
	if (wpa_request(fd, "STATUS", rep, sizeof(rep), 2000) > 0 && (p = strstr(rep, "\nfreq=")))
		f = atoi(p + 6);
	wpa_close(&fd, "sta");
	return f;
}

static void p2p_listen(void)
{
	/* extended listen: 250 ms on the listen channel every 1.5 s, the rest of the time the
	 * radio is back on wlan0's channel (a plain P2P_LISTEN would hold it for seconds) */
	p2p_cmd("P2P_EXT_LISTEN 250 1500");
	p2p_cmd("P2P_LISTEN");
	p2p_listen_at = mc_now_ms();
}

static int p2p_start(void)
{
	FILE *f;
	int i, ch, oper_class, go_ok;

	sta_freq = sta_frequency();
	ch = sta_freq >= 5000 ? (sta_freq - 5000) / 5 : sta_freq >= 2412 ? (sta_freq - 2407) / 5 : 6;
	oper_class = sta_freq >= 5000 ? (ch <= 48 ? 115 : ch >= 149 ? 124 : 0) : 81;
	go_ok = oper_class != 0;			/* no group on DFS channels */
	if (!go_ok) {
		oper_class = 81;
		ch = 6;
	}
	mkdir(RUN_DIR, 0700);
	f = fopen(RUN_DIR "/p2p.conf", "w");
	if (!f)
		return -1;
	fprintf(f, "ctrl_interface=" RUN_DIR "\nupdate_config=0\ncountry=US\n"
		"device_name=%s\ndevice_type=7-0050F204-1\nmanufacturer=LuxMIPS\nmodel_name=VF320\n"
		"config_methods=virtual_push_button physical_display keypad display\n"
		"p2p_no_group_iface=1\npersistent_reconnect=0\np2p_go_intent=15\n"
		"p2p_listen_reg_class=81\np2p_listen_channel=6\n"
		"p2p_oper_reg_class=%d\np2p_oper_channel=%d\n"
		"p2p_ssid_postfix=-VF320\n"
		"ip_addr_go=" GO_IP "\nip_addr_mask=255.255.255.0\nip_addr_start=" GO_LEASE "\nip_addr_end=192.168.173.20\n",
		dev_name, oper_class, ch);
	fclose(f);
	snprintf(wpa_path, sizeof(wpa_path), RUN_DIR "/%s", p2p_if);
	unlink(wpa_path);
	wpa_pid = fork();
	if (wpa_pid == 0) {
		int lf = open(RUN_DIR "/wpa_p2p.log", O_WRONLY | O_CREAT | O_TRUNC, 0600);

		if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); }
		execlp("wpa_supplicant", "wpa_supplicant", "-t", "-Dnl80211", "-i", p2p_if, "-c", RUN_DIR "/p2p.conf",
		       (char *)NULL);
		_exit(127);
	}
	for (i = 0; i < 50 && access(wpa_path, F_OK); i++)
		usleep(100000);
	wpa_cmd_fd = wpa_open(wpa_path, "cmd");
	wpa_ev_fd = wpa_open(wpa_path, "ev");
	if (wpa_cmd_fd < 0 || wpa_ev_fd < 0) {
		mlog("p2p: wpa_supplicant on %s did not come up (see " RUN_DIR "/wpa_p2p.log)", p2p_if);
		return -1;
	}
	{
		char rep[64];

		if (wpa_request(wpa_ev_fd, "ATTACH", rep, sizeof(rep), 2000) < 0 || strncmp(rep, "OK", 2))
			return -1;
	}
	if (p2p_cmd("SET wifi_display 1") ||
	    p2p_cmd("WFD_SUBELEM_SET 0 000600111c440032"))	/* primary sink, available, RTSP 7236, 50 Mbit/s */
		return -1;
	if (opt_mice && strlen(host_label) < 64 && !strchr(host_label, '.')) {
		/* MS-MICE 2.2.8: Windows finds infrastructure sinks through a WSC vendor extension (0x1049,
		 * OUI 00:01:37) in P2P probe responses / beacons: Capability 0x2001 = 0x05 (supported,
		 * version 1, no stream encryption, no PIN), Host Name 0x2002 (resolved over mDNS), then it
		 * connects to TCP 7250. Sent as an extra WSC IE (DD .. 00 50 F2 04). */
		char hex[400], ipa[16] = "";
		struct in_addr ip;
		int hl = (int)strlen(host_label), il, vl, k, n;

		if (!iface_ip(wlan_if, &ip))	/* IP Address attribute 0x2005 (ASCII): lets the source skip name resolution */
			snprintf(ipa, sizeof(ipa), "%s", inet_ntoa(ip));
		il = (int)strlen(ipa);
		vl = 3 + 5 + 4 + hl + (il ? 4 + il : 0);
		n = snprintf(hex, sizeof(hex), "dd%02x0050f204" "1049%04x" "000137" "2001000105" "2002%04x",
			     4 + 4 + vl, vl, hl);
		for (k = 0; k < hl; k++)
			n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x", (unsigned char)host_label[k]);
		if (il) {
			n += snprintf(hex + n, sizeof(hex) - (size_t)n, "2005%04x", il);
			for (k = 0; k < il; k++)
				n += snprintf(hex + n, sizeof(hex) - (size_t)n, "%02x", (unsigned char)ipa[k]);
		}
		for (k = 1; k <= 3; k++)	/* P2P probe response, GO probe response, GO beacon */
			p2p_cmd("VENDOR_ELEM_ADD %d %s", k, hex);
	}
	go_freq = go_ok ? sta_freq : 0;	/* the driver serves one channel: the group goes where wlan0 is */
	if (sta_freq)
		mlog("p2p: station on %d MHz -> group owner channel %d%s", sta_freq, ch, go_ok ? "" : " (DFS: client only)");
	p2p_go = 0;
	p2p_ready = 1;
	p2p_listen();
	return 0;
}

static void p2p_stop(void)
{
	if (wpa_cmd_fd >= 0) {
		p2p_cmd("P2P_GROUP_REMOVE %s", p2p_if);
		p2p_cmd("P2P_EXT_LISTEN");
		p2p_cmd("P2P_STOP_FIND");
		p2p_cmd("TERMINATE");
	}
	wpa_close(&wpa_cmd_fd, "cmd");
	wpa_close(&wpa_ev_fd, "ev");
	if (wpa_pid > 0) {
		int i;

		for (i = 0; i < 20 && waitpid(wpa_pid, NULL, WNOHANG) == 0; i++)
			usleep(100000);
		if (i == 20) {
			kill(wpa_pid, SIGTERM);
			waitpid(wpa_pid, NULL, 0);
		}
	}
	wpa_pid = -1;
	p2p_ready = 0;
}

static int ev_field(const char *ev, const char *key, char *out, size_t cap)
{
	const char *p = strstr(ev, key);
	size_t kl = strlen(key);

	if (!p)
		return -1;
	p += kl;
	if (*p == '\'' || *p == '"') {
		char q = *p++;
		const char *e = strchr(p, q);

		if (!e)
			return -1;
		snprintf(out, cap, "%.*s", (int)(e - p), p);
	} else {
		size_t n = strcspn(p, " \r\n");

		snprintf(out, cap, "%.*s", (int)n, p);
	}
	return 0;
}

/* wpa_supplicant's P2P_PEER record of a peer into rep; 0 when it answered */
static int p2p_peer(const char *addr, char *rep, size_t cap)
{
	char cmd[64];

	snprintf(cmd, sizeof(cmd), "P2P_PEER %s", addr);
	return wpa_request(wpa_cmd_fd, cmd, rep, cap, 2000) > 0 ? 0 : -1;
}

/* WFD RTSP port of a peer from its WFD device information subelement */
static int peer_rtsp_port(const char *addr)
{
	char rep[4096], v[64];

	if (!p2p_peer(addr, rep, sizeof(rep)) && !ev_field(rep, "wfd_subelems=", v, sizeof(v)) &&
	    strlen(v) >= 14 && !strncmp(v, "000006", 6)) {
		unsigned port = 0;

		if (sscanf(v + 10, "%4x", &port) == 1 && port)
			return (int)port;
	}
	return WFD_PORT_DEFAULT;
}

/* ---- DHCP server for the group (we are its owner) ---- */
static int dhcp_fd = -1;
static uint8_t dhcp_mac[6];
static int dhcp_have_mac;

static void dhcp_stop(void)
{
	if (dhcp_fd >= 0)
		close(dhcp_fd);
	dhcp_fd = -1;
	dhcp_have_mac = 0;
}

static void dhcp_start(void)
{
	struct sockaddr_in a;
	int one = 1;

	dhcp_stop();
	dhcp_fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (dhcp_fd < 0)
		return;
	setsockopt(dhcp_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	setsockopt(dhcp_fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	setsockopt(dhcp_fd, SOL_SOCKET, SO_BINDTODEVICE, p2p_if, (socklen_t)strlen(p2p_if) + 1);
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(67);
	if (bind(dhcp_fd, (struct sockaddr *)&a, sizeof(a))) {
		mlog("dhcp: bind: %s", strerror(errno));
		dhcp_stop();
	}
}

static void source_has_ip(const char *ip);

static void dhcp_read(void)
{
	uint8_t m[1024], r[400];
	int n = (int)recv(dhcp_fd, m, sizeof(m), 0), i = 240, type = 0, k;
	struct sockaddr_in to;
	uint32_t yi = inet_addr(GO_LEASE), si = inet_addr(GO_IP), mask = inet_addr("255.255.255.0");

	if (n < 240 || m[0] != 1 || m[236] != 99 || m[237] != 130 || m[238] != 83 || m[239] != 99)
		return;
	while (i + 1 < n && m[i] != 255) {
		if (m[i] == 0) { i++; continue; }
		if (m[i] == 53 && i + 2 < n)
			type = m[i + 2];
		i += 2 + m[i + 1];
	}
	if (type != 1 && type != 3)
		return;
	if (dhcp_have_mac && memcmp(dhcp_mac, m + 28, 6))
		return;				/* one source per group */
	memcpy(dhcp_mac, m + 28, 6);
	dhcp_have_mac = 1;
	memset(r, 0, sizeof(r));
	r[0] = 2; r[1] = 1; r[2] = 6;
	memcpy(r + 4, m + 4, 4);		/* xid */
	memcpy(r + 10, m + 10, 2);		/* flags */
	memcpy(r + 16, &yi, 4);
	memcpy(r + 20, &si, 4);
	memcpy(r + 28, m + 28, 16);
	r[236] = 99; r[237] = 130; r[238] = 83; r[239] = 99;
	k = 240;
	r[k++] = 53; r[k++] = 1; r[k++] = type == 1 ? 2 : 5;	/* OFFER / ACK */
	r[k++] = 54; r[k++] = 4; memcpy(r + k, &si, 4); k += 4;
	r[k++] = 51; r[k++] = 4; r[k++] = 0; r[k++] = 0; r[k++] = 0x0e; r[k++] = 0x10;	/* 3600 s */
	r[k++] = 1; r[k++] = 4; memcpy(r + k, &mask, 4); k += 4;
	r[k++] = 255;
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port = htons(68);
	to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
	sendto(dhcp_fd, r, (size_t)(k < 300 ? 300 : k), 0, (struct sockaddr *)&to, sizeof(to));
	mlog("dhcp: %s %s", type == 1 ? "offer" : "ack", GO_LEASE);
	if (type == 3)
		source_has_ip(GO_LEASE);
}

static void source_has_ip(const char *ip)
{
	if (state != ST_FORMING || rq.kind != 1)
		return;
	snprintf(rq.ip, sizeof(rq.ip), "%s", ip);
	mlog("p2p: source at %s, RTSP port %d", rq.ip, rq.port);
	rtsp_start();
}

static void p2p_event(void)
{
	char ev[4096], v[128], addr[18];
	ssize_t n = recv(wpa_ev_fd, ev, sizeof(ev) - 1, 0);
	const char *e, *level_end;

	if (n <= 0)
		return;
	ev[n] = 0;
	level_end = ev[0] == '<' ? strchr(ev, '>') : NULL;	/* "<3>P2P-..." */
	e = level_end ? level_end + 1 : ev;
	if (verbose)
		mlog("p2p event: %s", e);
	addr[0] = 0;
	if (!strncmp(e, "P2P-PROV-DISC-PBC-REQ ", 22) || !strncmp(e, "P2P-GO-NEG-REQUEST ", 19) ||
	    !strncmp(e, "P2P-PROV-DISC-SHOW-PIN ", 23)) {
		int show_pin = !strncmp(e, "P2P-PROV-DISC-SHOW-PIN ", 23);
		const char *args = strchr(e, ' ') + 1;	/* each matched prefix ends with a space */

		sscanf(args, "%17s", addr);
		if (ev_field(e, "p2p_dev_addr=", v, sizeof(v)) == 0)
			snprintf(addr, sizeof(addr), "%.*s", (int)sizeof(addr) - 1, v);
		if (state == ST_ASK && rq.kind == 1 && !strcasecmp(rq.p2p_addr, addr))
			return;			/* repeated request while the question is on screen */
		if (state == ST_FORMING && rq.kind == 1 && !strcasecmp(rq.p2p_addr, addr)) {
			/* accepted peer asks again: answer with our connect (the source retries) */
			if (!strncmp(e, "P2P-GO-NEG-REQUEST", 18))
				p2p_connect();
			return;
		}
		if (state != ST_IDLE) {
			mlog("p2p: request from %s while busy: rejected", addr);
			p2p_cmd("P2P_REJECT %s", addr);
			return;
		}
		memset(&rq, 0, sizeof(rq));
		snprintf(rq.p2p_addr, sizeof(rq.p2p_addr), "%s", addr);
		if (ev_field(e, "name=", v, sizeof(v)) == 0)
			snprintf(rq.name, sizeof(rq.name), "%.*s", (int)sizeof(rq.name) - 1, v);
		else {
			char rep[4096];
			const char *dn;

			/* P2P_PEER has one key=value per line; a device name may contain spaces */
			if (!p2p_peer(addr, rep, sizeof(rep)) && (dn = strstr(rep, "\ndevice_name=")))
				snprintf(rq.name, sizeof(rq.name), "%.*s", (int)strcspn(dn + 13, "\r\n"), dn + 13);
		}
		if (!rq.name[0])
			snprintf(rq.name, sizeof(rq.name), "%s", addr);
		if (show_pin)
			sscanf(args, "%*s %11s", rq.pin);	/* "<addr> <pin> ..." */
		rq.port = peer_rtsp_port(addr);
		mlog("p2p: %s from '%s' %s", show_pin ? "PIN request" : "connection request", rq.name, addr);
		ask(1);
	} else if (!strncmp(e, "P2P-GO-NEG-SUCCESS", 18)) {
		ev_field(e, "role=", v, sizeof(v));
		p2p_go = !strcmp(v, "GO");
		mlog("p2p: negotiation done, we are %s", p2p_go ? "group owner" : "client");
	} else if (!strncmp(e, "P2P-GROUP-STARTED", 17)) {
		char role[16] = "", ip[46];

		sscanf(e, "P2P-GROUP-STARTED %*s %15s", role);
		p2p_go = !strcmp(role, "GO");
		mlog("p2p: group started (%s): %s", role, e);
		if (p2p_go) {
			char cmd[128];

			snprintf(cmd, sizeof(cmd), "ip addr flush dev %s; ip addr add " GO_IP "/24 dev %s", p2p_if, p2p_if);
			if (system(cmd))
				mlog("p2p: setting " GO_IP " failed");
			dhcp_start();
		} else if (!ev_field(e, "go_ip_addr=", ip, sizeof(ip)) && !ev_field(e, " ip_addr=", v, sizeof(v))) {
			char cmd[256], mask[32] = "255.255.255.0";

			ev_field(e, "ip_mask=", mask, sizeof(mask));
			snprintf(cmd, sizeof(cmd), "ip addr flush dev %s; ip addr add %s/%s dev %s", p2p_if, v, mask, p2p_if);
			if (system(cmd))
				mlog("p2p: address setup failed");
			source_has_ip(ip);
		} else {
			/* client without an address from the owner: DHCP; the owner's address is the source */
			char cmd[256];
			FILE *f;

			f = fopen(RUN_DIR "/udhcpc.sh", "w");
			if (f) {
				fprintf(f, "#!/bin/sh\n[ \"$1\" = bound ] || exit 0\nip addr flush dev $interface\n"
					"ip addr add $ip/${mask:-24} dev $interface\necho ${serverid:-$router} > " RUN_DIR "/go_ip\n");
				fclose(f);
				chmod(RUN_DIR "/udhcpc.sh", 0700);
			}
			unlink(RUN_DIR "/go_ip");
			snprintf(cmd, sizeof(cmd), "udhcpc -i %s -n -q -t 8 -T 1 -s " RUN_DIR "/udhcpc.sh >/dev/null 2>&1 &", p2p_if);
			if (system(cmd))
				mlog("p2p: udhcpc failed");
		}
	} else if (!strncmp(e, "AP-STA-CONNECTED", 16)) {
		sscanf(e, "AP-STA-CONNECTED %17s", go_iface_addr);
		if (!ev_field(e, "ip_addr=", v, sizeof(v)))
			source_has_ip(v);	/* address handed out in the EAPOL handshake */
	} else if (!strncmp(e, "AP-STA-DISCONNECTED", 19) || !strncmp(e, "P2P-GROUP-REMOVED", 17)) {
		if (state != ST_IDLE && rq.kind == 1)
			session_end("Wi-Fi Direct link gone");
	} else if (!strncmp(e, "P2P-GO-NEG-FAILURE", 18) || !strncmp(e, "P2P-GROUP-FORMATION-FAILURE", 27) ||
		   !strncmp(e, "WPS-TIMEOUT", 11)) {
		if (state == ST_FORMING && rq.kind == 1)
			session_end("Wi-Fi Direct connection failed");
	} else if (!strncmp(e, "P2P-INVITATION-RECEIVED", 23)) {
		mlog("p2p: invitation (persistent group) ignored: %s", e);
	}
}

/* ---------------------------------------------------------------- session flow ---- */
static void ask(int kind)
{
	rq.kind = kind;
	rq.t0 = mc_now_ms();
	state = ST_ASK;
	write_status();
	if (opt_auto_accept && !rq.pin[0]) {
		mlog("auto-accept (test option)");
		accept_request();
		return;
	}
	ui_ask();
	if (kind == 1 && rq.pin[0]) {	/* only someone who can read the screen can finish this */
		state = ST_FORMING;
		p2p_cmd("P2P_EXT_LISTEN");
		p2p_connect();
		write_status();
	}
}

static int p2p_connect(void)
{
	char fq[24] = "";

	if (go_freq)
		snprintf(fq, sizeof(fq), " freq=%d", go_freq);
	return p2p_cmd("P2P_CONNECT %s %s%s go_intent=%d%s", rq.p2p_addr, rq.pin[0] ? rq.pin : "pbc",
		       rq.pin[0] ? " display" : "", go_freq ? 15 : 0, fq);
}

static void accept_request(void)
{
	mlog("accepted '%s'", rq.name);
	if (rq.kind == 1) {
		state = ST_FORMING;
		rq.t0 = mc_now_ms();
		ui_message(LX("mc.connecting.title"), rq.name);
		p2p_cmd("P2P_EXT_LISTEN");
		if (p2p_connect())
			mlog("p2p: connect command failed (the source will retry)");
		write_status();
	} else {
		if (p2p_ready) {
			/* Stop off-channel P2P listen (250 ms every 1.5 s) so wlan0 does not black out mid-stream. */
			p2p_cmd("P2P_EXT_LISTEN");
			p2p_cmd("P2P_STOP_FIND");
		}
		rtsp_start();
	}
}

static void reject_request(void)
{
	mlog("denied '%s'", rq.name);
	if (rq.kind == 1)
		p2p_cmd("P2P_REJECT %s", rq.p2p_addr);
	if (rq.kind == 2) {
		mice_close();
		if (p2p_ready)
			p2p_listen();
	}
	state = ST_IDLE;
	memset(&rq, 0, sizeof(rq));
	ui_idle();
	write_status();
}

static void session_end(const char *why)
{
	int was = state;

	mlog("session end: %s", why);
	if (rt.fd >= 0 && !rt.teardown_at && rt.session[0] && was == ST_PLAYING && strstr(why, "BACK"))
		rtsp_request("TEARDOWN", rt.url, NULL, NULL, NULL);
	rtsp_close();
	media_end();
	if (rq.kind == 2) {
		mice_close();
		if (p2p_ready)
			p2p_listen();
	}
	if (rq.kind == 1 && p2p_ready) {
		dhcp_stop();
		p2p_cmd("P2P_GROUP_REMOVE %s", p2p_if);
		p2p_listen();
	}
	state = ST_IDLE;
	memset(&rq, 0, sizeof(rq));
	ui_idle();
	if (was == ST_PLAYING && ui_ok) {
		ui_message(LX("mc.ended.title"), LX("mc.ended.who"));
		toast_until = mc_now_ms() + 3000;
	}
	write_status();
}

static void stop_casting(void)
{
	if (rt.fd >= 0 && rt.session[0]) {
		rtsp_request("TEARDOWN", rt.url, NULL, NULL, &rt.c_teardown);
		rt.teardown_at = mc_now_ms();	/* session_end once the source answers, or after 1.5 s */
		if (ui_ok)
			ui_message(LX("mc.stopping.title"), NULL);
	} else {
		session_end("BACK");
	}
}

/* ---------------------------------------------------------------- main ---- */
/* first signal: orderly exit; if that takes longer than 4 s, leave at once */
static void on_alarm(int s)
{
	(void)s;
	_exit(3);
}
static volatile sig_atomic_t sig_allow, sig_deny;
static void on_signal(int s) { (void)s; if (!quit) alarm(4); quit = 1; }
static void on_usr1(int s) { (void)s; sig_allow = 1; }
static void on_usr2(int s) { (void)s; sig_deny = 1; }

static void usage(void)
{
	fprintf(stderr,
		"usage: luxmiracast [options]\n"
		"  --name NAME        device name (default \"VF320 LuxMIPS\")\n"
		"  --p2p              Wi-Fi Direct discovery (default; starts wpa_supplicant on p2p0)\n"
		"  --no-p2p           no Wi-Fi Direct (network casting and --connect only)\n"
		"  --no-mice          no network casting (mDNS _display._tcp + TCP 7250)\n"
		"  --connect IP[:P]   connect to a WFD source's RTSP server directly (test)\n"
		"  --auto-accept      do not ask on the screen (tests only)\n"
		"  --native MODE      720p60 (default) or 720p30\n"
		"  --no-sound         decode audio but do not play it\n"
		"  --video-only       skip audio packets and show the picture only\n"
		"  --volume N         vf-play volume 0..100 (default: system volume)\n"
		"  --rtp-port N       (default 1028)\n"
		"  --no-early-au      wait for the next frame's start before decoding a frame\n"
		"  --no-ui            no screen text (fb0 / tty1 untouched)\n"
		"  --log-frames       per-frame timing on stderr\n"
		"  -v                 log RTSP and P2P traffic\n");
	exit(2);
}

static void parse_args(int argc, char **argv)
{
	int i;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!strcmp(a, "--name") && i + 1 < argc) snprintf(dev_name, sizeof(dev_name), "%s", argv[++i]);
		else if (!strcmp(a, "--p2p")) opt_p2p = 1;
		else if (!strcmp(a, "--no-p2p")) opt_p2p = 0;
		else if (!strcmp(a, "--no-mice")) opt_mice = 0;
		else if (!strcmp(a, "--connect") && i + 1 < argc) snprintf(opt_connect, sizeof(opt_connect), "%s", argv[++i]);
		else if (!strcmp(a, "--auto-accept")) opt_auto_accept = 1;
		else if (!strcmp(a, "--native") && i + 1 < argc) {
			a = argv[++i];
			native_mode = !strcmp(a, "720p30") ? 5 : 6;
		}
		else if (!strcmp(a, "--no-sound")) mcfg.sound = 0;
		else if (!strcmp(a, "--video-only")) mcfg.video_only = 1, mcfg.sound = 0;
		else if (!strcmp(a, "--volume") && i + 1 < argc) mcfg.volume = atoi(argv[++i]);
		else if (!strcmp(a, "--rtp-port") && i + 1 < argc) mcfg.rtp_port = atoi(argv[++i]);
		else if (!strcmp(a, "--no-early-au")) mcfg.early_au = 0;
		else if (!strcmp(a, "--no-ui")) opt_ui = 0;
		else if (!strcmp(a, "--log-frames")) mcfg.log_frames = 1;
		else if (!strcmp(a, "-v")) verbose = 1;
		else usage();
	}
}

/* remote and keyboards; not grabbed (volume stays with luxvol) */
static int open_inputs(int *inputs, int max)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	int n = 0;

	while (d && (de = readdir(d)) && n < max) {
		char path[300];

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		if ((inputs[n] = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
			continue;
		if (luxpad_is_motion_sensor(inputs[n]))
			close(inputs[n]);	/* a controller's accelerometer: a flood of events for nobody */
		else
			n++;
	}
	if (d)
		closedir(d);
	return n;
}

/* OK accepts the request on the screen; BACK denies it, stops casting, or leaves when idle */
static void read_keys(int fd)
{
	struct input_event ev;

	while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
		int ok = ev.code == KEY_OK || ev.code == KEY_ENTER || ev.code == KEY_SELECT;
		int back = ev.code == KEY_BACK || ev.code == KEY_ESC || ev.code == KEY_EXIT;

		if (ev.type != EV_KEY)
			continue;
		if (ev.value != 1)
			continue;
		if (state == ST_ASK) {
			if (ok && !rq.pin[0])
				accept_request();
			else if (back)
				reject_request();
		} else if (state == ST_IDLE && back) {
			quit = 1;
		} else if ((state == ST_FORMING || state == ST_RTSP) && back) {
			session_end("BACK");
		} else if (state == ST_PLAYING && back) {
			stop_casting();
		}
	}
}

/* the RTSP socket: writable once a connect attempt finished, then readable */
static void rtsp_ready(int64_t now)
{
	if (rt.connecting) {
		int err = 0;
		socklen_t el = sizeof(err);

		getsockopt(rt.fd, SOL_SOCKET, SO_ERROR, &err, &el);
		if (err) {
			close(rt.fd);
			rt.fd = -1;	/* retried by check_timeouts() */
		} else {
			rt.connecting = 0;
			rt.last_rx = now;
			mlog("RTSP connected");
		}
	} else {
		rtsp_read();
	}
}

/* Wi-Fi Direct client: the udhcpc script leaves the group owner's address (the source) in go_ip */
static void take_go_ip(void)
{
	char ip[46] = "";
	FILE *f = fopen(RUN_DIR "/go_ip", "r");

	if (f) {
		if (fscanf(f, "%45s", ip) != 1)
			ip[0] = 0;
		fclose(f);
	}
	unlink(RUN_DIR "/go_ip");
	if (ip[0])
		source_has_ip(ip);
}

static void check_timeouts(int64_t now)
{
	if (state == ST_ASK && now - rq.t0 > ASK_TIMEOUT_MS)
		reject_request();
	if (state == ST_FORMING && now - rq.t0 > 40000)
		session_end("Wi-Fi Direct connection timed out");
	if (state == ST_FORMING && rq.kind == 1 && !p2p_go && !access(RUN_DIR "/go_ip", R_OK))
		take_go_ip();
	if (state == ST_RTSP && rt.fd < 0 && now - rt.t_retry > 500) {
		if (now - rt.t_connect > 15000)
			session_end("source's RTSP server not reachable");
		else
			rtsp_connect_try();
	}
	if (rt.teardown_at && now - rt.teardown_at > 1500)
		session_end("teardown (no answer)");
	if ((state == ST_RTSP || state == ST_PLAYING) && rt.fd >= 0 && !rt.connecting &&
	    now - rt.last_rx > (int64_t)(rt.timeout_s + 15) * 1000)
		session_end("source silent (RTSP keep-alive missing)");
	if (state == ST_PLAYING) {
		struct mc_media_stats s;

		mc_media_get_stats(&s);
		if (s.last_rx_ms && now - s.last_rx_ms > 15000)
			session_end("no video for 15 s");
	}
}

/* SIGUSR1 / SIGUSR2 from the menu (the phone remote): allow / deny or stop */
static void menu_signals(void)
{
	if (sig_allow) {
		sig_allow = 0;
		if (state == ST_ASK)
			accept_request();
	}
	if (sig_deny) {
		sig_deny = 0;
		if (state == ST_ASK)
			reject_request();
		else if (state == ST_PLAYING)
			stop_casting();
		else if (state == ST_FORMING || state == ST_RTSP)
			session_end("cancelled");
	}
}

/* end of a toast; once a second: status file, stats log, P2P listen and mDNS refresh */
static void housekeeping(int64_t now)
{
	static int64_t last_status;

	if (toast_until && now > toast_until) {
		toast_until = 0;
		if (state == ST_PLAYING && ui_ok)
			lxui_info(NULL, -1);
		else if (state == ST_IDLE)
			ui_idle();
	}
	if (now - last_status >= 1000) {
		last_status = now;
		write_status();
		if (state == ST_PLAYING && verbose) {
			struct mc_media_stats s;

			mc_media_get_stats(&s);
			mlog("stats: %ux%u %u.%u fps, latency avg %u ms max %u ms, frames %u dropped %u lost %u, audio %s %u",
			     s.width, s.height, s.fps_x10 / 10, s.fps_x10 % 10, s.lat_us_avg / 1000, s.lat_us_max / 1000,
			     s.frames, s.dropped, s.lost_packets, s.audio, s.audio_pes);
		}
		if (p2p_ready && state == ST_IDLE && now - p2p_listen_at > 120000)
			p2p_listen();		/* listen state can lapse after failed attempts */
		if (mdns_fd >= 0 && now % 60000 < 1000)
			mdns_announce(0);
	}
}

/* --connect IP[:PORT]: as if that source had asked */
static void connect_direct(void)
{
	char *c;

	memset(&rq, 0, sizeof(rq));
	snprintf(rq.ip, sizeof(rq.ip), "%.*s", (int)sizeof(rq.ip) - 1, opt_connect);
	rq.port = WFD_PORT_DEFAULT;
	if ((c = strchr(rq.ip, ':'))) {
		*c = 0;
		rq.port = atoi(c + 1);
	}
	snprintf(rq.name, sizeof(rq.name), "%s", rq.ip);
	ask(3);
}

int main(int argc, char **argv)
{
	int inputs[8], ninputs;

	parse_args(argc, argv);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGUSR1, on_usr1);
	signal(SIGUSR2, on_usr2);
	signal(SIGALRM, on_alarm);
	mkdir(RUN_DIR, 0700);
#ifndef MC_HOST
	/* LuxCast and Miracast use the same physical decoder and scanout buffers. */
	int receiver_lock = open("/run/lxrx.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (receiver_lock < 0 || flock(receiver_lock, LOCK_EX | LOCK_NB)) {
		perror("luxmiracast: receiver lock");
		return 1;
	}
#endif
	if (mc_media_init()) {
		perror("luxmiracast: /dev/mem");
		return 1;
	}
	gethostname(host_label, sizeof(host_label) - 1);
	if (!host_label[0])
		strcpy(host_label, "luxmips");
	iface_mac(p2p_if, p2p_mac);
	ninputs = opt_ui ? open_inputs(inputs, 8) : 0;

	if (opt_mice) {
		mice_lfd = tcp_listen(MICE_PORT);
		if (mice_lfd < 0) {
			perror("luxmiracast: listen on TCP 7250");
			if (!opt_connect[0] && !opt_p2p)
				return 1;
			opt_mice = 0;
		} else {
			mdns_fd = mdns_open();
			if (mdns_fd < 0)
				mlog("mDNS unavailable; network casting requires the projector address");
		}
		mdns_announce(0);
	}
	ui_open();
	if (opt_p2p && p2p_start()) {
		mlog("Wi-Fi Direct unavailable");
		p2p_stop();
		opt_p2p = 0;
	}
	ui_idle();
	write_status();
	mlog("ready: '%s' (Wi-Fi Direct %s, network casting %s)", dev_name, opt_p2p ? "on" : "off", opt_mice ? "on" : "off");
	if (opt_connect[0])
		connect_direct();

	while (!quit) {
		struct pollfd p[20];
		int np = 0, k, t_ms = 100;
		int64_t now;

		for (k = 0; k < ninputs; k++)
			p[np++] = (struct pollfd){ inputs[k], POLLIN, 0 };
#define ADD(fd, ev) do { if ((fd) >= 0) p[np++] = (struct pollfd){ (fd), (ev), 0 }; } while (0)
		ADD(mice_lfd, POLLIN);
		ADD(mice_fd, POLLIN);
		ADD(mdns_fd, POLLIN);
		ADD(wpa_ev_fd, POLLIN);
		ADD(dhcp_fd, POLLIN);
		ADD(rtcp_fd, POLLIN);
		ADD(mc_media_wake_fd(), POLLIN);
		ADD(rt.fd, rt.connecting ? POLLOUT : POLLIN);
#undef ADD
		if (poll(p, (nfds_t)np, t_ms) < 0 && errno != EINTR)
			break;
		now = mc_now_ms();
		for (k = 0; k < np; k++) {
			int fd = p[k].fd;

			if (!p[k].revents)
				continue;
			if (k < ninputs) {
				read_keys(fd);
			} else if (fd == mice_lfd) {
				mice_accept();
			} else if (fd == mice_fd) {
				mice_read();
			} else if (fd == mdns_fd) {
				mdns_read();
			} else if (fd == wpa_ev_fd) {
				p2p_event();
			} else if (fd == dhcp_fd) {
				dhcp_read();
			} else if (fd == rtcp_fd) {
				char b[1500];

				while (recv(rtcp_fd, b, sizeof(b), 0) > 0)
					;
			} else if (fd == mc_media_wake_fd()) {
				if (mc_media_take_idr_request() && rt.fd >= 0 && state == ST_PLAYING) {
					mlog("IDR request");
					rtsp_request("SET_PARAMETER", rt.url, NULL, "wfd_idr_request\r\n", NULL);
				}
			} else if (fd == rt.fd) {
				rtsp_ready(now);
			}
		}
		check_timeouts(now);
		menu_signals();
		housekeeping(now);
	}
	if (state != ST_IDLE)
		session_end("exit");
	/* The screen goes back first: LuxMenu sends SIGKILL 2 s after SIGTERM, and stopping the
	 * Wi-Fi Direct supplicant below can take that long; killed before ui_close() we left our
	 * VT in front and the picture black. */
	ui_close();
	if (opt_mice)
		mdns_announce(1);
	if (p2p_ready || wpa_pid > 0)
		p2p_stop();
	unlink(STATUS_FILE);
	mlog("bye");
	return 0;
}

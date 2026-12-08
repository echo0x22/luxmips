/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcastd children: one LXC2 cast connection (handshake, pairing, encrypted stream into lxrx)
 * or one HTTP request of the phone-browser page (which may turn into a ScreenStream MJPEG pull).
 * Protocol: lxproto.h; daemon messages: luxcastd.h. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "luxcastd.h"
#include "lxcrypto.h"
#include "lxmedia.h"
#include "lxproto.h"
#include "lxrx.h"
#include "lxscreen.h"
#include "lxscreenstream44.h"
#include "lxui.h"

#include "../luxpadmap.h"

static volatile sig_atomic_t term;
static void on_term(int s) { (void)s; term = 1; }

static int64_t now_us(void) { return lxrx_now_us(); }
static void be32w(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void be64w(uint8_t *p, uint64_t v) { be32w(p, (uint32_t)(v >> 32)); be32w(p + 4, (uint32_t)v); }
static unsigned be16r(const uint8_t *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t be32r(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t be64r(const uint8_t *p) { return (uint64_t)be32r(p) << 32 | be32r(p + 4); }

/* ---------------------------------------------------------------- socket helpers */
static int read_to(int fd, void *pv, size_t n, int timeout_ms)
{
	uint8_t *p = pv;
	size_t got = 0;
	int64_t end = now_us() + (int64_t)timeout_ms * 1000;

	while (got < n) {
		struct pollfd pf = { fd, POLLIN, 0 };
		int64_t left = (end - now_us()) / 1000;
		ssize_t r;

		if (term || left <= 0)
			return -1;
		if (poll(&pf, 1, left > 200 ? 200 : (int)left) <= 0)
			continue;
		r = read(fd, p + got, n - got);
		if (r < 0 && (errno == EINTR || errno == EAGAIN))
			continue;
		if (r <= 0)
			return -1;
		got += (size_t)r;
	}
	return 0;
}

static int write_all(int fd, const void *pv, size_t n)
{
	const uint8_t *p = pv;

	while (n) {
		ssize_t w = send(fd, p, n, MSG_NOSIGNAL);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return -1;
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

/* ---------------------------------------------------------------- encrypted channel */
struct chan {
	int fd;
	uint8_t ktx[32], krx[32];
	uint64_t ntx, nrx;
	pthread_mutex_t mu;
	uint8_t *buf;
	size_t cap;
};

static void nonce12(uint8_t n[12], uint64_t ctr) { memset(n, 0, 4); be64w(n + 4, ctr); }

static int chan_send(struct chan *c, uint8_t type, const void *a, size_t an, const void *b, size_t bn)
{
	uint8_t stack[256], *m, nonce[12];
	size_t len = 1 + an + bn;
	int rc;

	m = 4 + len + 16 <= sizeof(stack) ? stack : malloc(4 + len + 16);
	if (!m)
		return -1;
	pthread_mutex_lock(&c->mu);
	be32w(m, (uint32_t)(len + 16));
	m[4] = type;
	if (an)
		memcpy(m + 5, a, an);
	if (bn)
		memcpy(m + 5 + an, b, bn);
	nonce12(nonce, c->ntx++);
	lx_aead_seal(c->ktx, nonce, m, 4, m + 4, len, m + 4);
	rc = write_all(c->fd, m, 4 + len + 16);
	pthread_mutex_unlock(&c->mu);
	if (m != stack)
		free(m);
	return rc;
}

/* 1 = a record (type, payload in c->buf + 1, *n bytes), 0 = nothing within wait_ms, -1 = closed/bad */
static int chan_recv(struct chan *c, uint8_t *type, size_t *n, int wait_ms)
{
	struct pollfd pf = { c->fd, POLLIN, 0 };
	uint8_t hdr[4], nonce[12];
	uint32_t len;

	if (poll(&pf, 1, wait_ms) <= 0)
		return 0;
	if (read_to(c->fd, hdr, 4, 10000))
		return fprintf(stderr, "luxcastd: connection: closed or 10 s silent mid-record (%s)\n", strerror(errno)), -1;
	len = be32r(hdr);
	if (len < 17 || len > LXC2_MAX_RECORD + 64)
		return fprintf(stderr, "luxcastd: connection: bad record length %u\n", len), -1;
	if (len > c->cap) {
		uint8_t *nb = realloc(c->buf, len);

		if (!nb)
			return -1;
		c->buf = nb;
		c->cap = len;
	}
	if (read_to(c->fd, c->buf, len, 10000))
		return fprintf(stderr, "luxcastd: connection: record of %u bytes cut short (%s)\n", len, strerror(errno)), -1;
	nonce12(nonce, c->nrx++);
	if (lx_aead_open(c->krx, nonce, hdr, 4, c->buf, len - 16, c->buf))
		return fprintf(stderr, "luxcastd: connection: record %llu failed authentication\n", (unsigned long long)c->nrx - 1), -1;
	*type = c->buf[0];
	*n = len - 17;
	return 1;
}

/* ---------------------------------------------------------------- MACs and keys */
static void hmac_parts(uint8_t out[32], const uint8_t *key, size_t klen, const char *label, ...)
{
	struct lx_hmac h;
	va_list ap;
	const uint8_t *p;

	lx_hmac_init(&h, key, klen);
	lx_hmac_update(&h, label, strlen(label));
	va_start(ap, label);
	while ((p = va_arg(ap, const uint8_t *))) {	/* (pointer, length) pairs, NULL-terminated */
		size_t n = va_arg(ap, size_t);

		lx_hmac_update(&h, p, n);
	}
	va_end(ap);
	lx_hmac_final(&h, out);
}

static void session_keys(struct chan *c, const uint8_t K[32], const uint8_t cn[16], const uint8_t sn[16])
{
	hmac_parts(c->krx, K, 32, "LXC2 key c2s", cn, (size_t)16, sn, (size_t)16, NULL);
	hmac_parts(c->ktx, K, 32, "LXC2 key s2c", cn, (size_t)16, sn, (size_t)16, NULL);
	c->ntx = c->nrx = 0;
}

static int store_lookup(const uint8_t cid[16], uint8_t key[32], char *name, size_t nn)
{
	FILE *f = fopen(STORE_PATH, "r");
	char line[256], want[33];
	int found = 0;

	if (!f)
		return 0;
	hex(want, cid, 16);
	while (!found && fgets(line, sizeof(line), f)) {
		char c[40], k[80];
		long t;
		int off = 0;

		if (sscanf(line, "%39s %79s %ld %n", c, k, &t, &off) >= 3 && !strcmp(c, want) && !unhex(key, k, 32)) {
			snprintf(name, nn, "%s", line + off);
			name[strcspn(name, "\n")] = 0;
			found = 1;
		}
	}
	fclose(f);
	return found;
}

/* ---------------------------------------------------------------- remote (BACK) without lxrx */
static int keys_open(int *fds, int max)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	int n = 0;

	while (d && (de = readdir(d)) && n < max) {
		char path[300];

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		if ((fds[n] = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0)
			continue;
		if (luxpad_is_motion_sensor(fds[n]))
			close(fds[n]);		/* a controller's accelerometer: a flood of events for nobody */
		else
			n++;
	}
	if (d)
		closedir(d);
	return n;
}

static int keys_back(int *fds, int n)
{
	struct input_event ev;
	int i, back = 0;

	for (i = 0; i < n; i++)
		while (read(fds[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
			if (ev.type == EV_KEY && ev.value == 1 && (ev.code == KEY_BACK || ev.code == KEY_EXIT || ev.code == KEY_ESC))
				back = 1;
	return back;
}

static void keys_close(int *fds, int n) { while (n--) close(fds[n]); }

/* ---------------------------------------------------------------- the cast loop */
struct sess {
	struct chan ch;
	struct lxrx *rx;
	int ipc;
	volatile int stop_reason;	/* LXB_* */
	volatile int want_idr;
	char who[96];
	int pending_web_fd;	/* phone form waits for the first displayed picture */
	int64_t first_frame_deadline;
};

static void on_rx_event(void *arg, const struct lxrx_event *e)
{
	struct sess *s = arg;
	uint8_t b[16];

	if (e->type == LXRX_EV_SHOWN && s->ch.fd >= 0) {
		be64w(b, (uint64_t)e->pts_us);
		be64w(b + 8, (uint64_t)e->t_us);
		chan_send(&s->ch, LXM_SHOWN, b, 16, NULL, 0);
	} else if (e->type == LXRX_EV_DECODE_ERROR) {
		s->want_idr = 1;
	} else if (e->type == LXRX_EV_KEY && e->key == KEY_STOP) {
		s->stop_reason = LXB_STOPPED;
	}
}

static int ipc_stop_pending(int ipc)
{
	char m[64];

	return ipc_recv(ipc, m, sizeof(m), 0) != 0;	/* "stop", or the daemon went away */
}

static void stats_text(struct sess *s, char *o, size_t n, uint64_t rx_bytes, int64_t t0)
{
	struct lxrx_stats st;
	int64_t el = now_us() - t0;

	lxrx_stats(s->rx, &st);
	snprintf(o, n, "fps=%d.%d latency_ms=%d jitter_ms=%d kbps=%llu shown=%u dropped=%u errors=%u decode_us=%d video=%dx%d audio_ms=%d audio_late=%u audio_cpu=%s audio_dec_us=%d",
		 st.fps_x10 / 10, st.fps_x10 % 10, st.latency_ms, st.jitter_ms,
		 (unsigned long long)(el > 0 ? rx_bytes * 8000 / (uint64_t)el : 0), st.v_shown, st.v_dropped, st.v_errors,
		 st.decode_us, st.width, st.height, st.audio_queue_ms, st.a_late, st.audio_scpu ? "second" : "main", st.audio_dec_us);
}

static int start_rx(struct sess *s)
{
	struct lxrx_opts o;
	char m[128];

	if (ipc_send(s->ipc, "start %s", s->who) || ipc_recv(s->ipc, m, sizeof(m), 8000) <= 0 || strncmp(m, "go", 2))
		return -1;
	lxrx_opts_default(&o);
	o.latency_ms = CONF.latency_ms;
	o.sync = CONF.sync;
	o.audio_offset_ms = CONF.audio_offset_ms;
	o.event = on_rx_event;
	o.event_arg = s;
	/* who is "KIND IP NAME" (every caller writes both spaces): the log label is NAME */
	o.label = strchr(s->who, ' ') ? strchr(strchr(s->who, ' ') + 1, ' ') + 1 : s->who;
	s->rx = lxrx_open(&o);
	if (!s->rx) {
		fprintf(stderr, "luxcastd: %s\n", lxrx_error);
		return -1;
	}
	return 0;
}

static void cast_loop(struct sess *s)
{
	uint64_t rx_bytes = 0;
	int64_t t0 = now_us(), last_stats = t0, last_rx = t0, last_idr = 0;
	uint8_t type;
	size_t n;

	while (!term && !s->stop_reason) {
		int rc = chan_recv(&s->ch, &type, &n, 100);
		int64_t now = now_us();
		const uint8_t *p = s->ch.buf + 1;

		if (rc < 0)
			break;
		if (ipc_stop_pending(s->ipc)) {
			s->stop_reason = LXB_TAKEN;
			break;
		}
		if (s->want_idr && now - last_idr > 500000) {	/* at most two IDR requests a second */
			s->want_idr = 0;
			last_idr = now;
			chan_send(&s->ch, LXM_IDR, NULL, 0, NULL, 0);
		}
		if (now - last_stats >= 1000000) {
			char t[300];

			stats_text(s, t, sizeof(t), rx_bytes, t0);
			ipc_send(s->ipc, "stats %s", t);
			chan_send(&s->ch, LXM_STATS, t, strlen(t), NULL, 0);
			last_stats = now;
		}
		if (!rc) {
			if (now - last_rx > 10000000) {	/* the sender pings every second */
				fprintf(stderr, "luxcastd: connection: nothing for 10 s\n");
				break;
			}
			continue;
		}
		last_rx = now;
		rx_bytes += n + 21;		/* + length (4), type (1) and tag (16) */
		switch (type) {
		case LXM_VCONF:
			if (n >= 7 && lxrx_video_start(s->rx, p[0], (int)be16r(p + 1), (int)be16r(p + 3)))
				fprintf(stderr, "luxcastd: video: %s\n", lxrx_error);
			break;
		case LXM_VFRAME:
			if (n > 13) {
				uint8_t ack[16];
				int64_t arr = now;
				struct lxrx_stats st;

				if (lxrx_video_frame(s->rx, p + 13, n - 13, (int64_t)be64r(p + 4), arr) < 0 && lxrx_error[0])
					fprintf(stderr, "luxcastd: %s\n", lxrx_error), lxrx_error[0] = 0;
				lxrx_stats(s->rx, &st);
				memcpy(ack, p, 4);
				be64w(ack + 4, (uint64_t)arr);
				be32w(ack + 12, (uint32_t)st.decode_us);
				chan_send(&s->ch, LXM_ACK, ack, 16, NULL, 0);
			}
			break;
		case LXM_ACONF:
			if (n >= 7 && n >= 7u + p[6] &&
			    lxrx_audio_start(s->rx, p[0], (int)be32r(p + 1), p[5], p + 7, p[6]))
				fprintf(stderr, "luxcastd: audio: %s\n", lxrx_error);
			break;
		case LXM_AFRAME:
			if (n > 8)
				lxrx_audio_frame(s->rx, p + 8, n - 8, (int64_t)be64r(p), now);
			break;
		case LXM_PING:
			if (n >= 8) {
				uint8_t b[16];

				memcpy(b, p, 8);
				be64w(b + 8, (uint64_t)now);
				chan_send(&s->ch, LXM_PONG, b, 16, NULL, 0);
			}
			break;
		case LXM_INFO:
			{
				char t[200];

				snprintf(t, sizeof(t), "%.*s", (int)(n < 199 ? n : 199), (const char *)p);
				lxrx_hud(s->rx, t);
			}
			break;
		case LXM_BYE:
			s->stop_reason = -1;
			break;
		}
	}
	if (s->stop_reason > 0) {
		uint8_t b = (uint8_t)s->stop_reason;

		chan_send(&s->ch, LXM_SBYE, &b, 1, NULL, 0);
	}
}

/* ---------------------------------------------------------------- LXC2 connection child */
static void send_status_hello(int fd, int status, const uint8_t sn[16])
{
	uint8_t m[128];
	size_t nl = strlen(CONF.name);

	memcpy(m, "LXS2", 4);
	m[4] = LXC2_VERSION;
	m[5] = (uint8_t)status;
	memcpy(m + 6, SID, 16);
	memcpy(m + 22, sn, 16);
	m[38] = (uint8_t)nl;
	memcpy(m + 39, CONF.name, nl);
	write_all(fd, m, 39 + nl);
}

static void pin_screen(const char *pin, const char *name, const char *ip, int left, int total)
{
	struct lxui_prompt p;
	char who[160];

	memset(&p, 0, sizeof(p));
	snprintf(who, sizeof(who), "%s  \xc2\xb7  %s", name, ip);
	p.caps = lxui_text("pair.caps");
	p.title = lxui_text("pair.title");
	p.who = who;
	p.code = pin;
	p.line1 = lxui_text("pair.line1");
	p.line2 = lxui_text("pair.line2");
	p.seconds_left = left;
	p.seconds_total = total;
	lxui_prompt(&p);
}

/* mask_x of lxproto.h: SHA-256(label | pin | cid | sid | cn | sn), top bit cleared */
static void pin_mask(uint8_t out[32], const char *label, const char *pin, size_t pl,
		     const uint8_t cid[16], const uint8_t cn[16], const uint8_t sn[16])
{
	struct lx_sha256 h;

	lx_sha256_init(&h);
	lx_sha256_update(&h, label, strlen(label)); lx_sha256_update(&h, pin, pl); lx_sha256_update(&h, cid, 16);
	lx_sha256_update(&h, SID, 16); lx_sha256_update(&h, cn, 16); lx_sha256_update(&h, sn, 16);
	lx_sha256_final(&h, out);
	out[31] &= 0x7f;
}

/* the EKE of lxproto.h; 0 = paired (K set), else an LXS_* status to send */
static int pair(int fd, int ipc, const char *ip, const char *name, const char *pin, int draw,
		const uint8_t cid[16], const uint8_t cn[16], const uint8_t sn[16], uint8_t K[32])
{
	uint8_t b[32], Xs[32], Xc[32], mc[32], ms[32], Z[32], conf[32], want[32];
	int keys[8], nk = draw ? keys_open(keys, 8) : 0, i, got = 0, total = 120;
	int64_t t0 = now_us(), drawn = -1;
	size_t pl = strlen(pin);

	pin_mask(mc, "LXC2 mask c", pin, pl, cid, cn, sn);
	pin_mask(ms, "LXC2 mask s", pin, pl, cid, cn, sn);
	/* wait for the client's masked key while the PIN is up (the user is typing) */
	while (!got) {
		struct pollfd pf = { fd, POLLIN, 0 };
		int left = total - (int)((now_us() - t0) / 1000000);

		if (term || left <= 0) {
			keys_close(keys, nk);
			return LXS_REFUSED;
		}
		if (draw && left != drawn) {
			pin_screen(pin, name, ip, left, total);
			drawn = left;
		}
		if (keys_back(keys, nk)) {
			ipc_send(ipc, "refused");
			keys_close(keys, nk);
			return LXS_REFUSED;
		}
		if (ipc_stop_pending(ipc)) {
			keys_close(keys, nk);
			return LXS_REFUSED;
		}
		if (poll(&pf, 1, 100) > 0) {
			if (read_to(fd, b, 32, 5000)) {
				keys_close(keys, nk);
				return -1;
			}
			got = 1;
		}
	}
	keys_close(keys, nk);
	for (i = 0; i < 32; i++)
		Xc[i] = b[i] ^ mc[i];
	if (lx_random(b, 32) || lx_x25519(Xs, b, NULL))
		return -1;
	for (i = 0; i < 32; i++)
		conf[i] = Xs[i] ^ ms[i];
	if (write_all(fd, conf, 32))
		return -1;
	if (lx_x25519(Z, b, Xc)) {			/* low-order key: a broken or hostile client */
		ipc_send(ipc, "pairfail");
		return LXS_PIN;
	}
	{
		uint8_t pinb[8];

		memcpy(pinb, pin, pl);
		hmac_parts(K, Z, 32, "LXC2 pair", cid, (size_t)16, SID, (size_t)16, cn, (size_t)16, sn, (size_t)16,
			   Xc, (size_t)32, Xs, (size_t)32, pinb, pl, NULL);
	}
	if (read_to(fd, conf, 32, 10000))
		return -1;
	hmac_parts(want, K, 32, "LXC2 confirm c", cn, (size_t)16, sn, (size_t)16, NULL);
	if (!lx_ct_equal(conf, want, 32)) {
		ipc_send(ipc, "pairfail");
		return LXS_PIN;
	}
	return 0;
}

void sess_lxc2(int fd, int ipc, const char *ip)
{
	uint8_t h[40], cid[16], cn[16], sn[16], K[32], mac[32], want[32], st;
	char name[256];			/* the hello may send 255 bytes; 64 are kept */
	char stored[80], reply[160], cidhex[33];
	struct sess s;
	int mode, kind;
	int one = 1;

	signal(SIGTERM, on_term);
	signal(SIGPIPE, SIG_IGN);
	lxs_fatal_handlers();
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	if (read_to(fd, h, 40, 10000) || memcmp(h, "LXC2", 4))
		_exit(1);
	if (read_to(fd, name, h[39], 5000))
		_exit(1);
	name[h[39] > 64 ? 64 : h[39]] = 0;
	for (char *c = name; *c; c++)		/* one line, no control characters */
		if ((unsigned char)*c < 32)
			*c = ' ';
	if (!name[0])
		snprintf(name, sizeof(name), "unnamed");
	mode = h[5];
	kind = h[6];
	memcpy(cid, h + 7, 16);
	memcpy(cn, h + 23, 16);
	lx_random(sn, 16);
	if (h[4] != LXC2_VERSION) {
		send_status_hello(fd, LXS_VERSION, sn);
		_exit(1);
	}
	hex(cidhex, cid, 16);
	if (ipc_send(ipc, "hello %s %s %s %d %s", mode ? "pair" : "session", ip, cidhex, kind, name) ||
	    ipc_recv(ipc, reply, sizeof(reply), 5000) <= 0) {
		send_status_hello(fd, LXS_BUSY, sn);
		_exit(1);
	}
	if (strncmp(reply, "ok", 2)) {
		int code = LXS_BUSY;

		sscanf(reply, "deny %d", &code);
		send_status_hello(fd, code, sn);
		_exit(1);
	}
	memset(&s, 0, sizeof(s));
	s.ch.fd = fd;
	s.ipc = ipc;
	pthread_mutex_init(&s.ch.mu, NULL);
	if (mode == 0) {
		if (!store_lookup(cid, K, stored, sizeof(stored))) {
			send_status_hello(fd, LXS_UNKNOWN, sn);
			_exit(1);
		}
		send_status_hello(fd, LXS_OK, sn);
		if (read_to(fd, mac, 32, 10000))
			_exit(1);
		hmac_parts(want, K, 32, "LXC2 auth c", cid, (size_t)16, SID, (size_t)16, cn, (size_t)16, sn, (size_t)16, NULL);
		if (!lx_ct_equal(mac, want, 32)) {
			st = LXS_AUTH;
			write_all(fd, &st, 1);
			ipc_send(ipc, "pairfail");
			_exit(1);
		}
		st = LXS_OK;
		hmac_parts(mac, K, 32, "LXC2 auth s", cid, (size_t)16, SID, (size_t)16, cn, (size_t)16, sn, (size_t)16, NULL);
		write_all(fd, &st, 1);
		write_all(fd, mac, 32);
	} else {
		char pin[16] = "";
		int draw = 0, rc;

		if (sscanf(reply, "ok %15s %d", pin, &draw) < 1 || strlen(pin) != 6) {
			send_status_hello(fd, LXS_BUSY, sn);
			_exit(1);
		}
		send_status_hello(fd, LXS_OK, sn);
		if (draw && lxs_take())
			draw = 0;
		rc = pair(fd, ipc, ip, name, pin, draw, cid, cn, sn, K);
		if (rc) {
			if (rc > 0) {
				st = (uint8_t)rc;
				write_all(fd, &st, 1);
			}
			lxs_release();
			_exit(1);
		}
		{
			char khex[65];

			hex(khex, K, 32);
			ipc_send(ipc, "paired %s %s %s", cidhex, khex, name);
		}
		st = LXS_OK;
		hmac_parts(mac, K, 32, "LXC2 confirm s", cn, (size_t)16, sn, (size_t)16, NULL);
		write_all(fd, &st, 1);
		write_all(fd, mac, 32);
	}
	session_keys(&s.ch, K, cn, sn);
	snprintf(s.who, sizeof(s.who), "%s %s %s", kind == 2 ? "phone" : kind == 1 ? "laptop" : "device", ip, name);
	if (start_rx(&s)) {
		uint8_t b = LXB_ERROR;
		char t[200];

		snprintf(t, sizeof(t), "error=%s", lxrx_error[0] ? lxrx_error : "projector busy");
		chan_send(&s.ch, LXM_STATS, t, strlen(t), NULL, 0);
		chan_send(&s.ch, LXM_SBYE, &b, 1, NULL, 0);
		lxs_release();
		_exit(1);
	}
	fprintf(stderr, "luxcastd: casting from %s\n", s.who);
	cast_loop(&s);
	lxrx_close(s.rx);
	fprintf(stderr, "luxcastd: cast from %s ended (%d)\n", s.who, s.stop_reason);
	_exit(0);
}

/* ---------------------------------------------------------------- phone browser page + ScreenStream */
static const char PAGE_HEAD[] =
	"<!doctype html><html lang=%s%s><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1,viewport-fit=cover'>"
	"<meta name=theme-color content='#0c0e10'><meta name=color-scheme content=dark>"
	"<title>%s · luxmips.local</title><style>"
	":root{color-scheme:dark;background:#0c0e10;color:#fff0da}"
	"*{box-sizing:border-box}body{background:radial-gradient(70%% 40%% at 50%% 0%%,rgba(255,96,84,.12),transparent 70%%),#0c0e10;"
	"color:#fff0da;font:16px/1.5 system-ui,-apple-system,sans-serif;margin:0 auto;padding:max(24px,env(safe-area-inset-top)) 20px max(24px,env(safe-area-inset-bottom));max-width:520px}"
	"h1{font-size:26px;font-weight:620;margin:8px 0 6px;text-wrap:balance}p{color:#beac94;text-wrap:pretty}.k{color:#ffd696}"
	"label{display:block;color:#beac94;font-size:14px;margin-top:12px}"
	"input[type=text],input[type=url],input:not([type=checkbox]):not([type=hidden]){font:18px/1.3 ui-monospace,monospace;padding:12px 14px;min-height:48px;"
	"border-radius:12px;border:1.5px solid #463d33;background:#15120f;color:#fff0da;width:100%%;margin:6px 0 4px}"
	"input:focus-visible,button:focus-visible{outline:2.5px solid #ffd696;outline-offset:2px}"
	".chk{display:flex;align-items:center;gap:10px;min-height:44px;margin:10px 0 14px;color:#fff0da;cursor:pointer}"
	".chk input{width:20px;height:20px;accent-color:#ff6054;margin:0}"
	"button{font:600 17px system-ui,sans-serif;min-height:50px;padding:12px 20px;border-radius:14px;border:0;background:#ffd696;color:#0c0e10;width:100%%;margin:8px 0;cursor:pointer;touch-action:manipulation}"
	"button.s{background:#1b1714;color:#fff0da;border:1.5px solid #463d33}"
	".cap{letter-spacing:.12em;font-size:12px;font-weight:620;color:#ff6054;text-transform:uppercase}</style></head>"
	"<body><main><div class=cap>&mdash; luxmips.local &middot; %s</div>";

static void http_reply(int fd, int code, const char *body)
{
	char h[256];

	snprintf(h, sizeof(h), "HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
		 "Content-Length: %zu\r\nConnection: close\r\n\r\n", code, code == 200 ? "OK" : code == 404 ? "Not Found" : code == 400 ? "Bad Request" : code == 422 ? "Unprocessable Content" : "Forbidden", strlen(body));
	write_all(fd, h, strlen(h));
	write_all(fd, body, strlen(body));
}

/* A "luxcast" catalog text for the phone page, HTML-escaped. The browser shapes and orders
 * right-to-left text itself, so it gets the catalog text in logical order (lxui_text_raw). */
static const char *wt(const char *key)
{
	static char ring[8][1536];
	static int next;
	char *o = ring[next = (next + 1) % 8], *e = o + sizeof(ring[0]) - 8;
	const char *t = lxui_text_raw(key);

	for (; *t && o < e; t++) {
		if (*t == '&' || *t == '<' || *t == '>' || *t == '\'' || *t == '"')
			o += snprintf(o, 8, "&#%u;", (unsigned)(unsigned char)*t);
		else
			*o++ = *t;
	}
	*o = 0;
	return ring[next];
}

/* why the projector said no, from luxcastd's English reason (its IPC and log language) */
static const char *deny_text(const char *why, char *out, size_t n)
{
	static const struct { const char *start, *key; } map[] = {
		{ "another phone", "web.deny.other_phone" }, { "pairing is switched off", "web.deny.off" },
		{ "too many", "web.deny.wait" }, { "a cast is running", "web.deny.casting" },
		{ "AirPlay is playing", "web.deny.airplay" }, { "wrong or expired code", "web.deny.code" },
	};
	const char *tail;
	size_t i;

	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (!strncmp(why, map[i].start, strlen(map[i].start)))
			return wt(map[i].key);
	if ((tail = strstr(why, " is open on the projector")) || (tail = strstr(why, " is running"))) {
		char name[64];

		snprintf(name, sizeof(name), "%.*s", (int)(tail - why < 63 ? tail - why : 63), why);
		for (char *p = name; *p; p++)		/* a process name: nothing for HTML */
			if (*p == '<' || *p == '>' || *p == '&' || *p == '\'' || *p == '"')
				*p = '_';
		snprintf(out, n, wt("web.deny.app"), name);
		return out;
	}
	snprintf(out, n, "%s", why);
	for (char *p = out; *p; p++)
		if (*p == '<' || *p == '>' || *p == '&' || *p == '\'' || *p == '"')
			*p = '_';
	return out;
}

static void page(int fd, int code, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void page(int fd, int code, const char *fmt, ...)
{
	char *b = malloc(8192);
	size_t o;
	va_list ap;

	if (!b)
		return;
	{
		char title[256];

		snprintf(title, sizeof(title), wt("web.title"), CONF.name);
		o = (size_t)snprintf(b, 8192, PAGE_HEAD, lxui_lang(), lxui_rtl() ? " dir=rtl" : "", title, wt("web.cap"));
	}
	if (o >= 8192)
		o = 8191;
	va_start(ap, fmt);
	vsnprintf(b + o, 8192 - o, fmt, ap);
	va_end(ap);
	strncat(b, "</main></body></html>", 8191 - strlen(b));
	http_reply(fd, code, b);
	free(b);
}

/* the stream form (tok: the QR token or ""; extra: more fields; ip: the address field's value) */
static void form_html(char *o, size_t n, const char *tok, const char *extra, const char *ip)
{
	snprintf(o, n, "<form method=post action=/cast><input type=hidden name=t value='%s'>"
		 "%s<label for=addr>%s</label><input id=addr name=addr type=url inputmode=url autocomplete=off spellcheck=false placeholder='%s' value='%s' dir=ltr>"
		 "<label for=sspin>%s</label><input id=sspin name=sspin inputmode=numeric autocomplete=off placeholder='%s'>"
		 "<label class=chk for=aud><input id=aud type=checkbox name=audio value=1> %s</label>"
		 "<button type=submit>%s</button></form>"
		 "<form method=post action=/stop><button type=submit class=s>%s</button></form>",
		 tok, extra, wt("web.form.addr"), wt("web.form.addr_hint"), ip, wt("web.form.sspin"), wt("web.form.sspin_hint"),
		 wt("web.form.audio"), wt("web.form.play"), wt("web.stop"));
}

/* The value of key in an urlencoded form body, cut to n - 1 characters. The fields read this way
 * are codes, tokens, PINs and flags, so anything but a hex digit becomes '_' and can never reach
 * a page, a URL or a log unescaped. */
static void form_get(const char *body, const char *key, char *out, size_t n)
{
	size_t kl = strlen(key);
	const char *p = body;

	out[0] = 0;
	while (p && *p) {
		if (!strncmp(p, key, kl) && p[kl] == '=') {
			size_t i = 0;

			for (p += kl + 1; *p && *p != '&' && i + 1 < n; p++)
				out[i++] = (char)((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F') ? *p : '_');
			out[i] = 0;
			return;
		}
		p = strchr(p, '&');
		if (p)
			p++;
	}
}

struct source_addr {
	char host[128], url[512];
	int port;
	int media;
};

/* A blank address uses the requesting phone. Bare IPv4 and root HTTP URLs retain
 * the ScreenStream PIN/cookie flow. An explicit media path or RTSP URL is passed intact. */
static int form_addr(const char *body, const char *peer, struct source_addr *src)
{
	const char *field = body;
	char value[sizeof(src->url)], *host, *end, *path, *port_text;
	size_t len = 0;
	int rtsp = 0, http = 0;
	memset(src, 0, sizeof(*src));
	while (strncmp(field, "addr=", 5)) {
		field = strchr(field, '&');
		if (!field)
			break;
		field++;
	}
	if (field) {
		for (field += 5; *field && *field != '&'; field++) {
			unsigned char c = *field;
			if (c == '%') {
				if (!isxdigit((unsigned char)field[1]) || !isxdigit((unsigned char)field[2]))
					return -1;
				char hex[3] = { field[1], field[2], 0 };
				c = (unsigned char)strtoul(hex, NULL, 16);
				field += 2;
			}
			if (len + 1 >= sizeof(value) || c <= ' ' || c >= 127 || c == '#' || c == 92)
				return -1;
			value[len++] = c;
		}
	}
	value[len] = 0;
	if (!len)
		snprintf(value, sizeof(value), "%s", peer);
	rtsp = !strncasecmp(value, "rtsp://", 7);
	http = !strncasecmp(value, "http://", 7);
	if (!http && !rtsp && strstr(value, "://"))
		return -1;
	host = value + (rtsp || http ? 7 : 0);
	path = strchr(host, '/');
	end = path ? path : host + strlen(host);
	if (path && strcmp(path, "/") && !http && !rtsp)
		return -1;
	port_text = memchr(host, ':', end - host);
	size_t n = (size_t)((port_text ? port_text : end) - host);
	if (!n || n >= sizeof(src->host))
		return -1;
	for (size_t i = 0; i < n; i++)
		if (!isalnum((unsigned char)host[i]) && host[i] != '.' && host[i] != '-')
			return -1;
	memcpy(src->host, host, n);
	src->media = rtsp || (http && path && strcmp(path, "/") && strcmp(path, "/mjpeg") && strcmp(path, "/stream.mjpeg"));
	src->port = rtsp ? 554 : http ? 80 : 8080;
	if (port_text) {
		char *parsed;
		if (!isdigit((unsigned char)port_text[1]))
			return -1;
		long port = strtol(port_text + 1, &parsed, 10);
		if (parsed != end || port < 1 || port > 65535)
			return -1;
		src->port = (int)port;
	}
	if (!src->media) {
		struct in_addr ip;
		return inet_pton(AF_INET, src->host, &ip) == 1 ? 0 : -1;
	}
	int written = snprintf(src->url, sizeof(src->url), "%s://%s:%d%s", rtsp ? "rtsp" : "http",
	                       src->host, src->port, path ? path : "/");
	return written < 0 || (size_t)written >= sizeof(src->url) ? -1 : 0;
}

static int pull_stopped(void *arg)
{
	struct sess *s = arg;
	if (s->pending_web_fd >= 0 && now_us() >= s->first_frame_deadline)
		return 1;
	if (!s->stop_reason && ipc_stop_pending(s->ipc))
		s->stop_reason = LXB_STOPPED;
	return term || s->stop_reason;
}

static void pull_stats(void *arg)
{
	struct sess *s = arg;
	struct lxrx_stats st;
	lxrx_stats(s->rx, &st);
	if (s->pending_web_fd >= 0 && st.v_shown) {
		page(s->pending_web_fd, 200, "<h1>%s</h1><p>%s</p><form method=post action=/stop><button class=s>%s</button></form>",
		     wt("web.casting.title"), wt("web.casting.text"), wt("web.stop"));
		close(s->pending_web_fd);
		s->pending_web_fd = -1;
	}
	ipc_send(s->ipc, "stats fps=%d.%d video=%dx%d shown=%u dropped=%u errors=%u audio_packets=%u audio_cpu=%s",
	         st.fps_x10 / 10, st.fps_x10 % 10, st.width, st.height, st.v_shown, st.v_dropped, st.v_errors, st.a_in, st.audio_scpu ? "second" : "main");
}

/* ScreenStream (4.5+: GET /mjpeg, chunked multipart; older: /stream.mjpeg): pull, decode, show */
struct hstream {
	struct sess *session;
	struct lxss44 *control;
	int64_t frame_deadline, next_control_check;
	int fd, chunked;
	size_t chunk_left;
	uint8_t buf[16384];
	size_t pos, len;
};

#define SS_FRAME_TIMEOUT_US 10000000

/* One byte from the socket. Waits at most 10 s and never past the frame deadline, and looks every
 * 200 ms whether the cast was stopped (or the 4.4 control connection closed). */
static int hs_raw(struct hstream *h, uint8_t *c)
{
	if (h->pos == h->len) {
		struct pollfd pf = { h->fd, POLLIN, 0 };
		int64_t deadline = now_us() + SS_FRAME_TIMEOUT_US;
		ssize_t r;

		if (h->frame_deadline < deadline)
			deadline = h->frame_deadline;
		for (;;) {
			int64_t left_ms = (deadline - now_us() + 999) / 1000;
			if (h->control && now_us() >= h->next_control_check) {
				h->next_control_check = now_us() + 100000;
				if (lxss44_closed(h->control))
					return -1;
			}
			if (left_ms <= 0 || pull_stopped(h->session))
				return -1;
			int ready = poll(&pf, 1, left_ms < 200 ? (int)left_ms : 200);
			if (ready > 0)
				break;
			if (ready < 0 && errno != EINTR)
				return -1;
		}
		r = read(h->fd, h->buf, sizeof(h->buf));
		if (r <= 0)
			return -1;
		h->pos = 0;
		h->len = (size_t)r;
	}
	*c = h->buf[h->pos++];
	return 0;
}

static int hs_get(struct hstream *h, uint8_t *c);

/* one header line (CR LF stripped); raw = below the chunked layer */
static int hs_line(struct hstream *h, char *out, size_t n, int raw)
{
	size_t i = 0;
	uint8_t c;

	for (;;) {
		int rc = raw ? hs_raw(h, &c) : hs_get(h, &c);

		if (rc)
			return -1;
		if (c == '\n')
			break;
		if (c != '\r' && i + 1 < n)
			out[i++] = (char)c;
	}
	out[i] = 0;
	return 0;
}

static int hs_get(struct hstream *h, uint8_t *c)
{
	if (h->chunked && !h->chunk_left) {
		char l[32];

		do {
			if (hs_line(h, l, sizeof(l), 1))
				return -1;
		} while (!l[0]);			/* the CRLF after the previous chunk */
		h->chunk_left = strtoul(l, NULL, 16);
		if (!h->chunk_left)
			return -1;
	}
	if (hs_raw(h, c))
		return -1;
	if (h->chunked)
		h->chunk_left--;
	return 0;
}

static int ss_connect(const char *ip, int port)
{
	struct sockaddr_in a;
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct timeval tv = { 5, 0 };

	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons((uint16_t)port);
	if (fd < 0)
		return -1;
	if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) {
		close(fd);
		return -1;
	}
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(fd, (struct sockaddr *)&a, sizeof(a))) {
		close(fd);
		return -1;
	}
	return fd;
}

/* returns the HTTP status and fills the stream; cookie may be "" */
static int ss_open(struct hstream *h, struct sess *s, const char *ip, int port, const char *path, const char *cookie, char *boundary, size_t bn)
{
	char req[512], l[512];
	int status = 0;

	memset(h, 0, sizeof(*h));
	h->session = s;
	h->frame_deadline = s->first_frame_deadline;
	h->fd = ss_connect(ip, port);
	if (h->fd < 0)
		return -1;
	snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: %s:%d\r\nAccept-Encoding: identity\r\nUser-Agent: luxcastd\r\n%s%s%sConnection: close\r\n\r\n",
		 path, ip, port, cookie[0] ? "Cookie: " : "", cookie, cookie[0] ? "\r\n" : "");
	if (write_all(h->fd, req, strlen(req)) || hs_line(h, l, sizeof(l), 1) || sscanf(l, "HTTP/%*s %d", &status) != 1)
		return -1;
	boundary[0] = 0;
	while (!hs_line(h, l, sizeof(l), 1) && l[0]) {
		char *b;

		if (!strncasecmp(l, "Transfer-Encoding:", 18) && strcasestr(l, "chunked"))
			h->chunked = 1;
		if (!strncasecmp(l, "Content-Type:", 13) && (b = strstr(l, "boundary="))) {
			b += 9;
			if (*b == '"')
				b++;
			snprintf(boundary, bn, "--%s", b);
			boundary[strcspn(boundary, "\";")] = 0;
		}
	}
	return status;
}

static int ss_pin(struct sess *s, const char *ip, int port, const char *pin, char *cookie, size_t cn)
{
	char req[512], l[512], body[64];
	struct hstream h;
	int fd, status = 0;

	cookie[0] = 0;
	fd = ss_connect(ip, port);
	if (fd < 0)
		return -1;
	snprintf(body, sizeof(body), "pin=%s", pin);
	snprintf(req, sizeof(req), "POST /pin HTTP/1.1\r\nHost: %s:%d\r\nOrigin: http://%s:%d\r\nContent-Type: application/x-www-form-urlencoded\r\n"
		 "Content-Length: %zu\r\nConnection: close\r\n\r\n%s", ip, port, ip, port, strlen(body), body);
	memset(&h, 0, sizeof(h));
	h.session = s;
	h.frame_deadline = s->first_frame_deadline;
	h.fd = fd;
	if (!write_all(fd, req, strlen(req)) && !hs_line(&h, l, sizeof(l), 1))
		sscanf(l, "HTTP/%*s %d", &status);
	while (status && !hs_line(&h, l, sizeof(l), 1) && l[0]) {
		char *c = strcasestr(l, "screenstream_access=");

		if (!strncasecmp(l, "Set-Cookie:", 11) && c) {
			snprintf(cookie, cn, "%s", c);
			cookie[strcspn(cookie, ";")] = 0;
		}
	}
	close(fd);
	return status;
}

static void ss_pull(struct sess *s, const char *ip, int port, const char *sspin)
{
	char cookie[200] = "", boundary[128], l[512], path[144] = "/mjpeg";
	struct lxss44 *legacy = NULL;
	struct hstream h = { .fd = -1 };
	uint8_t *jpg = NULL;
	size_t cap = 0;
	int status;

	if (sspin[0]) {
		int unsupported;
		/* Identify the protocol with a PIN-free request. A 4.4 peer only
		 * receives its challenge proof; an authentication error ends here. */
		legacy = lxss44_authorize(ip, port, sspin, path, sizeof(path), pull_stopped, s, &unsupported);
		if (!legacy) {
			if (!unsupported || pull_stopped(s))
				goto refused;
			if (ss_pin(s, ip, port, sspin, cookie, sizeof(cookie)) != 204 || !cookie[0])
				goto refused;
		}
	}
	if (pull_stopped(s))
		goto out;
	status = ss_open(&h, s, ip, port, path, cookie, boundary, sizeof(boundary));
	if (!legacy && !sspin[0] && status == 404 && !pull_stopped(s)) {
		close(h.fd);
		status = ss_open(&h, s, ip, port, "/stream.mjpeg", cookie, boundary, sizeof(boundary));
	}
	h.control = legacy;
	ipc_send(s->ipc, "stats source=screenstream http=%d", status);
	if (status != 200 || !boundary[0]) {
		fprintf(stderr, "luxcastd: ScreenStream at %s:%d answered %d\n", ip, port, status);
		goto out;
	}
	if (lxrx_video_start(s->rx, LXRX_MJPEG, 0, 0))
		goto out;
	while (!pull_stopped(s)) {
		size_t len = 0, i;
		/* boundary line, part headers, the JPEG (Content-Length bytes) */
		do {
			if (hs_line(&h, l, sizeof(l), 0))
				goto out;
		} while (strncmp(l, boundary, strlen(boundary)));
		while (!hs_line(&h, l, sizeof(l), 0) && l[0])
			if (!strncasecmp(l, "Content-Length:", 15))
				len = strtoul(l + 15, NULL, 10);
		if (!len || len > LXC2_MAX_RECORD)
			break;
		if (len > cap) {
			uint8_t *nb = realloc(jpg, len);

			if (!nb)
				break;
			jpg = nb;
			cap = len;
		}
		for (i = 0; i < len; i++)
			if (hs_get(&h, jpg + i))
				goto out;
		if (lxrx_video_frame(s->rx, jpg, len, now_us(), 0) >= 0)
			h.frame_deadline = now_us() + SS_FRAME_TIMEOUT_US;
		else if (lxrx_error[0])
			fprintf(stderr, "luxcastd: %s\n", lxrx_error), lxrx_error[0] = 0;
		{
			static int64_t last;
			int64_t now = now_us();

			if (now - last >= 1000000) {
				pull_stats(s);
				last = now;
			}
		}
	}
out:
	free(jpg);
	if (h.fd >= 0)
		close(h.fd);
	lxss44_close(legacy);
	return;
refused:
	ipc_send(s->ipc, "stats error=ScreenStream PIN authorization did not complete");
	goto out;
}

static void code_screen(int ipc, const char *code, const char *ip)
{
	struct lxui_prompt p;
	char who[96];
	int keys[8], nk, total = 120, drawn = -1;
	int64_t t0 = now_us();

	if (lxs_take())
		return;
	nk = keys_open(keys, 8);
	memset(&p, 0, sizeof(p));
	snprintf(who, sizeof(who), lxui_text("code.who"), ip);
	p.caps = lxui_text("code.caps");
	p.title = lxui_text("code.title");
	p.who = who;
	p.code = code;
	p.line1 = lxui_text("code.line1");
	p.line2 = lxui_text("code.line2");
	p.seconds_total = total;
	while (!term) {
		int left = total - (int)((now_us() - t0) / 1000000);

		if (left <= 0 || ipc_stop_pending(ipc))
			break;
		if (keys_back(keys, nk)) {
			ipc_send(ipc, "refused");
			break;
		}
		if (left != drawn) {
			p.seconds_left = left;
			lxui_prompt(&p);
			drawn = left;
		}
		usleep(100000);
	}
	keys_close(keys, nk);
	lxs_fill(0);
	lxs_release();
}

/* POST /code: a one-time code on the projector, the form with its field on the phone */
static void web_code(int fd, int ipc, const char *ip)
{
	char code[16], reply[160] = "", why[256], form[4096], extra[256];
	int draw = 0;

	if (ipc_send(ipc, "code %s", ip) || ipc_recv(ipc, reply, sizeof(reply), 3000) <= 0 ||
	    sscanf(reply, "ok %15s %d", code, &draw) < 1) {
		page(fd, 403, "<h1>%s</h1><p>%s</p><form method=get action=/><button class=s>%s</button></form>", wt("web.notnow"),
		     strncmp(reply, "deny", 4) ? wt("web.noanswer") : deny_text(reply + 5, why, sizeof(why)), wt("web.back"));
		_exit(0);
	}
	snprintf(extra, sizeof(extra), "<label>%s</label><input name=code inputmode=numeric autocomplete=off autofocus>",
		 wt("web.form.code"));
	form_html(form, sizeof(form), "", extra, ip);
	page(fd, 200, "<h1>%s</h1><p>%s</p>%s", wt("web.code.title"), wt("web.code.text"), form);
	close(fd);
	if (draw)
		code_screen(ipc, code, ip);
	_exit(0);
}

/* POST /cast: check the code or QR token, then pull the stream on the projector until it ends */
static void web_cast(int fd, int ipc, const char *ip, const char *body)
{
	char code[40], tok[40], sspin[16], error[160] = "", reply[160] = "", why[256];
	struct source_addr src;
	struct sess s;

	form_get(body, "code", code, sizeof(code));
	form_get(body, "t", tok, sizeof(tok));
	form_get(body, "sspin", sspin, sizeof(sspin));
	/* The phone's address: the shared network AP NATs client-to-client traffic, so the request's source
	 * (often the gateway) is not the phone; ScreenStream shows its own address. */
	if (form_addr(body, ip, &src)) {
		page(fd, 400, "<h1>%s</h1><p>%s</p>", wt("web.bad_addr.title"), wt("web.bad_addr.text"));
		_exit(0);
	}
	if (ipc_send(ipc, "cast %s %s", ip, tok[0] ? tok : code) || ipc_recv(ipc, reply, sizeof(reply), 3000) <= 0 ||
	    strncmp(reply, "ok", 2)) {
		page(fd, 403, "<h1>%s</h1><p>%s</p><form method=get action=/><button class=s>%s</button></form>", wt("web.failed"),
		     !strncmp(reply, "deny", 4) ? deny_text(reply + 5, why, sizeof(why)) : wt("web.noanswer"), wt("web.retry"));
		_exit(0);
	}
	memset(&s, 0, sizeof(s));
	s.pending_web_fd = fd;
	s.first_frame_deadline = now_us() + 15000000;
	s.ch.fd = -1;
	s.ipc = ipc;
	snprintf(s.who, sizeof(s.who), "%s %.47s %s", src.media ? "media" : "screenstream",
	         src.host, src.media ? "Network video" : "ScreenStream");
	if (start_rx(&s)) {
		page(fd, 403, "<h1>%s</h1><p>%s</p>", wt("web.busy.title"), wt("web.busy.text"));
		ipc_send(ipc, "stats error=%s", lxrx_error[0] ? lxrx_error : "projector busy");
		_exit(1);
	}
	if (src.media) {
		char sound[4];
		form_get(body, "audio", sound, sizeof(sound));
		if (lxmedia_pull(s.rx, src.url, !strcmp(sound, "1"), pull_stopped, pull_stats, NULL, &s, error, sizeof(error)) < 0) {
			ipc_send(ipc, "stats error=%s", error);
			fprintf(stderr, "luxcastd: network video: %s\n", error);
		}
	} else {
		ss_pull(&s, src.host, src.port, sspin);
	}
	if (s.pending_web_fd >= 0) {
		for (char *p = error; *p; p++)		/* lxmedia's English detail, shown as it is */
			if (*p == '<' || *p == '>' || *p == '&')
				*p = '_';
		page(fd, 422, "<h1>%s</h1><p>%s</p>", wt("web.noplay.title"), error[0] ? error : wt("web.noplay.text"));
		close(fd);
	}
	lxrx_close(s.rx);
	_exit(0);
}

void sess_web(int fd, int ipc, const char *ip)
{
	char req[4096], method[8] = "", path[128] = "", reply[160], *body, form[4096];
	size_t got = 0;
	long clen = 0;

	signal(SIGTERM, on_term);
	signal(SIGPIPE, SIG_IGN);
	lxs_fatal_handlers();
	/* request: headers, then Content-Length bytes of form body (small) */
	while (got < sizeof(req) - 1) {
		struct pollfd pf = { fd, POLLIN, 0 };
		ssize_t r;
		char *e;

		if (poll(&pf, 1, 5000) <= 0 || (r = read(fd, req + got, sizeof(req) - 1 - got)) <= 0)
			_exit(1);
		got += (size_t)r;
		req[got] = 0;
		if ((e = strstr(req, "\r\n\r\n"))) {
			char *cl = strcasestr(req, "\r\nContent-Length:");

			clen = cl ? strtol(cl + 17, NULL, 10) : 0;
			if (clen < 0 || clen > 1024)
				_exit(1);
			if (got >= (size_t)(e + 4 - req) + (size_t)clen)
				break;
		}
	}
	sscanf(req, "%7s %127s", method, path);
	body = strstr(req, "\r\n\r\n");
	body = body ? body + 4 : req + got;
	if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strncmp(path, "/?", 2))) {
		page(fd, 200, "<h1>%s</h1><p>%s<br>%s</p><form method=post action=/code><button>%s</button></form>"
			      "<form method=post action=/stop><button class=s>%s</button></form>", wt("web.home.title"),
			      wt("web.home.text"), wt("web.home.code"), wt("web.home.show_code"), wt("web.stop"));
	} else if (!strcmp(method, "GET") && !strncmp(path, "/c/", 3)) {
		char tok[40];

		snprintf(tok, sizeof(tok), "%.32s", path + 3);
		if (ipc_send(ipc, "token %s %s", ip, tok) || ipc_recv(ipc, reply, sizeof(reply), 3000) <= 0 || strncmp(reply, "ok", 2))
			page(fd, 403, "<h1>%s</h1><p>%s</p>", wt("web.link.expired"), wt("web.link.rescan"));
		else {
			form_html(form, sizeof(form), tok, "", ip);
			page(fd, 200, "<h1>%s</h1><p>%s</p>%s", wt("web.home.title"), wt("web.link.text"), form);
		}
	} else if (!strcmp(method, "POST") && !strcmp(path, "/code")) {
		web_code(fd, ipc, ip);
	} else if (!strcmp(method, "POST") && !strcmp(path, "/cast")) {
		web_cast(fd, ipc, ip, body);
	} else if (!strcmp(method, "POST") && !strcmp(path, "/stop")) {
		int ok = !ipc_send(ipc, "stopreq %s", ip) && ipc_recv(ipc, reply, sizeof(reply), 3000) > 0 && !strncmp(reply, "ok", 2);

		page(fd, 200, "<h1>%s</h1><form method=get action=/><button class=s>%s</button></form>",
		     wt(ok ? "web.stopped" : "web.nothing"), wt("web.back"));
	} else {
		page(fd, 404, "<h1>%s</h1>", wt("web.notfound"));
	}
	_exit(0);
}

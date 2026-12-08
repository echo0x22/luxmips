/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: HTTPS through libcurl 8.23 + Mbed TLS 4.1.2 (DESIGN-content.md 8.3). */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <curl/curl.h>
#include <psa/crypto.h>
#include "cdb_net.h"

#ifndef LUXCDB_BUILD_TIME
#define LUXCDB_BUILD_TIME 1795392000	/* 2026-11-23 */
#endif
#define UA "Luanti/5.18.0-luxmips (Linux mipsel) luxcdb/" LUXCDB_VERSION
#define MAX_HEADERS (16 * 1024)
#define MAX_REDIRECTS 3
#define IDLE_MAX_S 15

_Static_assert(sizeof(psa_hash_operation_t) <= sizeof(((struct cdb_sha256 *)0)->op), "SHA-256 state fits");

struct host {
	char name[128];
	int port;
	int aes;	/* the server refused a ChaCha20-only offer: AES-GCM added */
};
static struct host hosts[2];
static char api_base[200] = "https://content.luanti.org";
static char ca_file[300];
static long long build_time = LUXCDB_BUILD_TIME;
static long low_speed_s = 30;	/* < 1 KiB/s for this long: the transfer is dropped */
static int backoff_div = 1;
static CURLSH *share;
static pthread_mutex_t share_mx[CURL_LOCK_DATA_LAST];
static pthread_mutex_t host_mx = PTHREAD_MUTEX_INITIALIZER;
static struct curl_slist *req_headers;

struct cdb_net {
	CURL *h[2];
	uint64_t used[2];
};

static void lock_cb(CURL *h, curl_lock_data d, curl_lock_access a, void *u)
{
	(void)h; (void)a; (void)u;
	pthread_mutex_lock(&share_mx[d]);
}

static void unlock_cb(CURL *h, curl_lock_data d, void *u)
{
	(void)h; (void)u;
	pthread_mutex_unlock(&share_mx[d]);
}

static int set_host(struct host *ho, const char *base)
{
	const char *h = base + 8, *e;

	if (strncmp(base, "https://", 8))
		return -1;
	e = h + strcspn(h, ":/");
	if ((size_t)(e - h) >= sizeof(ho->name) || e == h)
		return -1;
	memcpy(ho->name, h, (size_t)(e - h));
	ho->name[e - h] = 0;
	ho->port = *e == ':' ? atoi(e + 1) : 443;
	return 0;
}

const char *cdb_api_base(void)
{
	return api_base;
}

int cdb_net_global_init(struct cdb_error *e)
{
	const char *cdn = "https://cdn.content.luanti.org";

	snprintf(ca_file, sizeof(ca_file), "%s/cacert.pem", P.share);
#ifdef LUXCDB_TEST	/* the test build talks to a local mirror (test/mirror.py) */
	{
		const char *v;

		if ((v = getenv("LUXCDB_BASE")))
			cdb_strlcpy(api_base, v, sizeof(api_base));
		if ((v = getenv("LUXCDB_CDN")))
			cdn = v;
		if ((v = getenv("LUXCDB_CAFILE")))
			cdb_strlcpy(ca_file, v, sizeof(ca_file));
		if ((v = getenv("LUXCDB_BUILD_TIME")))
			build_time = atoll(v);
		if ((v = getenv("LUXCDB_LOWSPEED_S")))
			low_speed_s = atol(v);
		if (getenv("LUXCDB_FAST"))
			backoff_div = 20;
	}
#endif
	if (set_host(&hosts[0], api_base) || set_host(&hosts[1], cdn))
		return cdb_fail(e, "internal", "bad base URL");
	if (psa_crypto_init() != PSA_SUCCESS)
		return cdb_fail(e, "internal", "psa_crypto_init");
	if (curl_global_init(CURL_GLOBAL_DEFAULT))
		return cdb_fail(e, "internal", "curl_global_init");
	for (int i = 0; i < CURL_LOCK_DATA_LAST; i++)
		pthread_mutex_init(&share_mx[i], NULL);
	share = curl_share_init();
	if (!share)
		return cdb_fail(e, "memory", "curl_share_init");
	curl_share_setopt(share, CURLSHOPT_LOCKFUNC, lock_cb);
	curl_share_setopt(share, CURLSHOPT_UNLOCKFUNC, unlock_cb);
	curl_share_setopt(share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
	curl_share_setopt(share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
	req_headers = curl_slist_append(NULL, "Accept-Language: en");
	return 0;
}

void cdb_net_global_cleanup(void)
{
	if (share)
		curl_share_cleanup(share);
	share = NULL;
	curl_slist_free_all(req_headers);
	req_headers = NULL;
	curl_global_cleanup();
}

struct cdb_net *cdb_net_new(void)
{
	return calloc(1, sizeof(struct cdb_net));
}

void cdb_net_close_idle(struct cdb_net *n)
{
	for (int i = 0; n && i < 2; i++)
		if (n->h[i]) {
			curl_easy_cleanup(n->h[i]);
			n->h[i] = NULL;
		}
}

void cdb_net_free(struct cdb_net *n)
{
	cdb_net_close_idle(n);
	free(n);
}

/* https://<allowed host>[:port]/path: the host's index, else -1 */
static int url_host(const char *url)
{
	const char *h, *e;
	size_t hl;
	int port = 443;

	if (strncmp(url, "https://", 8) || strlen(url) > 480)
		return -1;
	for (const char *p = url; *p; p++)
		if ((unsigned char)*p <= 0x20 || (unsigned char)*p >= 0x7F || *p == '\\')
			return -1;
	h = url + 8;
	e = h + strcspn(h, ":/?#@");
	hl = (size_t)(e - h);
	if (*e == '@' || !hl)
		return -1;
	if (*e == ':') {
		char *end;
		long p = strtol(e + 1, &end, 10);

		if (end == e + 1 || (*end && *end != '/') || p <= 0 || p > 65535)
			return -1;
		port = (int)p;
		e = end;
	}
	if (*e && *e != '/')
		return -1;
	for (int i = 0; i < 2; i++)
		if (strlen(hosts[i].name) == hl && !strncasecmp(h, hosts[i].name, hl) && port == hosts[i].port)
			return i;
	return -1;
}

int cdb_url_allowed(const char *url)
{
	return url_host(url) >= 0;
}

int cdb_net_route(void)
{
	char buf[4096], *line, *save = NULL;
	const char *path = "/proc/net/route";
	FILE *f;
	size_t n;

#ifdef LUXCDB_TEST
	if (getenv("LUXCDB_ROUTE"))
		path = getenv("LUXCDB_ROUTE");
#endif
	if (!(f = fopen(path, "re")))
		return 1;	/* cannot tell: try */
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char ifn[32], dst[16];
		unsigned flags;

		if (sscanf(line, "%31s %15s %*s %x", ifn, dst, &flags) == 3 && !strcmp(dst, "00000000") && (flags & 1))
			return 1;
	}
	return 0;
}

/* ---------------------------------------------------------------- one transfer */
struct xfer {
	struct cdb_fetch *f;
	CURL *h;
	long status;
	size_t hdr_bytes;
	int hdr_over, body_over, stop, range_ignored, data_err;
	char date[64];
	uint64_t recv;
	size_t cap;
};

static size_t on_header(char *p, size_t sz, size_t nm, void *u)
{
	struct xfer *x = u;
	size_t n = sz * nm;

	x->hdr_bytes += n;
	if (x->hdr_bytes > MAX_HEADERS) {
		x->hdr_over = 1;
		return 0;
	}
	if (n > 5 && !strncmp(p, "HTTP/", 5)) {	/* a new response (redirect hops, 100 Continue) */
		const char *sp = memchr(p, ' ', n);

		x->status = sp ? strtol(sp + 1, NULL, 10) : 0;
		x->hdr_bytes = n;
		return n;
	}
	if (n > 14 && !strncasecmp(p, "Retry-After:", 12))
		x->f->retry_after = strtol(p + 12, NULL, 10);
	else if (n > 5 && !strncasecmp(p, "Date:", 5)) {
		size_t l = n - 5 < sizeof(x->date) - 1 ? n - 5 : sizeof(x->date) - 1;

		memcpy(x->date, p + 5, l);
		x->date[l] = 0;
	} else if (n > 20 && !strncasecmp(p, "Content-Range:", 14)) {
		unsigned long long a, b, t;
		char tmp[96];
		size_t l = n < sizeof(tmp) - 1 ? n : sizeof(tmp) - 1;

		memcpy(tmp, p, l);
		tmp[l] = 0;
		if (sscanf(tmp + 14, " bytes %llu-%llu/%llu", &a, &b, &t) == 3) {
			x->f->cr_start = a;
			x->f->cr_total = t;
		}
	} else if (n <= 2 && x->f->kind == NB_ZIP && x->f->range_from &&
		   (x->status == 200 || (x->status == 206 && (x->f->cr_start != x->f->range_from ||
							       x->f->cr_total != x->f->size)))) {
		/* end of headers: the whole file is coming, or a part that is not the rest we asked
		 * for (it would be written at the wrong offset): from the start */
		x->range_ignored = 1;
		return 0;
	}
	return n;
}

static size_t on_body(char *p, size_t sz, size_t nm, void *u)
{
	struct xfer *x = u;
	struct cdb_fetch *f = x->f;
	size_t n = sz * nm;

	if (x->status < 200 || x->status >= 300)
		return n;	/* redirect or error bodies: dropped */
	if (f->kind == NB_ZIP) {
		if (x->recv + n > f->size - f->range_from) {
			x->body_over = 1;
			return 0;
		}
		if (f->on_data && f->on_data(f->ctx, p, n)) {
			x->data_err = 1;
			return 0;
		}
		x->recv += n;
		return n;
	}
	if (f->len + n > x->cap) {
		x->body_over = 1;
		return 0;
	}
	{
		char *nb = realloc(f->body, f->len + n + 1);

		if (!nb) {
			x->body_over = 1;
			return 0;
		}
		f->body = nb;
		memcpy(f->body + f->len, p, n);
		f->len += n;
		f->body[f->len] = 0;
	}
	return n;
}

static int on_xferinfo(void *u, curl_off_t dt, curl_off_t dn, curl_off_t ut, curl_off_t un)
{
	struct xfer *x = u;

	(void)dt; (void)ut; (void)un;
	if (x->f->on_progress && x->f->on_progress(x->f->ctx, (uint64_t)dn)) {
		x->stop = 1;
		return 1;
	}
	return 0;
}

static CURL *handle(struct cdb_net *n, int hi)
{
	if (!n->h[hi]) {
		n->h[hi] = curl_easy_init();
		if (!n->h[hi])
			return NULL;
	}
	return n->h[hi];
}

static int map_curl(CURLcode r, struct xfer *x, struct cdb_error *e, const char *url)
{
	switch (r) {
	case CURLE_OK:
		return 0;
	case CURLE_PEER_FAILED_VERIFICATION:
		return cdb_fail(e, "tls", "certificate check failed");
	case CURLE_SSL_CONNECT_ERROR:
		return cdb_fail(e, "tls", "secure connection failed");
	case CURLE_SSL_CACERT_BADFILE:
	case CURLE_SSL_ENGINE_INITFAILED:
		return cdb_fail(e, "tls", "certificate bundle missing or bad");
	case CURLE_ABORTED_BY_CALLBACK:
		return cdb_fail(e, "stopped", "stopped");
	case CURLE_FILESIZE_EXCEEDED:
		return cdb_fail(e, "toolarge", "answer too large");
	case CURLE_WRITE_ERROR:
		if (x->hdr_over || x->body_over)
			return cdb_fail(e, "toolarge", "answer too large");
		if (x->range_ignored)
			return cdb_fail(e, "restart", "server sent the whole file");
		if (x->data_err)
			return -1;	/* the caller's on_data set it */
		return cdb_fail(e, "io", "write error");
	case CURLE_OPERATION_TIMEDOUT:
		return cdb_fail(e, "stall", "the transfer stalled");
	case CURLE_COULDNT_RESOLVE_HOST:
		return cdb_fail(e, "net", "name lookup failed");
	case CURLE_OUT_OF_MEMORY:
		return cdb_fail(e, "memory", "out of memory");
	case CURLE_BAD_CONTENT_ENCODING:
		return cdb_fail(e, "net", "bad compressed answer");
	default:
		(void)url;
		return cdb_fail(e, "net", "connection failed (curl %d)", (int)r);
	}
}

static const char *chacha13 = "TLS_CHACHA20_POLY1305_SHA256";
static const char *chacha12 = "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256:TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256";
static const char *aes13 = "TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256";
static const char *aes12 = "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256:TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256:"
			   "TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256:TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256";

static int one_hop(struct cdb_net *n, struct cdb_fetch *f, const char *url, char *next, size_t next_cap,
		   struct cdb_error *e)
{
	int hi = url_host(url), aes, tries;
	CURL *h;
	CURLcode r = CURLE_OK;
	struct xfer x;
	char range[64] = "";

	if (hi < 0)
		return cdb_fail(e, "net", "address not allowed");
	if (!(h = handle(n, hi)))
		return cdb_fail(e, "memory", "curl handle");
	if (f->kind == NB_ZIP && f->range_from)
		snprintf(range, sizeof(range), "%llu-", (unsigned long long)f->range_from);
	else if (f->kind == NB_PREFLIGHT && f->suffix)
		snprintf(range, sizeof(range), "-%llu", (unsigned long long)f->suffix);
	else if (f->kind == NB_PREFLIGHT)
		snprintf(range, sizeof(range), "%llu-%llu", (unsigned long long)f->range_from,
			 (unsigned long long)f->range_to);
	for (tries = 0; tries < 2; tries++) {
		pthread_mutex_lock(&host_mx);
		aes = hosts[hi].aes;
		pthread_mutex_unlock(&host_mx);
		memset(&x, 0, sizeof(x));
		x.f = f;
		x.h = h;
		x.cap = f->kind == NB_JSON ? (1u << 20) : f->kind == NB_THUMB ? (512u << 10) : (2u << 20);
		free(f->body);
		f->body = NULL;
		f->len = 0;
		f->cr_start = f->cr_total = 0;
		f->retry_after = 0;
		curl_easy_reset(h);
		curl_easy_setopt(h, CURLOPT_URL, url);
		curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "https");
		curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "https");
		curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
		curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(h, CURLOPT_SHARE, share);
		curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, 1L);
		curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, 2L);
		curl_easy_setopt(h, CURLOPT_CAINFO, ca_file);
		curl_easy_setopt(h, CURLOPT_CAPATH, NULL);
		curl_easy_setopt(h, CURLOPT_SSLVERSION, (long)CURL_SSLVERSION_TLSv1_2);
		curl_easy_setopt(h, CURLOPT_TLS13_CIPHERS, aes ? aes13 : chacha13);
		curl_easy_setopt(h, CURLOPT_SSL_CIPHER_LIST, aes ? aes12 : chacha12);
		curl_easy_setopt(h, CURLOPT_USERAGENT, UA);
		curl_easy_setopt(h, CURLOPT_HTTPHEADER, req_headers);
		curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, f->kind == NB_JSON ? "gzip" : NULL);
		curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
		curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1024L);
		curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, low_speed_s);
		curl_easy_setopt(h, CURLOPT_TIMEOUT, f->kind == NB_ZIP ? 0L : 60L);
		curl_easy_setopt(h, CURLOPT_MAXAGE_CONN, (long)IDLE_MAX_S);
		/* (a zip: the whole file, so that a 200 answer to a Range request reaches the
		 * header callback, which restarts it; the exact cap is checked in on_body) */
		curl_easy_setopt(h, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)(f->kind == NB_ZIP ? f->size : x.cap));
		curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
		curl_easy_setopt(h, CURLOPT_HEADERDATA, &x);
		curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_body);
		curl_easy_setopt(h, CURLOPT_WRITEDATA, &x);
		curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
		curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_xferinfo);
		curl_easy_setopt(h, CURLOPT_XFERINFODATA, &x);
		if (range[0])
			curl_easy_setopt(h, CURLOPT_RANGE, range);
		r = curl_easy_perform(h);
		n->used[hi] = cdb_now_ms();
		if (r == CURLE_SSL_CONNECT_ERROR && !aes) {	/* ChaCha20 refused: once more with AES-GCM */
			pthread_mutex_lock(&host_mx);
			hosts[hi].aes = 1;
			pthread_mutex_unlock(&host_mx);
			cdb_log("%s refused ChaCha20-only TLS: AES-128-GCM added for this host", hosts[hi].name);
			continue;
		}
		break;
	}
	f->status = x.status;
	if (r != CURLE_OK)
		return map_curl(r, &x, e, url);
	curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &f->status);
	if (f->status >= 300 && f->status < 400 && f->status != 304) {
		char *loc = NULL;

		curl_easy_getinfo(h, CURLINFO_REDIRECT_URL, &loc);
		if (!loc || strlen(loc) >= next_cap)
			return cdb_fail(e, "net", "redirect without a usable location");
		cdb_strlcpy(next, loc, next_cap);
		return 1;
	}
	if (f->kind == NB_ZIP)
		f->written = x.recv;
	if (f->status == 404)
		return cdb_fail(e, "404", "not found");
	if (f->status == 416 && f->kind == NB_ZIP)
		return cdb_fail(e, "416", "range not satisfiable");
	if (f->status < 200 || f->status >= 300)
		return cdb_fail(e, "http", "server answered %ld", f->status);
	if (f->kind == NB_ZIP && f->range_from && f->status != 206)
		return cdb_fail(e, "restart", "server sent the whole file");
	return 0;
}

int cdb_get(struct cdb_net *n, struct cdb_fetch *f, struct cdb_error *e)
{
	char url[2][512];
	int cur = 0, hop, r;

	f->status = 0;
	f->written = 0;
	f->restarted = 0;
	if (!cdb_url_allowed(f->url))
		return cdb_fail(e, "net", "address not allowed: %.120s", f->url);
	if (cdb_clock_ok(e))
		return -1;
	cdb_strlcpy(url[0], f->url, sizeof(url[0]));
	for (hop = 0; hop <= MAX_REDIRECTS; hop++) {
		r = one_hop(n, f, url[cur], url[!cur], sizeof(url[0]), e);
		if (r <= 0) {
			if (r < 0 && !strcmp(e->code, "restart"))
				f->restarted = 1;
			if (r < 0 && !strcmp(e->code, "tls") && cdb_clock_ok(e))
				return -1;	/* clock went wrong meanwhile */
			return r;
		}
		if (!cdb_url_allowed(url[!cur]))
			return cdb_fail(e, "net", "redirect to an address that is not allowed");
		cur = !cur;
	}
	return cdb_fail(e, "net", "too many redirects");
}

static int sleep_stop(int ms, int (*stop)(void *), void *sctx)
{
	for (int t = 0; t < ms; t += 250) {
		if (stop && stop(sctx))
			return 1;
		usleep(250000);
	}
	return stop && stop(sctx);
}

int cdb_get_retry(struct cdb_net *n, struct cdb_fetch *f, struct cdb_error *e, int (*stop)(void *), void *sctx)
{
	static const int backoff[3] = { 2, 8, 30 };

	for (int i = 0;; i++) {
		int r = cdb_get(n, f, e), again;

		if (!r)
			return 0;
		again = !strcmp(e->code, "net") || !strcmp(e->code, "stall") ||
			(!strcmp(e->code, "http") && (f->status == 429 || f->status >= 500));
		if (!again || i >= 3)
			return -1;
		{
			long s = f->retry_after > 0 && f->retry_after <= 60 ? f->retry_after : backoff[i];

			cdb_log("%s (%s), retrying in %ld s", e->text, e->code, s);
			cdb_net_close_idle(n);
			if (sleep_stop((int)s * 1000 / backoff_div, stop, sctx))
				return cdb_fail(e, "stopped", "stopped");
		}
	}
}

int cdb_backoff_div(void)
{
	return backoff_div;
}

/* ---------------------------------------------------------------- clock */
#define CLOCK_WINDOW_S (2LL * 366 * 86400)
static size_t date_hdr(char *p, size_t sz, size_t nm, void *u)
{
	size_t n = sz * nm;
	char *d = u;

	if (n > 5 && !strncasecmp(p, "Date:", 5)) {
		size_t l = n - 5 < 63 ? n - 5 : 63;

		memcpy(d, p + 5, l);
		d[l] = 0;
	}
	return n;
}

/* The plain-HTTP Date is not authenticated: it may only move the clock forward, into a window
 * after the build (a forged date far ahead would expire every certificate until a reboot). */
int cdb_clock_date_ok(long long t, long long now, long long build)
{
	return t > 0 && t > now && t >= build && t <= build + CLOCK_WINDOW_S;
}

static int clock_resync(void)
{
	static int tried;
	static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
	char date[64] = "";
	CURL *h;
	time_t t;
	int ok = -1;

	pthread_mutex_lock(&mx);
	if (tried) {
		pthread_mutex_unlock(&mx);
		return -1;
	}
	tried = 1;
	h = curl_easy_init();
	if (h) {
		curl_easy_setopt(h, CURLOPT_URL, "http://content.luanti.org/");
		curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http");
		curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
		curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
		curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(h, CURLOPT_TIMEOUT, 15L);
		curl_easy_setopt(h, CURLOPT_USERAGENT, UA);
		curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, date_hdr);
		curl_easy_setopt(h, CURLOPT_HEADERDATA, date);
		curl_easy_perform(h);
		curl_easy_cleanup(h);
	}
	t = date[0] ? curl_getdate(date, NULL) : -1;
	if (cdb_clock_date_ok((long long)t, (long long)time(NULL), build_time)) {
		struct timeval tv = { t, 0 };

		if (!settimeofday(&tv, NULL)) {
			FILE *f = fopen("/run/lux-timesync", "we");

			if (f) {
				fprintf(f, "%lld luxcdb http-date\n", (long long)t);
				fclose(f);
			}
			cdb_log("clock set from the HTTP Date of content.luanti.org");
			ok = 0;
		}
	}
	pthread_mutex_unlock(&mx);
	return ok;
}

int cdb_clock_ok(struct cdb_error *e)
{
	if ((long long)time(NULL) >= build_time)
		return 0;
	clock_resync();
	if ((long long)time(NULL) >= build_time)
		return 0;
	return cdb_fail(e, "clock", "the clock is not set");
}

/* ---------------------------------------------------------------- SHA-256 */
int cdb_sha256_init(struct cdb_sha256 *h)
{
	psa_hash_operation_t *op = (psa_hash_operation_t *)h->op;

	*op = psa_hash_operation_init();
	h->on = psa_hash_setup(op, PSA_ALG_SHA_256) == PSA_SUCCESS;
	return h->on ? 0 : -1;
}

int cdb_sha256_update(struct cdb_sha256 *h, const void *p, size_t n)
{
	return h->on && psa_hash_update((psa_hash_operation_t *)h->op, p, n) == PSA_SUCCESS ? 0 : -1;
}

int cdb_sha256_hex(struct cdb_sha256 *h, char out[65])
{
	unsigned char d[32];
	size_t l = 0;

	out[0] = 0;
	if (!h->on || psa_hash_finish((psa_hash_operation_t *)h->op, d, sizeof(d), &l) != PSA_SUCCESS || l != 32)
		return -1;
	h->on = 0;
	for (int i = 0; i < 32; i++)
		snprintf(out + 2 * i, 3, "%02x", d[i]);
	return 0;
}

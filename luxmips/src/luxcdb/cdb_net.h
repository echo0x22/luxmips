/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: HTTPS to ContentDB through libcurl + Mbed TLS (DESIGN-content.md 8.3).
 * Two hosts only (content.luanti.org, cdn.content.luanti.org), HTTPS only, redirects followed here
 * (at most 3, each checked), certificates checked against the Mozilla bundle, ChaCha20 suites first
 * (AES-GCM added once per host after a handshake failure), body caps, Range resume, a clock check
 * before TLS (one plain-HTTP Date resync that only moves the clock forward, to at most two years
 * after the build). A 206 answer must start at the offset asked for and name the release's size. */
#ifndef CDB_NET_H
#define CDB_NET_H
#include <stdint.h>
#include "cdb_util.h"

enum { NB_JSON, NB_THUMB, NB_PREFLIGHT, NB_ZIP };

struct cdb_fetch {
	const char *url;
	int kind;		/* NB_*: caps, encoding, timeouts */
	uint64_t range_from;	/* NB_ZIP: resume at this offset; NB_PREFLIGHT: first byte */
	uint64_t range_to;	/* NB_PREFLIGHT: last byte (inclusive) */
	uint64_t suffix;	/* NB_PREFLIGHT: the last N bytes instead ("bytes=-N") */
	int fd;			/* NB_ZIP: the .part file (written at range_from on) */
	uint64_t size;		/* NB_ZIP: the release's exact size */
	/* NB_ZIP: every body chunk (hash); progress (non-zero stops the transfer) */
	int (*on_data)(void *ctx, const void *p, size_t n);
	int (*on_progress)(void *ctx, uint64_t done_now);
	void *ctx;
	/* results */
	long status;
	char *body;		/* NB_JSON/NB_THUMB/NB_PREFLIGHT: malloc'd, NUL-terminated */
	size_t len;
	uint64_t written;	/* NB_ZIP: bytes appended by this call */
	int restarted;		/* NB_ZIP: the server sent the whole file (200): the caller restarts */
	uint64_t cr_start, cr_total;	/* Content-Range of a 206 answer */
	long retry_after;	/* seconds, 0 = none */
};

int cdb_net_global_init(struct cdb_error *e);	/* once, before any thread */
void cdb_net_global_cleanup(void);
struct cdb_net *cdb_net_new(void);		/* one per lane: kept-alive handles per host */
void cdb_net_free(struct cdb_net *n);
void cdb_net_close_idle(struct cdb_net *n);	/* drop the connections (pause, idle) */

/* One GET (following allowed redirects). 0 = HTTP 2xx; -1 with e->code:
 * net, clock, tls, 404, http (f->status), toolarge, stall, stopped, io, space */
int cdb_get(struct cdb_net *n, struct cdb_fetch *f, struct cdb_error *e);
/* JSON/thumbnail requests with back-off (2, 8, 30 s; Retry-After) for net/5xx/429/stall */
int cdb_get_retry(struct cdb_net *n, struct cdb_fetch *f, struct cdb_error *e, int (*stop)(void *), void *sctx);

/* base URLs: https://content.luanti.org and https://cdn.content.luanti.org (test builds: env) */
const char *cdb_api_base(void);
int cdb_url_allowed(const char *url);	/* https on an allowed host and port */
/* a default route exists (/proc/net/route) */
int cdb_net_route(void);
/* time() is not before the build: else try the HTTP Date resync; 0 ok, -1 clock */
int cdb_clock_ok(struct cdb_error *e);
/* the resync accepts an HTTP Date t only forward and within [build, build + 2 years] */
int cdb_clock_date_ok(long long t, long long now, long long build);
/* back-off sleeps are divided by this (1; test builds: LUXCDB_FAST=1 -> 20) */
int cdb_backoff_div(void);

/* SHA-256 (PSA) */
struct cdb_sha256 {
	unsigned long long op[96];	/* psa_hash_operation_t lives here (size checked in cdb_net.c) */
	int on;
};
int cdb_sha256_init(struct cdb_sha256 *h);
int cdb_sha256_update(struct cdb_sha256 *h, const void *p, size_t n);
int cdb_sha256_hex(struct cdb_sha256 *h, char out[65]);

#endif

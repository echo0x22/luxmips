/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf ad blocker: the matcher (plain C, no NetSurf types; core/content/lux_adb.c adapts it). */
#ifndef LUXSURF_ADB_H
#define LUXSURF_ADB_H

#include <stddef.h>
#include <stdint.h>
#include "adb_format.h"

struct adb {
	const uint8_t *base;
	size_t size;
	const struct adb_header *h;
	int fd;
};

/* one request: every string lowercase; host points into url; doc_* is the page (frame) that
 * asked for it; *_domain are the registrable domains (eTLD+1), "" when unknown */
struct adb_req {
	const char *url;
	size_t url_len;
	const char *host, *doc_host, *req_domain, *doc_domain;
	size_t host_len, doc_host_len, req_domain_len, doc_domain_len;
	unsigned type;		/* one ADB_T_* */
};

enum { ADB_NONE = 0, ADB_BLOCK = 1, ADB_ALLOW = 2 };

int adb_open(struct adb *a, const char *path, int verify);	/* 0 ok, -1 error (errno-ish message on stderr) */
void adb_close(struct adb *a);

/* the filter that decided (pattern not NUL-terminated; "(host)" for ||host^ rules) */
struct adb_why {
	const char *pat;
	size_t len;
	unsigned types, flags;
};

/* ADB_BLOCK, ADB_ALLOW (an exception matched: it undid a block, or it is a page-level one such as
 * $document or $generichide) or ADB_NONE; why may be NULL */
int adb_match(const struct adb *a, const struct adb_req *r, struct adb_why *why);

/* element hiding for a page: calls emit() for each selector that applies. keys: the page's
 * ".class" and "#id" strings (the generic selectors are looked up by them); flags: what the
 * page's exceptions turned off (ADB_T_GENERICHIDE, ADB_T_SPECIFICHIDE, ADB_T_ELEMHIDE).
 * Returns the number emitted (at most max). */
int adb_cosmetic(const struct adb *a, const char *host, size_t host_len, const char *entity,
		 const char *const *keys, const size_t *key_lens, int nkeys, unsigned flags, int max,
		 void (*emit)(void *ctx, const char *sel), void *ctx);

uint64_t adb_fnv64(const char *s, size_t n);
uint32_t adb_fnv32(const char *s, size_t n);

#endif

/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: the ad blocker inside NetSurf. Every fetch passes lux_adb_filter() (called from
 * hlcache_handle_retrieve, where the kind of content wanted and the page asking are known); a
 * blocked fetch is turned into an empty data: URL of the expected kind, so every caller sees an
 * ordinary, instantly finished fetch (no network, no error paths). Documents (the page itself)
 * reset the page state: the per-site switch (lux_sites), @@...$document and $generichide.
 *
 * The index (adb.c) is mmapped read-only from LUXSURF_ADB (default
 * /usr/local/lib/luxsurf/adblock.idx): its pages are shared, clean and reclaimable, only those
 * a lookup touches become resident. LUXSURF_ADB_LOG=1: one stderr line per blocked fetch. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <nspsl.h>

#include "utils/nsurl.h"
#include "utils/log.h"
#include "content/adb.h"
#include "content/lux_adb.h"
#include "content/lux_sites.h"

static struct adb idx = { .fd = -1 };
static int state;			/* 0 not tried, 1 open, -1 failed */
static int log_blocks = -1;
static struct nsurl *page;
static bool page_off;
static unsigned page_hide, blocked;
static bool enabled = true;

void lux_adb_enable(bool on) { enabled = on; }

bool lux_adb_ready(void)
{
	if (!state) {
		const char *p = getenv("LUXSURF_ADB");

		state = adb_open(&idx, p ? p : "/usr/local/lib/luxsurf/adblock.idx",
				 getenv("LUXSURF_ADB_VERIFY") != NULL) ? -1 : 1;
		if (state > 0)
			NSLOG(netsurf, INFO, "ad blocker: index of %u bytes, built %u", idx.h->total, idx.h->built);
	}
	return state > 0;
}

struct nsurl *lux_adb_page(void) { return page; }
unsigned lux_adb_blocked(void) { return blocked; }
bool lux_adb_page_off(void) { return page_off; }
unsigned lux_adb_page_hide(void) { return page_hide; }

static size_t lower(char *dst, size_t cap, const char *src, size_t n)
{
	size_t i;

	if (n >= cap)
		n = cap - 1;
	for (i = 0; i < n; i++) {
		char c = src[i];

		dst[i] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
	}
	dst[n] = 0;
	return n;
}

/* registrable domain of a host: libnspsl costs ~12000 instructions a lookup on the 74Kc, and a
 * page asks for the same few hosts again and again, so the last 32 answers are kept */
static const char *psl_domain(const char *host, size_t n)
{
	static struct { char host[96]; const char *dom; } cache[32];
	static unsigned next;
	const char *d;
	unsigned i;

	if (n >= sizeof(cache[0].host))
		return (d = nspsl_getpublicsuffix(host)) ? d : host;
	for (i = 0; i < 32; i++)
		if (cache[i].dom && !strcmp(cache[i].host, host))
			return cache[i].host + (cache[i].dom - cache[i].host);
	i = next++ % 32;
	memcpy(cache[i].host, host, n + 1);
	d = nspsl_getpublicsuffix(cache[i].host);
	cache[i].dom = d ? d : cache[i].host;
	return cache[i].dom;
}

/* lowercase host of a URL and its registrable domain (eTLD+1) */
struct who {
	char host[256], domain[256];
	size_t host_len, domain_len;
};

static bool who_of(struct nsurl *u, struct who *w)
{
	lwc_string *h = u ? nsurl_get_component(u, NSURL_HOST) : NULL;
	const char *d;

	w->host_len = w->domain_len = 0;
	w->host[0] = w->domain[0] = 0;
	if (!h)
		return false;
	w->host_len = lower(w->host, sizeof(w->host), lwc_string_data(h), lwc_string_length(h));
	lwc_string_unref(h);
	d = psl_domain(w->host, w->host_len);
	w->domain_len = lower(w->domain, sizeof(w->domain), d, strlen(d));
	return true;
}

static bool is_web(struct nsurl *u)
{
	lwc_string *s = nsurl_get_component(u, NSURL_SCHEME);
	bool web = false;

	if (s) {
		web = !strcasecmp(lwc_string_data(s), "http") || !strcasecmp(lwc_string_data(s), "https");
		lwc_string_unref(s);
	}
	return web;
}

static int decide(const char *lurl, size_t ulen, const struct who *req, const struct who *doc, unsigned type,
		  struct adb_why *why)
{
	struct adb_req r;
	const char *h = strstr(lurl, "://");

	memset(&r, 0, sizeof(r));
	r.url = lurl;
	r.url_len = ulen;
	/* the host inside the URL (after "://" and any user@) */
	h = h ? strstr(h + 3, req->host) : NULL;
	r.host = h ? h : lurl;
	r.host_len = h ? req->host_len : 0;
	r.doc_host = doc->host;
	r.doc_host_len = doc->host_len;
	r.req_domain = req->domain;
	r.req_domain_len = req->domain_len;
	r.doc_domain = doc->domain;
	r.doc_domain_len = doc->domain_len;
	r.type = type;
	return adb_match(&idx, &r, why);
}

static const char blocked_page[] =
	"data:text/html;charset=utf-8,%3C!DOCTYPE html%3E%3Chtml%3E%3Chead%3E%3Ctitle%3EBlocked%3C/title%3E%3C/head%3E"
	"%3Cbody style=%22background:%231b1714;color:%23e8dccb;font-family:sans-serif;font-size:22px;padding:48px%22%3E"
	"%3Ch1 style=%22color:%23ffb000%22%3E%D0%97%D0%B0%D0%B1%D0%BB%D0%BE%D0%BA%D0%B8%D1%80%D0%BE%D0%B2%D0%B0%D0%BD"
	"%D0%BE / Blocked%3C/h1%3E%3Cp%3EThe ad blocker stopped this page (a filter list marks its address as an ad, "
	"tracker or malware server).%3C/p%3E%3Cp%3ETo open it anyway: UP to the toolbar, the %3Cb%3EBlock%3C/b%3E "
	"button (blocking off for this site), then reload.%3C/p%3E%3C/body%3E%3C/html%3E";

bool lux_adb_filter(struct nsurl *url, struct nsurl *referer, content_type accepted, bool child, struct nsurl **out)
{
	static char lurl[4096];
	struct who req, doc;
	struct adb_why why;
	unsigned type;
	size_t ulen;
	int r;

	*out = NULL;
	if (!url || !is_web(url))
		return false;
	if (accepted == CONTENT_ANY)
		type = child ? ADB_T_SUBDOCUMENT : ADB_T_DOCUMENT;
	else if (accepted == CONTENT_CSS)
		type = ADB_T_STYLESHEET;
	else if (accepted == CONTENT_IMAGE)
		type = ADB_T_IMAGE;
	else if (accepted == CONTENT_SCRIPT)
		type = ADB_T_SCRIPT;
	else if (accepted & CONTENT_HTML)
		type = ADB_T_SUBDOCUMENT;
	else
		type = ADB_T_OTHER;

	if (type == ADB_T_DOCUMENT) {		/* a new page */
		if (page)
			nsurl_unref(page);
		page = nsurl_ref(url);
		blocked = 0;
		page_hide = 0;
		page_off = !enabled || !lux_site_block(url);
	}
	if (!lux_adb_ready())
		return false;
	if (log_blocks < 0)
		log_blocks = getenv("LUXSURF_ADB_LOG") != NULL;
	ulen = lower(lurl, sizeof(lurl), nsurl_access(url), strlen(nsurl_access(url)));
	who_of(url, &req);
	if (type == ADB_T_DOCUMENT) {
		doc = req;
		if (!page_off) {
			r = decide(lurl, ulen, &req, &doc, ADB_T_DOCUMENT, &why);
			if (r == ADB_ALLOW && (why.types & ADB_T_DOCUMENT)) {
				page_off = true;	/* @@||site^$document: nothing on this page is blocked */
			} else if (r == ADB_BLOCK) {
				blocked++;
				if (log_blocks)
					fprintf(stderr, "adb: block document %s (%.*s)\n", lurl, (int)why.len, why.pat);
				return nsurl_create(blocked_page, out) == NSERROR_OK;
			}
			if (decide(lurl, ulen, &req, &doc, ADB_T_GENERICHIDE, NULL) == ADB_ALLOW)
				page_hide |= ADB_T_GENERICHIDE;
			if (decide(lurl, ulen, &req, &doc, ADB_T_SPECIFICHIDE, NULL) == ADB_ALLOW)
				page_hide |= ADB_T_SPECIFICHIDE;
			if (decide(lurl, ulen, &req, &doc, ADB_T_ELEMHIDE, NULL) == ADB_ALLOW)
				page_hide |= ADB_T_ELEMHIDE;
		}
		return false;
	}
	if (page_off)
		return false;
	if (!who_of(referer ? referer : page, &doc))
		doc = req;
	r = decide(lurl, ulen, &req, &doc, type, &why);
	if (r != ADB_BLOCK)
		return false;
	blocked++;
	if (log_blocks)
		fprintf(stderr, "adb: block %s %s (%.*s)\n",
			type == ADB_T_SCRIPT ? "script" : type == ADB_T_IMAGE ? "image" : type == ADB_T_STYLESHEET ?
			"css" : type == ADB_T_SUBDOCUMENT ? "frame" : "other", lurl, (int)why.len, why.pat);
	return nsurl_create(type == ADB_T_STYLESHEET ? "data:text/css," :
			    type == ADB_T_SCRIPT ? "data:text/javascript," :
			    type == ADB_T_SUBDOCUMENT ? "data:text/html," :
			    "data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7", out) == NSERROR_OK;
}

int lux_adb_cosmetic(const char *host, size_t host_len, const char *const *keys, const size_t *key_lens,
		     int nkeys, int max, void (*emit)(void *ctx, const char *sel), void *ctx)
{
	char h[256], ent[260];
	const char *d, *dot;

	static int mode = -1;		/* LUXSURF_COSMETIC: 0 off, 1 keyed + site only, 2 all (default) */

	if (mode < 0)
		mode = getenv("LUXSURF_COSMETIC") ? atoi(getenv("LUXSURF_COSMETIC")) : 2;
	if (page_off || !mode || !lux_adb_ready())
		return 0;
	lower(h, sizeof(h), host, host_len);
	d = psl_domain(h, strlen(h));
	dot = d ? strchr(d, '.') : NULL;
	ent[0] = 0;
	if (dot)
		snprintf(ent, sizeof(ent), "%.*s.*", (int)(dot - d), d);
	return adb_cosmetic(&idx, h, strlen(h), ent, keys, key_lens, nkeys, page_hide | (mode < 2 ? ADB_T_NOHIGHLY : 0),
			    max, emit, ctx);
}

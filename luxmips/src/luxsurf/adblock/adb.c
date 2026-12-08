/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf ad blocker: the matcher. Plain C (no NetSurf types), used by the browser
 * (core/content/lux_adb.c) and by the laptop tests (tests/adb_test.c).
 *
 * A request is checked against
 *   - the host table: the request host and each parent domain (||host^ rules, the bulk),
 *   - the token buckets: every [a-z0-9%] run of the URL (each pattern filter is filed under
 *     the rarest whole token it contains, as uBO does; the bucket's patterns are then tested),
 *   - the per-site table: filters without a token but with domain= (looked up by the page),
 *   - the few filters with neither (the "no token" chain),
 *   - for documents only: the URL-prefix table (||host/path^$document, the malware list).
 * Block wins over nothing, an exception (@@) over a block, $important over an exception. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "adb.h"

#define MAXLABELS	12

#ifdef ADB_TOUCH	/* tests: which 4 KiB pages of the index a run reads (its true working set) */
unsigned char adb_touched[1 << 16];
#define TOUCH(a, p, n) adb_touch(a, (const void *)(p), (size_t)(n))
static void adb_touch(const struct adb *a, const void *p, size_t n)
{
	size_t o = (size_t)((const uint8_t *)p - a->base), e = o + (n ? n : 1);

	for (; o < e; o = (o | 4095) + 1)
		adb_touched[(o >> 12) & 0xffff] = 1;
}
#else
#define TOUCH(a, p, n) ((void)0)
#endif

#ifdef ADB_STATS
unsigned long adb_stat_tests, adb_stat_globs, adb_stat_lookups;
#define STAT(x) (adb_stat_##x++)
#else
#define STAT(x) ((void)0)
#endif

#define MAXTOKENS	96

uint64_t adb_fnv64(const char *s, size_t n)
{
	uint64_t h = 0xcbf29ce484222325ull;

	while (n--)
		h = (h ^ (unsigned char)*s++) * 0x100000001b3ull;
	return h;
}

uint32_t adb_fnv32(const char *s, size_t n)
{
	uint32_t h = 0x811c9dc5u;

	while (n--)
		h = (h ^ (unsigned char)*s++) * 0x01000193u;
	return h;
}

int adb_open(struct adb *a, const char *path, int verify)
{
	struct stat st;
	void *m;

	memset(a, 0, sizeof(*a));
	a->fd = open(path, O_RDONLY | O_CLOEXEC);
	if (a->fd < 0 || fstat(a->fd, &st) || st.st_size < (off_t)sizeof(struct adb_header)) {
		fprintf(stderr, "adb: %s: %s\n", path, strerror(errno ? errno : EINVAL));
		goto fail;
	}
	m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, a->fd, 0);
	if (m == MAP_FAILED) {
		perror("adb: mmap");
		goto fail;
	}
	a->base = m;
	a->size = (size_t)st.st_size;
	a->h = m;
	/* lookups jump around: no read-ahead around each page fault (on the projector that would read
	 * 128 KiB from the USB stick for every 4 KiB page the matcher needs) */
	madvise(m, a->size, MADV_RANDOM);
	if (memcmp(a->h->magic, ADB_MAGIC, 8) || a->h->version != ADB_VERSION || a->h->total != a->size) {
		fprintf(stderr, "adb: %s: not a version %d index (or truncated)\n", path, ADB_VERSION);
		goto fail;
	}
	if (verify && adb_fnv32((const char *)a->base + 128, a->size - 128) != a->h->checksum) {
		fprintf(stderr, "adb: %s: checksum mismatch\n", path);
		goto fail;
	}
	return 0;
fail:
	adb_close(a);
	return -1;
}

void adb_close(struct adb *a)
{
	if (a->base)
		munmap((void *)a->base, a->size);
	if (a->fd >= 0)
		close(a->fd);
	memset(a, 0, sizeof(*a));
	a->fd = -1;
}

static const uint32_t *u32at(const struct adb *a, uint32_t off)
{
	return (const uint32_t *)(const void *)(a->base + off);
}

static const uint32_t *pool32(const struct adb *a, uint32_t off)
{
	return u32at(a, a->h->off_pool + off);
}

static int tab_get(const struct adb *a, uint32_t tab, uint64_t h, uint32_t *val)
{
	const uint32_t *t = u32at(a, tab), *start = t + 2, *e;
	uint32_t bits = t[0], b = (uint32_t)(h >> (64 - bits)), lo = (uint32_t)h, i, end;

	e = start + (1u << bits) + 1;
	TOUCH(a, t, 8);
	TOUCH(a, start + b, 8);
	STAT(lookups);
	for (i = start[b], end = start[b + 1]; i < end; i++) {
		TOUCH(a, e + 2 * i, 8);
		if (e[2 * i] == lo) {
			*val = e[2 * i + 1];
			return 1;
		}
		if (e[2 * i] > lo)
			break;
	}
	return 0;
}

/* ---------------------------------------------------------------- one request */
struct mctx {
	const struct adb *a;
	const struct adb_req *r;
	int third, block, except, important;
	long tok_pos;		/* where the token of the chain being tested is in the URL, -1: none */
	int tok_first;		/* its first occurrence (filters without a fixed offset run only then) */
	size_t host_off, host_end;
	uint32_t doc_h[MAXLABELS], req_h[MAXLABELS], doc_ent, req_ent;
	int ndoc, nreq;
	const struct adb_rec *why_block, *why_except;
};

static int is_sep(unsigned char c)
{
	return !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || c == '_' ||
		 c == '-' || c == '.' || c == '%');
}

/* the pattern [p, pe) against the URL from s; anchor_end: it must use up the URL */
static int glob(const char *p, const char *pe, const char *s, const char *se, int anchor_end)
{
	const char *sp = NULL, *ss = NULL;

	for (;;) {
		if (p < pe && *p == '*') {
			sp = ++p;
			ss = s;
			continue;
		}
		if (p == pe) {
			if (!anchor_end || s == se)
				return 1;
		} else if (s < se && (*p == '^' ? is_sep((unsigned char)*s) : *p == *s)) {
			p++;
			s++;
			continue;
		} else if (*p == '^' && s == se) {
			p++;
			continue;
		}
		if (!sp || ss >= se)
			return 0;
		p = sp;
		s = ++ss;
	}
}

static int pattern(const struct mctx *c, const struct adb_rec *rec)
{
	const char *pat = rec->pat, *pe = rec->pat + rec->pat_len, *url = c->r->url, *ue = url + c->r->url_len, *s;
	int ae = (rec->flags & ADB_F_ANCHOR_RIGHT) != 0;
	size_t i;

	if (c->tok_pos >= 0 && rec->tok_off != 0xffff) {
		/* filed under a token at a known place: one alignment to try */
		long st = c->tok_pos - rec->tok_off;

		if (st < 0)
			return 0;
		if ((rec->flags & ADB_F_ANCHOR_LEFT) && st != 0)
			return 0;
		if ((rec->flags & ADB_F_ANCHOR_HOST) && ((size_t)st < c->host_off || (size_t)st >= c->host_end ||
							 ((size_t)st != c->host_off && url[st - 1] != '.')))
			return 0;
		return glob(pat, pe, url + st, ue, ae);
	}
	if (rec->flags & ADB_F_ANCHOR_LEFT)
		return glob(pat, pe, url, ue, ae);
	if (rec->flags & ADB_F_ANCHOR_HOST) {
		for (i = c->host_off; i < c->host_end; i++)
			if ((i == c->host_off || url[i - 1] == '.') && glob(pat, pe, url + i, ue, ae))
				return 1;
		return 0;
	}
	if (pat == pe)
		return 1;
	if (*pat != '*' && *pat != '^') {
		for (s = url; s < ue && (s = memchr(s, *pat, (size_t)(ue - s))); s++)
			if (glob(pat, pe, s, ue, ae))
				return 1;
		return 0;
	}
	for (s = url; s <= ue; s++)
		if (glob(pat, pe, s, ue, ae))
			return 1;
	return 0;
}

static int dom_ok(const struct adb *a, uint32_t off, const uint32_t *hs, int n, uint32_t ent)
{
	const uint32_t *l;
	uint32_t i;
	int j, pos = 0, posmatch = 0;

	if (!off)
		return 1;
	l = pool32(a, off);
	TOUCH(a, l, 4 + 4 * l[0]);
	for (i = 0; i < l[0]; i++) {
		uint32_t e = l[1 + i], key = e & ~3u;
		int m = 0;

		if (e & 2)
			m = ent && key == ent;
		else
			for (j = 0; j < n && !m; j++)
				m = hs[j] == key;
		if (e & 1) {
			if (m)
				return 0;
		} else {
			pos = 1;
			posmatch |= m;
		}
	}
	return !pos || posmatch;
}

static void test(struct mctx *c, const struct adb_rec *rec)
{
	unsigned types = rec->types;

	STAT(tests);
	if (!types)
		types = rec->flags & (ADB_F_EXCEPT | ADB_F_PUREHOST) ? ADB_T_ALL : ADB_T_DEFAULT;
	if (!(types & c->r->type))
		return;
	if ((rec->party == ADB_P_3P && !c->third) || (rec->party == ADB_P_1P && c->third))
		return;
	if (rec->doms && !dom_ok(c->a, rec->doms, c->doc_h, c->ndoc, c->doc_ent))
		return;
	if (rec->to && !dom_ok(c->a, rec->to, c->req_h, c->nreq, c->req_ent))
		return;
	if (c->tok_pos >= 0 && !c->tok_first && rec->tok_off == 0xffff)
		return;			/* a full scan already ran at the token's first occurrence */
	if (!(rec->flags & ADB_F_PUREHOST) && (STAT(globs), !pattern(c, rec)))
		return;
	if (rec->flags & ADB_F_EXCEPT) {
		if (!c->except)
			c->why_except = rec;
		c->except = 1;
	} else {
		if (!c->block || (rec->flags & ADB_F_IMPORTANT))
			c->why_block = rec;
		c->block = 1;
		if (rec->flags & ADB_F_IMPORTANT)
			c->important = 1;
	}
}

static void chain(struct mctx *c, uint32_t v)
{
	const struct adb *a = c->a;
	const uint32_t *p;
	uint32_t i;

	if (v & 0x80000000u) {
		const struct adb_rec *r = (const void *)(a->base + a->h->off_recs + (v & 0x7fffffffu) * 4);

		TOUCH(a, r, sizeof(*r) + r->pat_len);
		test(c, r);
		return;
	}
	p = pool32(a, v);
	TOUCH(a, p, 4 + 4 * p[0]);
	for (i = 0; i < p[0] && !c->important; i++) {
		const struct adb_rec *r = (const void *)(a->base + a->h->off_recs + p[1 + i] * 4);

		TOUCH(a, r, sizeof(*r) + r->pat_len);
		test(c, r);
	}
}

/* fnv32 & ~3 of the host and each parent domain (not the last label alone) */
static int suffixes(const char *h, size_t n, uint32_t *out)
{
	int k = 0;
	size_t i;

	if (!n)
		return 0;
	out[k++] = adb_fnv32(h, n) & ~3u;
	for (i = 0; i < n && k < MAXLABELS; i++)
		if (h[i] == '.' && memchr(h + i + 1, '.', n - i - 1))
			out[k++] = adb_fnv32(h + i + 1, n - i - 1) & ~3u;
	return k;
}

/* the entity "name.*" of a registrable domain "name.suffix" into buf: its length, 0 = none */
static size_t entity_key(const char *d, size_t n, char buf[128])
{
	const char *dot = memchr(d, '.', n);
	size_t l;

	if (!dot || (l = (size_t)(dot - d)) + 3 > 128)
		return 0;
	memcpy(buf, d, l);
	memcpy(buf + l, ".*", 2);
	return l + 2;
}

int adb_match(const struct adb *a, const struct adb_req *r, struct adb_why *why)
{
	struct mctx c;
	uint64_t seen[MAXTOKENS];
	int nseen = 0, k;
	size_t i, j, dent_len, rent_len;
	uint32_t v;
	const struct adb_rec *w;
	char dent[128], rent[128];	/* the page's and the request's entity ("name.*") */

	if (!a || !a->base)
		return ADB_NONE;
	memset(&c, 0, sizeof(c));
	c.a = a;
	c.r = r;
	c.tok_pos = -1;
	c.host_off = r->host ? (size_t)(r->host - r->url) : 0;
	c.host_end = c.host_off + r->host_len;
	if (r->req_domain_len && r->doc_domain_len)
		c.third = r->req_domain_len != r->doc_domain_len || memcmp(r->req_domain, r->doc_domain, r->req_domain_len);
	else
		c.third = r->host_len != r->doc_host_len || memcmp(r->host, r->doc_host, r->host_len);
	c.ndoc = suffixes(r->doc_host, r->doc_host_len, c.doc_h);
	c.nreq = suffixes(r->host, r->host_len, c.req_h);
	dent_len = r->doc_domain_len ? entity_key(r->doc_domain, r->doc_domain_len, dent) : 0;
	rent_len = r->req_domain_len ? entity_key(r->req_domain, r->req_domain_len, rent) : 0;
	c.doc_ent = dent_len ? adb_fnv32(dent, dent_len) & ~3u : 0;	/* as domain lists store them */
	c.req_ent = rent_len ? adb_fnv32(rent, rent_len) & ~3u : 0;

	/* the host and its parents */
	for (i = 0; i < r->host_len && !c.important; i++)
		if (i == 0 || r->host[i - 1] == '.') {
			if (i && !memchr(r->host + i, '.', r->host_len - i))
				break;			/* not the top-level label alone */
			if (tab_get(a, a->h->off_hosts, adb_fnv64(r->host + i, r->host_len - i), &v))
				chain(&c, v);
		}
	/* every token of the URL, once */
	for (i = 0; i < r->url_len && !c.important;) {
		unsigned char ch = (unsigned char)r->url[i];
		uint64_t h;

		if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '%')) {
			i++;
			continue;
		}
		for (j = i; j < r->url_len; j++) {
			ch = (unsigned char)r->url[j];
			if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '%'))
				break;
		}
		h = adb_fnv64(r->url + i, j - i);
		for (k = 0; k < nseen && seen[k] != h; k++)
			;
		c.tok_first = k == nseen;
		if (c.tok_first && nseen < MAXTOKENS)
			seen[nseen++] = h;
		c.tok_pos = (long)i;
		i = j;
		if (tab_get(a, a->h->off_tokens, h, &v))
			chain(&c, v);
	}
	c.tok_pos = -1;
	/* filters without a token, filed under the sites they are for */
	for (i = 0; i < r->doc_host_len && !c.important; i++)
		if (i == 0 || r->doc_host[i - 1] == '.')
			if (tab_get(a, a->h->off_domains, adb_fnv64(r->doc_host + i, r->doc_host_len - i), &v))
				chain(&c, v);
	if (!c.important && dent_len && tab_get(a, a->h->off_domains, adb_fnv64(dent, dent_len), &v))
		chain(&c, v);		/* and under the page's entity */
	if (!c.important)
		chain(&c, a->h->notok);
	/* documents: ||host/path^ prefixes */
	if (r->type == ADB_T_DOCUMENT && !c.important && !c.block)
		for (i = 0; i < r->host_len; i++)
			if (i == 0 || r->host[i - 1] == '.') {
				uint64_t h = 0xcbf29ce484222325ull;
				size_t s = c.host_off + i;

				for (j = s; j <= r->url_len; j++) {
					if (j >= c.host_end && (j == r->url_len || is_sep((unsigned char)r->url[j])) &&
					    tab_get(a, a->h->off_docurl, h, &v))
						chain(&c, v);
					if (j < r->url_len)
						h = (h ^ (unsigned char)r->url[j]) * 0x100000001b3ull;
				}
			}

	w = NULL;
	k = ADB_NONE;
	if (c.important) {
		k = ADB_BLOCK;
		w = c.why_block;
	} else if (c.block && c.except) {
		k = ADB_ALLOW;
		w = c.why_except;
	} else if (c.block) {
		k = ADB_BLOCK;
		w = c.why_block;
	} else if (c.except) {
		w = c.why_except;		/* an exception with nothing to undo: e.g. $document, $generichide */
		k = r->type & (ADB_T_DOCUMENT | ADB_T_GENERICHIDE | ADB_T_ELEMHIDE | ADB_T_SPECIFICHIDE) ? ADB_ALLOW : ADB_NONE;
	}
	if (why) {
		why->pat = w ? w->pat : "";
		why->len = w ? w->pat_len : 0;
		why->types = w ? w->types : 0;
		why->flags = w ? w->flags : 0;
		if (w && (w->flags & ADB_F_PUREHOST)) {
			why->pat = "(host)";
			why->len = 6;
		}
	}
	return k;
}

/* ---------------------------------------------------------------- element hiding */
struct cctx {
	const struct adb *a;
	uint32_t exc[512], done[1024];
	int nexc, ndone, max;
	void (*emit)(void *ctx, const char *sel);
	void *ctx;
};

static void sel_list(struct cctx *c, uint32_t off, int is_exc)
{
	const uint32_t *l = pool32(c->a, off);
	uint32_t i;
	int k;

	TOUCH(c->a, l, 4 + 4 * l[0]);
	for (i = 0; i < l[0]; i++) {
		uint32_t s = l[1 + i];

		if (is_exc) {
			if (c->nexc < (int)(sizeof(c->exc) / sizeof(c->exc[0])))
				c->exc[c->nexc++] = s;
			continue;
		}
		if (c->ndone >= c->max)
			return;
		for (k = 0; k < c->nexc && c->exc[k] != s; k++)
			;
		if (k < c->nexc)
			continue;
		for (k = 0; k < c->ndone && c->done[k] != s; k++)
			;
		if (k < c->ndone)
			continue;
		c->done[c->ndone++] = s;
		TOUCH(c->a, c->a->base + c->a->h->off_pool + s, strlen((const char *)c->a->base + c->a->h->off_pool + s) + 1);
		c->emit(c->ctx, (const char *)c->a->base + c->a->h->off_pool + s);
	}
}

static void site_lists(struct cctx *c, uint32_t tab, const char *host, size_t n, const char *ent, int is_exc)
{
	size_t i;
	uint32_t v;

	for (i = 0; i < n; i++)
		if (i == 0 || host[i - 1] == '.')
			if (tab_get(c->a, tab, adb_fnv64(host + i, n - i), &v))
				sel_list(c, v, is_exc);
	if (ent && *ent && tab_get(c->a, tab, adb_fnv64(ent, strlen(ent)), &v))
		sel_list(c, v, is_exc);
}

int adb_cosmetic(const struct adb *a, const char *host, size_t host_len, const char *ent,
		 const char *const *keys, const size_t *key_lens, int nkeys, unsigned flags, int max,
		 void (*emit)(void *ctx, const char *sel), void *ctx)
{
	static struct cctx c;	/* 6 KiB: not on the stack */
	uint32_t v;
	int i;

	if (!a || !a->base)
		return 0;
	memset(&c, 0, sizeof(c));
	c.a = a;
	c.max = max < 1024 ? max : 1024;
	c.emit = emit;
	c.ctx = ctx;
	site_lists(&c, a->h->off_siteexc, host, host_len, ent, 1);
	if (!(flags & (ADB_T_SPECIFICHIDE | ADB_T_ELEMHIDE)))
		site_lists(&c, a->h->off_site, host, host_len, ent, 0);
	if (!(flags & (ADB_T_GENERICHIDE | ADB_T_ELEMHIDE))) {
		for (i = 0; i < nkeys && c.ndone < c.max; i++)
			if (tab_get(a, a->h->off_generic, adb_fnv64(keys[i], key_lens[i]), &v))
				sel_list(&c, v, 0);
		if (!(flags & ADB_T_NOHIGHLY))
			sel_list(&c, a->h->highly, 0);
	}
	return c.ndone;
}

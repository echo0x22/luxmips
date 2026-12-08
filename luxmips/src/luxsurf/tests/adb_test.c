/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf ad blocker tests on the laptop (also runs under qemu-mipsel for instruction counts).
 *
 *   adb_test INDEX VECTORS            check every vector, print failures, exit 1 if any
 *   adb_test INDEX -bench URLS N      time N passes over a file of "type url doc_url" lines
 *   adb_test INDEX -css HOST KEY...   print the element-hiding selectors for a page
 *
 * Vector lines: "block|allow|none TYPE URL DOC_URL" or "css HOST SELECTOR [KEY...]" (the
 * selector must be emitted for that page with those class/id keys) or "nocss HOST SELECTOR
 * [KEY...]" (must not be). TYPE: script image stylesheet object subdocument document xhr font
 * media other generichide elemhide. Registrable domains come from NetSurf's libnspsl. */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>

#include "adb.h"

const char *nspsl_getpublicsuffix(const char *hostname);

static const struct { const char *n; unsigned t; } types[] = {
	{ "script", ADB_T_SCRIPT }, { "image", ADB_T_IMAGE }, { "stylesheet", ADB_T_STYLESHEET },
	{ "object", ADB_T_OBJECT }, { "subdocument", ADB_T_SUBDOCUMENT }, { "document", ADB_T_DOCUMENT },
	{ "xhr", ADB_T_XHR }, { "font", ADB_T_FONT }, { "media", ADB_T_MEDIA }, { "other", ADB_T_OTHER },
	{ "generichide", ADB_T_GENERICHIDE }, { "elemhide", ADB_T_ELEMHIDE }, { "specifichide", ADB_T_SPECIFICHIDE },
};

static unsigned type_of(const char *n)
{
	unsigned i;

	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
		if (!strcmp(n, types[i].n))
			return types[i].t;
	fprintf(stderr, "unknown type %s\n", n);
	exit(2);
}

/* host of a lowercased URL, in place */
static void host_of(const char *url, const char **h, size_t *n)
{
	const char *p = strstr(url, "://"), *e;

	if (!p) {
		*h = url;
		*n = 0;
		return;
	}
	p += 3;
	for (e = p; *e && *e != '/' && *e != ':' && *e != '?' && *e != '#'; e++)
		;
	*h = p;
	*n = (size_t)(e - p);
}

static void domain_of(const char *h, size_t n, char *out, size_t cap)
{
	char buf[256];
	const char *s;

	snprintf(buf, sizeof(buf), "%.*s", (int)n, h);
	s = nspsl_getpublicsuffix(buf);
	snprintf(out, cap, "%s", s ? s : buf);
}

static void lower(char *s)
{
	for (; *s; s++)
		*s = (char)tolower((unsigned char)*s);
}

static int decide(const struct adb *a, char *url, char *doc, unsigned type, struct adb_why *why)
{
	struct adb_req r;
	static char rd[256], dd[256];

	lower(url);
	lower(doc);
	memset(&r, 0, sizeof(r));
	r.url = url;
	r.url_len = strlen(url);
	host_of(url, &r.host, &r.host_len);
	host_of(doc, &r.doc_host, &r.doc_host_len);
	domain_of(r.host, r.host_len, rd, sizeof(rd));
	domain_of(r.doc_host, r.doc_host_len, dd, sizeof(dd));
	r.req_domain = rd;
	r.req_domain_len = strlen(rd);
	r.doc_domain = dd;
	r.doc_domain_len = strlen(dd);
	r.type = type;
	return adb_match(a, &r, why);
}

struct sels { char buf[65536]; size_t n; int count; };

static void collect(void *ctx, const char *sel)
{
	struct sels *s = ctx;
	size_t l = strlen(sel);

	if (s->n + l + 2 < sizeof(s->buf)) {
		memcpy(s->buf + s->n, sel, l);
		s->n += l;
		s->buf[s->n++] = '\n';
		s->buf[s->n] = 0;
	}
	s->count++;
}

static int css_for(const struct adb *a, const char *host, char **keys, int nkeys, struct sels *out)
{
	size_t lens[64];
	char dom[256], ent[260];
	const char *dot;
	int i;

	for (i = 0; i < nkeys; i++)
		lens[i] = strlen(keys[i]);
	domain_of(host, strlen(host), dom, sizeof(dom));
	dot = strchr(dom, '.');
	snprintf(ent, sizeof(ent), "%.*s.*", dot ? (int)(dot - dom) : 0, dom);
	memset(out, 0, sizeof(*out));
	return adb_cosmetic(a, host, strlen(host), dot ? ent : "", (const char *const *)keys, lens, nkeys, 0, 1000,
			    collect, out);
}

int main(int argc, char **argv)
{
	struct adb a;
	char line[8192];
	int fails = 0, n = 0;
	FILE *f;

	if (argc < 3 || adb_open(&a, argv[1], !getenv("ADB_NOVERIFY")))
		return 2;
	if (getenv("ADB_RANDOM"))
		madvise((void *)a.base, a.size, MADV_RANDOM);
	if (!strcmp(argv[2], "-css") && argc >= 4) {
		struct sels s;

		css_for(&a, argv[3], argv + 4, argc - 4, &s);
		fputs(s.buf, stdout);
		return 0;
	}
	if (!strcmp(argv[2], "-bench") && argc >= 5) {
		static char urls[4096][2][1024];
		static unsigned ty[4096];
		struct timespec t0, t1;
		int m = 0, pass, reps = atoi(argv[4]), blocked = 0, i;
		char t[32];

		f = fopen(argv[3], "r");
		while (f && m < 4096 && fgets(line, sizeof(line), f))
			if (sscanf(line, "%31s %1023s %1023s", t, urls[m][0], urls[m][1]) == 3)
				ty[m++] = type_of(t);
		clock_gettime(CLOCK_MONOTONIC, &t0);
		if (getenv("ADB_BENCH_MATCH_ONLY")) {	/* requests prepared once: adb_match() alone */
			static struct adb_req rq[4096];
			static char dom[4096][2][256];

			for (i = 0; i < m; i++) {
				lower(urls[i][0]);
				lower(urls[i][1]);
				memset(&rq[i], 0, sizeof(rq[i]));
				rq[i].url = urls[i][0];
				rq[i].url_len = strlen(urls[i][0]);
				host_of(urls[i][0], &rq[i].host, &rq[i].host_len);
				host_of(urls[i][1], &rq[i].doc_host, &rq[i].doc_host_len);
				domain_of(rq[i].host, rq[i].host_len, dom[i][0], 256);
				domain_of(rq[i].doc_host, rq[i].doc_host_len, dom[i][1], 256);
				rq[i].req_domain = dom[i][0];
				rq[i].req_domain_len = strlen(dom[i][0]);
				rq[i].doc_domain = dom[i][1];
				rq[i].doc_domain_len = strlen(dom[i][1]);
				rq[i].type = ty[i];
			}
			clock_gettime(CLOCK_MONOTONIC, &t0);
			for (pass = 0; pass < reps; pass++)
				for (i = 0; i < m; i++)
					blocked += adb_match(&a, &rq[i], NULL) == ADB_BLOCK;
		} else {
			for (pass = 0; pass < reps; pass++)
				for (i = 0; i < m; i++) {
					char u[1024], d[1024];

					strcpy(u, urls[i][0]);
					strcpy(d, urls[i][1]);
					blocked += decide(&a, u, d, ty[i], NULL) == ADB_BLOCK;
				}
		}
		clock_gettime(CLOCK_MONOTONIC, &t1);
#ifdef ADB_STATS
		{
			extern unsigned long adb_stat_tests, adb_stat_globs, adb_stat_lookups;

			printf("per request: %.1f table lookups, %.1f filters tested, %.1f patterns matched\n",
			       (double)adb_stat_lookups / (m * reps), (double)adb_stat_tests / (m * reps),
			       (double)adb_stat_globs / (m * reps));
		}
#endif
		{	/* resident pages of the index after these requests */
			FILE *sm = fopen("/proc/self/smaps", "r");
			char l2[512];
			int in = 0;
			long rss = 0;

			while (sm && fgets(l2, sizeof(l2), sm)) {
				if (!strncmp(l2, "Rss:", 4) || !strchr(l2, ' ') || strchr(l2, ':') < strchr(l2, ' '))
					;	/* a field line */
				else
					in = strstr(l2, ".idx") != NULL;	/* a mapping line */
				if (in && !strncmp(l2, "Rss:", 4))
					rss += atol(l2 + 4);
			}
			if (sm)
				fclose(sm);
			printf("index resident (this kernel): %ld KiB of %zu KiB\n", rss, a.size / 1024);
#ifdef ADB_TOUCH
			{
				extern unsigned char adb_touched[1 << 16];
				int pg, np = 0;

				for (pg = 0; pg < (1 << 16); pg++)
					np += adb_touched[pg];
				printf("index pages read by the matcher: %d (%d KiB)\n", np, np * 4);
			}
#endif
		}
		printf("%d requests x %d: %.2f us per request, %d blocked per pass\n", m, reps,
		       ((t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3) / ((double)m * reps), blocked / reps);
		return 0;
	}
	f = fopen(argv[2], "r");
	if (!f) {
		perror(argv[2]);
		return 2;
	}
	while (fgets(line, sizeof(line), f)) {
		char *w[66], *p = line;
		int nw = 0;

		line[strcspn(line, "\r\n")] = 0;
		while (nw < 66 && (w[nw] = strtok(nw ? NULL : p, " \t")))
			nw++;
		if (!nw || w[0][0] == '#')
			continue;
		n++;
		if (!strcmp(w[0], "css") || !strcmp(w[0], "nocss")) {
			struct sels s;
			char needle[1024];
			int has;

			css_for(&a, w[1], w + 3, nw - 3, &s);
			snprintf(needle, sizeof(needle), "\n%s\n", w[2]);
			memmove(s.buf + 1, s.buf, s.n + 1);
			s.buf[0] = '\n';
			has = strstr(s.buf, needle) != NULL;
			if (has != !strcmp(w[0], "css")) {
				printf("FAIL %s %s %s (got %d selectors)\n", w[0], w[1], w[2], s.count);
				fails++;
			}
			continue;
		}
		if (nw < 4) {
			printf("bad line: %s\n", line);
			fails++;
			continue;
		}
		{
			struct adb_why why;
			int want = !strcmp(w[0], "block") ? ADB_BLOCK : !strcmp(w[0], "allow") ? ADB_ALLOW : ADB_NONE;
			int got = decide(&a, w[2], w[3], type_of(w[1]), &why);

			if (got != want) {
				printf("FAIL want %s got %s: %s %s from %s (filter: %.*s)\n", w[0],
				       got == ADB_BLOCK ? "block" : got == ADB_ALLOW ? "allow" : "none", w[1], w[2], w[3],
				       (int)why.len, why.pat);
				fails++;
			}
		}
	}
	printf("%d vectors, %d failures\n", n, fails);
	adb_close(&a);
	return fails ? 1 : 0;
}

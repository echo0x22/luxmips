/* SPDX-License-Identifier: GPL-2.0-only */
/* curlbench: libcurl 8.23 + Mbed TLS 4.1 cost on the projector's CPU (qemu-mipsel + qcount.so).
 *   curlbench CAFILE OUT URL [URL2]   GET URL (following redirects) into OUT ("-" = count only),
 *                                     then URL2 with the same handle (connection reuse)
 *   env CB_CHACHA=1: offer only ChaCha20-Poly1305 (TLS 1.3 and 1.2)
 * Heap = everything libcurl (curl_global_init_mem) and Mbed TLS/PSA (platform hooks) allocate. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curl/curl.h>
#include <mbedtls/platform.h>

#define MARK(n) __attribute__((noinline)) void qm##n(void) { __asm__ volatile("" ::: "memory"); }
MARK(0) MARK(1) MARK(2) MARK(3) MARK(4) MARK(5) MARK(6) MARK(7)

static size_t cur, peak, nalloc;
static void *h_malloc(size_t n)
{
	size_t *p = malloc(n + 8);

	if (!p)
		return NULL;
	*p = n;
	cur += n;
	nalloc++;
	if (cur > peak)
		peak = cur;
	return (char *)p + 8;
}
static void h_free(void *q)
{
	size_t *p;

	if (!q)
		return;
	p = (size_t *)((char *)q - 8);
	cur -= *p;
	free(p);
}
static void *h_calloc(size_t n, size_t s)
{
	void *p;

	if (s && n * s / s != n)
		return NULL;
	p = h_malloc(n * s);
	if (p)
		memset(p, 0, n * s);
	return p;
}
static void *h_realloc(void *q, size_t n)
{
	void *p;
	size_t old;

	if (!q)
		return h_malloc(n);
	old = *(size_t *)((char *)q - 8);
	p = h_malloc(n);
	if (!p)
		return NULL;
	memcpy(p, q, old < n ? old : n);
	h_free(q);
	return p;
}
static char *h_strdup(const char *s)
{
	size_t n = strlen(s) + 1;
	char *p = h_malloc(n);

	if (p)
		memcpy(p, s, n);
	return p;
}

static size_t got;
static FILE *out;
static size_t on_data(char *b, size_t sz, size_t n, void *u)
{
	got += sz * n;
	if (out && fwrite(b, sz, n, out) != n)
		return 0;
	return sz * n;
}

static int get(CURL *e, const char *url, const char *tag)
{
	long code = 0, conns = 0;
	CURLcode r;

	got = 0;
	curl_easy_setopt(e, CURLOPT_URL, url);
	peak = cur;
	r = curl_easy_perform(e);
	curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &code);
	curl_easy_getinfo(e, CURLINFO_NUM_CONNECTS, &conns);
	printf("%s: %s (%d) code %ld bytes %zu new-connections %ld heap now %zu peak %zu allocs %zu\n", tag,
	       curl_easy_strerror(r), (int)r, code, got, conns, cur, peak, nalloc);
	return r != CURLE_OK;
}

int main(int argc, char **argv)
{
	CURL *e;
	int bad;

	if (argc < 4)
		return fprintf(stderr, "usage: curlbench CAFILE OUT URL [URL2]\n"), 2;
	mbedtls_platform_set_calloc_free(h_calloc, h_free);
	if (curl_global_init_mem(CURL_GLOBAL_DEFAULT, h_malloc, h_free, h_realloc, h_strdup, h_calloc))
		return 1;
	out = strcmp(argv[2], "-") ? fopen(argv[2], "wb") : NULL;
	e = curl_easy_init();
	curl_easy_setopt(e, CURLOPT_CAINFO, argv[1]);
	curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(e, CURLOPT_USERAGENT, "luxanti-study/0 (libcurl)");
	curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_data);
	if (getenv("CB_CHACHA")) {
		curl_easy_setopt(e, CURLOPT_TLS13_CIPHERS, "TLS_CHACHA20_POLY1305_SHA256");
		curl_easy_setopt(e, CURLOPT_SSL_CIPHER_LIST, "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256:"
				 "TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256");
	}
	if (getenv("CB_NOREUSE"))	/* close after each transfer: the next one needs a new connection (resumption?) */
		curl_easy_setopt(e, CURLOPT_FORBID_REUSE, 1L);
	printf("init: heap now %zu peak %zu\n", cur, peak);
	qm0();
	bad = get(e, argv[3], "first");
	qm1();
	if (argc > 4) {
		qm2();
		bad |= get(e, argv[4], "second");
		qm3();
	}
	curl_easy_cleanup(e);
	curl_global_cleanup();
	if (out)
		fclose(out);
	printf("cleanup: heap now %zu\n", cur);
	return bad;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb tests: heap accounting through the linker (-Wl,--wrap=malloc,--wrap=free,--wrap=calloc,
 * --wrap=realloc), printed at exit when LUXCDB_HEAPSTAT is set: "heapstat: peak N now N calls N".
 * musl's calloc and realloc call malloc themselves, so they are rebuilt here on __real_malloc
 * (wrapping all four would otherwise count them twice; see the vf320-luxanti memory note). */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *__real_malloc(size_t n);
void __real_free(void *p);

static size_t cur, peak, calls;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
#define HDR 16

void *__wrap_malloc(size_t n)
{
	unsigned char *p = __real_malloc(n + HDR);

	if (!p)
		return NULL;
	memcpy(p, &n, sizeof(n));
	pthread_mutex_lock(&mx);
	cur += n;
	calls++;
	if (cur > peak)
		peak = cur;
	pthread_mutex_unlock(&mx);
	return p + HDR;
}

void __wrap_free(void *q)
{
	size_t n;

	if (!q)
		return;
	memcpy(&n, (unsigned char *)q - HDR, sizeof(n));
	pthread_mutex_lock(&mx);
	cur -= n;
	pthread_mutex_unlock(&mx);
	__real_free((unsigned char *)q - HDR);
}

void *__wrap_calloc(size_t a, size_t b)
{
	void *p;

	if (b && a > SIZE_MAX / b)
		return NULL;
	p = __wrap_malloc(a * b);
	if (p)
		memset(p, 0, a * b);
	return p;
}

void *__wrap_realloc(void *q, size_t n)
{
	size_t old;
	void *p;

	if (!q)
		return __wrap_malloc(n);
	if (!n) {
		__wrap_free(q);
		return NULL;
	}
	memcpy(&old, (unsigned char *)q - HDR, sizeof(old));
	p = __wrap_malloc(n);
	if (!p)
		return NULL;
	memcpy(p, q, old < n ? old : n);
	__wrap_free(q);
	return p;
}

static void report(void)
{
	fprintf(stderr, "heapstat: peak %zu now %zu calls %zu\n", peak, cur, calls);
}

__attribute__((constructor)) static void heapstat_init(void)
{
	if (getenv("LUXCDB_HEAPSTAT"))
		atexit(report);
}

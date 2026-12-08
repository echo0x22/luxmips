/*
 * memlat — memory load-to-use latency microbenchmark for VF320 / HC16xx.
 *
 * Classic dependent pointer-chase over a random cyclic permutation at
 * working-set sizes from 4 KiB to 32 MiB. Every load depends on the
 * previous one, so the time per iteration is the true load latency at
 * that working-set size (L1 / L2-if-any / TLB / DDR CL+tRCD visible).
 *
 * Integer-only, static-linkable, no deps.
 *
 * Build: mipsel-linux-gcc -O2 -mips32r2 -mtune=74kc -static -o memlat memlat.c
 * Usage: memlat [max_mib]
 * Output: TSV "wset_kb\tns_per_load"
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* xorshift32 — deterministic, no libc rand */
static uint32_t rng = 0x12345678;
static uint32_t xr(void)
{
	rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
	return rng;
}

static volatile uint32_t sink;

int main(int argc, char **argv)
{
	size_t max_mib = argc > 1 ? (size_t)atoi(argv[1]) : 32;
	size_t max_sz = max_mib << 20;
	/* one pointer per cacheline (32B on 74Kc) to defeat spatial locality */
	const size_t stride = 32;
	size_t max_n = max_sz / stride;

	uint32_t **buf = malloc(max_n * sizeof(void *) * (stride / sizeof(void *)));
	if (!buf) {
		fprintf(stderr, "memlat: cannot allocate %zu MiB\n", max_mib);
		return 1;
	}

	printf("# memlat max=%zuMiB stride=%zuB\n", max_mib, stride);
	printf("wset_kb\tns_per_load\n");

	for (size_t sz = 4096; sz <= max_sz; sz <<= 1) {
		size_t n = sz / stride;
		size_t slots = stride / sizeof(void *);

		/* Sattolo's algorithm: single random cycle through all lines */
		uint32_t *idx = malloc(n * sizeof(uint32_t));
		if (!idx) break;
		for (size_t i = 0; i < n; i++) idx[i] = i;
		for (size_t i = n - 1; i > 0; i--) {
			size_t j = xr() % i;
			uint32_t t = idx[i]; idx[i] = idx[j]; idx[j] = t;
		}
		for (size_t i = 0; i < n; i++) {
			size_t from = idx[i], to = idx[(i + 1) % n];
			buf[from * slots] = (uint32_t *)&buf[to * slots];
		}
		free(idx);

		/* warm up one full cycle, then measure */
		uint32_t **p = (uint32_t **)&buf[0];
		for (size_t i = 0; i < n; i++) p = (uint32_t **)*p;

		size_t iters = n * 4;
		if (iters < 1u << 20) iters = 1u << 20; /* >=1M loads for timer resolution */
		uint64_t t0 = now_ns();
		for (size_t i = 0; i < iters; i += 8) {
			p = (uint32_t **)*p; p = (uint32_t **)*p;
			p = (uint32_t **)*p; p = (uint32_t **)*p;
			p = (uint32_t **)*p; p = (uint32_t **)*p;
			p = (uint32_t **)*p; p = (uint32_t **)*p;
		}
		uint64_t t1 = now_ns();
		sink = (uint32_t)(uintptr_t)p;

		uint64_t ns10 = (t1 - t0) * 10ull / iters;
		printf("%zu\t%llu.%llu\n", sz / 1024,
		       (unsigned long long)(ns10 / 10), (unsigned long long)(ns10 % 10));
		fflush(stdout);
	}
	free(buf);
	return 0;
}

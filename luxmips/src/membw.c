/*
 * membw — DDR bandwidth microbenchmark for VF320 / HC16xx (MIPS 74Kc).
 *
 * Measures memset / memcpy / sequential-read / sequential-write bandwidth
 * on a large (default 16 MiB) buffer, far beyond the 32K L1 caches, so the
 * numbers reflect DDR3 + controller behaviour, not cache.
 *
 * Integer-only (soft-float board), static-linkable, no deps.
 *
 * Build: mipsel-linux-gcc -O2 -mips32r2 -mtune=74kc -static -o membw membw.c
 * Usage: membw [buf_mib] [passes]
 * Output: TSV lines "test\tbytes\tms\tMB/s" plus a summary.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* MB/s scaled by 1e3 to keep integer math: returns KB/s effectively */
static void report(const char *name, uint64_t bytes, uint64_t ns)
{
	uint64_t ms = ns / 1000000ull;
	uint64_t mbs10 = ns ? (bytes * 10000ull) / ns : 0; /* MB/s x10 (1 MB = 1e6 B) */
	printf("%s\t%llu\t%llu\t%llu.%llu\n", name,
	       (unsigned long long)bytes, (unsigned long long)ms,
	       (unsigned long long)(mbs10 / 10), (unsigned long long)(mbs10 % 10));
	fflush(stdout);
}

static volatile uint32_t sink;

int main(int argc, char **argv)
{
	size_t mib = argc > 1 ? (size_t)atoi(argv[1]) : 16;
	int passes = argc > 2 ? atoi(argv[2]) : 3;
	if (mib < 1) mib = 1;
	if (passes < 1) passes = 1;
	size_t sz = mib << 20;

	uint8_t *a = malloc(sz), *b = malloc(sz);
	if (!a || !b) {
		fprintf(stderr, "membw: cannot allocate 2x%zu MiB\n", mib);
		return 1;
	}
	/* touch all pages up front so faults don't pollute timing */
	memset(a, 0x5a, sz);
	memset(b, 0xa5, sz);

	printf("# membw buf=%zuMiB passes=%d\n", mib, passes);
	for (int p = 0; p < passes; p++) {
		uint64_t t0, t1;

		t0 = now_ns();
		memset(a, p, sz);
		t1 = now_ns();
		report("memset", sz, t1 - t0);

		t0 = now_ns();
		memcpy(b, a, sz);
		t1 = now_ns();
		report("memcpy", sz, t1 - t0);

		/* sequential read: sum words (defeats dead-code elim via sink) */
		t0 = now_ns();
		{
			uint32_t *w = (uint32_t *)a, s = 0;
			size_t n = sz / 4;
			for (size_t i = 0; i < n; i += 8)
				s += w[i] + w[i+1] + w[i+2] + w[i+3] +
				     w[i+4] + w[i+5] + w[i+6] + w[i+7];
			sink = s;
		}
		t1 = now_ns();
		report("read32", sz, t1 - t0);

		/* sequential write of words (no RMW of memset's byte path) */
		t0 = now_ns();
		{
			uint32_t *w = (uint32_t *)b;
			size_t n = sz / 4;
			for (size_t i = 0; i < n; i += 8) {
				w[i] = i; w[i+1] = i; w[i+2] = i; w[i+3] = i;
				w[i+4] = i; w[i+5] = i; w[i+6] = i; w[i+7] = i;
			}
		}
		t1 = now_ns();
		report("write32", sz, t1 - t0);
	}
	free(a);
	free(b);
	return 0;
}

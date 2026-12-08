/* SPDX-License-Identifier: GPL-2.0-only */
/* Laptop test of la_softfp.c against the hardware float (SSE, round to nearest even, no FTZ):
 *   cc -O2 -DLA_SOFTFP_TEST -o softfp_test tools/softfp_test.c la_softfp.c && ./softfp_test [N]
 * Random operand pairs (exponents biased towards the interesting ranges: subnormal, near
 * overflow, close exponents for cancellation) plus every pair of a list of edge values. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t lux___mulsf3(uint32_t, uint32_t), lux___addsf3(uint32_t, uint32_t), lux___subsf3(uint32_t, uint32_t);
int lux___ltsf2(uint32_t, uint32_t), lux___lesf2(uint32_t, uint32_t), lux___gtsf2(uint32_t, uint32_t);
int lux___gesf2(uint32_t, uint32_t), lux___eqsf2(uint32_t, uint32_t), lux___nesf2(uint32_t, uint32_t);
uint32_t lux___floatsisf(int32_t), lux___floatunsisf(uint32_t);
int32_t lux___fixsfsi(uint32_t);
uint32_t lux___fixunssfsi(uint32_t);

static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static int isnan_u(uint32_t u) { return (u & 0x7FFFFFFF) > 0x7F800000; }

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }

static uint32_t rand_float(uint32_t near)
{
	uint32_t r = rnd(), s = rnd() & 0x80000000u, f = rnd() & 0x7FFFFF, e;

	switch (r % 8) {
	case 0: e = 0; break;				/* subnormal / zero */
	case 1: e = 1 + rnd() % 3; break;		/* smallest normals */
	case 2: e = 250 + rnd() % 5; break;		/* near overflow */
	case 3: e = rnd() % 2 ? 255 : 254; break;
	case 4: return (near & 0x7F800000) | s | f;	/* same exponent as the other operand */
	case 5: { uint32_t ne = (near >> 23) & 0xFF; e = ne + (rnd() % 5) - 2; if (e > 255) e = 255; break; }
	default: e = rnd() % 256; break;
	}
	if (r % 13 == 0)
		f &= 0x7FFF00;				/* few bits: exact cases, ties */
	return s | (e << 23) | f;
}

static long fails;
static void check(const char *op, uint32_t a, uint32_t b, uint32_t got, uint32_t want)
{
	if (got == want || (isnan_u(got) && isnan_u(want)))
		return;
	if (fails++ < 20)
		printf("%s %08x %08x: got %08x want %08x (%g %g -> %g / %g)\n", op, a, b, got, want,
		       u2f(a), u2f(b), u2f(got), u2f(want));
}

static void test_pair(uint32_t a, uint32_t b)
{
	float fa = u2f(a), fb = u2f(b);
	volatile float va = fa, vb = fb;

	check("mul", a, b, lux___mulsf3(a, b), f2u(va * vb));
	check("add", a, b, lux___addsf3(a, b), f2u(va + vb));
	check("sub", a, b, lux___subsf3(a, b), f2u(va - vb));
	if ((lux___ltsf2(a, b) < 0) != (va < vb)) check("lt", a, b, 1, 0);
	if ((lux___lesf2(a, b) <= 0) != (va <= vb)) check("le", a, b, 1, 0);
	if ((lux___gtsf2(a, b) > 0) != (va > vb)) check("gt", a, b, 1, 0);
	if ((lux___gesf2(a, b) >= 0) != (va >= vb)) check("ge", a, b, 1, 0);
	if ((lux___eqsf2(a, b) == 0) != (va == vb)) check("eq", a, b, 1, 0);
	if ((lux___nesf2(a, b) != 0) != (va != vb)) check("ne", a, b, 1, 0);
}

int main(int argc, char **argv)
{
	long n = argc > 1 ? atol(argv[1]) : 100000000L;
	static const uint32_t edge[] = { 0, 0x80000000, 1, 0x80000001, 0x7FFFFF, 0x807FFFFF, 0x800000, 0x80800000,
		0x00FFFFFF, 0x3F800000, 0xBF800000, 0x3F7FFFFF, 0x3F800001, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000,
		0xFF800000, 0x7FC00000, 0xFFC00000, 0x7F800001, 0x4B000000, 0x4B7FFFFF, 0x4F000000, 0xCF000000,
		0x4EFFFFFF, 0x33800000, 0x34000000, 0x00400000, 0x40000000, 0xC0000000, 0x3F000000, 0x00000002 };
	int ne = sizeof(edge) / sizeof(edge[0]);

	for (int i = 0; i < ne; i++)
		for (int j = 0; j < ne; j++)
			test_pair(edge[i], edge[j]);
	for (long i = 0; i < n; i++) {
		uint32_t a = rand_float(0), b = rand_float(a);

		test_pair(a, b);
		if (i % 4 == 0) {
			int32_t k = (int32_t)rnd() >> (rnd() % 32);
			uint32_t uk = rnd() >> (rnd() % 32);

			check("i2f", (uint32_t)k, 0, lux___floatsisf(k), f2u((float)k));
			check("u2f", uk, 0, lux___floatunsisf(uk), f2u((float)uk));
			if (!isnan_u(a) && fabsf(u2f(a)) < 2147483520.0f)
				check("f2i", a, 0, (uint32_t)lux___fixsfsi(a), (uint32_t)(int32_t)u2f(a));
			if (!isnan_u(a) && u2f(a) >= 0 && u2f(a) < 4294967040.0f)
				check("f2u", a, 0, lux___fixunssfsi(a), (uint32_t)u2f(a));
		}
	}
	printf("%ld pairs + %d^2 edge pairs: %ld mismatches\n", n, ne, fails);
	return fails != 0;
}

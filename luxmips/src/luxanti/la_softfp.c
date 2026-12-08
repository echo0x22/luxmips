/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: faster single-precision soft-float for the 74Kc (no FPU).
 *
 * The toolchain's libgcc implements __addsf3, __mulsf3, ... with the generic soft-fp C code,
 * built for MIPS I (no clz: it even calls __clzsi2) and full rounding-mode / exception
 * support. Luanti is float-heavy (mesh generation, physics, map generation, culling): about half
 * of all instructions of its worker threads were in these routines. These replacements give the
 * same results as IEEE 754 binary32 with round-to-nearest-even for all inputs (normal,
 * subnormal, zero, infinity, NaN; no exception flags, which nothing reads), with a short path
 * for normal operands and results. Verified against the laptop's hardware float on 10^9 random
 * and all edge-case operand pairs (tools/softfp_test.c).
 *
 * Linked before libgcc, so these definitions are used instead of libgcc's. Names follow the
 * libgcc ABI (soft-float o32: float arguments and results in integer registers). */
#include <stdint.h>

#ifdef LA_SOFTFP_TEST
#define SF(name) lux_##name		/* laptop test build: our versions next to the hardware ones */
#else
#define SF(name) name
#endif

static inline int clz32(uint32_t x) { return __builtin_clz(x); }	/* x != 0 */

#define SIGN	0x80000000u
#define EXPM	0x7F800000u
#define FRACM	0x007FFFFFu
#define QNAN	0x7FC00000u

/* Round and pack: sign, biased exponent e of the leading bit position, mantissa m with the
 * leading 1 at bit 30 (i.e. 7 extra bits below the 23 fraction bits), sticky folded into bit 0.
 * Handles overflow to infinity and underflow to subnormals/zero (round to nearest even). */
static uint32_t pack_round(uint32_t sign, int e, uint32_t m)
{
	uint32_t r;

	if (e <= 0) {			/* subnormal result: shift right by 1 - e more */
		int sh = 1 - e;

		if (sh > 31)
			m = m != 0;
		else
			m = (m >> sh) | ((m << (32 - sh)) != 0);
		e = 0;
	}
	r = m >> 7;
	{
		uint32_t rem = m & 0x7F;

		if (rem > 0x40 || (rem == 0x40 && (r & 1)))
			r++;
	}
	/* r may carry into the exponent field: that is the right result (also 0x7FFFFF -> 2^-126,
	 * and 0xFFFFFF -> next exponent) */
	if (e == 0)
		return sign | r;	/* r < 2^23 (or == 2^23: smallest normal) */
	r = (uint32_t)(e - 1) * 0x800000u + r;	/* leading 1 at bit 23 adds the 1 */
	if (r >= EXPM)
		return sign | EXPM;
	return sign | r;
}

/* unpack a finite nonzero operand: mantissa with the leading 1 at bit 23, unbiased-ish exponent
 * (biased, but subnormals normalised: may be <= 0) */
static inline uint32_t unpack(uint32_t a, int *e)
{
	uint32_t ea = (a >> 23) & 0xFF, m = a & FRACM;

	if (ea) {
		*e = (int)ea;
		return m | 0x800000u;
	}
	{
		int s = clz32(m) - 8;	/* bring the top bit to bit 23 */

		*e = 1 - s;
		return m << s;
	}
}

/*########################################################################################################################*
*-----------------------------------------------------------Multiply------------------------------------------------------*
*#########################################################################################################################*/
static uint32_t mul_slow(uint32_t a, uint32_t b)
{
	uint32_t sign = (a ^ b) & SIGN, aa = a & ~SIGN, ab = b & ~SIGN;
	int ea, eb, e;
	uint32_t ma, mb;
	uint64_t p;

	if (aa > EXPM || ab > EXPM)
		return QNAN;
	if (aa == EXPM || ab == EXPM)
		return (aa == 0 || ab == 0) ? QNAN : sign | EXPM;
	if (aa == 0 || ab == 0)
		return sign;
	ma = unpack(aa, &ea);
	mb = unpack(ab, &eb);
	p = (uint64_t)ma * mb;			/* [2^46, 2^48) */
	e = ea + eb - 127;
	if (p >> 47) {
		e++;
		return pack_round(sign, e, (uint32_t)(p >> 17) | ((p & 0x1FFFF) != 0));
	}
	return pack_round(sign, e, (uint32_t)(p >> 16) | ((p & 0xFFFF) != 0));
}

uint32_t SF(__mulsf3)(uint32_t a, uint32_t b)
{
	uint32_t ea = (a >> 23) & 0xFF, eb = (b >> 23) & 0xFF;
	uint32_t ma, mb, m, sign;
	uint64_t p;
	int e;

	if (ea - 1 >= 254 || eb - 1 >= 254)	/* zero, subnormal, inf, NaN operand */
		return mul_slow(a, b);
	sign = (a ^ b) & SIGN;
	ma = (a & FRACM) | 0x800000u;
	mb = (b & FRACM) | 0x800000u;
	p = (uint64_t)(ma << 8) * (mb << 8);	/* product in [2^62, 2^64) */
	e = (int)(ea + eb) - 127;
	if (!(p >> 63)) {
		p <<= 1;
		e--;
	}
	/* leading 1 at bit 63: 24 result bits 63..40, round bit 39, sticky below */
	m = (uint32_t)(p >> 40);
	{
		uint32_t low = (uint32_t)p, mid = (uint32_t)(p >> 32) & 0xFF;	/* bits 39..32 */

		if ((mid & 0x80) && ((mid & 0x7F) || low || (m & 1)))
			m++;
	}
	e += 1;
	if ((uint32_t)(e - 1) >= 254 || m >> 24)	/* over/underflow, or the rounding carried */
		return pack_round(sign, e, (uint32_t)(p >> 33) | (((uint32_t)p | ((uint32_t)(p >> 32) & 1)) != 0));
	return sign | (((uint32_t)(e - 1) << 23) + m);
}

/*########################################################################################################################*
*---------------------------------------------------------Add/subtract----------------------------------------------------*
*#########################################################################################################################*/
static uint32_t add_slow(uint32_t a, uint32_t b)
{
	uint32_t aa = a & ~SIGN, ab = b & ~SIGN;

	if (aa > EXPM || ab > EXPM)
		return QNAN;
	if (aa == EXPM)
		return (ab == EXPM && (a ^ b) & SIGN) ? QNAN : a;
	if (ab == EXPM)
		return b;
	if (!aa)
		return ab ? b : (a & b);	/* -0 + -0 = -0, else +0 */
	if (!ab)
		return a;
	{
		int ea, eb, e, d;
		uint32_t ma, mb, sign, m;

		if (ab > aa) {			/* |a| >= |b| */
			uint32_t t = a;
			a = b;
			b = t;
			t = aa;
			aa = ab;
			ab = t;
		}
		sign = a & SIGN;
		ma = unpack(aa, &ea) << 7;	/* leading 1 at bit 30 */
		mb = unpack(ab, &eb) << 7;
		d = ea - eb;
		if (d > 0)
			mb = d > 31 ? (mb != 0) : (mb >> d) | ((mb << (32 - d)) != 0);
		e = ea;
		if ((a ^ b) & SIGN) {
			m = ma - mb;
			if (!m)
				return 0;	/* exact cancellation: +0 */
			{
				int s = clz32(m) - 1;	/* leading 1 back to bit 30 */

				m <<= s;
				e -= s;
			}
		} else {
			m = ma + mb;
			if (m >> 31) {
				m = (m >> 1) | (m & 1);
				e++;
			}
		}
		return pack_round(sign, e, m);
	}
}

uint32_t SF(__addsf3)(uint32_t a, uint32_t b)
{
	uint32_t ea = (a >> 23) & 0xFF, eb = (b >> 23) & 0xFF, ma, mb, m, sign;
	int d, e;

	if (ea - 1 >= 254 || eb - 1 >= 254)
		return add_slow(a, b);
	if ((a & ~SIGN) < (b & ~SIGN)) {		/* |a| >= |b| */
		uint32_t t = a;
		a = b;
		b = t;
		t = ea;
		ea = eb;
		eb = t;
	}
	sign = a & SIGN;
	ma = ((a & FRACM) | 0x800000u) << 7;		/* leading 1 at bit 30 */
	mb = ((b & FRACM) | 0x800000u) << 7;
	d = (int)(ea - eb);
	if (d) {
		if (d > 31)
			mb = 1;				/* sticky only */
		else
			mb = (mb >> d) | ((mb << (32 - d)) != 0);
	}
	e = (int)ea;
	if ((a ^ b) & SIGN) {
		m = ma - mb;
		if (!m)
			return 0;
		if (!(m & 0x40000000u)) {
			int s = clz32(m) - 1;

			m <<= s;
			e -= s;
			if (e <= 0)
				return pack_round(sign, e, m);
		}
	} else {
		m = ma + mb;
		if (m >> 31) {
			m = (m >> 1) | (m & 1);
			e++;
			if (e >= 255)
				return sign | EXPM;
		}
	}
	/* round to nearest even: 7 guard bits */
	{
		uint32_t r = m >> 7, rem = m & 0x7F;

		if (rem > 0x40 || (rem == 0x40 && (r & 1)))
			r++;
		r = ((uint32_t)(e - 1) << 23) + r;	/* a carry out of the fraction bumps the exponent */
		if (r >= EXPM)
			return sign | EXPM;
		return sign | r;
	}
}

uint32_t SF(__subsf3)(uint32_t a, uint32_t b)
{
	return SF(__addsf3)(a, b ^ SIGN);
}

/*########################################################################################################################*
*-----------------------------------------------------------Compare-------------------------------------------------------*
*#########################################################################################################################*/
/* -1 less, 0 equal, 1 greater, 'unord' if either is NaN */
static inline int cmp(uint32_t a, uint32_t b, int unord)
{
	uint32_t aa = a & ~SIGN, ab = b & ~SIGN;

	if (aa > EXPM || ab > EXPM)
		return unord;
	if (!(aa | ab))
		return 0;			/* +0 == -0 */
	if ((int32_t)(a & b) < 0)		/* both negative: reversed */
		return (int32_t)a < (int32_t)b ? 1 : a == b ? 0 : -1;
	return (int32_t)a < (int32_t)b ? -1 : a == b ? 0 : 1;
}

/* libgcc semantics: __lt/__le return < 0 / <= 0 when true, 1 (> 0) on NaN; __gt/__ge > 0 / >= 0
 * when true, -1 on NaN; __eq/__ne 0 when equal, nonzero on NaN */
int SF(__ltsf2)(uint32_t a, uint32_t b) { return cmp(a, b, 1); }
int SF(__lesf2)(uint32_t a, uint32_t b) { return cmp(a, b, 1); }
int SF(__gtsf2)(uint32_t a, uint32_t b) { return cmp(a, b, -1); }
int SF(__gesf2)(uint32_t a, uint32_t b) { return cmp(a, b, -1); }
int SF(__eqsf2)(uint32_t a, uint32_t b) { return cmp(a, b, 1); }
int SF(__nesf2)(uint32_t a, uint32_t b) { return cmp(a, b, 1); }
int SF(__unordsf2)(uint32_t a, uint32_t b)
{
	return (a & ~SIGN) > EXPM || (b & ~SIGN) > EXPM;
}

/*########################################################################################################################*
*---------------------------------------------------------Conversions-----------------------------------------------------*
*#########################################################################################################################*/
uint32_t SF(__floatsisf)(int32_t i)
{
	uint32_t sign = 0, u = (uint32_t)i, m;
	int s;

	if (!i)
		return 0;
	if (i < 0) {
		sign = SIGN;
		u = 0u - u;
	}
	s = clz32(u);
	if (s >= 8)				/* exact: up to 24 bits */
		return sign | (((uint32_t)(157 - s) << 23) + (u << (s - 8)));
	m = u << s;				/* leading 1 at bit 31 */
	return pack_round(sign, 158 - s, (m >> 1) | (m & 1));
}

uint32_t SF(__floatunsisf)(uint32_t u)
{
	uint32_t m;
	int s;

	if (!u)
		return 0;
	s = clz32(u);
	if (s >= 8)
		return ((uint32_t)(157 - s) << 23) + (u << (s - 8));
	m = u << s;
	return pack_round(0, 158 - s, (m >> 1) | (m & 1));
}

/* truncation towards zero; out of range: INT_MIN / INT_MAX by sign, as libgcc's soft-fp. NaN
 * (undefined in C): INT_MIN, as the laptop's SSE; libgcc gives INT_MAX for a NaN with the sign
 * bit clear (both checked; libgcc under qemu-mipsel) */
int32_t SF(__fixsfsi)(uint32_t a)
{
	int e = (int)((a >> 23) & 0xFF) - 127;
	uint32_t m;
	int32_t r;

	if (e < 0)
		return 0;
	if (e >= 31) {
		if ((a & ~SIGN) > EXPM)
			return (int32_t)0x80000000u;	/* NaN */
		if (a == 0xCF000000u)
			return (int32_t)0x80000000u;	/* exactly -2^31 */
		return (a & SIGN) ? (int32_t)0x80000000u : 0x7FFFFFFF;
	}
	m = (a & FRACM) | 0x800000u;
	r = (int32_t)(e >= 23 ? m << (e - 23) : m >> (23 - e));
	return (a & SIGN) ? -r : r;
}

/* truncation towards zero; negative: 0, too large: 0xFFFFFFFF, as libgcc's soft-fp. NaN: 0, as
 * the laptop's SSE; libgcc gives 0xFFFFFFFF for a NaN with the sign bit clear */
uint32_t SF(__fixunssfsi)(uint32_t a)
{
	int e = (int)((a >> 23) & 0xFF) - 127;
	uint32_t m;

	if ((a & SIGN) || e < 0)
		return 0;
	if (e >= 32)
		return (a & ~SIGN) > EXPM ? 0 : 0xFFFFFFFFu;
	m = (a & FRACM) | 0x800000u;
	return e >= 23 ? m << (e - 23) : m >> (23 - e);
}

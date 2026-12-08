/* SPDX-License-Identifier: GPL-2.0-only */
/* lxcrypto: SHA-256, HMAC-SHA256, X25519, ChaCha20-Poly1305 (see lxcrypto.h). */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include "lxcrypto.h"

static uint32_t ld32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void st32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t ld32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void st32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t rotr(uint32_t x, int n) { return x >> n | x << (32 - n); }
static uint32_t rotl(uint32_t x, int n) { return x << n | x >> (32 - n); }

/* ---------------------------------------------------------------- SHA-256 */
static const uint32_t K256[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static void sha256_block(uint32_t h[8], const uint8_t *p)
{
	uint32_t w[64], a, b, c, d, e, f, g, k, t1, t2;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = ld32be(p + 4 * i);
	for (; i < 64; i++)
		w[i] = (rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10)) + w[i - 7] +
		       (rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 16];
	a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; k = h[7];
	for (i = 0; i < 64; i++) {
		t1 = k + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
		t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
		k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

void lx_sha256_init(struct lx_sha256 *s)
{
	static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
					0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

	memcpy(s->h, iv, sizeof(iv));
	s->n = 0;
	s->fill = 0;
}

void lx_sha256_update(struct lx_sha256 *s, const void *pv, size_t n)
{
	const uint8_t *p = pv;

	s->n += n;
	if (s->fill) {
		size_t k = 64 - s->fill < n ? 64 - s->fill : n;

		memcpy(s->buf + s->fill, p, k);
		s->fill += (unsigned)k;
		p += k;
		n -= k;
		if (s->fill < 64)
			return;
		sha256_block(s->h, s->buf);
		s->fill = 0;
	}
	for (; n >= 64; p += 64, n -= 64)
		sha256_block(s->h, p);
	memcpy(s->buf, p, n);
	s->fill = (unsigned)n;
}

void lx_sha256_final(struct lx_sha256 *s, uint8_t out[32])
{
	uint64_t bits = s->n * 8;
	int i;

	s->buf[s->fill++] = 0x80;
	if (s->fill > 56) {
		memset(s->buf + s->fill, 0, 64 - s->fill);
		sha256_block(s->h, s->buf);
		s->fill = 0;
	}
	memset(s->buf + s->fill, 0, 56 - s->fill);
	st32be(s->buf + 56, (uint32_t)(bits >> 32));
	st32be(s->buf + 60, (uint32_t)bits);
	sha256_block(s->h, s->buf);
	for (i = 0; i < 8; i++)
		st32be(out + 4 * i, s->h[i]);
}

void lx_sha256(const void *p, size_t n, uint8_t out[32])
{
	struct lx_sha256 s;

	lx_sha256_init(&s);
	lx_sha256_update(&s, p, n);
	lx_sha256_final(&s, out);
}

void lx_hmac_init(struct lx_hmac *h, const uint8_t *key, size_t klen)
{
	uint8_t k[64], pad[64];
	int i;

	memset(k, 0, sizeof(k));
	if (klen > 64)
		lx_sha256(key, klen, k);
	else
		memcpy(k, key, klen);
	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x36;
	lx_sha256_init(&h->in);
	lx_sha256_update(&h->in, pad, 64);
	for (i = 0; i < 64; i++)
		pad[i] = k[i] ^ 0x5c;
	lx_sha256_init(&h->out);
	lx_sha256_update(&h->out, pad, 64);
}

void lx_hmac_update(struct lx_hmac *h, const void *p, size_t n) { lx_sha256_update(&h->in, p, n); }

void lx_hmac_final(struct lx_hmac *h, uint8_t out[32])
{
	uint8_t inner[32];

	lx_sha256_final(&h->in, inner);
	lx_sha256_update(&h->out, inner, 32);
	lx_sha256_final(&h->out, out);
}

/* ---------------------------------------------------------------- X25519 (TweetNaCl arithmetic) */
typedef int64_t gf[16];

static void car25519(gf o)
{
	int64_t c;
	int i;

	for (i = 0; i < 16; i++) {
		o[i] += (int64_t)1 << 16;
		c = o[i] >> 16;
		o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
		o[i] -= c * 65536;
	}
}

static void sel25519(gf p, gf q, int b)
{
	int64_t t, c = ~(int64_t)(b - 1);
	int i;

	for (i = 0; i < 16; i++) {
		t = c & (p[i] ^ q[i]);
		p[i] ^= t;
		q[i] ^= t;
	}
}

static void pack25519(uint8_t *o, const gf n)
{
	gf m, t;
	int i, j, b;

	memcpy(t, n, sizeof(gf));
	car25519(t); car25519(t); car25519(t);
	for (j = 0; j < 2; j++) {
		m[0] = t[0] - 0xffed;
		for (i = 1; i < 15; i++) {
			m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
			m[i - 1] &= 0xffff;
		}
		m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
		b = (int)((m[15] >> 16) & 1);
		m[14] &= 0xffff;
		sel25519(t, m, 1 - b);
	}
	for (i = 0; i < 16; i++) {
		o[2 * i] = (uint8_t)(t[i] & 0xff);
		o[2 * i + 1] = (uint8_t)(t[i] >> 8);
	}
}

static void unpack25519(gf o, const uint8_t *n)
{
	int i;

	for (i = 0; i < 16; i++)
		o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
	o[15] &= 0x7fff;
}

static void fadd(gf o, const gf a, const gf b) { int i; for (i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void fsub(gf o, const gf a, const gf b) { int i; for (i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void fmul(gf o, const gf a, const gf b)
{
	int64_t t[31];
	int i, j;

	memset(t, 0, sizeof(t));
	for (i = 0; i < 16; i++)
		for (j = 0; j < 16; j++)
			t[i + j] += a[i] * b[j];
	for (i = 0; i < 15; i++)
		t[i] += 38 * t[i + 16];
	memcpy(o, t, sizeof(gf));
	car25519(o);
	car25519(o);
}

static void finv(gf o, const gf in)
{
	gf c;
	int a;

	memcpy(c, in, sizeof(gf));
	for (a = 253; a >= 0; a--) {
		fmul(c, c, c);
		if (a != 2 && a != 4)
			fmul(c, c, in);
	}
	memcpy(o, c, sizeof(gf));
}

int lx_x25519(uint8_t q[32], const uint8_t n[32], const uint8_t *p)
{
	static const gf k121665 = { 0xDB41, 1 };
	static const uint8_t nine[32] = { 9 };
	uint8_t z[32], acc = 0;
	gf x, a, b, c, d, e, f;
	int i;

	memcpy(z, n, 32);
	z[31] = (n[31] & 127) | 64;
	z[0] &= 248;
	unpack25519(x, p ? p : nine);
	for (i = 0; i < 16; i++) {
		b[i] = x[i];
		d[i] = a[i] = c[i] = 0;
	}
	a[0] = d[0] = 1;
	for (i = 254; i >= 0; --i) {
		int r = (z[i >> 3] >> (i & 7)) & 1;

		sel25519(a, b, r);
		sel25519(c, d, r);
		fadd(e, a, c);
		fsub(a, a, c);
		fadd(c, b, d);
		fsub(b, b, d);
		fmul(d, e, e);
		fmul(f, a, a);
		fmul(a, c, a);
		fmul(c, b, e);
		fadd(e, a, c);
		fsub(a, a, c);
		fmul(b, a, a);
		fsub(c, d, f);
		fmul(a, c, k121665);
		fadd(a, a, d);
		fmul(c, c, a);
		fmul(a, d, f);
		fmul(d, b, x);
		fmul(b, e, e);
		sel25519(a, b, r);
		sel25519(c, d, r);
	}
	finv(c, c);
	fmul(a, a, c);
	pack25519(q, a);
	for (i = 0; i < 32; i++)
		acc |= q[i];
	return acc ? 0 : -1;
}

/* ---------------------------------------------------------------- ChaCha20 */
#define QR(a, b, c, d) (a += b, d = rotl(d ^ a, 16), c += d, b = rotl(b ^ c, 12), \
			a += b, d = rotl(d ^ a, 8), c += d, b = rotl(b ^ c, 7))

static void chacha_block(const uint32_t in[16], uint8_t out[64])
{
	uint32_t x[16];
	int i;

	memcpy(x, in, sizeof(x));
	for (i = 0; i < 10; i++) {
		QR(x[0], x[4], x[8], x[12]); QR(x[1], x[5], x[9], x[13]);
		QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
		QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
		QR(x[2], x[7], x[8], x[13]); QR(x[3], x[4], x[9], x[14]);
	}
	for (i = 0; i < 16; i++)
		st32le(out + 4 * i, x[i] + in[i]);
}

static void chacha_init(uint32_t s[16], const uint8_t key[32], const uint8_t nonce[12], uint32_t ctr)
{
	int i;

	s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
	for (i = 0; i < 8; i++)
		s[4 + i] = ld32le(key + 4 * i);
	s[12] = ctr;
	s[13] = ld32le(nonce); s[14] = ld32le(nonce + 4); s[15] = ld32le(nonce + 8);
}

static void chacha_xor(uint32_t s[16], const uint8_t *in, uint8_t *out, size_t n)
{
	uint8_t ks[64];
	size_t i, k;

	for (i = 0; i < n; i += 64) {
		chacha_block(s, ks);
		s[12]++;
		for (k = 0; k < 64 && i + k < n; k++)
			out[i + k] = in[i + k] ^ ks[k];
	}
}

/* ---------------------------------------------------------------- Poly1305 (donna-32) */
struct poly { uint32_t r[5], h[5], pad[4]; };

static void poly_init(struct poly *p, const uint8_t key[32])
{
	p->r[0] = ld32le(key) & 0x3ffffff;
	p->r[1] = (ld32le(key + 3) >> 2) & 0x3ffff03;
	p->r[2] = (ld32le(key + 6) >> 4) & 0x3ffc0ff;
	p->r[3] = (ld32le(key + 9) >> 6) & 0x3f03fff;
	p->r[4] = (ld32le(key + 12) >> 8) & 0x00fffff;
	memset(p->h, 0, sizeof(p->h));
	p->pad[0] = ld32le(key + 16); p->pad[1] = ld32le(key + 20);
	p->pad[2] = ld32le(key + 24); p->pad[3] = ld32le(key + 28);
}

/* full 16-byte blocks (the AEAD pads every part to 16 with zeros: always the high bit) */
static void poly_blocks(struct poly *p, const uint8_t *m, size_t n)
{
	uint32_t r0 = p->r[0], r1 = p->r[1], r2 = p->r[2], r3 = p->r[3], r4 = p->r[4];
	uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
	uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4], c;
	uint64_t d0, d1, d2, d3, d4;

	for (; n >= 16; m += 16, n -= 16) {
		h0 += ld32le(m) & 0x3ffffff;
		h1 += (ld32le(m + 3) >> 2) & 0x3ffffff;
		h2 += (ld32le(m + 6) >> 4) & 0x3ffffff;
		h3 += (ld32le(m + 9) >> 6) & 0x3ffffff;
		h4 += (ld32le(m + 12) >> 8) | (1u << 24);
		d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
		d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
		d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
		d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
		d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;
		c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffff;
		d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffff;
		d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffff;
		d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffff;
		d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffff;
		h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
		h1 += c;
	}
	p->h[0] = h0; p->h[1] = h1; p->h[2] = h2; p->h[3] = h3; p->h[4] = h4;
}

static void poly_padded(struct poly *p, const uint8_t *m, size_t n)
{
	uint8_t last[16];

	poly_blocks(p, m, n & ~(size_t)15);
	if (n & 15) {
		memset(last, 0, sizeof(last));
		memcpy(last, m + (n & ~(size_t)15), n & 15);
		poly_blocks(p, last, 16);
	}
}

static void poly_finish(struct poly *p, uint8_t tag[16])
{
	uint32_t h0 = p->h[0], h1 = p->h[1], h2 = p->h[2], h3 = p->h[3], h4 = p->h[4];
	uint32_t g0, g1, g2, g3, g4, c, mask;
	uint64_t f;

	c = h1 >> 26; h1 &= 0x3ffffff;
	h2 += c; c = h2 >> 26; h2 &= 0x3ffffff;
	h3 += c; c = h3 >> 26; h3 &= 0x3ffffff;
	h4 += c; c = h4 >> 26; h4 &= 0x3ffffff;
	h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff;
	h1 += c;
	g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
	g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
	g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
	g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
	g4 = h4 + c - (1u << 26);
	mask = (g4 >> 31) - 1;
	g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
	mask = ~mask;
	h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1; h2 = (h2 & mask) | g2;
	h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;
	h0 = h0 | (h1 << 26);
	h1 = (h1 >> 6) | (h2 << 20);
	h2 = (h2 >> 12) | (h3 << 14);
	h3 = (h3 >> 18) | (h4 << 8);
	f = (uint64_t)h0 + p->pad[0]; h0 = (uint32_t)f;
	f = (uint64_t)h1 + p->pad[1] + (f >> 32); h1 = (uint32_t)f;
	f = (uint64_t)h2 + p->pad[2] + (f >> 32); h2 = (uint32_t)f;
	f = (uint64_t)h3 + p->pad[3] + (f >> 32); h3 = (uint32_t)f;
	st32le(tag, h0); st32le(tag + 4, h1); st32le(tag + 8, h2); st32le(tag + 12, h3);
}

static void aead_tag(const uint32_t s0[16], const uint8_t *aad, size_t alen, const uint8_t *c, size_t n, uint8_t tag[16])
{
	uint8_t pk[64], lens[16];
	struct poly p;
	uint64_t a = alen, b = n;
	int i;

	chacha_block(s0, pk);			/* block 0: the one-time Poly1305 key */
	poly_init(&p, pk);
	poly_padded(&p, aad, alen);
	poly_padded(&p, c, n);
	for (i = 0; i < 8; i++) {
		lens[i] = (uint8_t)(a >> (8 * i));
		lens[8 + i] = (uint8_t)(b >> (8 * i));
	}
	poly_blocks(&p, lens, 16);
	poly_finish(&p, tag);
}

void lx_aead_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
		  const uint8_t *m, size_t n, uint8_t *c)
{
	uint32_t s[16], s0[16];

	chacha_init(s0, key, nonce, 0);
	memcpy(s, s0, sizeof(s));
	s[12] = 1;
	chacha_xor(s, m, c, n);
	aead_tag(s0, aad, alen, c, n, c + n);
}

int lx_aead_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
		 const uint8_t *c, size_t n, uint8_t *m)
{
	uint32_t s[16], s0[16];
	uint8_t tag[16];

	chacha_init(s0, key, nonce, 0);
	aead_tag(s0, aad, alen, c, n, tag);
	if (!lx_ct_equal(tag, c + n, 16))
		return -1;
	memcpy(s, s0, sizeof(s));
	s[12] = 1;
	chacha_xor(s, c, m, n);
	return 0;
}

int lx_ct_equal(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	uint8_t d = 0;
	size_t i;

	for (i = 0; i < n; i++)
		d |= x[i] ^ y[i];
	return d == 0;
}

int lx_random(void *p, size_t n)
{
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	size_t got = 0;

	if (fd < 0)
		return -1;
	while (got < n) {
		ssize_t r = read(fd, (uint8_t *)p + got, n - got);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		got += (size_t)r;
	}
	close(fd);
	return got == n ? 0 : -1;
}

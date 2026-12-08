/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: SHA-256 (FIPS 180-4) for Luanti's my_SHA256_* interface (compat/my_sha256.h). */
#include <string.h>
#include "compat/my_sha256.h"

static const unsigned int K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

void my_SHA256_Transform(SHA256_CTX *c, const unsigned char *p)
{
	unsigned int w[64], a, b, d, e, f, g, h, cc, t1, t2;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = (unsigned)p[4 * i] << 24 | (unsigned)p[4 * i + 1] << 16 | (unsigned)p[4 * i + 2] << 8 | p[4 * i + 3];
	for (; i < 64; i++)
		w[i] = (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10)) + w[i - 7] +
		       (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 16];
	a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3]; e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
	for (i = 0; i < 64; i++) {
		t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
		t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
		h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
	}
	c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
	c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

int my_SHA256_Init(SHA256_CTX *c)
{
	static const unsigned int iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
					    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

	memcpy(c->h, iv, sizeof(iv));
	c->len = 0;
	c->num = 0;
	return 1;
}

int my_SHA256_Update(SHA256_CTX *c, const void *data, size_t len)
{
	const unsigned char *p = data;

	c->len += len;
	if (c->num) {
		size_t k = 64 - c->num < len ? 64 - c->num : len;

		memcpy(c->buf + c->num, p, k);
		c->num += (unsigned)k;
		p += k;
		len -= k;
		if (c->num < 64)
			return 1;
		my_SHA256_Transform(c, c->buf);
		c->num = 0;
	}
	for (; len >= 64; p += 64, len -= 64)
		my_SHA256_Transform(c, p);
	memcpy(c->buf, p, len);
	c->num = (unsigned)len;
	return 1;
}

int my_SHA256_Final(unsigned char *md, SHA256_CTX *c)
{
	unsigned long long bits = c->len * 8;
	int i;

	c->buf[c->num++] = 0x80;
	if (c->num > 56) {
		memset(c->buf + c->num, 0, 64 - c->num);
		my_SHA256_Transform(c, c->buf);
		c->num = 0;
	}
	memset(c->buf + c->num, 0, 56 - c->num);
	for (i = 0; i < 8; i++)
		c->buf[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
	my_SHA256_Transform(c, c->buf);
	for (i = 0; i < 8; i++) {
		md[4 * i] = (unsigned char)(c->h[i] >> 24);
		md[4 * i + 1] = (unsigned char)(c->h[i] >> 16);
		md[4 * i + 2] = (unsigned char)(c->h[i] >> 8);
		md[4 * i + 3] = (unsigned char)c->h[i];
	}
	memset(c, 0, sizeof(*c));
	return 1;
}

unsigned char *my_SHA256(const unsigned char *d, size_t n, unsigned char *md)
{
	SHA256_CTX c;

	my_SHA256_Init(&c);
	my_SHA256_Update(&c, d, n);
	my_SHA256_Final(md, &c);
	return md;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* la_sha256.c against FIPS 180-4 vectors, and every length 0..299 hashed whole against the same
 * bytes hashed in two parts (split points every 13 bytes). usage: sha256_test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../compat/my_sha256.h"

static void hex(const unsigned char *m, char *o)
{
	for (int i = 0; i < 32; i++)
		sprintf(o + 2 * i, "%02x", m[i]);
}

int main(void)
{
	static const struct { const char *in; const char *out; } v[] = {
		{ "", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
		{ "abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
		{ "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
		  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" },
		{ "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
		  "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1" },
	};
	unsigned char md[32];
	char h[65];
	int bad = 0;
	SHA256_CTX c;

	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		hex(my_SHA256((const unsigned char *)v[i].in, strlen(v[i].in), md), h);
		bad += strcmp(h, v[i].out) != 0;
	}
	{	/* one million 'a', fed in uneven pieces */
		char a[997];

		memset(a, 'a', sizeof(a));
		my_SHA256_Init(&c);
		for (int left = 1000000; left > 0; left -= 997)
			my_SHA256_Update(&c, a, left < 997 ? (size_t)left : 997);
		my_SHA256_Final(md, &c);
		hex(md, h);
		bad += strcmp(h, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") != 0;
	}
	{	/* split points: every length 0..300 hashed whole and in two parts must agree */
		unsigned char buf[300], m2[32];

		for (int i = 0; i < 300; i++)
			buf[i] = (unsigned char)(i * 7 + 3);
		for (int n = 0; n < 300; n++)
			for (int s = 0; s <= n; s += 13) {
				my_SHA256(buf, (size_t)n, md);
				my_SHA256_Init(&c);
				my_SHA256_Update(&c, buf, (size_t)s);
				my_SHA256_Update(&c, buf + s, (size_t)(n - s));
				my_SHA256_Final(m2, &c);
				bad += memcmp(md, m2, 32) != 0;
			}
	}
	printf("sha256_test: %s\n", bad ? "FAILED" : "FIPS 180 vectors and split points ok");
	return bad != 0;
}

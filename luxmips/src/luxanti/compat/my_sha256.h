/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: the SHA-256 interface Luanti's util/hashing.cpp and util/srp.cpp use (lib/sha256's
 * my_sha256.h), on our own implementation (la_sha256.c). Luanti's lib/sha256/sha256.c carries the
 * OpenSSL/SSLeay licence, which a GPL-2.0-only binary cannot include. */
#ifndef HEADER_SHA_H
#define HEADER_SHA_H
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHA256_CBLOCK 64
#define SHA256_DIGEST_LENGTH 32

typedef struct la_sha256_ctx {
	unsigned int h[8];
	unsigned long long len;		/* bytes so far */
	unsigned char buf[64];
	unsigned int num;		/* bytes in buf */
} SHA256_CTX;

int my_SHA256_Init(SHA256_CTX *c);
int my_SHA256_Update(SHA256_CTX *c, const void *data, size_t len);
int my_SHA256_Final(unsigned char *md, SHA256_CTX *c);
unsigned char *my_SHA256(const unsigned char *d, size_t n, unsigned char *md);
void my_SHA256_Transform(SHA256_CTX *c, const unsigned char *data);

#ifdef __cplusplus
}
#endif
#endif

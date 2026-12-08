/* SPDX-License-Identifier: GPL-2.0-only */
/* lxcrypto: the few primitives the LXC2 cast protocol needs, in portable C99 (no FPU, no tables
 * that depend on the host, no allocation): SHA-256 and HMAC-SHA256 (FIPS 180-4, RFC 2104),
 * X25519 (RFC 7748, TweetNaCl-style field arithmetic: slow but small; one call per pairing) and
 * ChaCha20-Poly1305 AEAD (RFC 8439, IETF 96-bit nonce). Checked against the RFC vectors and
 * Python's `cryptography` by test/test_crypto.py. */
#ifndef LXCRYPTO_H
#define LXCRYPTO_H
#include <stddef.h>
#include <stdint.h>

struct lx_sha256 { uint32_t h[8]; uint64_t n; uint8_t buf[64]; unsigned fill; };
void lx_sha256_init(struct lx_sha256 *s);
void lx_sha256_update(struct lx_sha256 *s, const void *p, size_t n);
void lx_sha256_final(struct lx_sha256 *s, uint8_t out[32]);
void lx_sha256(const void *p, size_t n, uint8_t out[32]);

struct lx_hmac { struct lx_sha256 in, out; };
void lx_hmac_init(struct lx_hmac *h, const uint8_t *key, size_t klen);
void lx_hmac_update(struct lx_hmac *h, const void *p, size_t n);
void lx_hmac_final(struct lx_hmac *h, uint8_t out[32]);

/* out = X25519(scalar, point); point NULL = the base point 9. Returns 0, or -1 when the result is
 * all zero (low-order peer key: the caller must abort). */
int lx_x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *point);

/* ChaCha20-Poly1305: c = ciphertext (n bytes) followed by the 16-byte tag. In-place allowed. */
void lx_aead_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
		  const uint8_t *m, size_t n, uint8_t *c);
/* Opens c (n bytes + tag) into m; returns 0, or -1 (tag mismatch, m unchanged-ish: do not use). */
int lx_aead_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t alen,
		 const uint8_t *c, size_t n, uint8_t *m);

int lx_ct_equal(const void *a, const void *b, size_t n);	/* constant time; 1 = equal */
int lx_random(void *p, size_t n);				/* /dev/urandom; 0 = ok */
#endif

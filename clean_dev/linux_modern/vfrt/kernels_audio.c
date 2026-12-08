// SPDX-License-Identifier: GPL-2.0-only
/* vfrt audio kernels (ops 0x100-0x1FF, see vfrt_audio.h): AAC via faad2 2.11.2 and Opus via libopus
 * 1.5.2, both fixed point and built for this core (MIPS32 R1, no FPU: build-audio-libs.sh), decode
 * one access unit per job into 48 kHz stereo s16 (linear 16.16 resampling, integer only, the same
 * as luxplay/lxrx did on the main CPU). The decoders allocate from a bump arena in the audio area;
 * libc pieces they need are below. Kernels run on their own 64 KiB stack (Opus uses C99 VLAs). */
#include <stddef.h>
#include "vfrt_rt.h"
#include "vfrt_audio.h"
#include "neaacdec.h"
#include <opus.h>

#ifdef VFRT_TEST	/* test/audio_test.c: the same code as a Linux program (qemu-mipsel), glibc below */
extern uint8_t vfrt_test_area[];
#undef VFRT_KSEG0
#define VFRT_KSEG0(phys)	((void *)(vfrt_test_area + ((uint32_t)(phys) - VFRT_AUDIO_PHYS)))
#define vfrt_dcache_inv(p, n)	((void)0)
#define vfrt_dcache_wb(p, n)	((void)0)
#include <stdlib.h>
static uint32_t arena_used;
#else
/* ---------------------------------------------------------------- libc for the decoders */
void *memcpy(void *d, const void *s, size_t n)
{
	unsigned char *a = d;
	const unsigned char *b = s;

	if (!(((uintptr_t)a | (uintptr_t)b | n) & 3)) {
		uint32_t *wa = d;
		const uint32_t *wb = s;

		for (n >>= 2; n; n--)
			*wa++ = *wb++;
		return d;
	}
	while (n--)
		*a++ = *b++;
	return d;
}

void *memmove(void *d, const void *s, size_t n)
{
	unsigned char *a = d;
	const unsigned char *b = s;

	if (a <= b || a >= b + n)
		return memcpy(d, s, n);
	while (n--)
		a[n] = b[n];
	return d;
}

void *memset(void *d, int c, size_t n)
{
	unsigned char *a = d;

	if (!(((uintptr_t)a | n) & 3)) {
		uint32_t v = (unsigned char)c * 0x01010101u, *w = d;

		for (n >>= 2; n; n--)
			*w++ = v;
		return d;
	}
	while (n--)
		*a++ = (unsigned char)c;
	return d;
}

int memcmp(const void *x, const void *y, size_t n)
{
	const unsigned char *a = x, *b = y;

	for (; n; n--, a++, b++)
		if (*a != *b)
			return *a - *b;
	return 0;
}

size_t strlen(const char *s) { const char *p = s; while (*p) p++; return (size_t)(p - s); }

/* bump arena: the whole decoder lives until the next OPEN; free() is a no-op */
static uint32_t arena_used;

void *malloc(size_t n)
{
	uint8_t *p;

	n = (n + 15) & ~(size_t)15;
	if (arena_used + n > VFRT_AUDIO_ARENA_SIZE)
		return NULL;
	p = (uint8_t *)VFRT_KSEG0(VFRT_AUDIO_ARENA) + arena_used;
	arena_used += (uint32_t)n;
	return p;
}

void *calloc(size_t a, size_t b)
{
	void *p = malloc(a * b);

	if (p)
		memset(p, 0, a * b);
	return p;
}

void *realloc(void *o, size_t n)
{
	void *p = malloc(n);

	if (p && o)
		memcpy(p, o, n);	/* old size unknown; the arena is contiguous, over-read is harmless */
	return p;
}

void free(void *p) { (void)p; }
void abort(void) { for (;;) ; }

/* faad2's SBR tables sort a few dozen bytes */
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
	unsigned char *b = base, t[16];
	size_t i, j;

	if (sz > sizeof(t))
		return;
	for (i = 1; i < n; i++)
		for (j = i; j > 0 && cmp(b + (j - 1) * sz, b + j * sz) > 0; j--) {
			memcpy(t, b + j * sz, sz);
			memcpy(b + j * sz, b + (j - 1) * sz, sz);
			memcpy(b + (j - 1) * sz, t, sz);
		}
}

/* diagnostics of the libraries go nowhere (there is no console on this core) */
void *stderr;
int fprintf(void *f, const char *fmt, ...) { (void)f; (void)fmt; return 0; }
#endif

/* ---------------------------------------------------------------- run on the audio stack */
uint32_t vfrt_audio_call(uint32_t (*fn)(const uint32_t *), const uint32_t *a, uint32_t stack_top);
__asm__(
	".text\n"
	".set push\n.set noreorder\n"
	".globl vfrt_audio_call\n.type vfrt_audio_call,@function\n"
	"vfrt_audio_call:\n"
	"	addiu	$a2, $a2, -32\n"	/* 16 bytes o32 argument home area, then our saves */
	"	sw	$sp, 16($a2)\n"
	"	sw	$ra, 20($a2)\n"
	"	move	$sp, $a2\n"
	"	move	$t9, $a0\n"
	"	jalr	$t9\n"
	"	move	$a0, $a1\n"
	"	lw	$ra, 20($sp)\n"
	"	jr	$ra\n"
	"	lw	$sp, 16($sp)\n"
	".set pop\n");

/* ---------------------------------------------------------------- the decoder */
static struct {
	uint32_t handle;		/* 0 = none */
	int codec, ch;
	NeAACDecHandle aac;
	OpusDecoder *opus;
	int aac_ready;
	uint32_t pos, step;		/* resampler, 16.16 */
	int16_t prev[2];
	int16_t pcm[2 * 5760];		/* Opus output (AAC returns its own buffer) */
} D;
static uint32_t handles;

static uint32_t do_open(const uint32_t *a)
{
	uint32_t codec = a[0], len = a[3];
	uint8_t *cfg = VFRT_KSEG0(VFRT_AUDIO_IN);

	D.handle = 0;
	D.aac = NULL;
	D.opus = NULL;
	arena_used = 0;			/* the previous instance is gone */
	if (len > VFRT_AUDIO_IN_MAX || a[2] < 1 || a[2] > 8)
		return VFRT_AUDIO_ERR;
	vfrt_dcache_inv(VFRT_AUDIO_IN, len);
	D.codec = (int)codec;
	D.ch = (int)a[2];
	D.pos = 0;
	D.step = 0;
	D.prev[0] = D.prev[1] = 0;
	D.aac_ready = 0;
	if (codec == VFRT_AUDIO_AAC) {
		NeAACDecConfigurationPtr c;
		unsigned long rate = 0;
		unsigned char ch = 0;

		D.aac = NeAACDecOpen();
		if (!D.aac)
			return VFRT_AUDIO_ERR;
		c = NeAACDecGetCurrentConfiguration(D.aac);
		c->outputFormat = FAAD_FMT_16BIT;
		c->downMatrix = 1;
		NeAACDecSetConfiguration(D.aac, c);
		if (len) {			/* AudioSpecificConfig; without one: ADTS, set up on the first frame */
			if (NeAACDecInit2(D.aac, cfg, len, &rate, &ch) < 0)
				return VFRT_AUDIO_ERR;
			D.aac_ready = 1;
		}
	} else if (codec == VFRT_AUDIO_OPUS) {
		int sz = opus_decoder_get_size(2);

		D.opus = malloc((size_t)sz);
		if (!D.opus || opus_decoder_init(D.opus, 48000, 2) != OPUS_OK)
			return VFRT_AUDIO_ERR;
	} else {
		return VFRT_AUDIO_ERR;
	}
	D.handle = ++handles;
	return D.handle;
}

static uint32_t do_decode(const uint32_t *a)
{
	uint8_t *in = VFRT_KSEG0(VFRT_AUDIO_IN);
	int16_t *out = VFRT_KSEG0(VFRT_AUDIO_OUT);
	const int16_t *pcm = D.pcm;
	uint32_t len = a[1], n = 0, cap = VFRT_AUDIO_OUT_FRAMES, i;
	int frames = 0, ch = 2, rate = 48000;

	if (!D.handle || a[0] != D.handle || len > VFRT_AUDIO_IN_MAX)
		return VFRT_AUDIO_ERR;
	vfrt_dcache_inv(VFRT_AUDIO_IN, len);
	if (D.codec == VFRT_AUDIO_AAC) {
		NeAACDecFrameInfo info;
		void *o;

		if (!D.aac_ready) {
			unsigned long rr = 0;
			unsigned char cc = 0;

			if (NeAACDecInit(D.aac, in, len, &rr, &cc) < 0)
				return 0;
			D.aac_ready = 1;
		}
		o = NeAACDecDecode(D.aac, &info, in, len);
		if (info.error || !o || !info.channels)
			return 0;		/* a bad packet: nothing to play, keep going */
		pcm = o;
		ch = info.channels;
		rate = (int)info.samplerate;
		frames = (int)(info.samples / info.channels);
	} else {
		frames = opus_decode(D.opus, in, (opus_int32)len, D.pcm, 5760, 0);
		if (frames < 0)
			return 0;
	}
	if (rate == 48000) {			/* straight copy, mono duplicated */
		for (i = 0; i < (uint32_t)frames && i < cap; i++) {
			out[2 * i] = pcm[i * ch];
			out[2 * i + 1] = pcm[i * ch + (ch > 1)];
		}
		n = i;
	} else {
		D.step = ((uint32_t)rate * 4096u + 1500u) / 3000u;	/* rate / 48000 in 16.16, 32-bit math */
		while ((D.pos >> 16) < (uint32_t)frames && n < cap) {
			uint32_t k = D.pos >> 16, f = D.pos & 0xffff;
			int16_t l1 = pcm[k * ch], r1 = pcm[k * ch + (ch > 1)];
			int16_t l0 = k ? pcm[(k - 1) * ch] : D.prev[0], r0 = k ? pcm[(k - 1) * ch + (ch > 1)] : D.prev[1];

			out[2 * n] = (int16_t)(l0 + (((int32_t)(l1 - l0) * (int32_t)f) >> 16));
			out[2 * n + 1] = (int16_t)(r0 + (((int32_t)(r1 - r0) * (int32_t)f) >> 16));
			D.pos += D.step;
			n++;
		}
		/* the output slot filled before the input was used up (2048-sample frames at
		 * 16 kHz and below): restart at the next frame instead of wrapping the position */
		D.pos = (D.pos >> 16) < (uint32_t)frames ? 0 : D.pos - ((uint32_t)frames << 16);
	}
	if (frames) {
		D.prev[0] = pcm[(frames - 1) * ch];
		D.prev[1] = pcm[(frames - 1) * ch + (ch > 1)];
	}
	vfrt_dcache_wb(VFRT_AUDIO_OUT, n * 4);
	return n;
}

static uint32_t do_close(const uint32_t *a)
{
	if (a[0] == D.handle) {
		D.handle = 0;
		arena_used = 0;
	}
	return 0;
}

/* the ops (kernels_default.c puts them at 0x100..0x104) */
uint32_t vfrt_audio_hello(const uint32_t *a) { (void)a; return VFRT_AUDIO_MAGIC; }
uint32_t vfrt_audio_open(const uint32_t *a) { return vfrt_audio_call(do_open, a, (uint32_t)VFRT_KSEG0(VFRT_AUDIO_STACK_TOP)); }
uint32_t vfrt_audio_decode(const uint32_t *a) { return vfrt_audio_call(do_decode, a, (uint32_t)VFRT_KSEG0(VFRT_AUDIO_STACK_TOP)); }
uint32_t vfrt_audio_close(const uint32_t *a) { return do_close(a); }
uint32_t vfrt_audio_info(const uint32_t *a)
{
	(void)a;
	return (arena_used & 0xfffff) | ((uint32_t)D.ch << 20) | (D.handle ? 0x80000000u : 0);
}

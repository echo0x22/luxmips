// SPDX-License-Identifier: GPL-2.0-only
/* Register/RAM model for the same capture engine used by snd-vf320. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef int16_t s16;
typedef uint16_t u16, __le16;
typedef uint32_t u32;
typedef uint64_t u64, dma_addr_t;
struct device { int unused; };
struct mutex { int unused; };
struct resource { unsigned int address, length; const char *name; };
#define __iomem
#define BIT(n) (1u << (n))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define GFP_KERNEL 0
#define IS_ERR(v) ((uintptr_t)(v) >= (uintptr_t)-4095)
#define PTR_ERR(v) ((intptr_t)(v))
#define DEFINE_RES_MEM_NAMED(a,b,n) { a, b, n }
#define dma_rmb() ((void)0)
#define dma_wmb() ((void)0)
#define le16_to_cpu(v) (v)

static _Alignas(16) u8 ring[65536], reg[32], audio[32];
static u64 now;
static unsigned int advance = 12, writes;
static unsigned short left = 79, right = (unsigned short)-103;
static bool active;
static bool restart_at_zero, blocked_writer;
static unsigned int frees;
static void (*release_ring)(void *);
static void *release_arg;
#define dev_err(d, msg) ((void)(d))

static void *devm_ioremap_resource(struct device *dev, struct resource *r)
{
	(void)dev;
	assert(r->address == 0x1880a400 && r->length == sizeof(reg));
	return reg;
}

static void *dma_alloc_coherent(struct device *dev, size_t n, dma_addr_t *dma, int flags)
{
	(void)dev;
	(void)flags;
	assert(n == sizeof(ring));
	*dma = 0x00600000;
	return ring;
}

static void dma_free_coherent(struct device *d, size_t n, void *ptr, dma_addr_t dma)
{
	assert(d && n == sizeof(ring) && ptr == ring && dma == 0x00600000);
	frees++;
}

static int devm_add_action_or_reset(struct device *d, void (*fn)(void *), void *arg)
{
	assert(d);
	release_ring = fn;
	release_arg = arg;
	return 0;
}

static u32 readl(void *p) { u32 v; memcpy(&v, p, 4); return v; }
static u16 readw(void *p) { u16 v; memcpy(&v, p, 2); return v; }
static void writew(u16 v, void *p) { memcpy(p, &v, 2); writes++; }
static void writel(u32 v, void *p)
{
	if (p == audio + 8 || p == audio + 0x10)
		v = (v & 65535) | (readl(p) & ~v & 0xffff0000);
	if (p == audio + 4) {
		if (!(readl(p) & BIT(19)) && (v & BIT(19)) && restart_at_zero) {
			blocked_writer = readw(reg + 8) != 0;
			writew(0, reg + 10);
		}
		active = (v & 0x80808) == 0x80808;
	}
	memcpy(p, &v, 4);
	writes++;
}

static u64 ktime_get_ns(void) { return now; }
static void usleep_range(unsigned int low, unsigned int high)
{
	assert(low <= 1000 && high >= 1000);
	now += 1000000;
	if (active && !blocked_writer) {
		u16 pos = readw(reg + 10);
		for (unsigned int j = 0; j < 16 * advance; j += 4) {
			size_t at = (16 * pos + j) & 65535;
			memcpy(ring + at, &left, 2);
			memcpy(ring + at + 2, &right, 2);
		}
		writew((pos + advance) & 4095, reg + 10);
	}
}

#include "../kernel/vf320_spin.c"

int main(void)
{
	struct vf_spin s = {0};
	struct device d = {0};
	u8 saved[32], shared[32];
	u16 samples[128];
	unsigned int old_writes;

	assert(!vf_spin_init(&d, &s));
	for (unsigned int i = 0; i < sizeof(reg); i++)
		reg[i] = i * 17 + 0x61;
	writew(4000, reg + 10);
	writel(0xf03, audio + 4);
	writew(0x4000, audio + 8);
	memcpy(saved, reg, sizeof(saved));
	memcpy(shared, audio, sizeof(shared));

	assert(!vf_spin_capture(&s, audio, 0));
	assert(s.bytes == 24576 && s.peak[0] == 79 && s.peak[1] == 103);
	memcpy(reg + 10, saved + 10, 2); /* the producer is read-only */
	assert(!memcmp(reg, saved, sizeof(reg)) && !memcmp(audio, shared, sizeof(audio)));
	advance = 0;
	assert(vf_spin_capture(&s, audio, 0) == -ETIMEDOUT && !s.bytes);
	assert(!memcmp(reg, saved, sizeof(reg)) && !memcmp(audio, shared, sizeof(audio)));
	writel(0x80808, audio + 4);
	old_writes = writes;
	assert(vf_spin_capture(&s, audio, 0) == -EBUSY && writes == old_writes);
	writel(0xf03, audio + 4);

	advance = 12;
	assert(!vf_spin_begin(&s, audio, 0));
	assert(vf_spin_read(&s, samples, 8) == -EINVAL);
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EAGAIN);
	usleep_range(1000, 1200);
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EAGAIN);
	for (unsigned int i = 0; i < 2000; i++) {
		usleep_range(1000, 1200);
		assert(vf_spin_read(&s, samples, sizeof(samples)) == 192);
		for (unsigned int j = 0; j < 96; j += 2)
			assert(samples[j] == left && samples[j+1] == right);
		assert(readw(reg + 8) == readw(reg + 10));
	}
	left = 0xf872; right = 0x4e1f;
	usleep_range(1000, 1200);
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EPROTO);
	assert(!vf_spin_end(&s, audio));
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EPIPE);

	/* A stale cursor 1572 -> 0 after enable used to invent 40384 bytes. */
	writew(1572, reg + 10);
	assert(!vf_spin_begin(&s, audio, 0));
	now += 1000000;
	writew(0, reg + 10);
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EAGAIN);
	assert(!s.produced && !s.changes && !s.initial);
	now += 201000000;
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -ETIMEDOUT);
	assert(!vf_spin_end(&s, audio));
	assert(!vf_spin_begin(&s, audio, 0));
	usleep_range(1000, 1200);
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EAGAIN);
	writew(1700, reg + 10);
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EOVERFLOW);
	assert(!vf_spin_end(&s, audio));

	assert(!vf_spin_begin(&s, audio, 0));
	now += 201000000;
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -ETIMEDOUT);
	assert(!vf_spin_end(&s, audio));
	assert(!vf_spin_begin(&s, audio, 0));
	now += 301000000;
	assert(vf_spin_read(&s, samples, sizeof(samples)) == -EOVERFLOW);
	assert(!vf_spin_end(&s, audio));
	writew(4096, reg + 10);
	assert(vf_spin_begin(&s, audio, 0) == -EIO);
	assert(!s.active && !memcmp(audio, shared, sizeof(audio)));

	/* Two independent clips on one HDMI connection. The stopped hardware
	 * exposes its old producer until START. Only a zero consumer belongs
	 * to the fresh DMA generation when the writer resets under START. */
	restart_at_zero = true;
	for (int clip = 0; clip < 2; clip++) {
		writew(1572, reg + 10);
		left = 80 + clip;
		right = 100 + clip;
		assert(!vf_spin_begin(&s, audio, 0));
		assert(!blocked_writer && !readw(reg + 8));
		assert(vf_spin_read(&s, samples, sizeof(samples)) == -EAGAIN);
		usleep_range(1000, 1200);
		assert(vf_spin_read(&s, samples, sizeof(samples)) == -EAGAIN);
		for (int ms = 0; ms < 1800; ms++) {
			usleep_range(1000, 1200);
			assert(vf_spin_read(&s, samples, sizeof(samples)) == 192);
			assert(samples[0] == left && samples[1] == right);
		}
		assert(s.consumed / 4 == 86400);
		assert(!vf_spin_end(&s, audio));
	}

	s.active = true;
	release_ring(release_arg);
	assert(!frees);
	s.active = false;
	release_ring(release_arg);
	assert(frees == 1);
	puts("SPIN capture: DMA wrap, stalls, overrun, burst rejection, reopen, register restoration passed");
}

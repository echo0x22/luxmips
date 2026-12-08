/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt runtime helpers for kernels (SCPU side). The two CPUs do not share caches: data Linux
 * wrote must be invalidated here before reading it through KSEG0, and data written here through
 * KSEG0 must be written back before Linux looks at it. KSEG1 views are uncached (slow, simple). */
#ifndef VFRT_RT_H
#define VFRT_RT_H
#include "vfrt.h"

#define VFRT_KSEG0(phys)	((void *)(0x80000000u | (uint32_t)(phys)))
#define VFRT_KSEG1(phys)	((void *)(0xa0000000u | (uint32_t)(phys)))
#define VFRT_LINE		16u	/* D-cache line of this core */

static inline void vfrt_dcache_inv(uint32_t phys, uint32_t len)	/* drop lines, no write-back */
{
	uint32_t a = (0x80000000u | phys) & ~(VFRT_LINE - 1), e = (0x80000000u | phys) + len;

	for (; a < e; a += VFRT_LINE)
		__asm__ volatile("cache 0x11, 0(%0)" : : "r"(a));	/* Hit_Invalidate_D */
}

static inline void vfrt_dcache_wb(uint32_t phys, uint32_t len)	/* write back and drop */
{
	uint32_t a = (0x80000000u | phys) & ~(VFRT_LINE - 1), e = (0x80000000u | phys) + len;

	for (; a < e; a += VFRT_LINE)
		__asm__ volatile("cache 0x15, 0(%0)" : : "r"(a));	/* Hit_Writeback_Inv_D */
	__asm__ volatile("sync");
}

void vfrt_log(const char *s);

/* provided by the app's kernel file */
extern const vfrt_kernel_t vfrt_kernels[];
extern const uint32_t vfrt_nkernels;
#endif

/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __ASM_MACH_HC16XX_KMALLOC_H
#define __ASM_MACH_HC16XX_KMALLOC_H

/*
 * The HC16xx 74Kc has 32-byte L1 lines and no secondary cache, so buffers
 * used for non-coherent DMA need only L1_CACHE_BYTES alignment. The
 * mach-generic default of 128 makes kmalloc-128 the smallest kmalloc cache
 * and pads every small kernel allocation to 128 bytes.
 */
#ifdef CONFIG_DMA_NONCOHERENT
#define ARCH_DMA_MINALIGN	L1_CACHE_BYTES
#endif

#endif /* __ASM_MACH_HC16XX_KMALLOC_H */

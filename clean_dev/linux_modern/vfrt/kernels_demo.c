// SPDX-License-Identifier: GPL-2.0-only
/* vfrt demo kernels: what an app's kernel file looks like (see README "Jobs"). */
#include "vfrt_rt.h"

static uint32_t k_echo(const uint32_t *a) { return a[0] + 1; }

/* a[0] = phys, a[1] = words, a[2] = value: fill through the cache, then write back */
static uint32_t k_fill(const uint32_t *a)
{
	uint32_t *p = VFRT_KSEG0(a[0]), i;

	for (i = 0; i < a[1]; i++)
		p[i] = a[2] + i;
	vfrt_dcache_wb(a[0], a[1] * 4);
	return a[1];
}

/* a[0] = phys, a[1] = words: sum of what Linux wrote */
static uint32_t k_sum(const uint32_t *a)
{
	const uint32_t *p = VFRT_KSEG0(a[0]);
	uint32_t i, s = 0;

	vfrt_dcache_inv(a[0], a[1] * 4);
	for (i = 0; i < a[1]; i++)
		s += p[i];
	return s;
}

/* a[0] = iterations of integer work (to measure both CPUs working at once) */
static uint32_t k_spin(const uint32_t *a)
{
	uint32_t i, x = 1;

	for (i = 0; i < a[0]; i++)
		x = x * 1103515245u + 12345u;
	return x;
}

#ifndef VFRT_DEMO_NO_TABLE	/* kernels_default.c includes this file and makes the merged table */
const vfrt_kernel_t vfrt_kernels[] = { k_echo, k_fill, k_sum, k_spin };
const uint32_t vfrt_nkernels = sizeof(vfrt_kernels) / sizeof(vfrt_kernels[0]);
#endif

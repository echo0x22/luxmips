/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HC16XX_FB_FILTER_H
#define HC16XX_FB_FILTER_H

#include <linux/types.h>
#include <hcuapi/fb.h>

/* Tap-major Q8 weights. Reserve taps * phases + 1 shorts. */
int generate_scale_coef(short *coef, u32 input, u32 output, u8 taps,
			u8 phases, bool duplicate);
int generate_enhance_coef(int *coef, hcfb_enhance_t *settings);

#endif

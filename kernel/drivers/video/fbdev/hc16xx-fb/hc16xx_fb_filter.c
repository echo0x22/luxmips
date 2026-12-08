// SPDX-License-Identifier: GPL-2.0-only
/* Polyphase coefficient generation for the HC16xx graphics framebuffer. */
#include <linux/fixp-arith.h>
#include <linux/kernel.h>
#include <linux/string.h>

#include "hc16xx_fb_filter.h"

#define MAX_WEIGHTS	64
#define UNITY		(1 << 17)
#define HALF_TURN	(180 * 256)

/* sinc(x) = sin(pi*x)/(pi*x). x is nonnegative, in half-turn units. */
static int sinc_weight(unsigned int x)
{
	int degree = x / 256;
	int fraction = x % 256;
	int left, right, sine;

	if (x < 128)
		return UNITY;
	left = fixp_sin32(degree) / (1 << 14);
	right = fixp_sin32(degree + 1) / (1 << 14);
	sine = left + (right - left) * fraction / 256;
	/* sine is Q17. The multiplier is round(HALF_TURN / pi). */
	return sine * 14668 / (int)x;
}

int generate_scale_coef(short *coef, u32 input, u32 output, u8 taps,
			u8 phases, bool duplicate)
{
	int weights[MAX_WEIGHTS];
	int count = taps * phases;
	int cutoff = duplicate ? HALF_TURN : HALF_TURN * 9 / 10;
	int p, t;

	if (!coef || !input || !output || taps < 2 || !phases || count > MAX_WEIGHTS)
		return -1;
	if (output < input)
		cutoff = div_u64((u64)output * cutoff, input);

	for (p = 0; p < phases; p++) {
		int sum = 0, peak = 0, gain = 0;

		for (t = 0; t < taps; t++) {
			int distance = abs(2 * (t * phases + p) - count);
			int band = DIV_ROUND_CLOSEST(distance * cutoff, 2 * phases);
			int window = DIV_ROUND_CLOSEST(distance * HALF_TURN, count);

			weights[t] = ((s64)sinc_weight(band) * sinc_weight(window)) >> 17;
			sum += weights[t];
			if (weights[t] > weights[peak])
				peak = t;
		}

		/* Quantize a phase together so a flat colour stays flat. */
		for (t = 0; t < taps; t++) {
			int q = DIV_ROUND_CLOSEST(weights[t] * 256, sum);

			coef[t * phases + p] = q;
			gain += q;
		}
		coef[peak * phases + p] += 256 - gain;
	}
	coef[count] = 0;
	return 0;
}

int generate_enhance_coef(int *coef, hcfb_enhance_t *settings)
{
	/* Limited-range RGB to YCbCr, Q9. Chroma bias is external to the matrix. */
	static const int bt601[12] = {
		131, 258, 50, 0, -76, -149, 225, 0, 225, -188, -37, 0,
	};
	static const int bt709[12] = {
		93, 314, 32, 0, -52, -173, 225, 0, 225, -204, -21, 0,
	};

	if (!coef || !settings)
		return -1;

	memcpy(coef, settings->cscmode == HCFB_ENHANCE_CSCMODE_BT601 ?
	       bt601 : bt709, sizeof(bt601));
	coef[12] = (clamp(settings->sharpness, 0, 10) - 5) & 15;
	return 0;
}

// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <stdio.h>
#include "../hdmirx_core.h"

int main(void)
{
	struct hrx_audio a = { .cts = 0x38a5f, .n = 0x2580,
		.header = 0x700a01, .payload = 1, .sample_status = 1 };

	/* NVIDIA 1080p60 board receipt. ACR/AIF were also present on mute. */
	hrx_audio_rate(&a, 148500, 0x40000);
	assert(a.rate == 48000 && a.pcm48);
	for (unsigned int mode = 0; mode < 16; mode++) {
		a.sample_status = mode;
		hrx_audio_rate(&a, 148500, 0x40000);
		assert(a.pcm48 == (mode == 1));
	}
	a.sample_status = 1;
	for (unsigned int bit = 0; bit < 28; bit++) {
		a.payload = 1u << bit;
		hrx_audio_rate(&a, 148500, 0x40000);
		if (bit == 1 || bit == 2 || (bit >= 5 && bit <= 7) ||
		    (bit >= 10 && bit <= 12) || bit >= 24)
			assert(!a.pcm48);
	}
	a.payload = 0xc11;
	hrx_audio_rate(&a, 148500, 0);
	assert(a.pcm48);
	hrx_audio_rate(&a, 148500, 1u << 28);
	assert(!a.pcm48);
	a.header = 0;
	hrx_audio_rate(&a, 148500, 0);
	assert(!a.pcm48);
	a.header = 0xa01;
	a.n = 6272;
	a.cts = 165000;
	hrx_audio_rate(&a, 148500, 0);
	assert(a.rate == 44100 && !a.pcm48);
	a.n = 6144;
	a.cts = 74250;
	hrx_audio_rate(&a, 74250, 0);
	assert(a.rate == 48000 && a.pcm48);
	a.cts = 0;
	hrx_audio_rate(&a, 74250, 0);
	assert(!a.rate && !a.pcm48);
	puts("HDMI audio qualification passed");
}

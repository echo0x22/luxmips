/* SPDX-License-Identifier: GPL-2.0-only */
/* Network test only. Observe the actual decoder output before the simulated
 * output device discards the PCM. */
#include <stdint.h>
#include <stdio.h>
#include <neaacdec.h>
#include <opus.h>

struct decoded {
	unsigned long frames;
	int peak;
};
static struct decoded aac, opus;

static void sample(struct decoded *d, const int16_t *pcm, unsigned frames, unsigned channels)
{
	d->frames += frames;
	for (unsigned i = 0; i < frames * channels; i++) {
		int amplitude = pcm[i] < 0 ? -(int)pcm[i] : pcm[i];
		if (d->peak < amplitude)
			d->peak = amplitude;
	}
}

extern void *__real_NeAACDecDecode(NeAACDecHandle, NeAACDecFrameInfo *, unsigned char *, unsigned long);
void *__wrap_NeAACDecDecode(NeAACDecHandle decoder, NeAACDecFrameInfo *info, unsigned char *packet, unsigned long bytes)
{
	void *pcm = __real_NeAACDecDecode(decoder, info, packet, bytes);
	if (pcm && !info->error && info->channels)
		sample(&aac, pcm, info->samples / info->channels, info->channels);
	return pcm;
}

extern int __real_opus_decode(OpusDecoder *, const unsigned char *, opus_int32, opus_int16 *, int, int);
int __wrap_opus_decode(OpusDecoder *decoder, const unsigned char *packet, opus_int32 bytes, opus_int16 *pcm, int max, int fec)
{
	int frames = __real_opus_decode(decoder, packet, bytes, pcm, max, fec);
	if (frames > 0)
		sample(&opus, pcm, frames, 2); /* lxrx opens a stereo Opus output */
	return frames;
}

__attribute__((destructor)) static void show_totals(void)
{
	fprintf(stderr, "luxdlna test: AAC frames=%lu peak=%d; Opus frames=%lu peak=%d\n",
	        aac.frames, aac.peak, opus.frames, opus.peak);
}

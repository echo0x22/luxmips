/* SPDX-License-Identifier: GPL-2.0-only */
/* kernels_audio.c (built exactly as for the SCPU, -DVFRT_TEST) as a Linux program, run under
 * qemu-mipsel by test_audio.sh: feeds one access unit per "job" like vfrt_audio_client.h does.
 *   audio_test adts FILE.aac OUT.s16      AAC in ADTS (no config: set up from the stream)
 *   audio_test asc  FILE.aac OUT.s16      the same frames without ADTS headers + AudioSpecificConfig
 *   audio_test opus FILE.pkt OUT.s16      Opus packets, each "u32 LE length + data" */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../vfrt.h"
#include "../vfrt_audio.h"

uint8_t vfrt_test_area[VFRT_AUDIO_SIZE] __attribute__((aligned(16)));
uint32_t vfrt_audio_open(const uint32_t *a), vfrt_audio_decode(const uint32_t *a);

int main(int argc, char **argv)
{
	static uint8_t buf[8 << 20];
	FILE *f = argc == 4 ? fopen(argv[2], "rb") : NULL, *o = argc == 4 ? fopen(argv[3], "wb") : NULL;
	size_t n, pos = 0, frames = 0, pcm = 0;
	uint32_t a[6] = { 0 }, h;
	int asc = argc == 4 && !strcmp(argv[1], "asc"), opus = argc == 4 && !strcmp(argv[1], "opus");

	if (!f || !o)
		return fprintf(stderr, "usage: audio_test adts|asc|opus IN OUT.s16\n"), 2;
	n = fread(buf, 1, sizeof(buf), f);
	a[0] = opus ? VFRT_AUDIO_OPUS : VFRT_AUDIO_AAC;
	a[1] = 48000;
	a[2] = 2;
	if (asc) {	/* AudioSpecificConfig from the first ADTS header: object, rate index, channels */
		uint8_t obj = (uint8_t)((buf[2] >> 6) + 1), sri = (buf[2] >> 2) & 15, ch = (uint8_t)((buf[2] & 1) << 2 | buf[3] >> 6);

		vfrt_test_area[0] = (uint8_t)(obj << 3 | sri >> 1);
		vfrt_test_area[1] = (uint8_t)((sri & 1) << 7 | ch << 3);
		a[3] = 2;
	}
	h = vfrt_audio_open(a);
	if (h == VFRT_AUDIO_ERR)
		return fprintf(stderr, "open failed\n"), 1;
	while (pos + 8 < n) {
		uint32_t len, r, hdr = 0;

		if (opus) {
			len = buf[pos] | buf[pos + 1] << 8 | buf[pos + 2] << 16 | (uint32_t)buf[pos + 3] << 24;
			pos += 4;
		} else {
			if (buf[pos] != 0xff || (buf[pos + 1] & 0xf0) != 0xf0)
				return fprintf(stderr, "lost ADTS sync at %zu\n", pos), 1;
			len = (uint32_t)(buf[pos + 3] & 3) << 11 | buf[pos + 4] << 3 | buf[pos + 5] >> 5;
			hdr = asc ? ((buf[pos + 1] & 1) ? 7 : 9) : 0;
		}
		if (pos + len > n || len - hdr > VFRT_AUDIO_IN_MAX)
			break;
		memcpy(vfrt_test_area, buf + pos + hdr, len - hdr);
		a[0] = h;
		a[1] = len - hdr;
		r = vfrt_audio_decode(a);
		if (r == VFRT_AUDIO_ERR)
			return fprintf(stderr, "decode error at frame %zu\n", frames), 1;
		fwrite(vfrt_test_area + (VFRT_AUDIO_OUT - VFRT_AUDIO_PHYS), 4, r, o);
		pcm += r;
		frames++;
		pos += len;
	}
	fclose(o);
	printf("%s: %zu packets -> %zu frames at 48 kHz\n", argv[1], frames, pcm);
	return 0;
}

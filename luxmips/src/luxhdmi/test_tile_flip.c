/* Verify the packed 4:2:2 memory layout independently of the flip loop. */
#include "tile_flip.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

static unsigned byte_offset(unsigned x, unsigned y)
{
	return ((y / 16) * 40 + x / 32) * 512 + (y % 16) * 32 + x % 32;
}

static unsigned char sample(unsigned x, unsigned y, unsigned plane)
{
	return (unsigned char)((y ^ (y >> 4)) + (x ^ (x >> 6)) * 3 + plane * 83);
}

int main(void)
{
	uint8_t *src = mmap(NULL, HDMI_FRAME_BYTES, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	uint8_t *buf = mmap(NULL, HDMI_FRAME_BYTES + 8192, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (src == MAP_FAILED || buf == MAP_FAILED) return 1;
	uint8_t *dst = buf + 4096;
	if (mprotect(dst, HDMI_FRAME_BYTES, PROT_READ | PROT_WRITE)) return 1;
	for (unsigned p = 0; p < 2; p++)
		for (unsigned y = 0; y < HDMI_H; y++)
			for (unsigned x = 0; x < HDMI_W; x++)
				src[p * HDMI_PLANE_BYTES + byte_offset(x, y)] = sample(x, y, p);
	if (mprotect(src, HDMI_FRAME_BYTES, PROT_READ)) return 1;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (unsigned i = 0; i < 12; i++)
		for (unsigned p = 0; p < 2; p++)
			hdmi_flip_plane((uint32_t *)(dst + p * HDMI_PLANE_BYTES),
					(const uint32_t *)(src + p * HDMI_PLANE_BYTES));
	clock_gettime(CLOCK_MONOTONIC, &b);
	for (unsigned p = 0; p < 2; p++)
		for (unsigned y = 0; y < HDMI_H; y++)
			for (unsigned x = 0; x < HDMI_W; x++)
				if (dst[p * HDMI_PLANE_BYTES + byte_offset(x, y)] != sample(x, HDMI_H - 1 - y, p))
					return 1;
	double seconds = b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) * 1e-9;
	printf("PASS %u bytes, Y and CbCr, guarded output, read-only input; ordinary RAM %.1f frames/s\n",
	       HDMI_FRAME_BYTES, 12 / seconds);
	return 0;
}

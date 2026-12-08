/* SPDX-License-Identifier: GPL-2.0-only */
/* fbshot: the projector's graphics layer (/dev/fb0, 32 bpp ARGB) as a half-size PPM over a dark
 * grey background, small enough (691 KB) to copy off the device. usage: fbshot OUT.ppm */
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	struct fb_var_screeninfo v;
	struct fb_fix_screeninfo f;
	int fd = open("/dev/fb0", O_RDONLY);
	unsigned char *m, *row;
	FILE *o;

	if (argc < 2 || fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f) ||
	    v.bits_per_pixel != 32)
		return fprintf(stderr, "fbshot: no 32 bpp framebuffer\n"), 1;
	m = mmap(NULL, f.smem_len, PROT_READ, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED || !(o = fopen(argv[1], "wb")))
		return 1;
	fprintf(o, "P6\n%u %u\n255\n", v.xres / 2, v.yres / 2);
	row = malloc(v.xres / 2 * 3);
	for (unsigned y = 0; y < v.yres / 2; y++) {
		const unsigned char *s = m + (size_t)(v.yoffset + y * 2) * f.line_length;

		for (unsigned x = 0; x < v.xres / 2; x++) {
			const unsigned char *p = s + x * 8;	/* B G R A */
			unsigned a = p[3];

			for (int c = 0; c < 3; c++)
				row[x * 3 + c] = (unsigned char)((p[2 - c] * a + 24 * (255 - a)) / 255);
		}
		fwrite(row, 3, v.xres / 2, o);
	}
	fclose(o);
	return 0;
}

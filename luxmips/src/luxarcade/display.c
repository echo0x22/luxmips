/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade screen (luxchess/display.c): fb0 at 1280x720 ARGB8888 (rows bottom-up, as hc16xx_fb scans them), the back
 * buffer copied out per changed rectangle through a cached mapping + cacheflush() (copy_px in gfx.c:
 * whole destination cache lines claimed with pref 30, the source read ahead). /dev/tty1 is in
 * graphics mode while we run and goes back to text mode on every exit, crashes included (a VT left
 * in KD_GRAPHICS blocks every console switch). The laptop build writes PPM screenshots instead. */
#define _GNU_SOURCE
#include "arcade.h"
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/kd.h>
#if defined(__mips__)
#include <sys/cachectl.h>
#else
#define DCACHE 2
static inline int cacheflush(void *a, int n, int c) { (void)a; (void)n; (void)c; return 0; }
#endif

#ifndef LUXARCADE_HOST
struct hcfb_scale {
	uint16_t h_div, v_div, h_mul, v_mul;
};
#define HCFBIOSET_SCALE _IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE _IO(13, 4)
static int fbfd = -1, ttyfd = -1, mode_set, fbpitch;
static uint8_t *fbmem;
static size_t fblen;
static struct fb_var_screeninfo orig_var;

void display_close(void)
{
	if (ttyfd >= 0) {
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		close(ttyfd);
		ttyfd = -1;
	}
	if (fbmem) {
		munmap(fbmem, fblen);
		fbmem = NULL;
	}
	if (fbfd >= 0) {
		if (mode_set) {
			orig_var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
			ioctl(fbfd, FBIOPUT_VSCREENINFO, &orig_var);
		}
		close(fbfd);
		fbfd = -1;
	}
}

/* a crash must not leave tty1 in graphics mode: the kernel would refuse every console switch */
static void on_crash(int sig)
{
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
	signal(sig, SIG_DFL);
	raise(sig);
}

int display_open(void)
{
	struct fb_fix_screeninfo fix;
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &orig_var)) {
		perror("luxarcade: /dev/fb0");
		return -1;
	}
	struct fb_var_screeninfo v = orig_var;
	if (v.xres != SW || v.yres != SH || v.xres_virtual != SW || v.yres_virtual != SH || v.bits_per_pixel != 32 ||
	    v.xoffset || v.yoffset || v.red.offset != 16 || v.blue.offset != 0) {
		v.xres = v.xres_virtual = SW;
		v.yres = v.yres_virtual = SH;
		v.xoffset = v.yoffset = 0;
		v.bits_per_pixel = 32;
		v.red = (struct fb_bitfield){ 16, 8, 0 };
		v.green = (struct fb_bitfield){ 8, 8, 0 };
		v.blue = (struct fb_bitfield){ 0, 8, 0 };
		v.transp = (struct fb_bitfield){ 24, 8, 0 };
		v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &v)) {
			perror("luxarcade: mode");
			return -1;
		}
		mode_set = 1;
	}
	struct hcfb_scale unity = { SW, SH, SW, SH };
	ioctl(fbfd, HCFBIOSET_SCALE, &unity);
	if (ioctl(fbfd, FBIOGET_FSCREENINFO, &fix))
		return -1;
	fbpitch = (int)fix.line_length;
	fblen = (size_t)fbpitch * SH;
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fbmem = mmap(NULL, fblen, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0); /* a device-wide flag, read at mmap time: leave it off */
	if (fbmem == MAP_FAILED) {
		fbmem = NULL;
		perror("luxarcade: mmap");
		return -1;
	}
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
	signal(SIGSEGV, on_crash);
	signal(SIGBUS, on_crash);
	signal(SIGABRT, on_crash);
	signal(SIGFPE, on_crash);
	signal(SIGILL, on_crash);
	return 0;
}

void present(int x, int y, int w, int h)
{
	if (!fbmem)
		return;
	if (x < 0)
		w += x, x = 0;
	if (y < 0)
		h += y, y = 0;
	if (x + w > SW)
		w = SW - x;
	if (y + h > SH)
		h = SH - y;
	if (w <= 0 || h <= 0)
		return;
	for (int yy = y; yy < y + h; yy++) /* the panel scans fb0 bottom-up */
		copy_px((uint32_t *)(void *)(fbmem + (size_t)(SH - 1 - yy) * fbpitch) + x, buf + yy * SW + x, w);
	cacheflush(fbmem + (size_t)(SH - y - h) * fbpitch, h * fbpitch, DCACHE);
}
#else
void present(int x, int y, int w, int h)
{
	(void)x;
	(void)y;
	(void)w;
	(void)h;
}

void shot(const char *name)
{
	char path[300];
	snprintf(path, sizeof(path), "%s.ppm", name);
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	fprintf(f, "P6\n%d %d\n255\n", SW, SH);
	for (int i = 0; i < SW * SH; i++) {
		unsigned char px[3] = { (unsigned char)(buf[i] >> 16), (unsigned char)(buf[i] >> 8), (unsigned char)buf[i] };
		fwrite(px, 1, 3, f);
	}
	fclose(f);
	printf("shot %s\n", path);
}
#endif

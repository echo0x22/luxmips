/* SPDX-License-Identifier: GPL-2.0-only */
/* luxtermd on the projector: the framebuffer and a virtual terminal of its own.
 *
 * Showing the wall switches to a free VT (VT_OPENQRY) in KD_GRAPHICS and VT_PROCESS mode, like
 * LuxMenu does for itself. Whoever had the screen gets its release signal and stops drawing:
 * LuxMenu while it waits for the Terminal app (or on any of its screens, when luxterm is started
 * over SSH), or the text console on tty1. Leaving switches back; the previous owner redraws
 * itself (LuxMenu: acquire -> full redraw; tty1: fbcon). Nothing else of theirs is touched.
 *
 * Framebuffer: /dev/fb0 at 1280x720 ARGB8888 (set if needed, as LuxMenu does), mapped cached
 * (HCFBIOSET_MMAP_CACHE) and written back with cacheflush() for the rows drawn; rows bottom-up
 * (the panel is mounted upside down). Everything is drawn opaque: the video plane is not used. */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__mips__)
#include <sys/cachectl.h>
#endif
#include "lt.h"

struct hcfb_scale { uint16_t h_div, v_div, h_mul, v_mul; };
#define HCFBIOSET_SCALE		_IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE	_IO(13, 4)

static int fbfd = -1, ttyfd = -1, our_vt, prev_vt = 1, fg, cached;
static uint32_t *fbm = MAP_FAILED;
static uint32_t *backbuf;		/* disp_full_begin(): a full frame off screen */
static int in_back;
char disp_err[128];

uint32_t now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000000u + (uint32_t)(t.tv_nsec / 1000);
}

uint32_t cpu_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (uint32_t)t.tv_sec * 1000000u + (uint32_t)(t.tv_nsec / 1000);
}

uint32_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000);	/* 32-bit time_t: no signed overflow */
}

static int fb_mode(void)
{
	struct fb_var_screeninfo v;
	struct hcfb_scale unity = { SW, SH, SW, SH };

	if (ioctl(fbfd, FBIOGET_VSCREENINFO, &v))
		return -1;
	if (v.xres == SW && v.yres == SH && v.bits_per_pixel == 32 && v.transp.length == 8 && !v.yoffset)
		return 0;
	v.xres = v.xres_virtual = SW;
	v.yres = v.yres_virtual = SH;
	v.xoffset = v.yoffset = 0;
	v.bits_per_pixel = 32;
	v.red = (struct fb_bitfield){ 16, 8, 0 };
	v.green = (struct fb_bitfield){ 8, 8, 0 };
	v.blue = (struct fb_bitfield){ 0, 8, 0 };
	v.transp = (struct fb_bitfield){ 24, 8, 0 };
	v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &v))
		return -1;
	ioctl(fbfd, HCFBIOSET_SCALE, &unity);
	return 1;
}

static int fb_open(void)
{
	int y;

	if (fbm != MAP_FAILED)
		return 0;
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0) {
		snprintf(disp_err, sizeof(disp_err), "/dev/fb0: %s", strerror(errno));
		return -1;
	}
	if (fb_mode() < 0) {
		snprintf(disp_err, sizeof(disp_err), "cannot set 1280x720x32");
		goto fail;
	}
	cached = !getenv("LUXTERM_UNCACHED") && !ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fbm = mmap(NULL, (size_t)SW * SH * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	if (cached)
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);	/* device-wide flag, only read at mmap time */
	if (fbm == MAP_FAILED) {
		snprintf(disp_err, sizeof(disp_err), "mmap /dev/fb0: %s", strerror(errno));
		goto fail;
	}
	for (y = 0; y < SH; y++)
		fbrow[y] = fbm + (size_t)(SH - 1 - y) * SW;
	return 0;
fail:					/* the next disp_show() opens it again */
	close(fbfd);
	fbfd = -1;
	return -1;
}

static int active_vt(void)
{
	struct vt_stat st;
	int t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC), v = -1;

	if (t0 >= 0) {
		if (!ioctl(t0, VT_GETSTATE, &st))
			v = st.v_active;
		close(t0);
	}
	return v;
}

static int wait_vt(int n, int ms)
{
	uint32_t t0 = now_ms();

	while (active_vt() != n) {
		if ((int)(now_ms() - t0) > ms)
			return -1;
		usleep(10000);
	}
	return 0;
}

int disp_show(void)
{
	struct vt_mode m;
	char path[32];
	int t0, n = -1;

	disp_err[0] = 0;
	if (fb_open())
		return -1;
	t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t0 < 0) {
		snprintf(disp_err, sizeof(disp_err), "/dev/tty0: %s", strerror(errno));
		return -1;
	}
	prev_vt = active_vt();
	if (ioctl(t0, VT_OPENQRY, &n) || n < 2) {
		close(t0);
		snprintf(disp_err, sizeof(disp_err), "no free virtual terminal");
		return -1;
	}
	close(t0);
	snprintf(path, sizeof(path), "/dev/tty%d", n);
	ttyfd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (ttyfd < 0) {
		snprintf(disp_err, sizeof(disp_err), "%s: %s", path, strerror(errno));
		return -1;
	}
	ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);		/* before it is shown: fbcon never draws it */
	memset(&m, 0, sizeof(m));
	m.mode = VT_PROCESS; m.relsig = SIGUSR1; m.acqsig = SIGUSR2;
	ioctl(ttyfd, VT_SETMODE, &m);
	our_vt = n;
	ioctl(ttyfd, VT_ACTIVATE, n);
	if (wait_vt(n, 3000)) {				/* the owner did not let go */
		memset(&m, 0, sizeof(m));
		m.mode = VT_AUTO;
		ioctl(ttyfd, VT_SETMODE, &m);
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		close(ttyfd);
		ttyfd = -1;
		snprintf(disp_err, sizeof(disp_err), "the screen's owner (VT %d) did not release it", prev_vt);
		our_vt = 0;
		return -1;
	}
	fb_mode();
	fg = 1;
	fprintf(stderr, "luxtermd: shown on VT %d (was %d), %s framebuffer\n", n, prev_vt, cached ? "cached" : "uncached");
	return 0;
}

/* Leaving: our VT stays VT_PROCESS while we switch away, so the kernel asks us to release and we
 * answer at once (the kernel refuses to leave a VT_AUTO VT in KD_GRAPHICS, and switching it to
 * KD_TEXT first would show its empty text console for a frame). Then it goes back to auto/text
 * mode in the background and is deallocated. */
void disp_hide(void)
{
	struct vt_mode m;
	int t0, back = prev_vt > 0 && prev_vt != our_vt ? prev_vt : 1;
	uint32_t ts;

	if (ttyfd < 0)
		return;
	fg = 0;
	free(backbuf);		/* 3.6 MB only while the wall is shown */
	backbuf = NULL;
	ioctl(ttyfd, VT_ACTIVATE, back);
	ts = now_ms();
	while (active_vt() != back && now_ms() - ts < 1500) {
		ioctl(ttyfd, VT_RELDISP, 1);		/* EINVAL until the kernel has asked */
		usleep(5000);
	}
	memset(&m, 0, sizeof(m));
	m.mode = VT_AUTO;
	if (active_vt() != back) {			/* as LuxMenu leaves: text mode first */
		ioctl(ttyfd, VT_SETMODE, &m);
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		ioctl(ttyfd, VT_ACTIVATE, back);
		wait_vt(back, 1500);
	}
	ioctl(ttyfd, VT_SETMODE, &m);
	ioctl(ttyfd, KDSETMODE, KD_TEXT);		/* in the background now: fbcon does not draw it */
	close(ttyfd);
	ttyfd = -1;
	t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t0 >= 0) {
		ioctl(t0, VT_DISALLOCATE, our_vt);
		close(t0);
	}
	fprintf(stderr, "luxtermd: screen back to VT %d (active: %d)\n", back, active_vt());
	our_vt = 0;
}

/* SIGUSR1: someone switches away from our VT; SIGUSR2: we are back. 1 = repaint everything. */
int disp_vt_signal(int sig)
{
	if (ttyfd < 0)
		return 0;
	if (sig == SIGUSR1) {
		fg = 0;
		ioctl(ttyfd, VT_RELDISP, 1);
		return 0;
	}
	ioctl(ttyfd, VT_RELDISP, VT_ACKACQ);
	ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
	fb_mode();
	fg = 1;
	return 1;
}

int disp_fg(void) { return fg && fbm != MAP_FAILED; }

/* One back-buffer row into the cached mapping. memcpy with this constant size is expanded inline
 * by GCC into an unaligned lwl/lwr/swl/swr loop: 1.2 instructions per byte, no read-ahead, and
 * every framebuffer line read from DRAM before it is overwritten (the D-cache allocates on
 * write). Here the source is read 256 bytes ahead and every 32-byte line of the row (a row is 160
 * whole lines, the mapping is page aligned) is claimed with pref 30 (PrepareForStore: allocated,
 * not read): ~3.4x the copy rate on the 74Kc (docs/perf/2026-11-23/system-hardware-acceleration.md
 * 3.5). */
_Static_assert(SW * 4 % 32 == 0, "rows must be whole cache lines");
static void copy_row(uint32_t *d, const uint32_t *s)
{
#if defined(__mips__)
	uint32_t *end = d + SW;

	if (!cached) {			/* LUXTERM_UNCACHED: no cache lines to claim */
		memcpy(d, s, (size_t)SW * 4);
		return;
	}
	for (; d < end; d += 8, s += 8) {
		__asm__ volatile("pref 0, 256(%0)" : : "r"(s));
		__asm__ volatile("pref 30, 0(%0)" : : "r"(d) : "memory");
		d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
		d[4] = s[4]; d[5] = s[5]; d[6] = s[6]; d[7] = s[7];
	}
#else
	memcpy(d, s, (size_t)SW * 4);
#endif
}

/* A full frame is drawn off screen and copied in one go. Drawn straight into the cached mapping,
 * its rows reached the panel as the data cache evicted them: the waiting screen's QR card and the
 * text built up in pieces for the length of the paint. The buffer lives while the wall is shown. */
void disp_full_begin(void)
{
	int y;

	if (fbm == MAP_FAILED || in_back || (!backbuf && !(backbuf = malloc((size_t)SW * SH * 4))))
		return;
	for (y = 0; y < SH; y++)
		fbrow[y] = backbuf + (size_t)y * SW;
	in_back = 1;
}

void disp_full_end(void)
{
	int y;

	if (!in_back)
		return;
	in_back = 0;
	for (y = 0; y < SH; y++) {
		fbrow[y] = fbm + (size_t)(SH - 1 - y) * SW;
		copy_row(fbrow[y], backbuf + (size_t)y * SW);
	}
	touch_y0 = 0;
	touch_y1 = SH;
}

/* a band of rows drawn off screen and copied alone (the docked keyboard) */
void disp_area_begin(void) { disp_full_begin(); }

void disp_area_end(int y0, int y1)
{
	int y;

	if (!in_back)
		return;
	in_back = 0;
	for (y = 0; y < SH; y++) {
		fbrow[y] = fbm + (size_t)(SH - 1 - y) * SW;
		if (y >= y0 && y < y1)
			copy_row(fbrow[y], backbuf + (size_t)y * SW);
	}
	if (y0 < touch_y0) touch_y0 = y0;
	if (y1 > touch_y1) touch_y1 = y1;
}

void disp_flush(void)
{
#if defined(__mips__)
	if (cached && touch_y1 > touch_y0 && fbm != MAP_FAILED)
		cacheflush((uint8_t *)fbm + (size_t)(SH - touch_y1) * SW * 4, (int)((size_t)(touch_y1 - touch_y0) * SW * 4), DCACHE);
#endif
	touch_y0 = SH;
	touch_y1 = 0;
}

/* a crash must not leave the screen in graphics mode on our VT: give it back, then die */
static void on_fatal(int sig)
{
	struct vt_mode m;

	if (ttyfd >= 0) {
		memset(&m, 0, sizeof(m));
		m.mode = VT_AUTO;
		ioctl(ttyfd, VT_SETMODE, &m);
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		ioctl(ttyfd, VT_ACTIVATE, prev_vt > 0 && prev_vt != our_vt ? prev_vt : 1);
	}
	signal(sig, SIG_DFL);
	raise(sig);
}

void disp_fatal_handlers(void)
{
	signal(SIGSEGV, on_fatal);
	signal(SIGBUS, on_fatal);
	signal(SIGILL, on_fatal);
	signal(SIGFPE, on_fatal);
	signal(SIGABRT, on_fatal);
}

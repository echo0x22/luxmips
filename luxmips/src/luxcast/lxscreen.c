/* SPDX-License-Identifier: GPL-2.0-only */
/* lxscreen: VT + framebuffer for luxcastd (see lxscreen.h). The VT code follows
 * luxterm/disp_dev.c, which is verified on the projector against LuxMenu and the console. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#ifndef LXRX_SIM
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <sys/cachectl.h>
#endif
#include "lxscreen.h"

char lxs_err[160];
static uint32_t *fbm;
static int held, fg;
static volatile sig_atomic_t sig_rel, sig_acq;

#ifndef LXRX_SIM
static uint32_t ms_now(void)		/* VT switch timeouts (device only) */
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
#endif

uint32_t *lxs_row(int y) { return fbm ? fbm + (size_t)(LXS_H - 1 - y) * LXS_W : NULL; }
int lxs_held(void) { return held; }
int lxs_foreground(void) { return held && fg; }

void lxs_fill(uint32_t argb)
{
	size_t i;

	if (!fbm)
		return;
	for (i = 0; i < (size_t)LXS_W * LXS_H; i++)
		fbm[i] = argb;
	lxs_flush(0, LXS_H);
}

#ifdef LXRX_SIM
/* ---------------------------------------------------------------- host: memory only */
int lxs_take(void)
{
	if (!fbm)
		fbm = calloc((size_t)LXS_W * LXS_H, 4);
	held = fg = fbm != NULL;
	return held ? 0 : -1;
}
void lxs_release(void) { held = fg = 0; }
int lxs_poll(void) { return 0; }
void lxs_flush(int y0, int y1) { (void)y0; (void)y1; }
int lxs_fbmem(uint32_t *phys, uint32_t *len, uint8_t **virt)
{
	if (lxs_take())
		return -1;
	*phys = 0x01000000u;
	*len = LXS_W * LXS_H * 4;
	*virt = (uint8_t *)fbm;
	return 0;
}
void lxs_fatal_handlers(void) {}
#else
/* ---------------------------------------------------------------- device */
struct hcfb_scale { uint16_t h_div, v_div, h_mul, v_mul; };
#define HCFBIOSET_SCALE		_IOW(13, 0, struct hcfb_scale)
#define HCFBIOSET_MMAP_CACHE	_IO(13, 4)

static int fbfd = -1, ttyfd = -1, our_vt, prev_vt = 1;

static void on_rel(int s) { (void)s; sig_rel = 1; }
static void on_acq(int s) { (void)s; sig_acq = 1; }

static int fb_mode(void)
{
	struct fb_var_screeninfo v;
	struct hcfb_scale unity = { LXS_W, LXS_H, LXS_W, LXS_H };

	if (ioctl(fbfd, FBIOGET_VSCREENINFO, &v))
		return -1;
	if (v.xres == LXS_W && v.yres == LXS_H && v.bits_per_pixel == 32 && v.transp.length == 8 && !v.yoffset)
		return 0;
	v.xres = v.xres_virtual = LXS_W;
	v.yres = v.yres_virtual = LXS_H;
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
	int cached;

	if (fbm)
		return 0;
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0) {
		snprintf(lxs_err, sizeof(lxs_err), "/dev/fb0: %s", strerror(errno));
		return -1;
	}
	if (fb_mode() < 0) {
		snprintf(lxs_err, sizeof(lxs_err), "cannot set 1280x720x32");
		return -1;
	}
	cached = !ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fbm = mmap(NULL, (size_t)LXS_W * LXS_H * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	if (cached)
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);	/* device-wide flag, only read at mmap time */
	if (fbm == MAP_FAILED) {
		fbm = NULL;
		snprintf(lxs_err, sizeof(lxs_err), "mmap /dev/fb0: %s", strerror(errno));
		return -1;
	}
	return 0;
}

void lxs_flush(int y0, int y1)
{
	if (fbm && y1 > y0)
		cacheflush((uint8_t *)fbm + (size_t)(LXS_H - y1) * LXS_W * 4, (int)((size_t)(y1 - y0) * LXS_W * 4), DCACHE);
}

int lxs_fbmem(uint32_t *phys, uint32_t *len, uint8_t **virt)
{
	struct fb_fix_screeninfo fix;

	if (fb_open() || ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) || !fix.smem_start)
		return -1;
	*phys = (uint32_t)fix.smem_start;
	*len = fix.smem_len < LXS_W * LXS_H * 4 ? fix.smem_len : LXS_W * LXS_H * 4;
	*virt = (uint8_t *)fbm;
	return 0;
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
	uint32_t t0 = ms_now();

	while (active_vt() != n) {
		if ((int)(ms_now() - t0) > ms)
			return -1;
		usleep(10000);
	}
	return 0;
}

int lxs_take(void)
{
	struct vt_mode m;
	struct sigaction sa;
	char path[32];
	int t0, n = -1;

	if (held)
		return 0;
	lxs_err[0] = 0;
	if (fb_open())
		return -1;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_rel; sigaction(SIGUSR1, &sa, NULL);
	sa.sa_handler = on_acq; sigaction(SIGUSR2, &sa, NULL);
	t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t0 < 0) {
		snprintf(lxs_err, sizeof(lxs_err), "/dev/tty0: %s", strerror(errno));
		return -1;
	}
	prev_vt = active_vt();
	if (ioctl(t0, VT_OPENQRY, &n) || n < 2) {
		close(t0);
		snprintf(lxs_err, sizeof(lxs_err), "no free virtual terminal");
		return -1;
	}
	close(t0);
	snprintf(path, sizeof(path), "/dev/tty%d", n);
	ttyfd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (ttyfd < 0) {
		snprintf(lxs_err, sizeof(lxs_err), "%s: %s", path, strerror(errno));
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
		snprintf(lxs_err, sizeof(lxs_err), "the screen's owner (VT %d) did not release it", prev_vt);
		our_vt = 0;
		return -1;
	}
	fb_mode();
	held = fg = 1;
	sig_rel = sig_acq = 0;
	fprintf(stderr, "luxcastd: screen on VT %d (was %d)\n", n, prev_vt);
	return 0;
}

/* Our VT stays VT_PROCESS while we switch away, so the kernel asks us to release and we answer
 * at once (it refuses to leave a VT_AUTO VT in KD_GRAPHICS; KD_TEXT first would flash the empty
 * text console). Then auto/text mode in the background and deallocate. */
void lxs_release(void)
{
	struct vt_mode m;
	int t0, back = prev_vt > 0 && prev_vt != our_vt ? prev_vt : 1;
	uint32_t ts;

	if (ttyfd < 0)
		return;
	held = fg = 0;
	ioctl(ttyfd, VT_ACTIVATE, back);
	ts = ms_now();
	while (active_vt() != back && ms_now() - ts < 1500) {
		ioctl(ttyfd, VT_RELDISP, 1);		/* EINVAL until the kernel has asked */
		usleep(5000);
	}
	memset(&m, 0, sizeof(m));
	m.mode = VT_AUTO;
	if (active_vt() != back) {
		ioctl(ttyfd, VT_SETMODE, &m);
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		ioctl(ttyfd, VT_ACTIVATE, back);
		wait_vt(back, 1500);
	}
	ioctl(ttyfd, VT_SETMODE, &m);
	ioctl(ttyfd, KDSETMODE, KD_TEXT);
	close(ttyfd);
	ttyfd = -1;
	t0 = open("/dev/tty0", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (t0 >= 0) {
		ioctl(t0, VT_DISALLOCATE, our_vt);
		close(t0);
	}
	fprintf(stderr, "luxcastd: screen back to VT %d (active: %d)\n", back, active_vt());
	our_vt = 0;
}

int lxs_poll(void)
{
	if (ttyfd < 0)
		return 0;
	if (sig_rel) {
		sig_rel = 0;
		fg = 0;
		ioctl(ttyfd, VT_RELDISP, 1);
		return -1;
	}
	if (sig_acq) {
		sig_acq = 0;
		ioctl(ttyfd, VT_RELDISP, VT_ACKACQ);
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
		fb_mode();
		fg = 1;
		return 1;
	}
	return 0;
}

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

void lxs_fatal_handlers(void)
{
	signal(SIGSEGV, on_fatal);
	signal(SIGBUS, on_fatal);
	signal(SIGILL, on_fatal);
	signal(SIGFPE, on_fatal);
	signal(SIGABRT, on_fatal);
}
#endif

int lxs_dump_ppm(const char *path)
{
	FILE *f;
	int x, y;

	if (!fbm || !(f = fopen(path, "wb")))
		return -1;
	fprintf(f, "P6\n%d %d\n255\n", LXS_W, LXS_H);
	for (y = 0; y < LXS_H; y++) {
		const uint32_t *r = lxs_row(y);

		for (x = 0; x < LXS_W; x++) {
			uint32_t p = r[x], a = p >> 24;
			uint8_t c[3] = { (uint8_t)(((p >> 16) & 255) * a / 255), (uint8_t)(((p >> 8) & 255) * a / 255), (uint8_t)((p & 255) * a / 255) };

			fwrite(c, 1, 3, f);
		}
	}
	return fclose(f);
}

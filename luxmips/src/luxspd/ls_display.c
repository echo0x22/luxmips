/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd display: the game picture on the VF320's Linux framebuffer (same approach as luxcube
 * and luxdoom).
 *
 * The game lays out a 640x360 screen (LUXSPD_FB=WxH): SPD's smallest zoom is 2, so its art is
 * 320x180 "pixels" drawn 2x2. The renderer (ls_gl.c) draws that at half size (LUXSPD_SCALE=2,
 * the default; 1 = full size) into a top-down RGB565 back buffer (ls_target, 320x180): a quarter
 * of the pixels, the same picture for the pixel art (text and scaled pictures lose their
 * in-between pixels). Presenting copies it into a 16-bit framebuffer mode of that size, rows
 * bottom-up because the panel is mounted upside down; the graphics layer's hardware scaler
 * stretches it to the 1280x720 panel. The mapping is cached
 * (HCFBIOSET_MMAP_CACHE) and written back with one cacheflush() per frame; /dev/tty1 is in
 * KD_GRAPHICS while we run. Everything is restored on any exit or signal. The back buffer
 * keeps half-drawn frames off the screen (no page flipping here).
 *
 * Stand-in display (laptop builds, or LUXSPD_SHOTS=<dir> on the projector/qemu): the same
 * bottom-up framebuffer lives in memory; ls_shot() writes it as PNG.
 *
 * Also here: time, environment, memory numbers, exit, and the benchmark marks. */
#include "luxspd.h"
#include <stddef.h>
#include "../luxcube/lc_font.h"

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/kd.h>

#include "../luxgame.h"	/* hcfb ioctls; cacheflush() also in laptop builds */

#ifdef __mips__
#define LS_PROJECTOR 1
#else
#define LS_PROJECTOR 0
#endif

int ls_standin;
int ls_fb_w = 320, ls_fb_h = 180;	/* framebuffer mode = the picture presented */
int ls_game_w = 640, ls_game_h = 360, ls_rscale = 2;
uint16_t *ls_target;
int ls_tw = 320, ls_th = 180, ls_tscale = 2;	/* the target being drawn now */
int ls_ui_pending;

/* LUXSPD_UI=1 (default with LUXSPD_SCALE=2): the world at half size as before (320x180), the UI
 * at full size (640x360). SPD's pixel font has a 100-unit grid on a 2048-unit em: at the half
 * size its glyphs came out at 0.29 picture pixels per font pixel, a smear the scaler then
 * stretched 4x; at full size 0.59 and the scaler stretches 2x. The world's pixel art is the same
 * at both sizes (SPD draws it 2x2 at 640x360). The frame starts on `lo`; ls_target_hi() doubles
 * it into `hi` at the first UI draw (ls_gl.c draw()) and the rest of the frame goes there. */
static int ui_split, lo_w = 320, lo_h = 180;
static uint16_t *lo, *hi;

/* LUXSPD_SCPU (default 1 on the projector, with LUXSPD_UI): the second CPU presents. The
 * framebuffer is then the panel's own 1280x720 (no scaler: the graphics layer only has a
 * smoothing 4-tap filter, which softened every pixel) and its memory holds two 640x360 slots
 * after that page. A frame's UI target is a slot; after the refresh starts, the second CPU
 * doubles it into the page (vfrt_spd_present, vfrt ops 0x500/0x501, ~10 ms there), staying
 * ahead of the panel's scan, while this CPU goes on with the next frame in the other slot. If
 * the resident image has no such op, the lease is taken or a job does not come back, this CPU
 * does the same doubling. LUXSPD_SCPU=emu (laptop): the kernel runs here, for tests. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "libvfrt.h"
#pragma GCC diagnostic pop
#include "vfrt_spd.h"
#define PAGE_W	1280
#define PAGE_H	720
#define SLOT_BYTES	((size_t)(PAGE_W / 2) * (PAGE_H / 2) * 2)
static int scpu;			/* 0: no page (640x360 + scaler); 1: the second CPU presents; 2: emulated */
static int scpu_live;			/* jobs go to the second CPU (else this CPU doubles) */
static struct vfrt scpu_v;
static uint8_t *fbmem;			/* the framebuffer's memory, our cached view */
static uint32_t fbmem_phys;
static uint16_t *page, *slot[2];
static int slot_cur;
static uint32_t scpu_ticket;
static int scpu_pending;
static uint32_t scpu_flags = VFRT_SPD_FLIP | VFRT_SPD_CLAIM;
static uint32_t scpu_jobs, scpu_cpu_frames;	/* frames presented over there / here */
static int scpu_sync;			/* LUXSPD_SCPU_SYNC=1: wait for every job (measures its round trip) */
static int64_t scpu_rt_sum, scpu_rt_max;
#ifndef __mips__
uint8_t vfrt_spd_test_area[VFRT_SPD_FB_SIZE] __attribute__((aligned(32)));	/* emulation: the memory */
uint32_t vfrt_spd_present(const uint32_t *a);
#endif

/* the resident image answers VFRT_SPD_HELLO and the lease is ours */
static int scpu_start(void)
{
	uint32_t t;
	int i;

	if (vfrt_open(&scpu_v) || !vfrt_ready(&scpu_v) || scpu_v.sh->version != VFRT_VERSION ||
	    scpu_v.ring->nkernels <= VFRT_SPD_PRESENT || vfrt_claim(&scpu_v)) {
		fprintf(stderr, LS_NAME ": one CPU presents (second CPU absent, older image or in use)\n");
		vfrt_close(&scpu_v);
		return 0;
	}
	if (vfrt_flock(scpu_v.ringfd, LOCK_EX | LOCK_NB) < 0) {
		vfrt_close(&scpu_v);
		return 0;
	}
	t = vfrt_submit(&scpu_v, VFRT_SPD_HELLO, NULL);
	for (i = 0; i < 50 && !vfrt_done(&scpu_v, t); i++)
		vfrt_msleep(1);
	if (!vfrt_done(&scpu_v, t) || scpu_v.ring->job[t % VFRT_JOBS].ret != VFRT_SPD_ABI) {
		fprintf(stderr, LS_NAME ": one CPU presents (the second CPU did not answer)\n");
		vfrt_close(&scpu_v);		/* closing the lock files releases the ring and the lease */
		return 0;
	}
	vfrt_flock(scpu_v.ringfd, LOCK_UN);
	scpu_live = 1;
	return 1;
}

/* the last job done? (it reads its slot and writes the page) Waits up to wait_ms. */
static int scpu_idle(int wait_ms)
{
	int64_t end = ls_now_us() + (int64_t)wait_ms * 1000;
	uint32_t ret;

	if (!scpu_pending)
		return 1;
	while (!vfrt_done(&scpu_v, scpu_ticket)) {
		if (ls_now_us() >= end)
			return 0;
		usleep(200);
	}
	__sync_synchronize();
	ret = scpu_v.ring->job[scpu_ticket % VFRT_JOBS].ret;
	scpu_pending = 0;
	vfrt_flock(scpu_v.ringfd, LOCK_UN);
	if (ret != (PAGE_W / 2) * (PAGE_H / 2)) {
		fprintf(stderr, LS_NAME ": the second CPU refused a frame (%08x): this CPU presents from now on\n", ret);
		scpu_live = 0;
	}
	return 1;
}

static void upscale2(const uint16_t *s, int w, int h, uint16_t *d, int flip);

/* slot k to the panel: written back, then doubled by the second CPU (or here) */
static void present_slot(int k)
{
	uint32_t a[6] = { fbmem_phys + (uint32_t)((uint8_t *)slot[k] - fbmem), fbmem_phys,
			  (PAGE_W / 2) | (uint32_t)(PAGE_H / 2) << 16, PAGE_W * 2, scpu_flags, 0 };

	if (scpu_live && !scpu_idle(40)) {
		fprintf(stderr, LS_NAME ": the second CPU did not finish a frame in 40 ms: this CPU presents from now on\n");
		scpu_live = 0;		/* its ring lock stays held: nobody else queues behind a stuck job */
	}
#ifndef __mips__
	if (scpu == 2) {
		scpu_jobs++;
		vfrt_spd_present(a);
		return;
	}
#endif
	if (scpu_live && vfrt_flock(scpu_v.ringfd, LOCK_EX | LOCK_NB) == 0) {
		int64_t t0 = ls_now_us();

		scpu_ticket = vfrt_submit(&scpu_v, VFRT_SPD_PRESENT, a);
		scpu_pending = 1;
		scpu_jobs++;
		if (scpu_sync && scpu_idle(40)) {
			int64_t rt = ls_now_us() - t0;

			scpu_rt_sum += rt;
			scpu_rt_max = rt > scpu_rt_max ? rt : scpu_rt_max;
		}
		return;
	}
	scpu_cpu_frames++;
	upscale2(slot[k], PAGE_W / 2, PAGE_H / 2, page, 1);
	cacheflush(page, PAGE_W * PAGE_H * 2, DCACHE);
}
static const char *shot_dir = ".";
static int fbfd = -1, ttyfd = -1, pitch;	/* pitch in pixels */
static struct fb_var_screeninfo orig;
static int orig_valid, panel_w = 1280, panel_h = 720;
static uint16_t *fb, *paint, *composite;
/* `paint` is bottom-up (the framebuffer, or the composite copy) or, when the second CPU
 * presents, the top-down 640x360 slot it doubles from */
static int paint_topdown, paint_dirty;
static size_t fb_bytes;
static int fb_mapped, inited;
static volatile sig_atomic_t restored;
static char shot_name[128];
static int last_present_us;

/* Frame pacing (projector): a frame is shown on a refresh of the panel, at most every
 * pace_div-th one. The fb driver's FBIO_WAITFORVSYNC only times out; the display engine's own
 * registers have the frame toggle and the live scanline (found for luxmenu: VOUT+0x004 bit 19
 * flips at line 1, +0x008[27:16] is the line, +0x00c[27:16] the total; the panel runs at about
 * 63.85 Hz). Read-only mapping of that page through /dev/mem. */
#define VOUT_PHYS	0x18808000u
#define REFRESH_US	15661
static volatile uint32_t *vout;
static int pace_div;			/* 0 = unpaced (laptop, LUXSPD_PACE=0) */
static int pace_late_now;		/* LUXSPD_PACE=2: a frame that missed its refresh is shown at once */
static unsigned refresh_us = REFRESH_US;
static int64_t edge_us;			/* the refresh the last frame was presented on */
static int64_t work_start_us;		/* this frame's start (ls_bench_mark 0) */
static int work_est_us = 20000;		/* how long a frame takes from its start to the present call */
static int last_wait_us;

/*########################################################################################################################*
*-------------------------------------------------------Time, system-----------------------------------------------------*
*#########################################################################################################################*/
int64_t ls_now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

uint32_t ls_now_ms(void) { return (uint32_t)(ls_now_us() / 1000); }

void ls_sleep_us(int32_t us)
{
	if (us > 0)
		usleep((useconds_t)us);
}

int32_t ls_rss_kb(void)
{
	FILE *f = fopen("/proc/self/statm", "r");
	long size = 0, rss = 0;

	if (f) {
		if (fscanf(f, "%ld %ld", &size, &rss) != 2)
			rss = 0;
		fclose(f);
	}
	return (int32_t)(rss * (sysconf(_SC_PAGESIZE) / 1024));
}

int32_t ls_c_heap_kb(void)
{
#if defined(__GLIBC__)
	struct mallinfo2 mi = mallinfo2();

	return (int32_t)((mi.uordblks + mi.hblkhd) / 1024);
#else
	return -1;		/* musl has no mallinfo: see RSS */
#endif
}

int32_t ls_getenv_int(void *name, int32_t dflt)
{
	const char *s = getenv((const char *)name);

	return s && *s ? (int32_t)atoi(s) : dflt;
}

int32_t ls_getenv_buf(void *name, void *buf, int32_t cap)
{
	const char *s = getenv((const char *)name);
	int32_t n;

	if (!s)
		return -1;
	n = (int32_t)strlen(s);
	if (n > cap - 1)
		n = cap - 1;
	memcpy(buf, s, (size_t)n);
	((char *)buf)[n] = 0;
	return n;
}

void ls_urandom(void *buf, int32_t n)
{
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	ssize_t got = fd >= 0 ? read(fd, buf, (size_t)n) : -1;

	if (fd >= 0)
		close(fd);
	if (got != n) {			/* never on Linux; still something */
		uint32_t x = (uint32_t)ls_now_us() | 1;
		int i;

		for (i = 0; i < n; i++) {
			x ^= x << 13; x ^= x >> 17; x ^= x << 5;
			((uint8_t *)buf)[i] = (uint8_t)x;
		}
	}
}

/* QEMU instruction counting (tools/ls_icount.c) puts breakpoints on these: a frame is
 * frame -> (the game draws) -> drawn -> (the game updates) -> updated -> (present) -> presented */
__attribute__((noinline)) void ls_qmark_frame(void) { __asm__ __volatile__(""); }
__attribute__((noinline)) void ls_qmark_drawn(void) { __asm__ __volatile__(""); }
__attribute__((noinline)) void ls_qmark_updated(void) { __asm__ __volatile__(""); }
__attribute__((noinline)) void ls_qmark_presented(void) { __asm__ __volatile__(""); }

/* a new frame starts on the world target */
static void frame_target(void)
{
	if (!ui_split)
		return;
	if (scpu)
		hi = slot[slot_cur];
	ls_target = lo;
	ls_tw = lo_w;
	ls_th = lo_h;
	ls_tscale = ls_rscale;
	ls_ui_pending = 1;
}

/* s (w x h) doubled into d (2w x 2h; flip: s's first row becomes d's last two): whole 32-byte
 * lines of d are claimed, not read */
static void upscale2(const uint16_t *s, int w, int h, uint16_t *d, int flip)
{
	int x, y, k;

	for (y = 0; y < h; y++) {
		const uint32_t *r = (const uint32_t *)(const void *)(s + (size_t)(flip ? h - 1 - y : y) * w);
		uint32_t *d0 = (uint32_t *)(void *)(d + (size_t)y * 4 * w), *d1 = d0 + w;

		for (x = 0; x < w / 2; x += 4) {	/* 8 source pixels = one line of each output row */
			LS_PREFETCH(r + x + 16);
			LS_PREPARE_FOR_STORE(d0 + 2 * x);
			LS_PREPARE_FOR_STORE(d1 + 2 * x);
			for (k = 0; k < 4; k++) {
				uint32_t p = r[x + k], a = p & 0xFFFFu, b = p >> 16;

				d0[2 * (x + k)] = d1[2 * (x + k)] = a | a << 16;
				d0[2 * (x + k) + 1] = d1[2 * (x + k) + 1] = b | b << 16;
			}
		}
	}
}

/* rows y0..y1-1 of the world picture doubled into the UI target (by ls_gl_flush: band by band,
 * while each is still in the D-cache) */
static void lo_rows_hi(int y0, int y1)
{
	upscale2(lo + (size_t)y0 * lo_w, lo_w, y1 - y0, hi + (size_t)y0 * 4 * lo_w, 0);
}

void ls_target_hi(void)
{
	if (!ls_ui_pending)
		return;
	ls_gl_flush(lo_rows_hi);
	ls_ui_pending = 0;
	ls_target = hi;
	ls_tw = ls_fb_w;
	ls_th = ls_fb_h;
	ls_tscale = 1;
}

void ls_bench_mark(int32_t what)
{
	int64_t now = ls_now_us();

	if (what == 0) {
		work_start_us = now;
		frame_target();
	}
	ls_frame_mark(what, now);
	switch (what) {
	case 0: ls_qmark_frame(); break;
	case 1: ls_qmark_drawn(); break;
	case 2: ls_qmark_updated(); break;
	default: ls_qmark_presented();
	}
}

int32_t ls_last_present_us(void) { return last_present_us; }

/*########################################################################################################################*
*-----------------------------------------------------Framebuffer---------------------------------------------------------*
*#########################################################################################################################*/
void ls_display_restore(void)
{
	struct hcfb_scale unity = { (uint16_t)panel_w, (uint16_t)panel_h, (uint16_t)panel_w, (uint16_t)panel_h };

	if (restored || !inited)
		return;
	restored = 1;
	if (scpu == 1) {		/* a frame still being doubled writes into what is cleared below */
		scpu_idle(100);
		vfrt_close(&scpu_v);	/* the ring and the lease */
		scpu_live = 0;
	}
	if (fb && fb_mapped) {
		memset(fb, 0, fb_bytes);
		cacheflush(fb, (int)fb_bytes, DCACHE);
		munmap(fb, fb_bytes);
		fb = NULL;
	}
	if (fbfd >= 0) {
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);	/* device-wide flag: other tools expect uncached */
		ioctl(fbfd, HCFBIOSET_SCALE, &unity);
		if (orig_valid) {
			orig.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
			ioctl(fbfd, FBIOPUT_VSCREENINFO, &orig);	/* fbcon redraws on the mode change */
		}
		close(fbfd);
		fbfd = -1;
	}
	if (ttyfd >= 0) {
		ioctl(ttyfd, KDSETMODE, KD_TEXT);
		close(ttyfd);
		ttyfd = -1;
	}
}

void ls_shutdown(void)
{
	if (scpu)
		fprintf(stderr, LS_NAME ": frames doubled into the panel's page: %u by the second CPU, %u here\n", scpu_jobs, scpu_cpu_frames);
	if (scpu_sync && scpu_jobs)
		fprintf(stderr, LS_NAME ": second CPU round trip per frame (LUXSPD_SCPU_SYNC): mean %lld us, worst %lld us\n",
			(long long)(scpu_rt_sum / scpu_jobs), (long long)scpu_rt_max);
	free(composite);
	composite = NULL;
	ls_audio_shutdown();
	ls_input_close();
	ls_display_restore();
}

void ls_exit(int32_t code)
{
	fflush(stdout);
	fflush(stderr);
	ls_shutdown();
	_exit(code);		/* no atexit handlers of the Java runtime: everything is saved already */
}

static void on_signal(int sig)
{
	if (sig == SIGTERM || sig == SIGHUP) {	/* polite: leave through the game (saves) */
		static int asked;

		if (!asked++) {
			ls_push_event(LS_EV_QUIT, 0, 0, 0);
			return;
		}
	}
	ls_input_close();		/* terminal back to cooked mode */
	ls_display_restore();
	signal(sig, SIG_DFL);
	raise(sig);
}

/* LUXSPD_CONSOLE_TEXT=1: only put tty1 back into text mode and leave. The launcher runs this
 * when the game was killed (out of memory, SIGKILL) and could not do it itself. */
__attribute__((constructor)) static void console_text_only(void)
{
	int fd;

	if (!getenv("LUXSPD_CONSOLE_TEXT"))
		return;
	fd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		ioctl(fd, KDSETMODE, KD_TEXT);
		close(fd);
	}
	_exit(0);
}

/* A crash (or abort) must not leave tty1 in graphics mode: the kernel refuses every switch away
 * from a console in KD_GRAPHICS + VT_AUTO, so the menu could not come back in front. Only
 * ioctl() here; the signal is then delivered again
 * with its default action, so the exit status and a core dump are as without this handler. */
static void on_fatal(int sig)
{
	struct hcfb_scale unity = { (uint16_t)panel_w, (uint16_t)panel_h, (uint16_t)panel_w, (uint16_t)panel_h };

	if (!restored) {
		restored = 1;
		if (ttyfd >= 0)
			ioctl(ttyfd, KDSETMODE, KD_TEXT);
		if (fbfd >= 0) {
			ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);
			ioctl(fbfd, HCFBIOSET_SCALE, &unity);
			if (orig_valid) {
				orig.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
				ioctl(fbfd, FBIOPUT_VSCREENINFO, &orig);
			}
		}
	}
	signal(sig, SIG_DFL);
	raise(sig);
}

/* scpu == 1: the panel's 1280x720 with the scaler off, and the whole memory mapped (the slots
 * follow the page); -2 when that memory is not the window the second CPU may write */
static int projector_mode(void)
{
	struct fb_var_screeninfo var = orig;
	struct fb_fix_screeninfo fix;
	struct hcfb_scale scale;
	int w = scpu == 1 ? PAGE_W : ls_fb_w, h = scpu == 1 ? PAGE_H : ls_fb_h;

	var.xres = var.xres_virtual = (uint32_t)w;
	var.yres = var.yres_virtual = (uint32_t)h;
	var.xoffset = var.yoffset = 0;
	var.bits_per_pixel = 16;		/* RGB565: what luxdoom, luxcube and luxcast-rx set */
	var.green.length = 6;
	var.transp.length = 0;
	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	scale = (struct hcfb_scale){ (uint16_t)w, (uint16_t)h, (uint16_t)panel_w, (uint16_t)panel_h };
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &var) || ioctl(fbfd, HCFBIOSET_SCALE, &scale) ||
	    ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) || fix.line_length < (uint32_t)w * 2) {
		fprintf(stderr, LS_NAME ": cannot switch the framebuffer to %dx%d RGB565: %s\n", w, h, strerror(errno));
		return -1;
	}
	if (scpu == 1 && (panel_w != PAGE_W || panel_h != PAGE_H || fix.line_length != PAGE_W * 2 ||
			  fix.smem_start != VFRT_SPD_FB || fix.smem_len > VFRT_SPD_FB_SIZE ||
			  fix.smem_len < (uint32_t)(PAGE_W * PAGE_H * 2) + 2 * SLOT_BYTES)) {
		fprintf(stderr, LS_NAME ": framebuffer memory 0x%08lx + %u is not the second CPU's window: one CPU presents\n",
			(unsigned long)fix.smem_start, fix.smem_len);
		return -2;
	}
	pitch = (int)fix.line_length / 2;
	fb_bytes = scpu == 1 ? (size_t)fix.smem_len : (size_t)fix.line_length * (size_t)h;
	fbmem_phys = (uint32_t)fix.smem_start;
	/* uncached framebuffer writes manage ~45 MB/s here; cached + one write-back per frame is
	 * several times faster */
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fb = mmap(NULL, fb_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	if (fb == MAP_FAILED) {
		fb = NULL;
		fprintf(stderr, LS_NAME ": mmap /dev/fb0: %s\n", strerror(errno));
		return -1;
	}
	fb_mapped = 1;
	return 0;
}

static int open_projector(void)
{
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &orig)) {
		fprintf(stderr, LS_NAME ": /dev/fb0: %s\n", strerror(errno));
		return -1;
	}
	orig_valid = 1;
	panel_w = (int)orig.xres;
	panel_h = (int)orig.yres;
	ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
	if (ttyfd >= 0)
		ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);	/* the text console stops drawing */
	if (scpu == 1) {
		int r = projector_mode();

		if (r != -2)
			return r;
		vfrt_close(&scpu_v);		/* back to the 640x360 picture and the scaler */
		scpu = scpu_live = 0;
	}
	return projector_mode();
}

/* the picture's path to the panel, printed once at start */
static void log_layout(void)
{
	if (scpu)
		fprintf(stderr, LS_NAME ": game %dx%d, world drawn at %dx%d, UI at %dx%d RGB565 -> doubled into the panel's %dx%d by %s\n",
			ls_game_w, ls_game_h, lo_w, lo_h, ls_fb_w, ls_fb_h, PAGE_W, PAGE_H,
			scpu == 2 ? "this CPU running the second CPU's kernel (emulated)" : "the second CPU");
	else if (ui_split)
		fprintf(stderr, LS_NAME ": game %dx%d, world drawn at %dx%d, UI at %dx%d RGB565 -> %s %dx%d\n", ls_game_w, ls_game_h,
			lo_w, lo_h, ls_fb_w, ls_fb_h, ls_standin ? "stand-in (memory/PNG), would scale to" : "hardware scaler ->", panel_w, panel_h);
	else
		fprintf(stderr, LS_NAME ": game %dx%d, drawn at %dx%d RGB565 -> %s %dx%d\n", ls_game_w, ls_game_h, ls_fb_w, ls_fb_h,
			ls_standin ? "stand-in (memory/PNG), would scale to" : "hardware scaler ->", panel_w, panel_h);
}

/* Frame pacing by the panel's refresh (projector only): refreshes per frame from the frame rate
 * asked for (LUXSPD_FPS, default 30: every second refresh, about 32 fps on this panel);
 * LUXSPD_PACE=0: the loop's own timer instead, 1: a late frame waits for the next refresh,
 * 2 (default): it is shown at once. Measured on the device (fight, same script): 1 = 26.7 fps,
 * p95 55.6 ms; 2 = 28.2 fps, p95 48.3 ms; still and walking stay at a steady 31.5 ms with both.
 * Without the display engine's registers (/dev/mem) the loop's own timer stays in charge. */
static void pace_setup(void)
{
	const char *s = getenv("LUXSPD_PACE") ? getenv("LUXSPD_PACE") : "2";
	int fps, memfd;

	if (!atoi(s))
		return;
	fps = getenv("LUXSPD_FPS") ? atoi(getenv("LUXSPD_FPS")) : 30;
	memfd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
	if (memfd >= 0) {
		vout = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, memfd, VOUT_PHYS);
		close(memfd);
		if ((void *)vout == MAP_FAILED)
			vout = NULL;
	}
	if (vout) {
		pace_div = fps >= 48 ? 1 : fps >= 26 ? 2 : fps >= 18 ? 3 : 4;
		pace_late_now = atoi(s) == 2;
		fprintf(stderr, LS_NAME ": frames paced by the panel's refresh, one every %d (%d.%d fps)%s\n", pace_div,
			1000000 / (REFRESH_US * pace_div), 10000000 / (REFRESH_US * pace_div) % 10,
			pace_late_now ? ", a late frame at once" : "");
	}
}

int32_t ls_init(void)
{
	const char *s = getenv("LUXSPD_FB"), *shots = getenv("LUXSPD_SHOTS");
	int w, h;

	if (inited)
		return 0;
	if (s && sscanf(s, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 180 && w <= 1280 && h <= 720) {
		ls_game_w = w & ~3;
		ls_game_h = h & ~1;
	}
	if ((s = getenv("LUXSPD_SCALE")) && (atoi(s) == 1 || atoi(s) == 2))
		ls_rscale = atoi(s);
	lo_w = ls_game_w / ls_rscale;
	lo_h = ls_game_h / ls_rscale;
	ui_split = ls_rscale == 2 && !(lo_w & 7) && (!(s = getenv("LUXSPD_UI")) || atoi(s));
	ls_fb_w = ui_split ? ls_game_w : lo_w;
	ls_fb_h = ui_split ? ls_game_h : lo_h;
	ls_standin = !LS_PROJECTOR || (shots && *shots);
	if (shots && *shots)
		shot_dir = shots;
	inited = 1;
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGQUIT, on_signal);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGSEGV, on_fatal);
	signal(SIGBUS, on_fatal);
	signal(SIGILL, on_fatal);
	signal(SIGFPE, on_fatal);
	signal(SIGABRT, on_fatal);

	if (ui_split && ls_fb_w * 2 == PAGE_W && ls_fb_h * 2 == PAGE_H &&
	    (!(s = getenv("LUXSPD_SCPU")) || strcmp(s, "0"))) {
		if (s && !strcmp(s, "emu"))
			scpu = LS_PROJECTOR ? 0 : 2;
		else if (!ls_standin)
			scpu = scpu_start();
		if (getenv("LUXSPD_SCPU_FLAGS"))
			scpu_flags = (uint32_t)strtoul(getenv("LUXSPD_SCPU_FLAGS"), NULL, 0);
		scpu_sync = getenv("LUXSPD_SCPU_SYNC") && atoi(getenv("LUXSPD_SCPU_SYNC"));
	}
	if (posix_memalign((void **)&lo, 32, (size_t)lo_w * lo_h * 2))
		return -1;
	memset(lo, 0, (size_t)lo_w * lo_h * 2);
	if (!ls_standin && open_projector()) {
		ls_display_restore();
		return -1;
	}
#ifndef __mips__
	if (scpu == 2) {
		fb = (uint16_t *)(void *)vfrt_spd_test_area;
		fb_bytes = sizeof(vfrt_spd_test_area);
		fbmem_phys = VFRT_SPD_FB;
	}
#endif
	if (ls_standin && !scpu) {
		pitch = ls_fb_w;
		fb_bytes = (size_t)ls_fb_w * ls_fb_h * 2;
		fb = calloc(1, fb_bytes);
		if (!fb)
			return -1;
	}
	if (scpu) {			/* the page, then the two slots; the panel draws into a slot */
		fbmem = (uint8_t *)fb;
		page = fb;
		slot[0] = (uint16_t *)(void *)(fbmem + (size_t)PAGE_W * PAGE_H * 2);
		slot[1] = slot[0] + SLOT_BYTES / 2;
		hi = slot[0];
		pitch = ls_fb_w;
		paint = hi;
		paint_topdown = 1;
	} else {
		if (ui_split && posix_memalign((void **)&hi, 32, (size_t)ls_fb_w * ls_fb_h * 2))
			return -1;
		composite = calloc(1, fb_bytes);
		if (!composite) {
			ls_display_restore();
			return -1;
		}
		paint = fb;
	}
	ls_target = lo;
	ls_tw = lo_w;
	ls_th = lo_h;
	ls_tscale = ls_rscale;
	ls_ui_pending = ui_split;
	memset(fb, 0, fb_bytes);
	cacheflush(fb, (int)fb_bytes, DCACHE);
	log_layout();
	if (!ls_standin)
		pace_setup();
	ls_input_init();
	return 0;
}

/* the scale text is made for (LuxPlatformSupport.getFont): the UI's */
int32_t ls_render_scale(void) { return ui_split ? 1 : ls_rscale; }
int32_t ls_width(void) { return ls_game_w; }
int32_t ls_height(void) { return ls_game_h; }

/*########################################################################################################################*
*--------------------------------------------------Drawing into the fb----------------------------------------------------*
*#########################################################################################################################*/

static inline uint16_t *paint_row(int y) { return paint + (size_t)(paint_topdown ? y : ls_fb_h - 1 - y) * pitch; }

static inline void put_px(int x, int y, uint16_t c)
{
	if (x < 0 || y < 0 || x >= ls_fb_w || y >= ls_fb_h)
		return;
	paint_row(y)[x] = c;
	paint_dirty = 1;
}

void ls_fb_fill(int x0, int y0, int w, int h, uint16_t c)
{
	int x1 = x0 + w > ls_fb_w ? ls_fb_w : x0 + w, y1 = y0 + h > ls_fb_h ? ls_fb_h : y0 + h, x, y;

	x0 = x0 < 0 ? 0 : x0;
	y0 = y0 < 0 ? 0 : y0;
	if (x0 >= x1 || y0 >= y1)
		return;
	paint_dirty = 1;
	for (y = y0; y < y1; y++) {
		uint16_t *row = paint_row(y);

		for (x = x0; x < x1; x++)
			row[x] = c;
	}
}

/* darken a rectangle of the presented picture to a quarter (the key legend over every frame for
 * 4 s after a mode change: two pixels per word) */
void ls_fb_dim(int x0, int y0, int w, int h)
{
	int x, y, xs = x0 < 0 ? 0 : x0, xe = x0 + w < ls_fb_w ? x0 + w : ls_fb_w;

	paint_dirty = 1;
	for (y = y0 < 0 ? 0 : y0; y < y0 + h && y < ls_fb_h; y++) {
		uint16_t *row = paint_row(y);

		x = xs;
		if ((x & 1) && x < xe) {
			row[x] = (uint16_t)((row[x] >> 2) & 0x39E7);
			x++;
		}
		if (!((uintptr_t)row & 3))
			for (; x + 1 < xe; x += 2) {
				uint32_t *p = (uint32_t *)(void *)(row + x);

				*p = (*p >> 2) & 0x39E739E7u;
			}
		for (; x < xe; x++)
			row[x] = (uint16_t)((row[x] >> 2) & 0x39E7);
	}
}

/* the 5x7 font, scaled 2x when the picture is large (640x360: the scaler doubles again) */
static int font_scale(void) { return ls_fb_h >= 300 ? 2 : 1; }

void ls_fb_text(int x, int y, const char *t, uint16_t c)
{
	int s = font_scale();

	for (; *t; t++, x += LC_ADVANCE * s) {
		const uint8_t *g = lc_glyph(*t);
		int r, b;

		if (!g)
			continue;
		for (r = 0; r < LC_GLYPH_H; r++)
			for (b = 0; b < LC_GLYPH_W; b++)
				if (g[r] & (0x10 >> b)) {
					if (s == 1)
						put_px(x + b, y + r, c);
					else
						ls_fb_fill(x + b * s, y + r * s, s, s, c);
				}
	}
}

int ls_fb_text_w(const char *t)
{
	return t[0] ? ((int)strlen(t) * LC_ADVANCE - 1) * font_scale() : 0;
}

/*########################################################################################################################*
*--------------------------------------------------------Present----------------------------------------------------------*
*#########################################################################################################################*/
static void write_shot(void);

void ls_display_flush(void)
{
	if (scpu) {			/* the system panel drew into the slot shown last: show it again */
		if (paint_dirty) {
			cacheflush(paint, (int)SLOT_BYTES, DCACHE);
			present_slot(paint == slot[0] ? 0 : 1);
			paint_dirty = 0;
		}
		return;
	}
	cacheflush(fb, (int)fb_bytes, DCACHE);
	if (shot_name[0])
		write_shot();
}

/* back buffer -> framebuffer (bottom-up), the legend over it, write-back */
static inline unsigned vout_line(void) { return (vout[0x008 / 4] >> 16) & 0xfffu; }
static inline int vout_frame(void) { return (int)(vout[0x004 / 4] >> 19) & 1; }

/* Waits for the first refresh that starts at or after `earliest` and returns its time. Sleeps up
 * to about 1 ms before line 1 (the scanline says how far that is), then watches the toggle. */
static int64_t wait_refresh(int64_t earliest)
{
	unsigned vtotal = (vout[0x00c / 4] >> 16) & 0xfffu;
	int64_t now = ls_now_us(), give_up = now + 4 * (int64_t)REFRESH_US + (earliest > now ? earliest - now : 0);
	int bit;

	if (vtotal < 500 || vtotal > 2500)
		vtotal = 760;
	if (earliest - now > 1500)
		usleep((useconds_t)(earliest - now - 1000));
	for (;;) {
		unsigned line = vout_line(), rem;
		uint32_t rem_us;

		now = ls_now_us();
		if (now > give_up)
			return now;		/* the engine is not scanning: never hang the game */
		rem = line >= 1 && line < vtotal ? vtotal - line + 1 : 1;
		rem_us = (uint32_t)((uint64_t)rem * refresh_us / vtotal);
		if (now + rem_us < earliest) {	/* that refresh is still too early: skip it */
			usleep(rem_us + 300);
			continue;
		}
		if (rem_us > 1400) {
			usleep(rem_us - 1000);
			continue;
		}
		break;
	}
	bit = vout_frame();
	while (vout_frame() == bit && ls_now_us() < give_up)
		;
	now = ls_now_us();
	{
		unsigned line = vout_line();

		if (line >= 1 && line < vtotal / 2)	/* how long ago line 1 was */
			now -= (int64_t)(line - 1) * refresh_us / vtotal;
	}
	return now;
}

/* When the next refresh starts (now, when the engine is not scanning) */
static int64_t next_refresh(int64_t now)
{
	unsigned vtotal = (vout[0x00c / 4] >> 16) & 0xfffu, line = vout_line();

	if (vtotal < 500 || vtotal > 2500 || line < 1 || line >= vtotal)
		return now;
	return now + (int64_t)(vtotal - line + 1) * refresh_us / vtotal;
}

/* How long the game loop may sleep before it starts the next frame so that the frame is ready
 * about 3 ms before its refresh (ms; 0 when unpaced: the loop then uses its own frame budget).
 * Sleeping here rather than waiting in ls_present keeps the input that a frame shows fresh. */
int32_t ls_idle_ms(void)
{
	int64_t left;

	if (!pace_div || !edge_us)
		return 0;
	left = edge_us + (int64_t)pace_div * refresh_us - work_est_us - 3000 - ls_now_us();
	return left > 1000 ? (int32_t)(left / 1000) : 1;
}

int32_t ls_present(void)
{
	int64_t t0;
	int y, legend = ls_legend_visible();

	ls_target_hi();			/* a frame without UI draws: its world picture doubled */
	t0 = ls_now_us();
	if (scpu) {			/* the legend into the slot, which is then written back */
		paint = ls_target;
		if (legend)
			ls_legend_draw();
		cacheflush(ls_target, (int)SLOT_BYTES, DCACHE);
	}

	last_wait_us = 0;
	if (pace_div && vout) {
		int work = (int)(t0 - work_start_us);

		/* a slow-falling maximum: one long frame makes the next ones start earlier */
		if (work > 0 && work < 500000)
			work_est_us = work > work_est_us ? work : work_est_us - (work_est_us - work) / 16;
		/* the next slot, or any later refresh when this frame took longer than its slot. With
		 * LUXSPD_PACE=2 a frame that missed its slot does not wait up to one more refresh: it is
		 * copied at once (the refresh being scanned may show it torn at the beam), and the next
		 * slot counts from the refresh that shows it whole */
		int64_t slot = edge_us ? edge_us + (int64_t)pace_div * refresh_us - refresh_us / 2 : t0;

		if (pace_late_now && edge_us && t0 > slot + refresh_us / 2)
			edge_us = next_refresh(t0);
		else
			edge_us = wait_refresh(slot);
		last_wait_us = (int)(ls_now_us() - t0);
	}
	if (scpu) {			/* right after the refresh started: the job stays ahead of the scan */
		present_slot(slot_cur);
		paint_dirty = 0;
		slot_cur ^= 1;
		if (shot_name[0])
			write_shot();
		last_present_us = (int)(ls_now_us() - t0) - last_wait_us;
		ls_frame_waited(last_wait_us);
		return 0;
	}
	paint = legend ? composite : fb;

	/* in the order the panel scans the framebuffer (it is mounted upside down, so that is our
	 * last row first): the copy stays ahead of the scan and no frame is shown torn */
	for (y = ls_fb_h - 1; y >= 0; y--) {
		const uint16_t *s = ls_target + (size_t)y * ls_tw;	/* ls_tw == ls_fb_w here */
		uint16_t *d = paint + (size_t)(ls_fb_h - 1 - y) * pitch;

		if (y > 0)
			LS_PREFETCH(s - ls_fb_w);
		memcpy(d, s, (size_t)ls_fb_w * 2);
	}
	if (legend) {
		ls_legend_draw();
		memcpy(fb, paint, fb_bytes);
		paint = fb;
	}
	ls_display_flush();
	last_present_us = (int)(ls_now_us() - t0) - last_wait_us;
	ls_frame_waited(last_wait_us);
	return 0;
}

/*########################################################################################################################*
*--------------------------------------------------------Screenshots------------------------------------------------------*
*#########################################################################################################################*/
void ls_shot(void *name)
{
	snprintf(shot_name, sizeof(shot_name), "%s", (const char *)name);
}

static uint32_t crc_table[256];

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
	size_t i;

	if (!crc_table[1]) {
		uint32_t k, b;

		for (k = 0; k < 256; k++) {
			uint32_t v = k;

			for (b = 0; b < 8; b++)
				v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
			crc_table[k] = v;
		}
	}
	for (i = 0; i < n; i++)
		c = crc_table[(c ^ p[i]) & 255] ^ (c >> 8);
	return c;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
	uint8_t h[8];
	uint32_t c;

	be32(h, len);
	memcpy(h + 4, type, 4);
	fwrite(h, 1, 8, f);
	if (len)
		fwrite(data, 1, len, f);
	c = crc(0xFFFFFFFFu, (const uint8_t *)type, 4);
	c = crc(c, data, len) ^ 0xFFFFFFFFu;
	be32(h, c);
	fwrite(h, 1, 4, f);
}

/* an uncompressed PNG (deflate "stored" blocks): what the panel shows, top-down */
static void write_shot(void)
{
	char path[600];
	/* the picture shown: the framebuffer, or the second CPU's page (bottom-up both) */
	const uint16_t *img = scpu ? page : fb;
	int iw = scpu ? PAGE_W : ls_fb_w, ih = scpu ? PAGE_H : ls_fb_h, ip = scpu ? PAGE_W : pitch;
	size_t row = (size_t)iw * 3 + 1, raw_n = row * ih, z_n, o = 0, done = 0;
	uint8_t *raw, *z, ihdr[13];
	uint32_t a = 1, b = 0;
	FILE *f;
	int x, y;

	snprintf(path, sizeof(path), "%s/%s.png", shot_dir, shot_name);
	shot_name[0] = 0;
	raw = malloc(raw_n);
	z_n = raw_n + 6 + (raw_n / 65535 + 1) * 5;
	z = malloc(z_n);
	f = fopen(path, "wb");
	if (!raw || !z || !f) {
		fprintf(stderr, LS_NAME ": cannot write %s\n", path);
		free(raw); free(z);
		if (f)
			fclose(f);
		return;
	}
	for (y = 0; y < ih; y++) {
		const uint16_t *s = img + (size_t)(ih - 1 - y) * ip;
		uint8_t *d = raw + row * y;

		*d++ = 0;
		for (x = 0; x < iw; x++) {
			unsigned c = s[x], r = c >> 11, g = (c >> 5) & 63, bl = c & 31;

			*d++ = (uint8_t)(r << 3 | r >> 2);
			*d++ = (uint8_t)(g << 2 | g >> 4);
			*d++ = (uint8_t)(bl << 3 | bl >> 2);
		}
	}
	z[o++] = 0x78; z[o++] = 0x01;
	while (done < raw_n) {
		size_t n = raw_n - done > 65535 ? 65535 : raw_n - done, i;

		z[o++] = done + n == raw_n;
		z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8);
		z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
		memcpy(z + o, raw + done, n);
		for (i = 0; i < n; i++) {
			a = (a + raw[done + i]) % 65521;
			b = (b + a) % 65521;
		}
		o += n;
		done += n;
	}
	be32(z + o, b << 16 | a);
	o += 4;
	fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
	be32(ihdr, (uint32_t)iw);
	be32(ihdr + 4, (uint32_t)ih);
	ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
	chunk(f, "IHDR", ihdr, 13);
	chunk(f, "IDAT", z, (uint32_t)o);
	chunk(f, "IEND", NULL, 0);
	fclose(f);
	free(raw);
	free(z);
	fprintf(stderr, LS_NAME ": screenshot %s\n", path);
}

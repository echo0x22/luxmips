/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxRetro: lightweight native libretro runner for VF320 / HiChip D3100.
 *
 * Loads standard *_libretro.so cores via dlopen(), scales directly through the
 * D3100 hardware framebuffer scaler (RGB565 + HCFBIOSET_SCALE + row flip),
 * streams audio through vf-play with exact core sample rate, reads DualSense,
 * generic gamepads, IR remote and USB keyboards, provides an in-game Quick Menu
 * (Save/Load 4 slots, Aspect, Audio, Restart, Save & Exit), and writes SRAM and
 * resume states atomically.
 *
 * Usage:
 *   luxretro CORE.so ROM [--save-dir DIR] [--system-dir DIR]
 *            [--aspect auto|4:3|fill] [--audio 0|1] [--fresh]
 *            [--headless] [--bench N]
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "libretro.h"
#include "font8x8.h"
#define LUXMENU_GAME_INPUT
#include "../luxmenu/gamepad_focus.h"
#include "../luxpadmap.h"
#include "../luxgame.h"	/* hcfb scaler ioctls, cacheflush() */

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------------------------------------------------------------- core ABI */
struct core_api {
	void *dl;
	void (*init)(void);
	void (*deinit)(void);
	unsigned (*api_version)(void);
	void (*get_system_info)(struct retro_system_info *);
	void (*get_system_av_info)(struct retro_system_av_info *);
	void (*set_controller_port_device)(unsigned, unsigned);
	void (*reset)(void);
	void (*run)(void);
	size_t (*serialize_size)(void);
	bool (*serialize)(void *, size_t);
	bool (*unserialize)(const void *, size_t);
	bool (*load_game)(const struct retro_game_info *);
	void (*unload_game)(void);
	void *(*get_memory_data)(unsigned);
	size_t (*get_memory_size)(unsigned);
	void (*set_environment)(retro_environment_t);
	void (*set_video_refresh)(retro_video_refresh_t);
	void (*set_audio_sample)(retro_audio_sample_t);
	void (*set_audio_sample_batch)(retro_audio_sample_batch_t);
	void (*set_input_poll)(retro_input_poll_t);
	void (*set_input_state)(retro_input_state_t);
};

static struct core_api C;
static struct retro_system_info sys_info;
static struct retro_system_av_info av_info;
static volatile sig_atomic_t stop_req;

/* ---------------------------------------------------------------- options */
enum { ASP_AUTO = 0, ASP_43 = 1, ASP_FILL = 2 };
static int opt_aspect = ASP_AUTO;
static int opt_audio = 1;
static int opt_fresh = 0;
static int opt_headless = 0;
static int opt_bench = 0;
static char sys_dir[512] = "/var/lib/luxmips/bios";
static char save_dir[512] = "/var/lib/luxmips/saves/retro";
static char game_title[128] = "Game";

/* Core option table captured from SET_CORE_OPTIONS* / SET_VARIABLES */
struct copt { char key[96]; char val[96]; };
static struct copt copts[128];
static int n_copts;

/* ---------------------------------------------------------------- video */
#define MAX_W 1024
#define MAX_H 640
static unsigned pixel_format = RETRO_PIXEL_FORMAT_0RGB1555;
/* the Quick Menu's background (read back from the framebuffer when the menu opens), and a
 * staging copy for a frame the core drew into the framebuffer for another size */
static uint16_t frame_buf[MAX_W * MAX_H];
static uint16_t menu_buf[MAX_W * MAX_H];
static unsigned last_w = 256, last_h = 224;
static unsigned frames_drawn;

static int fbfd = -1, ttyfd = -1, oldkd = KD_TEXT;
static uint16_t *fb_map;
static size_t fb_size;
static unsigned fb_stride, fb_mode_w, fb_mode_h;
static int fb_mode_asp = -1;
static struct fb_var_screeninfo fb_orig;
/* GET_CURRENT_SOFTWARE_FRAMEBUFFER: the bottom row of the direct_w x direct_h picture the core
 * was given to draw into, NULL for none */
static uint16_t *fb_direct;
static unsigned direct_w, direct_h;

/* ---------------------------------------------------------------- audio */
static int audio_fd = -1;
static pid_t audio_pid = -1;
static int audio_rate = 44100;

/* ---------------------------------------------------------------- input */
#define MAX_IN 24
static int in_fds[MAX_IN], n_in;
static struct luxmenu_pad_focus pad_focus[MAX_IN];
static int is_pad[MAX_IN], is_kbd[MAX_IN];
static int pad_codes[MAX_IN][12];
static int pad_axes[MAX_IN][4];
static int abs_val[MAX_IN][ABS_CNT], abs_min[MAX_IN][ABS_CNT], abs_max[MAX_IN][ABS_CNT];
static uint16_t dev_btns[MAX_IN], dev_hat[MAX_IN][2], dev_stick[MAX_IN][2];

/* Menu / hold tracking */
static int menu_open;
static int menu_sel;
static int menu_slot;
static char menu_msg[48];
static uint64_t menu_msg_until;
static uint64_t hold_menu_t0, hold_back_t0;
/* Quick Menu keys pressed since the last input poll, EDGE_* bits */
enum { EDGE_UP = 1, EDGE_DOWN = 2, EDGE_LEFT = 4, EDGE_RIGHT = 8, EDGE_OK = 16, EDGE_BACK = 32, EDGE_TOGGLE = 64 };
static int menu_key_edge;
static uint64_t start_tap_until; /* a remote's tap: the button stays pressed until this time */
static int start_tap_dev, start_tap_bit = RETRO_DEVICE_ID_JOYPAD_START;

static uint64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

static void on_sig(int s) { (void)s; stop_req = 1; }

static void mkdir_p(const char *path)
{
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (char *p = tmp + 1; *p; p++) {
		if (*p == '/') {
			*p = 0;
			mkdir(tmp, 0755);
			*p = '/';
		}
	}
	mkdir(tmp, 0755);
}

/* Replace path with data so that a crash never leaves a half-written save: write path.tmp,
 * fsync it, keep the previous file as path.bak, rename into place. 0 = written; on failure the
 * previous save stays where it was. */
static int atomic_write_file(const char *path, const void *data, size_t len)
{
	char tmp[560], bak[560];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	snprintf(bak, sizeof(bak), "%s.bak", path);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return -1;
	const uint8_t *p = data;
	size_t left = len;
	while (left) {
		ssize_t w = write(fd, p, left);
		if (w < 0) {
			if (errno == EINTR) continue;
			close(fd);
			unlink(tmp);
			return -1;
		}
		p += w;
		left -= (size_t)w;
	}
	if (fsync(fd) < 0) { /* not safely written: keep the previous save */
		close(fd);
		unlink(tmp);
		return -1;
	}
	close(fd);
	int had_old = access(path, F_OK) == 0 && rename(path, bak) == 0;
	if (rename(tmp, path) < 0) {
		unlink(tmp);
		if (had_old)
			rename(bak, path); /* put the previous save back */
		return -1;
	}
	return 0;
}

/* the whole file in a malloc()ed buffer (the caller frees it); NULL if missing, empty, over
 * 64 MiB or not read completely */
static void *read_whole_file(const char *path, size_t *out_len)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return NULL;
	struct stat st;
	if (fstat(fd, &st) < 0 || st.st_size <= 0 || st.st_size > 64 * 1024 * 1024) {
		close(fd);
		return NULL;
	}
	size_t sz = (size_t)st.st_size;
	uint8_t *buf = malloc(sz);
	if (!buf) { close(fd); return NULL; }
	size_t got = 0;
	while (got < sz) {
		ssize_t r = read(fd, buf + got, sz - got);
		if (r < 0) { if (errno == EINTR) continue; free(buf); close(fd); return NULL; }
		if (!r) break;
		got += (size_t)r;
	}
	close(fd);
	if (got != sz) { free(buf); return NULL; }
	*out_len = sz;
	return buf;
}

/* ---------------------------------------------------------------- audio */
static void audio_close(void)
{
	if (audio_fd >= 0) {
		close(audio_fd);
		audio_fd = -1;
	}
	if (audio_pid > 0) {
		int st;
		if (waitpid(audio_pid, &st, WNOHANG) == 0) {
			kill(audio_pid, SIGTERM);
			usleep(30000);
			if (waitpid(audio_pid, &st, WNOHANG) == 0) {
				kill(audio_pid, SIGKILL);
				waitpid(audio_pid, &st, 0);
			}
		}
		audio_pid = -1;
	}
}

/* The pipe to vf-play is the sound's lag. vf-play plays whatever the pipe holds but starts late
 * (it waits up to 2 s for a PCM that a menu click still holds), so the pipe fills up at the start
 * and then stays about that full. A pipe holds 16 writes of up to a page by default: 16 frames of
 * sound, 267 ms. Eight frames (133 ms) still ride out a stall of eight frames on top of the 60 ms
 * vf-play keeps in hand. LUXRETRO_PIPE_FRAMES: another depth, 0 = the default pipe. */
static void audio_pipe_depth(int fd, uint32_t rate)
{
	const char *e = getenv("LUXRETRO_PIPE_FRAMES");
	long frames = e ? atol(e) : 8, page = sysconf(_SC_PAGESIZE);
	if (frames <= 0 || page <= 0) return;
	long per_write = ((long)rate * 4 / 50 + page - 1) / page;	/* pages one frame's write takes, at 50 fps or more */
	long want = frames * per_write * page, have = fcntl(fd, F_GETPIPE_SZ);
	if (have > 0 && want < have)
		fcntl(fd, F_SETPIPE_SZ, (int)want);	/* the kernel rounds up to a power of two pages */
}

/* vf-play gets a WAV stream (header with the core's own sample rate, sizes "unknown") rather
 * than raw PCM, so no resampling happens here. The pipe is non-blocking: when vf-play falls
 * behind, cb_audio_batch() drops samples instead of slowing the emulation down. */
static void audio_open(void)
{
	audio_close();
	if (!opt_audio || opt_headless || opt_bench) return;
	if (access("/usr/local/bin/vf-play", X_OK) != 0) return;
	int pfd[2];
	if (pipe(pfd) < 0) return;
	pid_t pid = fork();
	if (pid < 0) { close(pfd[0]); close(pfd[1]); return; }
	if (!pid) {
		close(pfd[1]);
		dup2(pfd[0], STDIN_FILENO);
		close(pfd[0]);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) { dup2(devnull, STDOUT_FILENO); dup2(devnull, STDERR_FILENO); close(devnull); }
		execl("/usr/local/bin/vf-play", "vf-play", "-", (char *)NULL);
		_exit(127);
	}
	close(pfd[0]);
	audio_pid = pid;
	audio_fd = pfd[1];
	uint32_t sr = (uint32_t)(audio_rate > 8000 && audio_rate <= 96000 ? audio_rate : 44100);
	uint32_t br = sr * 4u;
	uint8_t wav[44] = {
		'R','I','F','F', 0xff,0xff,0xff,0x7f, 'W','A','V','E',
		'f','m','t',' ', 16,0,0,0, 1,0, 2,0,
		(uint8_t)sr, (uint8_t)(sr >> 8), (uint8_t)(sr >> 16), (uint8_t)(sr >> 24),
		(uint8_t)br, (uint8_t)(br >> 8), (uint8_t)(br >> 16), (uint8_t)(br >> 24),
		4,0, 16,0, 'd','a','t','a', 0xff,0xff,0xff,0x7f
	};
	audio_pipe_depth(audio_fd, sr);
	(void)!write(audio_fd, wav, sizeof(wav));
	int fl = fcntl(audio_fd, F_GETFL, 0);
	if (fl >= 0) fcntl(audio_fd, F_SETFL, fl | O_NONBLOCK);
}

/* pipe full (EAGAIN): these samples are dropped; any other error: vf-play is gone, sound off */
static size_t cb_audio_batch(const int16_t *data, size_t frames)
{
	if (!opt_audio || audio_fd < 0 || !frames || menu_open)
		return frames;
	ssize_t w = write(audio_fd, data, frames * 4);
	if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
		audio_close();
	}
	return frames;
}

static void cb_audio_sample(int16_t l, int16_t r)
{
	int16_t s[2] = { l, r };
	cb_audio_batch(s, 1);
}

/* ---------------------------------------------------------------- video */
/* Leave the display as LuxMenu expects it: uncached mapping (a device-wide flag), unity scaler,
 * the original mode, tty1 back in its old KD mode. Also runs from atexit(). */
static void display_close(void)
{
	if (fb_map) { munmap(fb_map, fb_size); fb_map = NULL; }
	if (fbfd >= 0) {
		struct hcfb_scale unity = { 1280, 720, 1280, 720 };
		ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);
		ioctl(fbfd, HCFBIOSET_SCALE, &unity);
		fb_orig.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		ioctl(fbfd, FBIOPUT_VSCREENINFO, &fb_orig);
		close(fbfd);
		fbfd = -1;
	}
	if (ttyfd >= 0) {
		ioctl(ttyfd, KDSETMODE, oldkd);
		close(ttyfd);
		ttyfd = -1;
	}
	for (int i = 0; i < n_in; i++) close(in_fds[i]);
	n_in = 0;
}

/* framebuffer width for a w x h core picture: the scaler stretches the mode to the whole 16:9
 * panel, so the picture keeps its aspect by being centred in a wider mode (a multiple of 8) */
static unsigned compute_wide(unsigned w, unsigned h)
{
	if (opt_aspect == ASP_FILL) {
		unsigned wide = (w + 7u) & ~7u;
		return wide < w ? w : wide;
	}
	/* Target 16:9 canvas height = h; for 4:3 (or core's aspect ratio), pad width horizontally. */
	unsigned wide;
	if (opt_aspect == ASP_43) {
		wide = (h * 16u + 4u) / 9u;
		if (wide < (w * 4u + 1u) / 3u)
			wide = (w * 4u + 1u) / 3u;
	} else {
		/* ASP_AUTO: honor core's aspect_ratio when given, else 4:3 */
		double ar = av_info.geometry.aspect_ratio;
		if (ar > 0.5 && ar < 3.0) {
			/* Active image occupies width w, representing ar; 16:9 canvas width = w * (16/9) / ar */
			wide = (unsigned)((double)w * (16.0 / 9.0) / ar + 0.5);
		} else {
			wide = (w * 4u + 2u) / 3u;
		}
	}
	if (wide < w) wide = w;
	wide = (wide + 7u) & ~7u;
	if (wide > 1280u) wide = 1280u;
	return wide;
}

/* switch the framebuffer to the mode for a w x h picture (only when it changes). The mapping is
 * cached and written back once per frame; the cache flag is only read at mmap() time, so it is
 * cleared again at once for every other program. */
static void display_mode(unsigned w, unsigned h)
{
	if (opt_headless || fbfd < 0 || !w || !h) return;
	unsigned wide = compute_wide(w, h);
	if (fb_mode_w == wide && fb_mode_h == h && fb_mode_asp == opt_aspect && fb_map)
		return;
	fb_direct = NULL;
	if (fb_map) { munmap(fb_map, fb_size); fb_map = NULL; }
	struct fb_var_screeninfo v = fb_orig;
	v.xres = v.xres_virtual = wide;
	v.yres = v.yres_virtual = h;
	v.xoffset = v.yoffset = 0;
	v.bits_per_pixel = 16;
	v.red.offset = 11; v.red.length = 5; v.red.msb_right = 0;
	v.green.offset = 5; v.green.length = 6; v.green.msb_right = 0;
	v.blue.offset = 0; v.blue.length = 5; v.blue.msb_right = 0;
	v.transp.offset = 0; v.transp.length = 0;
	v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	struct hcfb_scale sc = { (uint16_t)wide, (uint16_t)h, 1280, 720 };
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &v) || ioctl(fbfd, HCFBIOSET_SCALE, &sc)) {
		perror("luxretro: fb mode");
		stop_req = 1;
		return;
	}
	struct fb_fix_screeninfo fix;
	if (ioctl(fbfd, FBIOGET_FSCREENINFO, &fix)) {
		perror("luxretro: fb fix");
		stop_req = 1;
		return;
	}
	fb_mode_w = wide;
	fb_mode_h = h;
	fb_mode_asp = opt_aspect;
	fb_stride = fix.line_length / 2;
	fb_size = (size_t)fix.line_length * h;
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fb_map = mmap(NULL, fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);
	if (fb_map == MAP_FAILED) {
		fb_map = NULL;
		perror("luxretro: fb mmap");
		stop_req = 1;
		return;
	}
	memset(fb_map, 0, fb_size);
}

/* the framebuffer's cache lines out to DRAM, where the display reads them */
static void fb_flush(void)
{
#ifdef __mips__
	cacheflush(fb_map, (int)fb_size, DCACHE);
#endif
}

/* rows bottom-up: the panel is mounted upside down (the Quick Menu) */
static void fb_present(const uint16_t *src, unsigned w, unsigned h)
{
	if (!fb_map || !w || !h || w > fb_stride || h > fb_mode_h) return;
	unsigned xoff = (fb_mode_w - w) / 2;
	for (unsigned y = 0; y < h; y++)
		memcpy(fb_map + (h - 1 - y) * fb_stride + xoff, src + y * w, w * 2);
	fb_flush();
}

/* The Quick Menu's background: the game's last picture, read back from the framebuffer (cb_video
 * keeps no copy of its own). Nothing before the first frame: frame_buf is still black then. */
static void menu_grab_frame(void)
{
	if (!fb_map || last_w > fb_mode_w || last_h != fb_mode_h) return;
	unsigned xoff = (fb_mode_w - last_w) / 2;
	for (unsigned y = 0; y < last_h; y++)
		memcpy(frame_buf + y * last_w, fb_map + (last_h - 1 - y) * fb_stride + xoff, last_w * 2);
}

/* Cache hints for the present. The framebuffer mapping is cached and the D-cache allocates on
 * write, so a plain store first reads the line it lands in from DRAM: "pref 30" (PrepareForStore)
 * claims a 32-byte line that is overwritten completely right after without that read, and "pref 0"
 * starts loading source data a few lines ahead. The 74Kc is DRAM-latency bound
 * here: musl's memcpy copies 90 MB/s, a copy with both hints 307 MB/s (docs/perf/2026-11-23/
 * system-hardware-acceleration.md, section 3.5). Hints never fault. */
#ifdef __mips__
#define PREFETCH(p)	__asm__ __volatile__("pref 0, 0(%0)" : : "r"(p))
#define CLAIM_LINE(p)	__asm__ __volatile__("pref 30, 0(%0)" : : "r"(p) : "memory")
#else
#define PREFETCH(p)	__builtin_prefetch(p)
#define CLAIM_LINE(p)	((void)(p))
#endif

/* Ordered dither (4x4 Bayer) for XRGB8888 cores, LUXRETRO_DITHER=1: a bias per position in the
 * 4x4 cell (0-7 for red and blue, 0-3 for green), added with a saturating byte add, then the
 * usual truncation. It only pays for cores that output gradients; the installed XRGB8888 core
 * (FCEUmm) uses a flat 64-colour palette, where it would only add a pattern, so it is off. */
static const uint8_t bayer4[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static inline uint32_t addu_s_qb(uint32_t a, uint32_t b)
{
#ifdef __mips__
	uint32_t r;

	/* DSP ASE (the 74Kc has rev2): four saturating byte adds in one instruction */
	__asm__(".set push\n\t.set dsp\n\taddu_s.qb %0, %1, %2\n\t.set pop" : "=r"(r) : "r"(a), "r"(b));
	return r;
#else
	/* SWAR: b's bytes are below 0x80, so a byte carries out when a's top bit and the carry into it
	 * are both set */
	uint32_t t = (a & 0x7f7f7f7f) + b, top = a & t & 0x80808080;

	return (t ^ (a & 0x80808080)) | (top - (top >> 7)) | top;
#endif
}

static inline uint16_t xrgb_565(uint32_t z)
{
	return (uint16_t)(((z >> 8) & 0xf800) | ((z >> 5) & 0x07e0) | ((z >> 3) & 0x001f));
}

static void xrgb_to_565_dither(const uint32_t *s, uint16_t *d, unsigned w, unsigned y)
{
	uint32_t bias[4];
	unsigned x;

	for (x = 0; x < 4; x++) {
		unsigned t = bayer4[y & 3][x];

		bias[x] = (t >> 1) << 16 | (t >> 2) << 8 | t >> 1;
	}
	for (x = 0; x + 4 <= w; x += 4) {
		d[x] = xrgb_565(addu_s_qb(s[x], bias[0]));
		d[x + 1] = xrgb_565(addu_s_qb(s[x + 1], bias[1]));
		d[x + 2] = xrgb_565(addu_s_qb(s[x + 2], bias[2]));
		d[x + 3] = xrgb_565(addu_s_qb(s[x + 3], bias[3]));
	}
	for (; x < w; x++)
		d[x] = xrgb_565(addu_s_qb(s[x], bias[x & 3]));
}

/* The present's rows: n core pixels from s to RGB565 at d, one pixel at a time up to the first
 * 32-byte line of d, then whole lines (claimed, the source prefetched AHEAD bytes on, two pixels
 * per word store), then the rest one at a time. */
#define AHEAD 256

static void row_565(uint16_t *d, const uint16_t *s, unsigned n)
{
	uint16_t *e = d + n;

	while (d < e && ((uintptr_t)d & 31))
		*d++ = *s++;
	if (!((uintptr_t)s & 3)) {
		for (; d + 16 <= e; d += 16, s += 16) {
			const uint32_t *ws = (const uint32_t *)s;
			uint32_t *wd = (uint32_t *)d;

			PREFETCH((const uint8_t *)s + AHEAD);
			CLAIM_LINE(d);
			wd[0] = ws[0]; wd[1] = ws[1]; wd[2] = ws[2]; wd[3] = ws[3];
			wd[4] = ws[4]; wd[5] = ws[5]; wd[6] = ws[6]; wd[7] = ws[7];
		}
	}
	while (d < e)
		*d++ = *s++;
}

/* XRGB8888 to RGB565 by truncation, as xrgb_565() does it, in five instructions: blue extracted,
 * green and red shifted down and inserted (GCC makes seven of the masks) */
static inline uint32_t xrgb_565_fast(uint32_t z)
{
#ifdef __mips__
	uint32_t v, t;

	__asm__("ext	%0, %2, 3, 5\n\t"
		"srl	%1, %2, 10\n\t"
		"ins	%0, %1, 5, 6\n\t"
		"srl	%1, %2, 19\n\t"
		"ins	%0, %1, 11, 5" : "=&r"(v), "=&r"(t) : "r"(z));
	return v;
#else
	return xrgb_565(z);
#endif
}

static void row_xrgb(uint16_t *d, const uint32_t *s, unsigned n)
{
	uint16_t *e = d + n;

	while (d < e && ((uintptr_t)d & 31))
		*d++ = (uint16_t)xrgb_565_fast(*s++);
	for (; d + 16 <= e; d += 16, s += 16) {
		uint32_t *wd = (uint32_t *)d;

		PREFETCH((const uint8_t *)s + AHEAD);
		PREFETCH((const uint8_t *)s + AHEAD + 32);
		CLAIM_LINE(d);
		for (unsigned i = 0; i < 8; i++)
			wd[i] = xrgb_565_fast(s[2 * i]) | xrgb_565_fast(s[2 * i + 1]) << 16;
	}
	while (d < e)
		*d++ = (uint16_t)xrgb_565_fast(*s++);
}

/* 0RGB1555: red and green up one bit, two pixels per word when the source allows it */
static void row_1555(uint16_t *d, const uint16_t *s, unsigned n)
{
	uint16_t *e = d + n;

	while (d < e && ((uintptr_t)d & 31)) {
		uint16_t c = *s++;
		*d++ = (uint16_t)(((c & 0x7fe0) << 1) | (c & 0x001f));
	}
	if (!((uintptr_t)s & 3)) {
		for (; d + 16 <= e; d += 16, s += 16) {
			const uint32_t *ws = (const uint32_t *)s;
			uint32_t *wd = (uint32_t *)d;

			PREFETCH((const uint8_t *)s + AHEAD);
			CLAIM_LINE(d);
			for (unsigned i = 0; i < 8; i++)
				wd[i] = ((ws[i] & 0x7fe07fe0u) << 1) | (ws[i] & 0x001f001fu);
		}
	}
	while (d < e) {
		uint16_t c = *s++;
		*d++ = (uint16_t)(((c & 0x7fe0) << 1) | (c & 0x001f));
	}
}

/* LUXRETRO_DITHER=1: XRGB8888 frames dithered (read once) */
static int xrgb_dither = -1;

/* libretro video callback: the core's picture goes straight into the framebuffer in one pass,
 * converted to RGB565 on the way, rows bottom-up and centred in the mode display_mode() picks.
 * A core that drew into the framebuffer itself (GET_CURRENT_SOFTWARE_FRAMEBUFFER) costs only the
 * cache write-back. Headless runs (--headless) show nothing and convert nothing. */
static void cb_video(const void *data, unsigned w, unsigned h, size_t pitch)
{
	if (!data || !w || !h || w > MAX_W || h > MAX_H) return;
	last_w = w;
	last_h = h;
	frames_drawn++;
	if (opt_headless) return;
	if (fb_map && data != fb_direct && (const uint16_t *)data >= fb_map &&
	    (const uint16_t *)data < fb_map + (size_t)fb_stride * fb_mode_h)
		return;		/* somewhere else inside fb0: the copy below would overlap its source */
	if (fb_direct && data == fb_direct) {
		if (w == direct_w && h == direct_h) {
			fb_flush();
			return;
		}
		if (w > direct_w || h > direct_h)
			return;	/* larger than the picture it was given: rows outside it are not its own */
		/* drawn there for another size: the mode change below unmaps it, so copy it out first */
		for (unsigned y = 0; y < h; y++)
			memcpy(frame_buf + y * w, (const uint8_t *)data + y * pitch, w * 2);
		data = frame_buf;
		pitch = w * 2;
	}
	if (xrgb_dither < 0)
		xrgb_dither = getenv("LUXRETRO_DITHER") && atoi(getenv("LUXRETRO_DITHER"));
	display_mode(w, h);
	if (!fb_map || w > fb_mode_w || h > fb_mode_h) return;
	uint16_t *d = fb_map + (h - 1) * fb_stride + (fb_mode_w - w) / 2;
	const uint8_t *s = data;
	for (unsigned y = 0; y < h; y++, d -= fb_stride, s += pitch) {
		if (pixel_format == RETRO_PIXEL_FORMAT_RGB565)
			row_565(d, (const uint16_t *)s, w);
		else if (pixel_format != RETRO_PIXEL_FORMAT_XRGB8888)
			row_1555(d, (const uint16_t *)s, w);
		else if (xrgb_dither)
			xrgb_to_565_dither((const uint32_t *)s, d, w, y);
		else
			row_xrgb(d, (const uint32_t *)s, w);
	}
	fb_flush();
}

/* ---------------------------------------------------------------- saves */
static void sram_path(char *out, size_t cap) { snprintf(out, cap, "%s/save.srm", save_dir); }
static void state_path(char *out, size_t cap, int slot)
{
	if (slot < 0) snprintf(out, cap, "%s/resume.state", save_dir);
	else snprintf(out, cap, "%s/slot%d.state", save_dir, slot);
}

static void save_sram(void)
{
	if (!C.get_memory_data || !C.get_memory_size) return;
	size_t sz = C.get_memory_size(RETRO_MEMORY_SAVE_RAM);
	void *p = C.get_memory_data(RETRO_MEMORY_SAVE_RAM);
	if (!p || !sz) return;
	char path[560];
	sram_path(path, sizeof(path));
	atomic_write_file(path, p, sz);
}

static void load_sram(void)
{
	if (!C.get_memory_data || !C.get_memory_size) return;
	size_t sz = C.get_memory_size(RETRO_MEMORY_SAVE_RAM);
	void *p = C.get_memory_data(RETRO_MEMORY_SAVE_RAM);
	if (!p || !sz) return;
	char path[560];
	sram_path(path, sizeof(path));
	size_t got = 0;
	void *buf = read_whole_file(path, &got);
	if (buf) {
		memcpy(p, buf, got < sz ? got : sz);
		free(buf);
	}
}

static int save_state_slot(int slot)
{
	if (!C.serialize_size || !C.serialize) return -1;
	size_t sz = C.serialize_size();
	if (!sz || sz > 32 * 1024 * 1024) return -1;
	void *buf = malloc(sz);
	if (!buf) return -1;
	int rc = C.serialize(buf, sz) ? 0 : -1;
	if (!rc) {
		char path[560];
		state_path(path, sizeof(path), slot);
		rc = atomic_write_file(path, buf, sz);
	}
	free(buf);
	return rc;
}

static int load_state_slot(int slot)
{
	if (!C.unserialize) return -1;
	char path[560];
	state_path(path, sizeof(path), slot);
	size_t sz = 0;
	void *buf = read_whole_file(path, &sz);
	if (!buf) return -1;
	int rc = C.unserialize(buf, sz) ? 0 : -1;
	free(buf);
	return rc;
}

/* ---------------------------------------------------------------- Quick Menu */
enum { ROW_RESUME, ROW_SAVE, ROW_LOAD, ROW_ASPECT, ROW_AUDIO, ROW_RESTART, ROW_EXIT, N_ROWS };

static inline uint16_t rgb565(int r, int g, int b)
{
	return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | ((b & 0xf8) >> 3));
}

static void m_rect(uint16_t *b, int bw, int bh, int x0, int y0, int x1, int y1, uint16_t col)
{
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > bw) x1 = bw;
	if (y1 > bh) y1 = bh;
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			b[y * bw + x] = col;
}

static void m_text(uint16_t *b, int bw, int bh, int x, int y, const char *s, uint16_t col)
{
	for (; *s; s++, x += 8) {
		int ch = (unsigned char)*s;
		if (ch < 32 || ch > 126) ch = '?';
		const uint8_t *g = FONT8X8[ch - 32];
		for (int row = 0; row < 8; row++) {
			int yy = y + row;
			if (yy < 0 || yy >= bh) continue;
			uint8_t bits = g[row];
			for (int c = 0; c < 8; c++) {
				int xx = x + c;
				if (xx >= 0 && xx < bw && (bits & (1u << c)))
					b[yy * bw + xx] = col;
			}
		}
	}
}

static void menu_draw(void)
{
	int w = (int)last_w, h = (int)last_h;
	if (w < 160 || h < 120) { w = 256; h = 224; }
	/* Dim frozen game frame by 75% (fast bit shift) */
	for (int i = 0; i < w * h; i++)
		menu_buf[i] = (uint16_t)((frame_buf[i] >> 2) & 0x39E7);

	int pw = w - 16;
	if (pw > 224) pw = 224;
	int ph = 114;
	if (ph > h - 8) ph = h - 8;
	int px = (w - pw) / 2, py = (h - ph) / 2;
	int narrow = pw < 200; /* 160 wide (Game Boy): short labels, the long ones lose their values */

	uint16_t c_bg = rgb565(14, 15, 20);
	uint16_t c_border = rgb565(228, 184, 120);
	uint16_t c_sel = rgb565(46, 38, 28);
	uint16_t c_ink = rgb565(245, 240, 232);
	uint16_t c_dim = rgb565(160, 158, 165);
	uint16_t c_lux = rgb565(250, 205, 130);
	uint16_t c_ok = rgb565(120, 224, 152);

	m_rect(menu_buf, w, h, px - 1, py - 1, px + pw + 1, py + ph + 1, c_border);
	m_rect(menu_buf, w, h, px, py, px + pw, py + ph, c_bg);

	char title[28];
	snprintf(title, sizeof(title), "%.*s", narrow ? (pw - 16) / 8 : 24, game_title);
	m_text(menu_buf, w, h, px + 8, py + 6, title, c_lux);
	m_rect(menu_buf, w, h, px + 6, py + 16, px + pw - 6, py + 17, rgb565(64, 58, 50));

	static const char *const asp_lbl[3] = { "AUTO", "4:3", "FILL" };
	char rows[N_ROWS][32];
	snprintf(rows[ROW_RESUME], sizeof(rows[0]), "RESUME");
	snprintf(rows[ROW_SAVE], sizeof(rows[0]), narrow ? "SAVE <SLOT %d>" : "SAVE STATE   <SLOT %d>", menu_slot);
	snprintf(rows[ROW_LOAD], sizeof(rows[0]), narrow ? "LOAD <SLOT %d>" : "LOAD STATE   <SLOT %d>", menu_slot);
	snprintf(rows[ROW_ASPECT], sizeof(rows[0]), narrow ? "ASPECT <%s>" : "ASPECT       <%s>", asp_lbl[opt_aspect]);
	snprintf(rows[ROW_AUDIO], sizeof(rows[0]), narrow ? "AUDIO <%s>" : "AUDIO        <%s>", opt_audio ? "ON" : "OFF");
	snprintf(rows[ROW_RESTART], sizeof(rows[0]), "RESTART GAME");
	snprintf(rows[ROW_EXIT], sizeof(rows[0]), "SAVE & EXIT");

	int row_h = (ph - 32) / N_ROWS;
	if (row_h < 10) row_h = 10;
	for (int i = 0; i < N_ROWS; i++) {
		int ry = py + 20 + i * row_h;
		if (i == menu_sel) {
			m_rect(menu_buf, w, h, px + 4, ry - 1, px + pw - 4, ry + 9, c_sel);
			m_rect(menu_buf, w, h, px + 4, ry - 1, px + 6, ry + 9, c_lux);
		}
		m_text(menu_buf, w, h, px + 10, ry, rows[i], i == menu_sel ? c_ink : c_dim);
	}
	if (menu_msg[0] && now_us() < menu_msg_until) {
		m_text(menu_buf, w, h, px + 8, py + ph - 11, menu_msg, c_ok);
	} else {
		m_text(menu_buf, w, h, px + 8, py + ph - 11, narrow ? "OK  BACK:RESUME" : "OK:SELECT  BACK:RESUME",
		       rgb565(120, 120, 130));
	}
	display_mode((unsigned)w, (unsigned)h);
	fb_present(menu_buf, (unsigned)w, (unsigned)h);
}

/* ---------------------------------------------------------------- input */
/* indexed by LUXPAD_CROSS..LUXPAD_TOUCHPAD (../luxpadmap.h) */
static const int PAD_BITS[12] = {
	RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A,
	RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_X,
	RETRO_DEVICE_ID_JOYPAD_L, RETRO_DEVICE_ID_JOYPAD_R,
	RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2,
	RETRO_DEVICE_ID_JOYPAD_START, RETRO_DEVICE_ID_JOYPAD_SELECT, -1, -1
};

/* axis a of device i as -32767..32767 around its centre, with a dead zone */
static int axis_norm(int i, int a)
{
	int half = (abs_max[i][a] - abs_min[i][a]) / 2;
	if (half <= 0) return 0;
	int mid = (abs_max[i][a] + abs_min[i][a] + 1) / 2;
	int v = (abs_val[i][a] - mid) * 32767 / half;
	if (abs(v) < 5500) return 0;
	return v < -32767 ? -32767 : v > 32767 ? 32767 : v;
}

/* Every input device except a controller's motion sensor. Controllers are not grabbed: LuxMenu
 * reads them too and hands them over (luxmenu_pad_open, ../luxmenu/gamepad_focus.h); remotes and
 * keyboards are grabbed so that nothing else sees their keys. A device with KEY_Z counts as a
 * keyboard. */
static void open_inputs(void)
{
	DIR *d = opendir("/dev/input");
	struct dirent *e;
	if (!d) return;
	while ((e = readdir(d)) && n_in < MAX_IN) {
		if (strncmp(e->d_name, "event", 5)) continue;
		char p[300];
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) continue;
		int idx = n_in;
		if (luxpad_is_motion_sensor(fd)) {	/* a controller's accelerometer is not a stick */
			close(fd);
			continue;
		}
		struct input_absinfo ai;
		if (luxpad_is_gamepad(fd)) {
			struct luxpad_map m;
			is_pad[idx] = 1;
			luxpad_map_load(fd, &m);
			memcpy(pad_codes[idx], m.btn, sizeof(pad_codes[idx]));
			pad_axes[idx][0] = m.lx; pad_axes[idx][1] = m.ly;
			pad_axes[idx][2] = m.rx; pad_axes[idx][3] = m.ry;
			for (int a = 0; a < ABS_CNT; a++)
				if (!ioctl(fd, EVIOCGABS(a), &ai)) {
					abs_min[idx][a] = ai.minimum;
					abs_max[idx][a] = ai.maximum;
					abs_val[idx][a] = ai.value;
				}
		} else {
			unsigned long kb[(KEY_MAX + 63) / 64] = {0};
			if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(kb)), kb) >= 0 &&
			    (kb[KEY_Z / (8 * sizeof(unsigned long))] & (1ul << (KEY_Z % (8 * sizeof(unsigned long))))))
				is_kbd[idx] = 1;
		}
		if (is_pad[idx]) luxmenu_pad_open(&pad_focus[idx], fd);
		else ioctl(fd, EVIOCGRAB, 1);
		in_fds[n_in++] = fd;
	}
	closedir(d);
}

/* remote, keyboard and generic evdev gamepad codes -> RetroPad bit, -1 for none */
static int nonpad_keybit(unsigned code)
{
	switch (code) {
	case KEY_UP: case KEY_W: return RETRO_DEVICE_ID_JOYPAD_UP;
	case KEY_DOWN: case KEY_S: return RETRO_DEVICE_ID_JOYPAD_DOWN;
	case KEY_LEFT: case KEY_A: return RETRO_DEVICE_ID_JOYPAD_LEFT;
	case KEY_RIGHT: case KEY_D: return RETRO_DEVICE_ID_JOYPAD_RIGHT;
	case KEY_OK: case KEY_Z: case BTN_SOUTH: return RETRO_DEVICE_ID_JOYPAD_B;
	case KEY_X: case KEY_PLAY: case KEY_PLAYPAUSE: case BTN_EAST: return RETRO_DEVICE_ID_JOYPAD_A;
	case KEY_C: case BTN_WEST: return RETRO_DEVICE_ID_JOYPAD_Y;
	case KEY_V: case BTN_NORTH: return RETRO_DEVICE_ID_JOYPAD_X;
	case KEY_ENTER: case KEY_KPENTER: case BTN_START: return RETRO_DEVICE_ID_JOYPAD_START;
	case KEY_RIGHTSHIFT: case KEY_TAB: case BTN_SELECT: return RETRO_DEVICE_ID_JOYPAD_SELECT;
	case KEY_Q: case BTN_TL: return RETRO_DEVICE_ID_JOYPAD_L;
	case KEY_E: case BTN_TR: return RETRO_DEVICE_ID_JOYPAD_R;
	default: return -1;
	}
}

/* A short key press on a remote sent as Start or Select (bit): held for 100 ms, so that the
 * game's next frames see it. A newer tap replaces an older one. */
static void start_tap(int i, int bit, uint64_t t)
{
	if (start_tap_until)
		dev_btns[start_tap_dev] &= (uint16_t)~(1u << start_tap_bit);
	start_tap_bit = bit;
	dev_btns[i] |= (uint16_t)(1u << start_tap_bit);
	start_tap_dev = i;
	start_tap_until = t + 100000ULL;
}

/* a controller button as a RetroPad bit, -1 for none; PS toggles the Quick Menu */
static int pad_keybit(int i, const struct input_event *ev)
{
	int b = -1;
	for (int j = 0; j < 12; j++) {
		if (ev->code == (unsigned)pad_codes[i][j]) {
			if (j == LUXPAD_PS && ev->value == 1) menu_key_edge |= EDGE_TOGGLE;
			else b = PAD_BITS[j];
			break;
		}
	}
	if (ev->code == BTN_DPAD_UP) b = RETRO_DEVICE_ID_JOYPAD_UP;
	else if (ev->code == BTN_DPAD_DOWN) b = RETRO_DEVICE_ID_JOYPAD_DOWN;
	else if (ev->code == BTN_DPAD_LEFT) b = RETRO_DEVICE_ID_JOYPAD_LEFT;
	else if (ev->code == BTN_DPAD_RIGHT) b = RETRO_DEVICE_ID_JOYPAD_RIGHT;
	return b;
}

/* a remote or keyboard key as a RetroPad bit, -1 for none; the Quick Menu keys and the
 * taps and holds of MENU and BACK are handled here */
static int remote_keybit(int i, const struct input_event *ev, uint64_t t)
{
	if (ev->code == KEY_ESC || ev->code == KEY_F1 || ev->code == KEY_HOME || ev->code == KEY_HOMEPAGE) {
		if (ev->value == 1) menu_key_edge |= EDGE_TOGGLE;
	} else if (ev->code == KEY_MENU) {
		if (ev->value == 1) hold_menu_t0 = t;
		else if (ev->value == 0) {
			/* short MENU on a remote, pressed on release for a few frames: Start when
			 * run alone. Under LuxMenu MENU is the settings drawer and only its PLAY
			 * sends MENU on: Select (Start is a short BACK there). */
			if (hold_menu_t0 && t - hold_menu_t0 < 450000ULL && !menu_open)
				start_tap(i, luxmenu_game_managed() ? RETRO_DEVICE_ID_JOYPAD_SELECT
								    : RETRO_DEVICE_ID_JOYPAD_START, t);
			hold_menu_t0 = 0;
		}
	} else if (ev->code == KEY_BACK || ev->code == KEY_EXIT) {
		if (menu_open && ev->value == 1) menu_key_edge |= EDGE_BACK;
		else if (!menu_open) {
			if (ev->value == 1) hold_back_t0 = t;
			else if (ev->value == 0) {
				/* a short BACK on a remote is Start: consoles need it and the
				 * remote has no other free key */
				if (hold_back_t0 && t - hold_back_t0 < 450000ULL && !is_kbd[i])
					start_tap(i, RETRO_DEVICE_ID_JOYPAD_START, t);
				hold_back_t0 = 0;
			}
		}
	} else {
		return nonpad_keybit(ev->code);
	}
	return -1;
}

/* one EV_KEY event of input device i: a RetroPad button for the game, or a Quick Menu edge
 * while the menu is open */
static void key_event(int i, const struct input_event *ev, uint64_t t)
{
	int b = is_pad[i] ? pad_keybit(i, ev) : remote_keybit(i, ev, t);
	int game_b = b;
	/* On a remote OK is the main button: A in the game, "choose" in the Quick
	 * Menu (where the code below reads B as choose and A as resume). */
	if (!is_pad[i] && !is_kbd[i]) {
		if (ev->code == KEY_OK) game_b = RETRO_DEVICE_ID_JOYPAD_A;
		else if (ev->code == KEY_PLAY || ev->code == KEY_PLAYPAUSE) game_b = RETRO_DEVICE_ID_JOYPAD_B;
	}
	if (menu_open && ev->value == 1) {
		if (b == RETRO_DEVICE_ID_JOYPAD_UP) menu_key_edge |= EDGE_UP;
		else if (b == RETRO_DEVICE_ID_JOYPAD_DOWN) menu_key_edge |= EDGE_DOWN;
		else if (b == RETRO_DEVICE_ID_JOYPAD_LEFT) menu_key_edge |= EDGE_LEFT;
		else if (b == RETRO_DEVICE_ID_JOYPAD_RIGHT) menu_key_edge |= EDGE_RIGHT;
		else if (b == RETRO_DEVICE_ID_JOYPAD_B || b == RETRO_DEVICE_ID_JOYPAD_START) menu_key_edge |= EDGE_OK;
		else if (b == RETRO_DEVICE_ID_JOYPAD_A) menu_key_edge |= EDGE_BACK;
	} else if (game_b >= 0) {
		if (ev->value) dev_btns[i] |= (uint16_t)(1u << game_b);
		else dev_btns[i] &= (uint16_t)~(1u << game_b);
	}
}

/* hats and a controller's left stick are the RetroPad's directions */
static void abs_event(int i, const struct input_event *ev)
{
	abs_val[i][ev->code] = ev->value;
	for (int a = 0; a < 2; a++) {
		int lo = a ? RETRO_DEVICE_ID_JOYPAD_UP : RETRO_DEVICE_ID_JOYPAD_LEFT;
		int hi = a ? RETRO_DEVICE_ID_JOYPAD_DOWN : RETRO_DEVICE_ID_JOYPAD_RIGHT;
		if (ev->code == (unsigned)(ABS_HAT0X + a)) {
			uint16_t oldh = dev_hat[i][a];
			uint16_t newh = ev->value < 0 ? (uint16_t)(1u << lo) : ev->value > 0 ? (uint16_t)(1u << hi) : 0;
			dev_hat[i][a] = newh;
			if (menu_open && newh && newh != oldh)
				menu_key_edge |= a ? (ev->value < 0 ? EDGE_UP : EDGE_DOWN) : (ev->value < 0 ? EDGE_LEFT : EDGE_RIGHT);
		}
		if (is_pad[i] && ev->code == (unsigned)pad_axes[i][a]) {
			int v = axis_norm(i, ev->code);
			uint16_t olds = dev_stick[i][a];
			uint16_t news = v < -12000 ? (uint16_t)(1u << lo) : v > 12000 ? (uint16_t)(1u << hi) : 0;
			dev_stick[i][a] = news;
			if (menu_open && news && news != olds)
				menu_key_edge |= a ? (v < 0 ? EDGE_UP : EDGE_DOWN) : (v < 0 ? EDGE_LEFT : EDGE_RIGHT);
		}
	}
}

/* libretro input poll, once per core frame (and per Quick Menu step): drains every device.
 * MENU held 0.45 s or BACK held 0.7 s opens the Quick Menu. */
static void cb_input_poll(void)
{
	uint64_t t = now_us();
	menu_key_edge = 0;
	if (start_tap_until && t >= start_tap_until) {
		dev_btns[start_tap_dev] &= (uint16_t)~(1u << start_tap_bit);
		start_tap_until = 0;
	}
	for (int i = 0; i < n_in; i++) {
		struct input_event ev;
		while (luxmenu_pad_read(is_pad[i] ? &pad_focus[i] : NULL, in_fds[i], &ev) == sizeof(ev)) {
			if (ev.type == EV_KEY)
				key_event(i, &ev, t);
			else if (ev.type == EV_ABS && ev.code < ABS_CNT)
				abs_event(i, &ev);
		}
	}
	if (!menu_open && hold_menu_t0 && t - hold_menu_t0 >= 450000ULL) {
		hold_menu_t0 = 0;
		menu_key_edge |= EDGE_TOGGLE;
	}
	if (!menu_open && hold_back_t0 && t - hold_back_t0 >= 700000ULL) {
		hold_back_t0 = 0;
		menu_key_edge |= EDGE_TOGGLE;
	}
}

/* libretro input state: player 1 only, every device ORed together; nothing while the Quick
 * Menu is open */
static int16_t cb_input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	if (port != 0 || menu_open) return 0;
	if (device == RETRO_DEVICE_JOYPAD) {
		uint16_t mask = 0;
		for (int i = 0; i < n_in; i++)
			mask |= dev_btns[i] | dev_hat[i][0] | dev_hat[i][1] | dev_stick[i][0] | dev_stick[i][1];
		if (id == RETRO_DEVICE_ID_JOYPAD_MASK) return (int16_t)mask;
		return (mask >> id) & 1;
	}
	if (device == RETRO_DEVICE_ANALOG && index == RETRO_DEVICE_INDEX_ANALOG_LEFT) {
		for (int i = 0; i < n_in; i++)
			if (is_pad[i]) {
				int v = axis_norm(i, pad_axes[i][id == RETRO_DEVICE_ID_ANALOG_Y ? 1 : 0]);
				if (v) return (int16_t)v;
			}
	}
	return 0;
}

/* ---------------------------------------------------------------- environment */
/* the core options table: the first definition of a key wins, at most 128 */
static void copt_add(const char *k, const char *def)
{
	if (!k || !def) return;
	for (int i = 0; i < n_copts; i++)
		if (!strcmp(copts[i].key, k)) return;
	if (n_copts < 128) {
		snprintf(copts[n_copts].key, sizeof(copts[n_copts].key), "%s", k);
		snprintf(copts[n_copts].val, sizeof(copts[n_copts].val), "%s", def);
		n_copts++;
	}
}

/* the defaults of v2 option definitions (an option without one starts at its first value) */
static void copt_add_v2(const struct retro_core_option_v2_definition *d)
{
	for (; d && d->key; d++)
		copt_add(d->key, d->default_value ? d->default_value : d->values[0].value);
}

static void cb_log(enum retro_log_level level, const char *fmt, ...)
{
	if (level < RETRO_LOG_WARN) return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static bool cb_env(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = cb_log;
		return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		*(const char **)data = sys_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = save_dir;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	case RETRO_ENVIRONMENT_GET_OVERSCAN:
		*(bool *)data = false;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
		unsigned pf = *(unsigned *)data;
		if (pf <= RETRO_PIXEL_FORMAT_RGB565) { pixel_format = pf; return true; }
		return false;
	}
	case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
		return true;
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
		*(unsigned *)data = 2;
		return true;
	case RETRO_ENVIRONMENT_SET_VARIABLES: {
		const struct retro_variable *v = data;
		for (; v && v->key && v->value; v++) {
			const char *sc = strchr(v->value, ';');
			if (!sc) continue;
			sc++;
			while (*sc == ' ') sc++;
			const char *bar = strchr(sc, '|');
			char def[96];
			size_t n = bar ? (size_t)(bar - sc) : strlen(sc);
			if (n >= sizeof(def)) n = sizeof(def) - 1;
			memcpy(def, sc, n); def[n] = 0;
			copt_add(v->key, def);
		}
		return true;
	}
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
		/* gpSP registers its options only the INTL way; unanswered, every gpsp_* lookup failed
		 * and it mixed sound at 65536 Hz instead of its declared default 32768 */
		const struct retro_core_option_definition *d = cmd == RETRO_ENVIRONMENT_SET_CORE_OPTIONS ? data
			: data ? ((const struct retro_core_options_intl *)data)->us : NULL;
		for (; d && d->key; d++)
			copt_add(d->key, d->default_value ? d->default_value : d->values[0].value);
		return true;
	}
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: {
		const struct retro_core_options_v2 *v2 = data;
		if (v2) copt_add_v2(v2->definitions);
		return true;
	}
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
		const struct retro_core_options_v2_intl *vi = data;
		if (vi && vi->us) copt_add_v2(vi->us->definitions);
		return true;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *v = data;
		v->value = NULL;
		/* forced per core: gpSP's MIPS dynarec whenever the core has one (a -DPIC build: 8.2
		 * instead of 22.2 ms per frame on µCity Advance); PicoDrive's DRC exists only for the
		 * 32X and is not built into its core */
		if (!strcmp(v->key, "gpsp_drc")) v->value = "enabled";
		else if (!strcmp(v->key, "gpsp_bios")) v->value = "auto";
		else if (!strcmp(v->key, "picodrive_drc")) v->value = "disabled";
		else {
			for (int i = 0; i < n_copts; i++)
				if (!strcmp(copts[i].key, v->key)) { v->value = copts[i].val; break; }
		}
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	case RETRO_ENVIRONMENT_SET_GEOMETRY:
		if (data) av_info.geometry = *(const struct retro_game_geometry *)data;
		return true;
	case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
		if (data) {
			av_info = *(const struct retro_system_av_info *)data;
			audio_rate = (int)(av_info.timing.sample_rate + 0.5);
		}
		return true;
	case RETRO_ENVIRONMENT_GET_LANGUAGE:
		*(unsigned *)data = RETRO_LANGUAGE_ENGLISH;
		return true;
	case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER: {
		/* An RGB565 core (FCEUmm built without WANT_32BPP asks every frame) draws straight into
		 * the framebuffer: the bottom row of the centred picture with a negative pitch, since
		 * the rows are stored bottom-up, so cb_video only writes the cache back. Any other
		 * format is converted by cb_video, as is a core that ignores the answer. */
		struct retro_framebuffer *f = data;
		fb_direct = NULL;
		if (opt_headless || fbfd < 0 || pixel_format != RETRO_PIXEL_FORMAT_RGB565 ||
		    !f->width || !f->height || f->width > MAX_W || f->height > MAX_H)
			return false;
		display_mode(f->width, f->height);
		if (!fb_map || f->width > fb_mode_w || f->height > fb_mode_h)
			return false;
		fb_direct = fb_map + (f->height - 1) * fb_stride + (fb_mode_w - f->width) / 2;
		direct_w = f->width;
		direct_h = f->height;
		f->data = fb_direct;
		f->pitch = (size_t)-(ptrdiff_t)(fb_stride * 2);
		f->format = RETRO_PIXEL_FORMAT_RGB565;
		f->memory_flags = RETRO_MEMORY_TYPE_CACHED;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_MESSAGE:
		return true;
	case RETRO_ENVIRONMENT_SHUTDOWN:
		stop_req = 1;
		return true;
	case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
	case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
	case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
	case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
	case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
	case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS:
	case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
	case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
	case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
		return true;
	default:
		return false;
	}
}

/* ---------------------------------------------------------------- core loader */
static int load_core(const char *path)
{
	C.dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!C.dl) {
		fprintf(stderr, "luxretro: dlopen(%s): %s\n", path, dlerror());
		return -1;
	}
#define SYM(field, name) do { \
	*(void **)(&C.field) = dlsym(C.dl, name); \
	if (!C.field) { fprintf(stderr, "luxretro: missing symbol %s\n", name); return -1; } \
} while (0)
	SYM(init, "retro_init");
	SYM(deinit, "retro_deinit");
	SYM(api_version, "retro_api_version");
	SYM(get_system_info, "retro_get_system_info");
	SYM(get_system_av_info, "retro_get_system_av_info");
	SYM(set_controller_port_device, "retro_set_controller_port_device");
	SYM(reset, "retro_reset");
	SYM(run, "retro_run");
	SYM(serialize_size, "retro_serialize_size");
	SYM(serialize, "retro_serialize");
	SYM(unserialize, "retro_unserialize");
	SYM(load_game, "retro_load_game");
	SYM(unload_game, "retro_unload_game");
	SYM(get_memory_data, "retro_get_memory_data");
	SYM(get_memory_size, "retro_get_memory_size");
	SYM(set_environment, "retro_set_environment");
	SYM(set_video_refresh, "retro_set_video_refresh");
	SYM(set_audio_sample, "retro_set_audio_sample");
	SYM(set_audio_sample_batch, "retro_set_audio_sample_batch");
	SYM(set_input_poll, "retro_set_input_poll");
	SYM(set_input_state, "retro_set_input_state");
#undef SYM
	return 0;
}

/* back to the game with no button held: presses that belonged to the menu must not reach it */
static void menu_close(void)
{
	menu_open = 0;
	memset(dev_btns, 0, sizeof(dev_btns));
}

static void audio_toggle(void)
{
	opt_audio = !opt_audio;
	if (opt_audio) audio_open(); else audio_close();
}

/* Left (dir -1) or Right (dir 1) on a row with a value */
static void menu_change(int dir)
{
	if (menu_sel == ROW_SAVE || menu_sel == ROW_LOAD) menu_slot = (menu_slot + (dir < 0 ? 3 : 1)) % 4;
	else if (menu_sel == ROW_ASPECT) opt_aspect = (opt_aspect + (dir < 0 ? 2 : 1)) % 3;
	else if (menu_sel == ROW_AUDIO) audio_toggle();
}

static void menu_step(void)
{
	if (menu_key_edge & (EDGE_TOGGLE | EDGE_BACK)) {
		menu_close();
		return;
	}
	if (menu_key_edge & EDGE_UP) menu_sel = (menu_sel + N_ROWS - 1) % N_ROWS;
	if (menu_key_edge & EDGE_DOWN) menu_sel = (menu_sel + 1) % N_ROWS;
	if (menu_key_edge & EDGE_LEFT) menu_change(-1);
	if (menu_key_edge & EDGE_RIGHT) menu_change(1);
	if (menu_key_edge & EDGE_OK) {
		switch (menu_sel) {
		case ROW_RESUME:
			menu_close();
			return;
		case ROW_SAVE:
			snprintf(menu_msg, sizeof(menu_msg),
			         save_state_slot(menu_slot) == 0 ? "SAVED TO SLOT %d" : "SAVE FAILED", menu_slot);
			menu_msg_until = now_us() + 2000000ULL;
			break;
		case ROW_LOAD:
			if (load_state_slot(menu_slot) == 0) {
				menu_close();
				return;
			}
			snprintf(menu_msg, sizeof(menu_msg), "SLOT %d IS EMPTY", menu_slot);
			menu_msg_until = now_us() + 2000000ULL;
			break;
		case ROW_ASPECT:
			opt_aspect = (opt_aspect + 1) % 3;
			break;
		case ROW_AUDIO:
			audio_toggle();
			break;
		case ROW_RESTART:
			C.reset();
			menu_close();
			return;
		case ROW_EXIT:
			stop_req = 1;
			return;
		}
	}
	menu_draw();
}

/* the options after CORE.so ROM (see the usage line in main) */
static void parse_options(int argc, char **argv)
{
	for (int i = 3; i < argc; i++) {
		if (!strcmp(argv[i], "--save-dir") && i + 1 < argc)
			snprintf(save_dir, sizeof(save_dir), "%s", argv[++i]);
		else if (!strcmp(argv[i], "--system-dir") && i + 1 < argc)
			snprintf(sys_dir, sizeof(sys_dir), "%s", argv[++i]);
		else if (!strcmp(argv[i], "--aspect") && i + 1 < argc) {
			const char *a = argv[++i];
			opt_aspect = !strcmp(a, "4:3") ? ASP_43 : !strcmp(a, "fill") ? ASP_FILL : ASP_AUTO;
		} else if (!strcmp(argv[i], "--audio") && i + 1 < argc)
			opt_audio = atoi(argv[++i]) != 0;
		else if (!strcmp(argv[i], "--fresh"))
			opt_fresh = 1;
		else if (!strcmp(argv[i], "--headless"))
			opt_headless = 1;
		else if (!strcmp(argv[i], "--bench") && i + 1 < argc)
			opt_bench = atoi(argv[++i]);
	}
}

/* Hand the ROM to the core: by path, or read into memory when the core wants the data. Returns
 * 0, or -1 after the core was deinitialised again. */
static int load_rom(const char *core_path, const char *rom_path)
{
	struct retro_game_info ginfo = {0};
	void *rom_buf = NULL;
	ginfo.path = rom_path;
	if (!sys_info.need_fullpath) {
		rom_buf = read_whole_file(rom_path, &ginfo.size);
		if (!rom_buf) {
			fprintf(stderr, "luxretro: cannot read ROM %s\n", rom_path);
			C.deinit();
			return -1;
		}
		ginfo.data = rom_buf;
	}
	if (!C.load_game(&ginfo)) {
		fprintf(stderr, "luxretro: core %s failed to load %s\n", sys_info.library_name ? sys_info.library_name : core_path, rom_path);
		free(rom_buf);
		C.deinit();
		return -1;
	}
	free(rom_buf);
	return 0;
}

/* /dev/fb0, tty1 in graphics mode and the input devices; without a framebuffer the game runs
 * headless. display_close() undoes it, also from atexit(). */
static void open_display(void)
{
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &fb_orig)) {
		perror("luxretro: /dev/fb0");
		opt_headless = 1;
	} else {
		atexit(display_close);
		ttyfd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
		if (ttyfd >= 0) {
			if (ioctl(ttyfd, KDGETMODE, &oldkd)) oldkd = KD_TEXT;
			ioctl(ttyfd, KDSETMODE, KD_GRAPHICS);
		}
		open_inputs();
	}
}

/* Run the core until a stop request (or opt_bench frames), paced to one frame every frame_us
 * from t_start; the Quick Menu runs as a modal loop in between. Returns the frames run. */
static int run_frames(uint64_t t_start, uint64_t frame_us)
{
	uint64_t next_t = t_start;
	int ran = 0;

	while (!stop_req) {
		if (menu_open) {
			cb_input_poll();
			menu_step();
			usleep(16000);
			next_t = now_us();
			continue;
		}
		C.run();
		ran++;
		if (menu_key_edge & EDGE_TOGGLE) {
			menu_open = 1;
			menu_sel = 0;
			menu_msg[0] = 0;
			menu_grab_frame();
			menu_draw();
			continue;
		}
		if (opt_bench > 0) {
			if (ran >= opt_bench) break;
			continue;
		}
		next_t += frame_us;
		uint64_t now = now_us();
		if (next_t > now) {
			uint64_t wait_us = next_t - now;
			if (wait_us > 100000ULL) { next_t = now; }
			else usleep((useconds_t)wait_us);
		} else if (now - next_t > frame_us * 3) {
			next_t = now;
		}
	}
	return ran;
}

int main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: luxretro CORE.so ROM [--save-dir DIR] [--system-dir DIR] [--aspect auto|4:3|fill] [--audio 0|1] [--fresh] [--headless] [--bench N]\n");
		return 2;
	}
	const char *core_path = argv[1];
	const char *rom_path = argv[2];
	parse_options(argc, argv);

	/* Extract display title from ROM filename */
	const char *base = strrchr(rom_path, '/');
	base = base ? base + 1 : rom_path;
	snprintf(game_title, sizeof(game_title), "%s", base);
	char *dot = strrchr(game_title, '.');
	if (dot && dot > game_title) *dot = 0;

	mkdir_p(save_dir);
	mkdir_p(sys_dir);

	prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);
	signal(SIGHUP, on_sig);
	signal(SIGPIPE, SIG_IGN);

	if (load_core(core_path) < 0) return 1;

	C.set_environment(cb_env);
	C.set_video_refresh(cb_video);
	C.set_audio_sample(cb_audio_sample);
	C.set_audio_sample_batch(cb_audio_batch);
	C.set_input_poll(cb_input_poll);
	C.set_input_state(cb_input_state);
	C.get_system_info(&sys_info);
	C.init();

	if (load_rom(core_path, rom_path) < 0)
		return 1;

	C.get_system_av_info(&av_info);
	C.set_controller_port_device(0, RETRO_DEVICE_JOYPAD);
	double fps = av_info.timing.fps > 10.0 && av_info.timing.fps < 120.0 ? av_info.timing.fps : 60.0;
	uint64_t frame_us = (uint64_t)(1000000.0 / fps + 0.5);
	audio_rate = (int)(av_info.timing.sample_rate + 0.5);

	load_sram();
	if (!opt_fresh && !opt_bench)
		load_state_slot(-1);

	if (!opt_headless)
		open_display();
	audio_open();

	fprintf(stderr, "luxretro: core=%s %s rom=%s geom=%ux%u fps=%.2f sr=%d\n",
	        sys_info.library_name ? sys_info.library_name : "?",
	        sys_info.library_version ? sys_info.library_version : "",
	        game_title, av_info.geometry.base_width, av_info.geometry.base_height, fps, audio_rate);

	uint64_t t_start = now_us();
	int ran = run_frames(t_start, frame_us);

	uint64_t elapsed = now_us() - t_start;
	if (opt_bench > 0 && elapsed > 0) {
		double real_fps = (double)ran * 1000000.0 / (double)elapsed;
		printf("BENCH core=%s frames=%d drawn=%u res=%ux%u elapsed_ms=%.1f fps=%.2f\n",
		       sys_info.library_name ? sys_info.library_name : "?",
		       ran, frames_drawn, last_w, last_h, (double)elapsed / 1000.0, real_fps);
	}

	audio_close();
	if (!opt_bench) {
		save_sram();
		save_state_slot(-1);
	}
	C.unload_game();
	C.deinit();
	dlclose(C.dl);
	display_close();
	return 0;
}

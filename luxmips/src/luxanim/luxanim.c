/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanim: play an LXA1 delta animation straight into /dev/fb0.
 *
 * File: "LXA1", u32 width, height, fps, frames, max_frame_bytes (LE), then per
 * frame: u32 runs, u32 bytes, runs x {u32 first_pixel, u32 pixels}, pixel data
 * (4 bytes each, framebuffer byte order and row order). Frame 0 is a full
 * frame; later frames only carry what changed, so a 1 GHz core keeps up.
 *
 *   luxanim FILE [FBDEV]
 */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static int read_full(int fd, void *p, size_t n)
{
	size_t done = 0;

	while (done < n) {
		ssize_t r = read(fd, (char *)p + done, n - done);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		done += (size_t)r;
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	struct timespec next;
	uint32_t head[6], fh[2], *runs, f, i;
	uint8_t *fb, *blob;
	size_t pixels, map_len;
	int in, fbfd, late = 0;

	if (argc < 2 || argc > 3) {
		fprintf(stderr, "usage: luxanim FILE [FBDEV]\n");
		return 2;
	}
	in = open(argv[1], O_RDONLY | O_CLOEXEC);
	if (in < 0 || read_full(in, head, sizeof(head)) || memcmp(head, "LXA1", 4)) {
		fprintf(stderr, "luxanim: %s is not an LXA1 file\n", argv[1]);
		return 1;
	}
	fbfd = open(argc == 3 ? argv[2] : "/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &var) || ioctl(fbfd, FBIOGET_FSCREENINFO, &fix)) {
		perror("luxanim: framebuffer");
		return 1;
	}
	if (var.xres != head[1] || var.yres != head[2] || var.bits_per_pixel != 32 ||
	    fix.line_length != head[1] * 4 || !head[3] || head[3] > 60 || head[5] > (64u << 20)) {
		fprintf(stderr, "luxanim: animation %ux%u does not fit %ux%u/%u line %u\n",
			head[1], head[2], var.xres, var.yres, var.bits_per_pixel, fix.line_length);
		return 1;
	}
	pixels = (size_t)head[1] * head[2];
	map_len = pixels * 4;
	fb = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	blob = malloc(head[5] ? head[5] : 1);
	if (fb == MAP_FAILED || !blob) {
		perror("luxanim: memory");
		return 1;
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (f = 0; f < head[4] && !stop; f++) {
		const uint8_t *px;

		if (read_full(in, fh, sizeof(fh)) || fh[1] > head[5] ||
		    (uint64_t)fh[0] * 8 > fh[1] || read_full(in, blob, fh[1])) {
			fprintf(stderr, "luxanim: truncated at frame %u\n", f);
			return 1;
		}
		runs = (uint32_t *)blob;
		px = blob + (size_t)fh[0] * 8;
		for (i = 0; i < fh[0]; i++) {
			uint32_t first = runs[i * 2], count = runs[i * 2 + 1];

			if (first > pixels || count > pixels - first ||
			    (size_t)(px - blob) + (size_t)count * 4 > fh[1]) {
				fprintf(stderr, "luxanim: bad run in frame %u\n", f);
				return 1;
			}
			memcpy(fb + (size_t)first * 4, px, (size_t)count * 4);
			px += (size_t)count * 4;
		}
		next.tv_nsec += 1000000000L / (long)head[3];
		if (next.tv_nsec >= 1000000000L) {
			next.tv_nsec -= 1000000000L;
			next.tv_sec++;
		}
		/* Deltas are sequential: a late frame is shown late, never skipped. */
		if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == 0) {
			struct timespec now;

			clock_gettime(CLOCK_MONOTONIC, &now);
			if (now.tv_sec > next.tv_sec ||
			    (now.tv_sec == next.tv_sec && now.tv_nsec - next.tv_nsec > 20000000L)) {
				late++;
				next = now;
			}
		}
	}
	printf("luxanim: %u/%u frames at %u fps, %d late\n", f, head[4], head[3], late);
	return 0;
}

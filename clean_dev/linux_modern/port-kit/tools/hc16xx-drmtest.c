// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * hc16xx-drmtest - KMS smoke test for the VF320 hc16xx-drm driver.
 *
 * Uses raw DRM ioctls only (no libdrm): finds the first connected connector,
 * creates two XRGB8888 dumb buffers, sets the mode, draws colour bars plus an
 * orientation marker and a frame counter, and then either page-flips between
 * the two buffers or reports damage on one of them, printing the measured
 * rates. Integer arithmetic only: the SoC has no FPU.
 *
 * Build (static, from clean_dev/linux_modern):
 *   toolchain-7x/bin/mipsel-linux-gcc -O2 -march=mips32r2 -static \
 *       -D_FILE_OFFSET_BITS=64 -Wall -Wextra \
 *       -o hc16xx-drmtest port-kit/tools/hc16xx-drmtest.c
 *
 * Usage: hc16xx-drmtest [-D /dev/dri/card0] [-t seconds] [-d] [-s]
 *   -t N  run each timed phase for N seconds (default 5)
 *   -d    damage mode: one buffer, DRM_IOCTL_MODE_DIRTYFB on the counter only
 *   -s    still picture: set the mode, wait for Enter, exit
 *
 * Expected picture: eight vertical bars, white on the LEFT to black on the
 * right, a white arrow and the readable text "TOP LEFT" in the top-left
 * corner, a red line along the top edge, a blue line along the bottom edge
 * and a running frame counter in the middle.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <drm/drm.h>
#include <drm/drm_mode.h>

struct buf {
	uint32_t handle, fb_id, pitch, width, height;
	uint64_t size;
	uint32_t *map;
};

static const char *card = "/dev/dri/card0";

static uint64_t now_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int ret;

	do {
		ret = ioctl(fd, req, arg);
	} while (ret < 0 && (errno == EINTR || errno == EAGAIN));
	return ret;
}

/* 5x7 glyphs, one byte per row, bit 4 is the leftmost pixel */
static const struct {
	char c;
	uint8_t rows[7];
} font[] = {
	{ '0', { 0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e } },
	{ '1', { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e } },
	{ '2', { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f } },
	{ '3', { 0x1f, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0e } },
	{ '4', { 0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02 } },
	{ '5', { 0x1f, 0x10, 0x1e, 0x01, 0x01, 0x11, 0x0e } },
	{ '6', { 0x06, 0x08, 0x10, 0x1e, 0x11, 0x11, 0x0e } },
	{ '7', { 0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 } },
	{ '8', { 0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e } },
	{ '9', { 0x0e, 0x11, 0x11, 0x0f, 0x01, 0x02, 0x0c } },
	{ 'T', { 0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 } },
	{ 'O', { 0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e } },
	{ 'P', { 0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10 } },
	{ 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f } },
	{ 'E', { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f } },
	{ 'F', { 0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10 } },
	{ ' ', { 0, 0, 0, 0, 0, 0, 0 } },
};

static void fill(struct buf *b, int x0, int y0, int w, int h, uint32_t colour)
{
	int x, y;

	for (y = y0; y < y0 + h; y++) {
		uint32_t *line;

		if (y < 0 || y >= (int)b->height)
			continue;
		line = (uint32_t *)((uint8_t *)b->map + (size_t)y * b->pitch);
		for (x = x0; x < x0 + w; x++)
			if (x >= 0 && x < (int)b->width)
				line[x] = colour;
	}
}

static void text(struct buf *b, int x, int y, int scale, const char *s, uint32_t colour)
{
	for (; *s; s++, x += 6 * scale) {
		unsigned int i, row, col;

		for (i = 0; i < sizeof(font) / sizeof(font[0]); i++)
			if (font[i].c == *s)
				break;
		if (i == sizeof(font) / sizeof(font[0]))
			continue;
		for (row = 0; row < 7; row++)
			for (col = 0; col < 5; col++)
				if (font[i].rows[row] & (0x10 >> col))
					fill(b, x + col * scale, y + row * scale,
					     scale, scale, colour);
	}
}

#define CNT_SCALE	12
#define CNT_DIGITS	6
#define CNT_W		(CNT_DIGITS * 6 * CNT_SCALE + 2 * CNT_SCALE)
#define CNT_H		(9 * CNT_SCALE)

static void counter_rect(const struct buf *b, int *x, int *y)
{
	*x = ((int)b->width - CNT_W) / 2;
	*y = ((int)b->height - CNT_H) / 2;
}

static void draw_counter(struct buf *b, unsigned int n)
{
	char s[CNT_DIGITS + 1];
	int x, y;

	counter_rect(b, &x, &y);
	snprintf(s, sizeof(s), "%0*u", CNT_DIGITS, n % 1000000u);
	fill(b, x, y, CNT_W, CNT_H, 0x00202020);
	text(b, x + CNT_SCALE, y + CNT_SCALE, CNT_SCALE, s, 0x00ffffff);
}

static void draw_pattern(struct buf *b)
{
	static const uint32_t bars[8] = {
		0x00ffffff, 0x00ffff00, 0x0000ffff, 0x0000ff00,
		0x00ff00ff, 0x00ff0000, 0x000000ff, 0x00000000,
	};
	int i, w = b->width / 8;

	for (i = 0; i < 8; i++)
		fill(b, i * w, 0, i == 7 ? (int)b->width - 7 * w : w, b->height, bars[i]);

	fill(b, 0, 0, b->width, 4, 0x00ff0000);			/* top edge: red */
	fill(b, 0, b->height - 4, b->width, 4, 0x000000ff);	/* bottom edge: blue */

	/* arrow pointing up at the top-left corner, then the label */
	for (i = 0; i < 24; i++)
		fill(b, 40 - i, 16 + i, 2 * i + 1, 1, 0x00000000);
	fill(b, 34, 40, 13, 30, 0x00000000);
	fill(b, 72, 12, 8 * 6 * 4 + 16, 7 * 4 + 16, 0x00000000);
	text(b, 80, 20, 4, "TOP LEFT", 0x00ffffff);
}

static int create_buf(int fd, struct buf *b, uint32_t w, uint32_t h)
{
	struct drm_mode_create_dumb creq = { .width = w, .height = h, .bpp = 32 };
	struct drm_mode_fb_cmd fbcmd = { 0 };
	struct drm_mode_map_dumb mreq = { 0 };

	if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) < 0) {
		perror("CREATE_DUMB");
		return -1;
	}
	b->handle = creq.handle;
	b->pitch = creq.pitch;
	b->size = creq.size;
	b->width = w;
	b->height = h;

	fbcmd.width = w;
	fbcmd.height = h;
	fbcmd.pitch = creq.pitch;
	fbcmd.bpp = 32;
	fbcmd.depth = 24;		/* XRGB8888 */
	fbcmd.handle = creq.handle;
	if (xioctl(fd, DRM_IOCTL_MODE_ADDFB, &fbcmd) < 0) {
		perror("ADDFB");
		return -1;
	}
	b->fb_id = fbcmd.fb_id;

	mreq.handle = creq.handle;
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) < 0) {
		perror("MAP_DUMB");
		return -1;
	}
	b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mreq.offset);
	if (b->map == MAP_FAILED) {
		perror("mmap dumb buffer");
		return -1;
	}
	return 0;
}

/* Returns 0 with *seq set once a flip-complete event arrived, -1 on timeout or error. */
static int wait_flip(int fd, uint32_t *seq)
{
	char data[256];

	for (;;) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		ssize_t len, off = 0;
		int ret = poll(&pfd, 1, 2000);

		if (ret < 0 && errno == EINTR)
			continue;
		if (ret <= 0) {
			fprintf(stderr, "no flip event within 2 s%s\n", ret ? " (poll error)" : "");
			return -1;
		}
		len = read(fd, data, sizeof(data));
		if (len < 0) {
			perror("read event");
			return -1;
		}
		while (off + (ssize_t)sizeof(struct drm_event) <= len) {
			struct drm_event ev;

			memcpy(&ev, data + off, sizeof(ev));
			if (ev.type == DRM_EVENT_FLIP_COMPLETE &&
			    off + (ssize_t)sizeof(struct drm_event_vblank) <= len) {
				struct drm_event_vblank vb;

				memcpy(&vb, data + off, sizeof(vb));
				*seq = vb.sequence;
				return 0;
			}
			if (ev.length < sizeof(ev))
				break;
			off += ev.length;
		}
	}
}

static void print_rate(const char *what, unsigned int count, uint64_t us)
{
	uint64_t mhz = us ? (uint64_t)count * 1000000000u / us : 0;

	printf("%s: %u in %u.%03u s = %u.%03u per second\n", what, count,
	       (unsigned int)(us / 1000000u), (unsigned int)(us / 1000u % 1000u),
	       (unsigned int)(mhz / 1000u), (unsigned int)(mhz % 1000u));
}

int main(int argc, char **argv)
{
	struct drm_version ver = { 0 };
	struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
	struct drm_mode_card_res res = { 0 };
	struct drm_mode_get_connector conn = { 0 };
	struct drm_mode_modeinfo mode, *modes = NULL;
	struct drm_mode_crtc crtc = { 0 };
	uint32_t *crtc_ids, *conn_ids, *enc_ids, crtc_id = 0, conn_id = 0;
	char name[64] = "", desc[64] = "";
	struct buf bufs[2];
	unsigned int seconds = 5, frame = 0, i;
	int damage_mode = 0, still = 0, opt, fd, cur = 0;
	uint64_t t0, t1;

	while ((opt = getopt(argc, argv, "D:t:ds")) != -1) {
		switch (opt) {
		case 'D':
			card = optarg;
			break;
		case 't':
			seconds = (unsigned int)atoi(optarg);
			break;
		case 'd':
			damage_mode = 1;
			break;
		case 's':
			still = 1;
			break;
		default:
			fprintf(stderr, "usage: %s [-D device] [-t seconds] [-d] [-s]\n", argv[0]);
			return 2;
		}
	}

	fd = open(card, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(card);
		return 1;
	}

	ver.name = name;
	ver.name_len = sizeof(name) - 1;
	ver.desc = desc;
	ver.desc_len = sizeof(desc) - 1;
	if (xioctl(fd, DRM_IOCTL_VERSION, &ver) < 0) {
		perror("DRM_IOCTL_VERSION");
		return 1;
	}
	printf("driver %s %d.%d.%d (%s)\n", name, ver.version_major, ver.version_minor,
	       ver.version_patchlevel, desc);

	if (xioctl(fd, DRM_IOCTL_GET_CAP, &cap) < 0 || !cap.value) {
		fprintf(stderr, "no dumb-buffer support\n");
		return 1;
	}

	/* resources: first call for the counts, second one for the ids */
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
		perror("GETRESOURCES");
		return 1;
	}
	if (!res.count_crtcs || !res.count_connectors) {
		fprintf(stderr, "no CRTC or connector\n");
		return 1;
	}
	crtc_ids = calloc(res.count_crtcs, sizeof(*crtc_ids));
	conn_ids = calloc(res.count_connectors, sizeof(*conn_ids));
	enc_ids = calloc(res.count_encoders ? res.count_encoders : 1, sizeof(*enc_ids));
	if (!crtc_ids || !conn_ids || !enc_ids)
		return 1;
	res.crtc_id_ptr = (uintptr_t)crtc_ids;
	res.connector_id_ptr = (uintptr_t)conn_ids;
	res.encoder_id_ptr = (uintptr_t)enc_ids;
	res.count_fbs = 0;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
		perror("GETRESOURCES");
		return 1;
	}
	printf("%u crtc, %u connector, %u encoder, fb size %ux%u..%ux%u\n",
	       res.count_crtcs, res.count_connectors, res.count_encoders,
	       res.min_width, res.min_height, res.max_width, res.max_height);

	for (i = 0; i < res.count_connectors && !conn_id; i++) {
		uint32_t n;

		memset(&conn, 0, sizeof(conn));
		conn.connector_id = conn_ids[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0)	/* probes */
			continue;
		if (!conn.count_modes)
			continue;
		n = conn.count_modes;
		modes = calloc(n, sizeof(*modes));
		if (!modes)
			return 1;
		memset(&conn, 0, sizeof(conn));
		conn.connector_id = conn_ids[i];
		conn.count_modes = n;
		conn.modes_ptr = (uintptr_t)modes;
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0 || !conn.count_modes) {
			free(modes);
			modes = NULL;
			continue;
		}
		conn_id = conn_ids[i];
	}
	if (!conn_id) {
		fprintf(stderr, "no connector with modes\n");
		return 1;
	}
	mode = modes[0];
	for (i = 0; i < conn.count_modes; i++) {
		if (modes[i].type & DRM_MODE_TYPE_PREFERRED) {
			mode = modes[i];
			break;
		}
	}
	printf("connector %u (type %u, connection %u): mode \"%s\" %ux%u@%u, clock %u kHz, total %ux%u\n",
	       conn_id, conn.connector_type, conn.connection, mode.name,
	       mode.hdisplay, mode.vdisplay, mode.vrefresh, mode.clock, mode.htotal, mode.vtotal);

	if (conn.encoder_id) {
		struct drm_mode_get_encoder enc = { .encoder_id = conn.encoder_id };

		if (!xioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc))
			crtc_id = enc.crtc_id;
	}
	if (!crtc_id)
		crtc_id = crtc_ids[0];

	for (i = 0; i < (damage_mode || still ? 1u : 2u); i++) {
		if (create_buf(fd, &bufs[i], mode.hdisplay, mode.vdisplay))
			return 1;
		draw_pattern(&bufs[i]);
		draw_counter(&bufs[i], 0);
	}
	printf("dumb buffers: %ux%u, pitch %u, %u bytes each\n", bufs[0].width, bufs[0].height,
	       bufs[0].pitch, (unsigned int)bufs[0].size);

	crtc.crtc_id = crtc_id;
	crtc.fb_id = bufs[0].fb_id;
	crtc.set_connectors_ptr = (uintptr_t)&conn_id;
	crtc.count_connectors = 1;
	crtc.mode = mode;
	crtc.mode_valid = 1;
	t0 = now_us();
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc) < 0) {
		perror("SETCRTC (is another DRM master running?)");
		return 1;
	}
	printf("SETCRTC on crtc %u took %u us\n", crtc_id, (unsigned int)(now_us() - t0));

	if (still) {
		printf("still picture; press Enter to exit\n");
		getchar();
		return 0;
	}

	/* 1. vblank rate as the driver reports it */
	t0 = now_us();
	for (i = 0; ; i++) {
		union drm_wait_vblank vbl;

		t1 = now_us();
		if (t1 - t0 >= (uint64_t)seconds * 1000000u)
			break;
		memset(&vbl, 0, sizeof(vbl));
		vbl.request.type = _DRM_VBLANK_RELATIVE;
		vbl.request.sequence = 1;
		if (xioctl(fd, DRM_IOCTL_WAIT_VBLANK, &vbl) < 0) {
			perror("WAIT_VBLANK");
			break;
		}
	}
	print_rate("vblank waits", i, t1 - t0);

	/* 2. full-frame page flips, or damage on the counter only */
	t0 = now_us();
	for (;;) {
		t1 = now_us();
		if (t1 - t0 >= (uint64_t)seconds * 1000000u)
			break;
		frame++;

		if (damage_mode) {
			struct drm_clip_rect clip;
			struct drm_mode_fb_dirty_cmd dirty = { 0 };
			int x, y;

			draw_counter(&bufs[0], frame);
			counter_rect(&bufs[0], &x, &y);
			clip.x1 = x;
			clip.y1 = y;
			clip.x2 = x + CNT_W;
			clip.y2 = y + CNT_H;
			dirty.fb_id = bufs[0].fb_id;
			dirty.num_clips = 1;
			dirty.clips_ptr = (uintptr_t)&clip;
			if (xioctl(fd, DRM_IOCTL_MODE_DIRTYFB, &dirty) < 0) {
				perror("DIRTYFB");
				return 1;
			}
		} else {
			struct drm_mode_crtc_page_flip flip = { 0 };
			uint32_t seq;

			cur ^= 1;
			draw_counter(&bufs[cur], frame);
			flip.crtc_id = crtc_id;
			flip.fb_id = bufs[cur].fb_id;
			flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
			if (xioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) < 0) {
				perror("PAGE_FLIP");
				return 1;
			}
			if (wait_flip(fd, &seq))
				return 1;
		}
	}
	print_rate(damage_mode ? "damage updates" : "page flips", frame, t1 - t0);

	return 0;
}

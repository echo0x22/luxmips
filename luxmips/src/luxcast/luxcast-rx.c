/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcast-rx: show a network video stream on the projector.
 *
 * The older, unauthenticated casting path (scripts/luxcast-mjpeg on the laptop,
 * luxcastd-mjpeg on the projector); LXC2 casts go through luxcastd and lxrx. The
 * sender (ffmpeg) decodes and downsizes, this side lets the SoC's graphics layer
 * do the upscaling. The framebuffer is switched to the stream's own size in
 * RGB565 and the layer's hardware scaler (HCFBIOSET_SCALE) stretches it to the
 * panel, so a frame costs one small copy instead of 3.7 MiB of slow framebuffer
 * writes.
 *
 * Stream on stdin (luxcastd-mjpeg does the nc | gzip -dc plumbing):
 *   "LXC1", u16 width, u16 height, u8 fps, u8 format, 6 reserved bytes, then
 *   width*height*2 bytes per frame of RGB565 LE; format 1 = each frame is the
 *   XOR with the previous one (what makes the gzip'd stream small);
 *   format 2 = MJPEG: u32 LE length + one baseline JPEG per frame, decoded in
 *   software (libjpeg-turbo, static).
 *
 * MJPEG output goes to the display engine's video plane when possible: the JPEG is
 * decoded only as far as its YCbCr 4:2:0 planes, which are written in the engine's
 * tiled layout into two page-flipped buffers inside the framebuffer memory; scaling
 * and colour conversion are then done by the hardware (see vplane.h). The older
 * path (decode to RGB565, graphics-layer scaler) remains as the fallback and for
 * the raw formats; LUXCAST_RGB565=1 forces it.
 */
#define _GNU_SOURCE
#include <sys/cachectl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sched.h>
#include <jpeglib.h>
#include "vplane.h"
#include "vplane_coef.h"
#include "vplane_coef_sharp.h"

struct hcfb_scale { uint16_t h_div, v_div, h_mul, v_mul; };
#define HCFBIOSET_SCALE _IOW(13, 0, struct hcfb_scale)	/* HCFB_IOCBASE 13, hcuapi/fb.h */
#define HCFBIOSET_MMAP_CACHE _IO(13, 4)			/* arg 1 = cached mmap, 0 = uncached */

static volatile sig_atomic_t quit;
static void on_signal(int sig) { (void)sig; quit = 1; }

static int read_full(int fd, void *p, size_t n)
{
	size_t done = 0;

	while (done < n && !quit) {
		ssize_t r = read(fd, (char *)p + done, n - done);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		done += (size_t)r;
	}
	return quit ? -1 : 0;
}

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

struct jerr {
	struct jpeg_error_mgr pub;
	jmp_buf jump;
};

static void jpeg_fail(j_common_ptr cinfo)
{
	longjmp(((struct jerr *)cinfo->err)->jump, 1);
}

/* Decode one JPEG into the bottom-up RGB565 framebuffer. 0 on success. */
static int show_jpeg(const uint8_t *data, size_t size, uint8_t *fb, unsigned w, unsigned h)
{
	struct jpeg_decompress_struct d;
	struct jerr err;
	JSAMPROW rows[1];

	d.err = jpeg_std_error(&err.pub);
	err.pub.error_exit = jpeg_fail;
	if (setjmp(err.jump)) {
		jpeg_destroy_decompress(&d);
		return -1;
	}
	jpeg_create_decompress(&d);
	jpeg_mem_src(&d, data, size);
	jpeg_read_header(&d, TRUE);
	d.out_color_space = JCS_RGB565;
	d.dct_method = JDCT_IFAST;
	d.do_fancy_upsampling = FALSE;
	d.dither_mode = JDITHER_NONE;
	jpeg_start_decompress(&d);
	if (d.output_width != w || d.output_height != h) {
		jpeg_destroy_decompress(&d);
		return -1;
	}
	while (d.output_scanline < h) {
		rows[0] = fb + (size_t)(h - 1 - d.output_scanline) * w * 2;	/* bottom-up, in place */
		jpeg_read_scanlines(&d, rows, 1);
	}
	jpeg_finish_decompress(&d);
	jpeg_destroy_decompress(&d);
	return 0;
}

/* Decode one 4:2:0 JPEG straight into a tiled Y and CbCr plane pair, bottom-up
 * (the panel is mounted upside down). 0 on success. */
static int jpeg_to_tiles(const uint8_t *data, size_t size, uint8_t *yplane, uint8_t *cplane,
			 unsigned w, unsigned h, uint8_t *rows[3])
{
	struct jpeg_decompress_struct d;
	struct jerr err;
	JSAMPROW yr[16], ur[8], vr[8];
	JSAMPARRAY planes[3] = { yr, ur, vr };
	unsigned wmb = vp_wmb(w), cw = wmb * 16, k;

	d.err = jpeg_std_error(&err.pub);
	err.pub.error_exit = jpeg_fail;
	if (setjmp(err.jump)) {
		jpeg_destroy_decompress(&d);
		return -1;
	}
	jpeg_create_decompress(&d);
	jpeg_mem_src(&d, data, size);
	jpeg_read_header(&d, TRUE);
	d.raw_data_out = TRUE;
	d.dct_method = JDCT_IFAST;
	jpeg_start_decompress(&d);
	if (d.output_width != w || d.output_height != h || d.num_components != 3 ||
	    d.comp_info[0].h_samp_factor != 2 || d.comp_info[0].v_samp_factor != 2 ||
	    d.comp_info[1].h_samp_factor != 1 || d.comp_info[1].v_samp_factor != 1 ||
	    d.comp_info[2].h_samp_factor != 1 || d.comp_info[2].v_samp_factor != 1) {
		jpeg_destroy_decompress(&d);
		return -1;
	}
	for (k = 0; k < 16; k++)
		yr[k] = rows[0] + (size_t)k * cw;
	for (k = 0; k < 8; k++) {
		ur[k] = rows[1] + (size_t)k * (cw / 2);
		vr[k] = rows[2] + (size_t)k * (cw / 2);
	}
	while (d.output_scanline < h) {
		unsigned y = d.output_scanline, o;

		/* The decoder overwrites these row buffers completely; they were pushed out
		 * of the 32 KiB cache by the tile writes of the previous batch, so claim
		 * their lines instead of letting every store read them back from DRAM. */
		for (o = 0; o < 16 * cw; o += 32)
			VP_FRESH(rows[0] + o);
		for (o = 0; o < 4 * cw; o += 32) {
			VP_FRESH(rows[1] + o);
			VP_FRESH(rows[2] + o);
		}
		jpeg_read_raw_data(&d, planes, 16);
		if (!(h & 7) && y + 16 <= h) {
			/* Bottom-up: source rows k..k+3 land on picture rows g+3..g. */
			for (k = 0; k < 16; k += 4) {
				const uint8_t *const r[4] = { yr[k + 3], yr[k + 2], yr[k + 1], yr[k] };

				vp_put_y4(yplane, wmb, h - 4 - (y + k), r);
			}
			for (k = 0; k < 8; k += 4) {
				const uint8_t *const u4[4] = { ur[k + 3], ur[k + 2], ur[k + 1], ur[k] };
				const uint8_t *const v4[4] = { vr[k + 3], vr[k + 2], vr[k + 1], vr[k] };

				vp_put_c4(cplane, wmb, h / 2 - 4 - (y / 2 + k), u4, v4);
			}
			continue;
		}
		for (k = 0; k < 16 && y + k < h; k++) {
			unsigned yo = h - 1 - (y + k);

			vp_put_y_row(yplane, wmb, yo, yr[k], (yo & 2) != 0);
		}
		for (k = 0; k < 8 && y / 2 + k < h / 2; k++) {
			unsigned yo = h / 2 - 1 - (y / 2 + k);

			vp_put_c_row(cplane, wmb, yo, ur[k], vr[k], (yo & 2) != 0);
		}
	}
	jpeg_finish_decompress(&d);
	jpeg_destroy_decompress(&d);
	return 0;
}

/* MJPEG through the video plane. Returns -1 when the plane cannot be used (nothing
 * changed, caller falls back), otherwise the exit status after the stream ended. */
static int run_plane(int fbfd, unsigned w, unsigned h, unsigned pw, unsigned ph)
{
	struct fb_fix_screeninfo fix;
	size_t ysz = (vp_plane_size(w, h) + 0xfff) & ~(size_t)0xfff;
	size_t csz = (vp_plane_size(w, h / 2) + 0xfff) & ~(size_t)0xfff;
	size_t fsz = ysz + csz, need = 2 * fsz + 0x1000, cap = 256 * 1024;
	unsigned wmb = vp_wmb(w), shown = 0, bad = 0, back = 0, k;
	uint8_t *mem = MAP_FAILED, *rows[3] = { NULL, NULL, NULL }, *jpg = NULL, len4[4];
	uint32_t phys, gma_alpha;
	double t0, tlast, ta, t_rx = 0, t_wait = 0, t_dec = 0, t_out = 0;
	int memfd;

	if ((w & 15) || (h & 1) || ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) || !fix.smem_start ||
	    fix.smem_len < need)
		return -1;
	memfd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (memfd < 0)
		return -1;
	vp_de = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, VP_DE_PHYS);
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	mem = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);	/* device-wide flag, only read at mmap time */
	rows[0] = aligned_alloc(32, (size_t)16 * wmb * 16);
	rows[1] = aligned_alloc(32, (size_t)8 * wmb * 8);
	rows[2] = aligned_alloc(32, (size_t)8 * wmb * 8);
	jpg = malloc(cap);
	if ((void *)vp_de == MAP_FAILED || mem == MAP_FAILED || !rows[0] || !rows[1] || !rows[2] || !jpg) {
		if (mem != MAP_FAILED)
			munmap(mem, need);
		close(memfd);
		return -1;
	}
	phys = (uint32_t)fix.smem_start;
	/* Two black frames and the coefficient table, then: graphics off, plane on. */
	for (k = 0; k < 2; k++) {
		memset(mem + k * fsz, 0x10, ysz);
		memset(mem + k * fsz + ysz, 0x80, csz);
	}
	memcpy(mem + 2 * fsz, vplane_coef, sizeof(vplane_coef));
	if (vp_coef_sharp_on())
		vp_coef_scaler(mem + 2 * fsz, w, h, pw, ph, 2);
	cacheflush(mem, (int)need, DCACHE);
	gma_alpha = VP_RD(0x308);
	vp_show(phys, phys + ysz, phys + 2 * fsz, w, h, 0, 0, pw, ph);
	vp_graphics(0);
	fprintf(stderr, "luxcast-rx: %ux%u MJPEG -> video plane (YCbCr 4:2:0, hardware scaling) -> %ux%u\n",
		w, h, pw, ph);
	back = 1;
	t0 = tlast = now();
	ta = now();
	while (!read_full(0, len4, 4)) {
		size_t n = len4[0] | len4[1] << 8 | len4[2] << 16 | (size_t)len4[3] << 24;
		uint32_t yp = phys + back * fsz;
		int spin = 0;

		if (n < 4 || n > (4u << 20))
			break;
		if (n > cap) {
			uint8_t *grown = realloc(jpg, n);

			if (!grown)
				break; /* jpg stays valid and is freed below */
			jpg = grown;
			cap = n;
		}
		if (read_full(0, jpg, n))
			break;
		/* The buffer we are about to overwrite was on screen until the previous
		 * flip took effect: wait for the engine to have moved off it. */
		t_rx += now() - ta; ta = now();
		while (shown && vp_active_y() == yp && spin++ < 200000)
			sched_yield();		/* at most one refresh, 16.7 ms */
		t_wait += now() - ta; ta = now();
		if (jpeg_to_tiles(jpg, n, mem + back * fsz, mem + back * fsz + ysz, w, h, rows)) {
			bad++;
			continue;
		}
		t_dec += now() - ta; ta = now();
		cacheflush(mem + back * fsz, (int)fsz, DCACHE);
		vp_flip(yp, yp + ysz);
		back ^= 1;
		shown++;
		t_out += now() - ta; ta = now();
		if (now() - tlast >= 2.0) {
			fprintf(stderr, "luxcast-rx: %.1f fps\n", shown / (now() - t0));
			tlast = now();
		}
	}
	fprintf(stderr, "luxcast-rx: stream ended: %u frames (%u bad), %.1f fps average\n",
		shown, bad, shown / (now() - t0 + 1e-9));
	if (shown)
		fprintf(stderr, "luxcast-rx: per frame ms: receive %.1f, wait for flip %.1f, decode %.1f, flush+flip %.1f\n",
			t_rx * 1e3 / shown, t_wait * 1e3 / shown, t_dec * 1e3 / shown, t_out * 1e3 / shown);
	/* Plane off first, then the graphics layer back; its memory held our frames, so
	 * clear it (luxcastd repaints the splash). */
	vp_off();
	usleep(40000);
	memset(mem, 0, need);
	cacheflush(mem, (int)need, DCACHE);
	VP_WR(0x308, gma_alpha);
	vp_graphics(1);
	munmap(mem, need);
	close(memfd);
	free(jpg);
	return 0;
}

int main(void)
{
	struct fb_var_screeninfo orig, var;
	struct fb_fix_screeninfo fix;
	struct hcfb_scale scale, unity;
	uint8_t head[16], *fb = MAP_FAILED, *frame = NULL, *in = NULL;
	unsigned w, h, y, shown = 0, bad = 0;
	size_t fsz = 0, i;
	double t0, tlast;
	int fbfd, rc = 1, delta;

	if (read_full(0, head, sizeof(head)) || memcmp(head, "LXC1", 4) || head[9] > 2) {
		fprintf(stderr, "luxcast-rx: bad stream header\n");
		return 1;
	}
	w = head[4] | head[5] << 8;
	h = head[6] | head[7] << 8;
	delta = head[9] == 1;
	fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fbfd < 0 || ioctl(fbfd, FBIOGET_VSCREENINFO, &orig)) {
		perror("luxcast-rx: /dev/fb0");
		return 1;
	}
	if (w < 64 || h < 36 || w > orig.xres || h > orig.yres || (w & 1)) {
		fprintf(stderr, "luxcast-rx: %ux%u not supported\n", w, h);
		return 1;
	}
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, on_signal);

	if (head[9] == 2 && !getenv("LUXCAST_RGB565")) {
		rc = run_plane(fbfd, w, h, orig.xres, orig.yres);
		if (rc >= 0)
			return rc;
		rc = 1;		/* plane not usable for this stream: RGB565 path below */
	}

	/* Source rectangle = the stream, destination = the whole panel. */
	scale = (struct hcfb_scale){ .h_div = (uint16_t)w, .v_div = (uint16_t)h,
				     .h_mul = (uint16_t)orig.xres, .v_mul = (uint16_t)orig.yres };
	unity = (struct hcfb_scale){ .h_div = (uint16_t)orig.xres, .v_div = (uint16_t)orig.yres,
				     .h_mul = (uint16_t)orig.xres, .v_mul = (uint16_t)orig.yres };
	var = orig;
	var.xres = var.xres_virtual = w;
	var.yres = var.yres_virtual = h;
	var.xoffset = var.yoffset = 0;
	var.bits_per_pixel = 16;
	var.green.length = 6;
	var.transp.length = 0;
	var.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &var) || ioctl(fbfd, HCFBIOSET_SCALE, &scale) ||
	    ioctl(fbfd, FBIOGET_FSCREENINFO, &fix) || fix.line_length != w * 2) {
		perror("luxcast-rx: cannot switch the framebuffer to the stream size");
		goto out;
	}
	fsz = (size_t)w * h * 2;
	/* Uncached framebuffer writes manage ~45 MB/s on this board; a cached mapping
	 * plus one cache write-back per frame is several times faster. */
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 1);
	fb = mmap(NULL, fsz, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
	frame = calloc(1, fsz);
	in = malloc(fsz);
	if (fb == MAP_FAILED || !frame || !in) {
		perror("luxcast-rx: memory");
		goto out;
	}
	memset(fb, 0, fsz);
	fprintf(stderr, "luxcast-rx: %ux%u %s -> hardware scaler -> %ux%u\n", w, h,
		head[9] == 2 ? "MJPEG" : delta ? "RGB565 (delta)" : "RGB565", orig.xres, orig.yres);
	t0 = tlast = now();
	if (head[9] == 2) {
		size_t cap = 256 * 1024;
		uint8_t *jpg = malloc(cap), len4[4];

		while (jpg && !read_full(0, len4, 4)) {
			size_t n = len4[0] | len4[1] << 8 | len4[2] << 16 | (size_t)len4[3] << 24;

			if (n < 4 || n > (4u << 20))
				break;
			if (n > cap) {
				uint8_t *grown = realloc(jpg, n);

				if (!grown)
					break; /* jpg stays valid and is freed below */
				jpg = grown;
				cap = n;
			}
			if (read_full(0, jpg, n))
				break;
			if (show_jpeg(jpg, n, fb, w, h))
				bad++;
			else
				shown++;
			cacheflush(fb, (int)fsz, DCACHE);	/* cached mapping: push the frame out */
			if (now() - tlast >= 2.0) {
				fprintf(stderr, "luxcast-rx: %.1f fps\n", shown / (now() - t0));
				tlast = now();
			}
		}
		fprintf(stderr, "luxcast-rx: stream ended: %u frames (%u bad), %.1f fps average\n",
			shown, bad, shown / (now() - t0 + 1e-9));
		free(jpg);
		rc = 0;
		goto out;
	}
	while (!read_full(0, in, fsz)) {
		if (delta) {
			uint32_t *d = (uint32_t *)frame, *s = (uint32_t *)in;

			for (i = 0; i < fsz / 4; i++)
				d[i] ^= s[i];
		} else {
			memcpy(frame, in, fsz);
		}
		for (y = 0; y < h; y++)		/* the panel is upside down: store bottom-up */
			memcpy(fb + (size_t)(h - 1 - y) * w * 2, frame + (size_t)y * w * 2, (size_t)w * 2);
		cacheflush(fb, (int)fsz, DCACHE);
		shown++;
		if (now() - tlast >= 2.0) {
			fprintf(stderr, "luxcast-rx: %.1f fps\n", shown / (now() - t0));
			tlast = now();
		}
	}
	fprintf(stderr, "luxcast-rx: stream ended: %u frames, %.1f fps average\n", shown, shown / (now() - t0 + 1e-9));
	rc = 0;
out:
	if (fb != MAP_FAILED) {
		cacheflush(fb, (int)fsz, DCACHE);
		munmap(fb, fsz);
	}
	ioctl(fbfd, HCFBIOSET_MMAP_CACHE, 0);	/* the flag is device-wide: other tools expect uncached */
	/* Back to the normal console mode; fbcon redraws on the mode change. */
	orig.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
	ioctl(fbfd, HCFBIOSET_SCALE, &unity);
	if (ioctl(fbfd, FBIOPUT_VSCREENINFO, &orig))
		perror("luxcast-rx: restoring the framebuffer mode");
	return rc;
}

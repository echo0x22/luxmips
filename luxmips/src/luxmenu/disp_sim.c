/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu host simulation of the projector's display: a framebuffer in RAM with the same
 * bottom-up rows and straight-alpha pixels the hardware gets, a video plane in RAM with the
 * same tile layout and page flips, and the engine's blend (out = a*C + (1-a)*plane) when a
 * screenshot is taken. Screenshots come from these simulated buffers, not from the drawing
 * canvas, so a missed dirty rectangle shows up as a stale pixel. Time is simulated too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef LUXMENU_NO_ZLIB
#include <zlib.h>
#endif
#include "lm.h"
#include "disp.h"
#include "picture.h"
#include "geometry.h"

static uint32_t *fb;
static uint8_t *pmem;
static int plane_ok, plane_shown, plane_cur = -1, fg = 1;
uint32_t sim_time = 1000;

uint32_t now_ms(void) { return sim_time; }
void time_freeze(int on) { (void)on; }
uint32_t now_us(void) { return sim_time * 1000u; }
uint32_t frame_us(void) { return sim_time * 1000u; }
void disp_defer_present(int on) { (void)on; }
void disp_flush_present(void) {}
int disp_has_pending_present(void) { return 0; }

/* A decoded loader frame for a boot preview, in planar 640x360 YUV420 order.
 * Tile it exactly as the loader does before exercising the normal inheritance. */
static int sim_loader_frame(const char *path)
{
	size_t ysize = PW * PH, csize = ysize / 4;
	uint8_t *raw = malloc(ysize + 2 * csize);
	FILE *f = fopen(path, "rb");
	int ok = f && raw && fread(raw, 1, ysize + 2 * csize, f) == ysize + 2 * csize && fgetc(f) == EOF;

	if (ok) {
		uint8_t *yp = pmem + PLANE_Y(0), *cp = pmem + PLANE_C(0);
		for (int y = 0; y < PH; y++)
			plane_put_y(yp, y, 0, PW / 16, raw + y * PW);
		for (int y = 0; y < PH / 2; y++)
			plane_put_c(cp, y, 0, PW / 16, raw + ysize + y * (PW / 2),
				    raw + ysize + csize + y * (PW / 2));
		soft_inherit(yp, cp);
		plane_cur = 0;
		plane_shown = 1;
	}
	if (f) fclose(f);
	free(raw);
	return ok ? 0 : -1;
}

int disp_open(int want_plane)
{
	disp_common_init();
	fb = calloc((size_t)SW * SH, 4);
	pmem = calloc(PLANE_LEN, 1);
	if (!fb || !pmem)
		return -1;
	plane_ok = want_plane;
	gfx_plane = plane_ok;
	const char *loader = getenv("LUXMENU_LOADER_FRAME");
	if (opt_intro && plane_ok && loader && sim_loader_frame(loader))
		return -1;
	return 0;
}

void disp_close(void) {}

void disp_boot_overlay(int alpha, int force)
{
	size_t lo, hi;

	if (fg) {
		present_boot_overlay(fb, alpha, force, &lo, &hi);
	}
}

void disp_present(void)
{
	size_t lo, hi;

	if (fg && dirty_count())
		present_rects(fb, &lo, &hi);
}

void disp_plane_off(void) { plane_shown = 0; }
void disp_plane_on(void) { if (plane_ok && fg && plane_cur >= 0) plane_shown = 1; }

int disp_plane_begin(void)
{
	if (!plane_ok || !fg)
		return -1;
	return (plane_cur + 1) % PLANE_CPU_PAGES;
}

/* no second CPU in the simulation (sim/test_soft_pages.c has one) */
int disp_scpu_open(uint8_t **base, struct vfrt_menu_light **light) { (void)base; (void)light; return -1; }
int disp_scpu_start(int k) { (void)k; return -1; }
int disp_scpu_poll(void) { return -1; }

/* Reference compositor reconstructs the soft samples in software. */
int disp_fold_supported(void) { return 0; }
int disp_fold_page(const uint8_t *y, const uint8_t *u, const uint8_t *v, unsigned shift) { return 0; }

void disp_plane_y(int k, int r, int mb0, int mb1, const uint8_t *src) { plane_put_y(pmem + PLANE_Y(k), r, mb0, mb1, src); }
void disp_plane_c(int k, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v) { plane_put_c(pmem + PLANE_C(k), r, mb0, mb1, u, v); }
void disp_plane_y_drift(int k, int r, int mb0, int mb1, const uint8_t *src, const uint32_t *f, uint32_t d)
{
	plane_put_y_drift(pmem + PLANE_Y(k), r, mb0, mb1, src, f, d);
}
void disp_plane_c_drift(int k, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v,
			const uint32_t *const f[4], uint32_t d)
{
	plane_put_c_drift(pmem + PLANE_C(k), r, mb0, mb1, u, v, f, d);
}

void disp_plane_end(int k)
{
	plane_cur = k;
	if (fg)
		plane_shown = 1;
}

int disp_release(void)
{
	disp_plane_off();
	memset(fb, 0, (size_t)SW * SH * 4);
	present_cleared();
	return 0;
}

void disp_console_reset(void) {}
int disp_reclaim(void) { memset(fb, 0, (size_t)SW * SH * 4); present_cleared(); soft_force(); disp_plane_on(); return 0; }

int disp_console(int on)
{
	if (on) {
		disp_plane_off();
		fg = 0;
		return 0;
	}
	fg = 1;
	disp_reclaim();
	return 1;
}

int disp_poll_vt(void) { return 0; }
int disp_poll_vt_pending(void) { return 0; }
int disp_frame_wait(const int *fds, int n) { (void)fds; (void)n; return 0; }
int disp_foreground(void) { return fg; }
int opt_lock;
void disp_memlock(int on) { (void)on; }
void disp_fatal_handlers(void) {}

#ifndef LUXMENU_NO_ZLIB
/* ---------------------------------------------------------------- PNG */
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }

static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n)
{
	uint8_t hdr[8];
	uint32_t crc;

	put32(hdr, n);
	memcpy(hdr + 4, type, 4);
	fwrite(hdr, 1, 8, f);
	if (n)
		fwrite(data, 1, n, f);
	crc = (uint32_t)crc32(0, hdr + 4, 4);
	if (n)		/* crc32(crc, NULL, 0) is not a no-op: zlib returns its initial value */
		crc = (uint32_t)crc32(crc, data, n);
	put32(hdr, crc);
	fwrite(hdr, 1, 4, f);
}

static int write_png(const char *path, const uint8_t *rgb, int w, int h)
{
	FILE *f = fopen(path, "wb");
	uLongf zn = compressBound((uLong)(w * 3 + 1) * h);
	uint8_t *raw = malloc((size_t)(w * 3 + 1) * h), *z = malloc(zn), ihdr[13];
	int y;

	if (!f || !raw || !z)
		return -1;
	for (y = 0; y < h; y++) {
		raw[(size_t)y * (w * 3 + 1)] = 0;
		memcpy(raw + (size_t)y * (w * 3 + 1) + 1, rgb + (size_t)y * w * 3, (size_t)w * 3);
	}
	compress2(z, &zn, raw, (uLong)(w * 3 + 1) * h, 6);
	fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
	put32(ihdr, (uint32_t)w); put32(ihdr + 4, (uint32_t)h);
	ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
	chunk(f, "IHDR", ihdr, 13);
	chunk(f, "IDAT", z, (uint32_t)zn);
	chunk(f, "IEND", NULL, 0);
	fclose(f);
	free(raw); free(z);
	return 0;
}

#else
/* MIPS build of the simulation (no zlib in the toolchain): binary PPM under the same name */
static int write_png(const char *path, const uint8_t *rgb, int w, int h)
{
	FILE *f = fopen(path, "wb");

	if (!f)
		return -1;
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	fwrite(rgb, 3, (size_t)w * h, f);
	fclose(f);
	return 0;
}
#endif

/* What the panel shows: graphics layer (straight alpha) over the scaled plane, or over black */
void disp_shot(const char *path)
{
	uint8_t *rgb = malloc((size_t)SW * SH * 3), *py = malloc(PW * PH), *pu = malloc(PW * PH / 4), *pv = malloc(PW * PH / 4);
	uint32_t *prow = malloc(SW * 4);
	uint32_t gain = picture_sim_gain();
	unsigned int gains[3] = {gain & 255, (gain >> 8) & 255, (gain >> 16) & 255};
	int x, y, keystone = geometry_keystone(), sat = picture_saturation();

	if (!fg) {				/* the text console is in front: not simulated, its background */
		for (x = 0; x < SW * SH; x++) { rgb[3 * x] = 12; rgb[3 * x + 1] = 14; rgb[3 * x + 2] = 16; }
		write_png(path, rgb, SW, SH);
		free(rgb); free(py); free(pu); free(pv); free(prow);
		return;
	}
	if (plane_shown)
		plane_untile(pmem + PLANE_Y(plane_cur), pmem + PLANE_C(plane_cur), py, pu, pv);
	for (y = 0; y < SH; y++) {
		const uint32_t *g = fb + (size_t)(SH - 1 - y) * SW;

		if (plane_shown)
			yuv_to_rgb_row(py, pu, pv, 0, SW, y, prow);
		else
			memset(prow, 0, SW * 4);
		/* DE line zero is last in our bottom-up panel model. The simulated
		 * resampling is nearest-neighbour; the chip's filter is undocumented. */
		int narrow = (keystone > 0 ? y * keystone : (SH - 1 - y) * -keystone) * 8 / (SH - 1);
		int width = SW - narrow;
		for (x = 0; x < SW; x++) {
			uint8_t *o = rgb + ((size_t)y * SW + x) * 3;
			int dx = x - narrow / 2;
			if (dx < 0 || dx >= width) { memset(o, 0, 3); continue; }
			int sx = narrow ? dx * SW / width : x;
			uint32_t c = g[sx], p = prow[sx], a = c >> 24, k;

			int mixed[3];
			for (k = 0; k < 3; k++) {
				uint32_t cc = c >> (16 - 8 * k) & 255, pp = p >> (16 - 8 * k) & 255;
				mixed[k] = (cc * a + pp * (255 - a) + 127) / 255;
			}
			/* A relative preview against the simulator's neutral RGB output;
			 * loader calibration and the panel gamma LUTs are device-specific. */
			int luma = (54 * mixed[0] + 183 * mixed[1] + 19 * mixed[2] + 128) >> 8;
			for (k = 0; k < 3; k++) {
				int value = (mixed[k] * sat + luma * (50 - sat) + 25) / 50;
				int output = (value * (int)gains[k] + 64) >> 7;
				o[k] = output < 0 ? 0 : output > 255 ? 255 : output;
			}
		}
	}
	if (write_png(path, rgb, SW, SH))
		fprintf(stderr, "luxmenu-sim: cannot write %s\n", path);
	free(rgb); free(py); free(pu); free(pv); free(prow);
}

/* For --verify: the plane buffer the engine shows, untiled (Y, U, V) */
int sim_plane_snapshot(uint8_t *out)
{
	if (!plane_shown || plane_cur < 0)
		return -1;
	plane_untile(pmem + PLANE_Y(plane_cur), pmem + PLANE_C(plane_cur), out, out + PW * PH, out + PW * PH + PW * PH / 4);
	return 0;
}

/* For --verify: the framebuffer as an image (straight alpha) to compare with a full redraw */
const uint32_t *sim_fb(void) { return fb; }

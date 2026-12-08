// SPDX-License-Identifier: GPL-2.0-only
/* Preview and timing of the music player's picture (viz.c) without the menu:
 *   viz-preview OUTDIR [PALETTE]   PPM frames of a synthetic track (120 bpm) into OUTDIR
 *   viz-preview --time             ms per frame of viz_render() alone (run it on the projector) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../viz.h"

#define PW 640
#define PH 360
static uint8_t Y[PW * PH], U[PW * PH / 4], Vp[PW * PH / 4];

static void row_y(void *ctx, int y, const uint8_t *px) { (void)ctx; memcpy(Y + y * PW, px, PW); }
static void row_c(void *ctx, int yc, const uint8_t *u, const uint8_t *v)
{
	(void)ctx;
	memcpy(U + yc * PW / 2, u, PW / 2);
	memcpy(Vp + yc * PW / 2, v, PW / 2);
}
int disp_plane_begin(void) { return 0; }
void disp_plane_y(int k, int r, int mb0, int mb1, const uint8_t *src) { (void)k; (void)mb0; (void)mb1; row_y(NULL, r, src); }
void disp_plane_c(int k, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v) { (void)k; (void)mb0; (void)mb1; row_c(NULL, r, u, v); }
void disp_plane_end(int k) { (void)k; }

static uint32_t seed = 12345;
static int rnd(int n) { seed = seed * 1664525u + 1013904223u; return (int)((seed >> 10) % (unsigned)n); }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* a made-up track: kick on the beat, snare on the off-beat, a moving middle */
static void music(int ms, struct viz_in *in)
{
	static int cur[VIZ_BANDS], peak[VIZ_BANDS], wob[VIZ_BANDS];
	int beat = ms % 500, off = (ms + 250) % 500;
	int kick = beat < 180 ? 255 - beat * 255 / 180 : 0, snare = off < 120 ? 255 - off * 255 / 120 : 0;

	for (int b = 0; b < VIZ_BANDS; b++) {
		int tri = abs(((ms / 3 + b * 37) % 512) - 256), target, v;

		if ((ms / 16) % 4 == 0) wob[b] = rnd(70);
		target = 235 - b * 2 - (b > 40 ? (b - 40) * 2 : 0) - 60 + tri / 5 + wob[b] - 35;
		if (b < 10) target += kick * (10 - b) / 22;
		if (b > 34) target += snare * 70 / 255;
		target = clampi(target, 8, 255);
		v = target > cur[b] ? cur[b] + (target - cur[b]) * 9 / 16 : cur[b] - (cur[b] - target) * 3 / 16;
		cur[b] = v;
		peak[b] = v > peak[b] ? v : peak[b] - 2;
		if (peak[b] < 0) peak[b] = 0;
		in->band[b] = (uint8_t)v;
		in->peak[b] = (uint8_t)peak[b];
	}
	in->kick = (uint8_t)kick;
	in->snare = (uint8_t)snare;
	in->level = 150;
}

static void ppm(const char *path)
{
	FILE *f = fopen(path, "wb");

	if (!f) { perror(path); exit(1); }
	fprintf(f, "P6\n%d %d\n255\n", PW, PH);
	for (int y = 0; y < PH; y++)
		for (int x = 0; x < PW; x++) {
			int c = 298 * (Y[y * PW + x] - 16), d = U[(y / 2) * (PW / 2) + x / 2] - 128, e = Vp[(y / 2) * (PW / 2) + x / 2] - 128;
			unsigned char rgb[3] = {
				(unsigned char)clampi((c + 409 * e + 128) >> 8, 0, 255),
				(unsigned char)clampi((c - 100 * d - 208 * e + 128) >> 8, 0, 255),
				(unsigned char)clampi((c + 516 * d + 128) >> 8, 0, 255) };
			fwrite(rgb, 1, 3, f);
		}
	fclose(f);
}

int main(int argc, char **argv)
{
	struct viz_in in;

	memset(&in, 0, sizeof(in));
	if (argc > 1 && !strcmp(argv[1], "--time")) {
		struct timespec a, b;
		int n = 300;

		for (int i = 0; i < 60; i++) { music(i * 16, &in); viz_render(&in, 1000 + (uint32_t)i * 16, row_y, row_c, NULL); }
		clock_gettime(CLOCK_MONOTONIC, &a);
		for (int i = 60; i < 60 + n; i++) { music(i * 16, &in); viz_render(&in, 1000 + (uint32_t)i * 16, row_y, row_c, NULL); }
		clock_gettime(CLOCK_MONOTONIC, &b);
		printf("viz_render: %.2f ms per frame (%d frames, rows copied to cached memory)\n",
		       ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6) / n, n);
		return 0;
	}
	if (argc < 2) return fprintf(stderr, "usage: viz-preview OUTDIR [PALETTE] | --time\n"), 2;
	in.palette = (uint8_t)(argc > 2 ? atoi(argv[2]) : 0);
	for (int i = 0; i < 260; i++) {
		char path[512];
		int ms = i * 16;

		music(ms, &in);
		viz_render(&in, 1000 + (uint32_t)ms, row_y, row_c, NULL);
		if (i == 12 || i == 64 || i == 79 || i == 126 || i == 190 || i == 252) {
			snprintf(path, sizeof(path), "%s/viz-p%d-%04d.ppm", argv[1], in.palette, ms);
			ppm(path);
		}
	}
	return 0;
}

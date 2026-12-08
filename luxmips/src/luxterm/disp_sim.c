/* SPDX-License-Identifier: GPL-2.0-only */
/* Host stand-in for the projector's framebuffer: 1280x720 in RAM, rows bottom-up exactly as on
 * the device, written out as PNG (stored deflate blocks, no zlib needed). The clock can be moved
 * forward by the simulation. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "lt.h"

static uint32_t fb[SW * SH];
static uint32_t clock_off;
long sim_flush_bytes;

void sim_clock_advance(uint32_t ms) { clock_off += ms; }

uint32_t now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000000u + (uint32_t)(t.tv_nsec / 1000) + clock_off * 1000u;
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
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000) + clock_off;
}

void disp_sim_open(void)
{
	int y;

	for (y = 0; y < SH; y++)
		fbrow[y] = fb + (size_t)(SH - 1 - y) * SW;	/* the panel is mounted upside down */
	memset(fb, 0, sizeof(fb));
}

void disp_flush(void)
{
	if (touch_y1 > touch_y0)
		sim_flush_bytes += (long)(touch_y1 - touch_y0) * SW * 4;
	touch_y0 = SH;
	touch_y1 = 0;
}

int disp_fg(void) { return 1; }
void disp_full_begin(void) {}	/* the simulation's frame is never on a panel mid-paint */
void disp_full_end(void) {}
void disp_area_begin(void) {}
void disp_area_end(int y0, int y1) { (void)y0; (void)y1; }

static uint32_t crc_tab[256];

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n)
{
	if (!crc_tab[1]) {
		uint32_t i, k, v;

		for (i = 0; i < 256; i++) {
			for (v = i, k = 0; k < 8; k++)
				v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
			crc_tab[i] = v;
		}
	}
	c = ~c;
	while (n--)
		c = crc_tab[(c ^ *p++) & 255] ^ (c >> 8);
	return ~c;
}

static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void chunk(FILE *f, const char *type, const uint8_t *d, size_t n)
{
	uint8_t h[8];
	uint32_t c;

	be32(h, (uint32_t)n);
	memcpy(h + 4, type, 4);
	fwrite(h, 1, 8, f);
	if (n)
		fwrite(d, 1, n, f);
	c = crc(0, (const uint8_t *)type, 4);
	c = crc(c, d, n);
	be32(h, c);
	fwrite(h, 1, 4, f);
}

int disp_shot(const char *path)
{
	size_t raw_n = (size_t)SH * (1 + SW * 3), z_n, i, o = 0;
	uint8_t *raw = malloc(raw_n), *z, ihdr[13];
	uint32_t a = 1, b = 0;
	FILE *f;
	int y, x;

	if (!raw)
		return -1;
	for (y = 0; y < SH; y++) {		/* screen row y is framebuffer row SH-1-y */
		uint8_t *r = raw + (size_t)y * (1 + SW * 3);

		r[0] = 0;
		for (x = 0; x < SW; x++) {
			uint32_t p = fbrow[y][x];

			r[1 + x * 3] = (uint8_t)(p >> 16); r[2 + x * 3] = (uint8_t)(p >> 8); r[3 + x * 3] = (uint8_t)p;
		}
	}
	z_n = 2 + raw_n + (raw_n / 65535 + 1) * 5 + 4;
	z = malloc(z_n);
	if (!z) { free(raw); return -1; }
	z[o++] = 0x78; z[o++] = 0x01;
	for (i = 0; i < raw_n; ) {
		size_t n = raw_n - i > 65535 ? 65535 : raw_n - i;

		z[o++] = i + n == raw_n;
		z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8);
		z[o++] = (uint8_t)~n; z[o++] = (uint8_t)(~n >> 8);
		memcpy(z + o, raw + i, n);
		o += n; i += n;
	}
	for (i = 0; i < raw_n; i++) {
		a = (a + raw[i]) % 65521;
		b = (b + a) % 65521;
	}
	be32(z + o, b << 16 | a); o += 4;
	f = fopen(path, "wb");
	if (!f) { free(raw); free(z); return -1; }
	fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
	be32(ihdr, SW); be32(ihdr + 4, SH);
	ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
	chunk(f, "IHDR", ihdr, 13);
	chunk(f, "IDAT", z, o);
	chunk(f, "IEND", NULL, 0);
	fclose(f);
	free(raw); free(z);
	return 0;
}

/* luxtermd built for the host (protocol tests): the screen is the RAM framebuffer */
char disp_err[128];
int disp_show(void) { disp_sim_open(); return 0; }
void disp_hide(void) { }
int disp_vt_signal(int sig) { (void)sig; return 0; }
void disp_fatal_handlers(void) { }

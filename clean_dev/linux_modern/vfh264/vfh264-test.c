/* vfh264-test: decode an Annex-B H.264 file on the HC16xx / D3100 hardware decoder from Linux user
 * space, through /dev/mem, with command queues built by vfh264 (no vendor code involved).
 *
 *   vfh264-test [options] FILE.264 [N]      decode the first N pictures (default: all)
 *	-x ADDR=VAL[,ADDR=VAL...]   set CTRL.scale_en and do these CPU register writes before every
 *	                            queue start (secondary scaler experiments; values are passed as is)
 *	-y OUT.yuv                  also write the frames (yuv420p, output order, cropped)
 *	-t MS                       per-picture timeout (default 500)
 *   vfh264-test --tiled Y.bin C.bin W H CX CY CW CH   host self-test of untile + MD5 (no hardware)
 *
 * stdout: frame MD5s of the untiled pictures in output order, in the format of
 *	ffmpeg -i FILE.264 -f framemd5 -pix_fmt yuv420p -
 * stderr: one line per picture in decoding order: type, slot, POC, hardware time, CTRL_STATE before
 * and after the acknowledge, MB_COUNT.  Exit 0 = all pictures decoded, 2 = timeout or decode error
 * (engine stopped with the reset pulse), 1 = other failure.
 *
 * Memory (all free DDR above Linux's mem=71M, as in vdec-probe/vdec-try.c):
 *	0x05800000 + 2 MiB   bitstream: one access unit at a time, 256-byte aligned
 *	0x05A00000 .. 0x08000000   vfh264 working area: queue, MB neighbour, mbcol, frame buffers
 * Queue start/poll/acknowledge exactly as vdec-try.c; the interrupt controller is never touched. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "vfh264.h"

#define BS_PHYS		0x05800000u
#define BS_SIZE		0x00200000u
#define WORK_PHYS	0x05A00000u
#define WORK_END	0x08000000u
#define MAP_PHYS	BS_PHYS
#define MAP_SIZE	(WORK_END - MAP_PHYS)

static volatile uint32_t *sys, *ve;
#define SYS(o)	sys[(o) / 4]
#define VE(o)	ve[(o) / 4]
#define H(o)	ve[(0x200 + (o)) / 4]

static uint8_t *mem;				/* MAP_PHYS .. WORK_END */
#define VIRT(phys)	(mem + ((phys) - MAP_PHYS))

static struct vfh264 dec;

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* ---- MD5 (RFC 1321) ---- */

struct md5 {
	uint32_t h[4];
	uint64_t n;
	uint8_t buf[64];
};

static const uint32_t md5_k[64] = {
	0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
	0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
	0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
	0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
	0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
	0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
	0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
	0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const uint8_t md5_r[64] = {
	7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
	4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

static void md5_block(struct md5 *m, const uint8_t *p)
{
	uint32_t w[16], a = m->h[0], b = m->h[1], c = m->h[2], d = m->h[3], f, t;
	int i, g;

	for (i = 0; i < 16; i++)
		w[i] = p[4 * i] | p[4 * i + 1] << 8 | p[4 * i + 2] << 16 | (uint32_t)p[4 * i + 3] << 24;
	for (i = 0; i < 64; i++) {
		if (i < 16) {
			f = (b & c) | (~b & d);
			g = i;
		} else if (i < 32) {
			f = (d & b) | (~d & c);
			g = (5 * i + 1) & 15;
		} else if (i < 48) {
			f = b ^ c ^ d;
			g = (3 * i + 5) & 15;
		} else {
			f = c ^ (b | ~d);
			g = (7 * i) & 15;
		}
		t = d;
		d = c;
		c = b;
		f += a + md5_k[i] + w[g];
		b += f << md5_r[i] | f >> (32 - md5_r[i]);
		a = t;
	}
	m->h[0] += a;
	m->h[1] += b;
	m->h[2] += c;
	m->h[3] += d;
}

static void md5_init(struct md5 *m)
{
	m->h[0] = 0x67452301;
	m->h[1] = 0xefcdab89;
	m->h[2] = 0x98badcfe;
	m->h[3] = 0x10325476;
	m->n = 0;
}

static void md5_update(struct md5 *m, const uint8_t *p, size_t n)
{
	size_t used = (size_t)(m->n & 63);

	m->n += n;
	if (used) {
		size_t k = 64 - used < n ? 64 - used : n;

		memcpy(m->buf + used, p, k);
		p += k;
		n -= k;
		if (used + k < 64)
			return;
		md5_block(m, m->buf);
	}
	for (; n >= 64; p += 64, n -= 64)
		md5_block(m, p);
	memcpy(m->buf, p, n);
}

static void md5_final(struct md5 *m, char hex[33])
{
	uint64_t bits = m->n * 8;
	uint8_t pad[72] = { 0x80 };
	int i, k = (int)((55 - (m->n & 63) + 64) % 64) + 1;

	for (i = 0; i < 8; i++)
		pad[k + i] = (uint8_t)(bits >> (8 * i));
	md5_update(m, pad, (size_t)k + 8);
	for (i = 0; i < 16; i++)
		sprintf(hex + 2 * i, "%02x", (m->h[i / 4] >> (8 * (i % 4))) & 0xff);
}

/* ---- tile mode 1 -> raster (docs/linux/reverse/H264_DECODER.md 7.2): 16x32 tiles of 512 bytes in
 * raster order, rows 0,2,1,3 swapped inside each group of four ---- */

static void untile(uint8_t *dst, const volatile uint8_t *src, unsigned wmb, unsigned rows)
{
	unsigned y, tx, w = wmb * 16;

	for (y = 0; y < rows; y++) {
		unsigned dy = y & 31, swz = (dy & ~3u) | ((dy & 1) << 1) | ((dy & 2) >> 1);
		const volatile uint8_t *s = src + (size_t)wmb * 512 * (y >> 5) + swz * 16;

		for (tx = 0; tx < wmb; tx++) {
			const volatile uint32_t *s4 = (const volatile uint32_t *)(s + tx * 512);
			uint32_t *d4 = (uint32_t *)(dst + (size_t)y * w + tx * 16);

			d4[0] = s4[0];			/* word loads: the mapping is uncached */
			d4[1] = s4[1];
			d4[2] = s4[2];
			d4[3] = s4[3];
		}
	}
}

static uint8_t *lin_y, *lin_c, *out_buf;
static size_t lin_size;

/* untile one frame, crop, convert CbCr to planar, MD5; optionally append to yuv */
static void frame_md5(const volatile uint8_t *ty, const volatile uint8_t *tc, unsigned wmb, unsigned h,
		      unsigned cx, unsigned cy, unsigned cw, unsigned ch, char hex[33], size_t *size, FILE *yuv)
{
	unsigned w = wmb * 16, cw2 = (cw + 1) / 2, ch2 = (ch + 1) / 2, x, y;
	uint8_t *o = out_buf;
	struct md5 m;

	if (lin_size < (size_t)w * h) {
		free(lin_y);
		free(lin_c);
		free(out_buf);
		lin_size = (size_t)w * h;
		lin_y = malloc(lin_size);
		lin_c = malloc(lin_size / 2 + w);
		out_buf = malloc(lin_size * 3 / 2 + 2 * w);
		o = out_buf;
		if (!lin_y || !lin_c || !out_buf) {
			fprintf(stderr, "out of memory\n");
			exit(1);
		}
	}
	untile(lin_y, ty, wmb, h);
	untile(lin_c, tc, wmb, h / 2);
	for (y = 0; y < ch; y++, o += cw)
		memcpy(o, lin_y + (size_t)(cy + y) * w + cx, cw);
	for (y = 0; y < ch2; y++)
		for (x = 0; x < cw2; x++)
			*o++ = lin_c[(size_t)(cy / 2 + y) * w + (cx & ~1u) + 2 * x];
	for (y = 0; y < ch2; y++)
		for (x = 0; x < cw2; x++)
			*o++ = lin_c[(size_t)(cy / 2 + y) * w + (cx & ~1u) + 2 * x + 1];
	*size = (size_t)(o - out_buf);
	md5_init(&m);
	md5_update(&m, out_buf, *size);
	md5_final(&m, hex);
	if (yuv)
		fwrite(out_buf, 1, *size, yuv);
}

static void print_header(unsigned w, unsigned h)
{
	printf("#format: frame checksums\n#version: 2\n#hash: MD5\n#software: vfh264-test\n#tb 0: 1/25\n"
	       "#media_type 0: video\n#codec_id 0: rawvideo\n#dimensions 0: %ux%u\n#sar 0: 1/1\n"
	       "#stream#, dts,        pts, duration,     size, hash\n", w, h);
}

/* ---- direct register writes (-x) ---- */

static struct vfh264_reg_write xw[VFH264_MAX_DIRECT];
static int nxw;

static int hook(void *arg, const struct vfh264_picture *pic, struct vfh264_reg_write *w, int max)
{
	int i;

	(void)arg;
	(void)pic;
	for (i = 0; i < nxw && i < max; i++)
		w[i] = xw[i];
	return i;
}

static void reg_write(uint32_t addr, uint32_t value)
{
	if (addr >= 0x18800000u && addr < 0x18801000u)
		SYS(addr - 0x18800000u) = value;
	else if (addr >= 0x18802000u && addr < 0x18803000u)
		VE(addr - 0x18802000u) = value;
	else
		fprintf(stderr, "ignored write outside SYS/VE: %08x\n", addr);
}

static void stop_engine(void)
{
	volatile uint8_t *rst = (volatile uint8_t *)&SYS(0x80);	/* vendor error path, as vdec-try */

	*rst = 0x02;
	usleep(50);
	*rst = 0x00;
	VE(0x00) = 1;
	fprintf(stderr, "engine reset: TOP c0=%08x c4=%08x cc=%08x H264 88=%08x 8c=%08x 90=%08x\n", VE(0xc0), VE(0xc4),
		VE(0xcc), H(0x88), H(0x8c), H(0x90));
}

static int self_test(char **a)		/* --tiled Y.bin C.bin W H CX CY CW CH */
{
	unsigned w = (unsigned)strtoul(a[2], 0, 0), h = (unsigned)strtoul(a[3], 0, 0);
	size_t ny = (size_t)w * 32 * ((h + 31) / 32), nc = (size_t)w * 32 * ((h / 2 + 31) / 32), size;	/* whole tiles */
	uint8_t *y = malloc(ny), *c = malloc(nc);
	FILE *fy = fopen(a[0], "rb"), *fc = fopen(a[1], "rb");
	char hex[33];

	if (!y || !c || !fy || !fc || fread(y, 1, ny, fy) != ny || fread(c, 1, nc, fc) != nc)
		return perror("tiled input"), 1;
	frame_md5(y, c, w / 16, h, (unsigned)strtoul(a[4], 0, 0), (unsigned)strtoul(a[5], 0, 0),
		  (unsigned)strtoul(a[6], 0, 0), (unsigned)strtoul(a[7], 0, 0), hex, &size, NULL);
	printf("0, %10d, %10d, %8d, %8zu, %s\n", 0, 0, 1, size, hex);
	return 0;
}

int main(int argc, char **argv)
{
	struct vfh264_config cfg;
	struct vfh264_picture pic;
	struct vfh264_frame f;
	const char *file = NULL, *yuv_name = NULL;
	FILE *in, *yuv = NULL;
	uint8_t *data;
	uint32_t *aus;
	long fsize;
	int i, n_au, max_pics = -1, timeout_ms = 500, pics = 0, out = 0, header = 0, fd, r;
	double hw_total = 0, hw_max = 0;

	if (argc == 10 && !strcmp(argv[1], "--tiled"))
		return self_test(argv + 2);
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-x") && i + 1 < argc) {
			char *s = argv[++i];

			while (*s && nxw < VFH264_MAX_DIRECT) {
				xw[nxw].addr = (uint32_t)strtoul(s, &s, 0);
				if (*s++ != '=')
					return fprintf(stderr, "-x ADDR=VALUE[,ADDR=VALUE...]\n"), 1;
				xw[nxw++].value = (uint32_t)strtoul(s, &s, 0);
				if (*s == ',')
					s++;
			}
		} else if (!strcmp(argv[i], "-y") && i + 1 < argc) {
			yuv_name = argv[++i];
		} else if (!strcmp(argv[i], "-t") && i + 1 < argc) {
			timeout_ms = atoi(argv[++i]);
		} else if (!file) {
			file = argv[i];
		} else {
			max_pics = atoi(argv[i]);
		}
	}
	if (!file)
		return fprintf(stderr, "usage: vfh264-test [-x ADDR=VAL,...] [-y OUT.yuv] [-t MS] FILE.264 [N]\n"), 1;
	in = fopen(file, "rb");
	if (!in || fseek(in, 0, SEEK_END) || (fsize = ftell(in)) <= 0 || fseek(in, 0, SEEK_SET))
		return perror(file), 1;
	data = malloc((size_t)fsize);
	aus = malloc(sizeof(*aus) * ((size_t)fsize / 4 + 1));
	if (!data || !aus || fread(data, 1, (size_t)fsize, in) != (size_t)fsize)
		return perror(file), 1;
	fclose(in);
	n_au = vfh264_split_au(data, (size_t)fsize, aus, (int)(fsize / 4 + 1));
	if (yuv_name && !(yuv = fopen(yuv_name, "wb")))
		return perror(yuv_name), 1;

	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0)
		return perror("/dev/mem"), 1;
	sys = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18800000);
	ve = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18802000);
	mem = mmap(NULL, MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, MAP_PHYS);
	if ((void *)sys == MAP_FAILED || (void *)ve == MAP_FAILED || (void *)mem == MAP_FAILED)
		return perror("mmap"), 1;
	if (VE(0xc0) & (1u << 29) || (VE(0xcc) & 1))
		fprintf(stderr, "note: queue state before start c0=%08x cc=%08x\n", VE(0xc0), VE(0xcc));

	memset(&cfg, 0, sizeof(cfg));
	cfg.work_phys = WORK_PHYS;
	cfg.work_size = WORK_END - WORK_PHYS;
	cfg.queue_virt = VIRT(WORK_PHYS);
	if (nxw) {
		cfg.scale_en = 1;
		cfg.hook = hook;
	}
	r = vfh264_init(&dec, &cfg);
	if (r)
		return fprintf(stderr, "vfh264_init: %s\n", vfh264_strerror(r)), 1;
	memset(VIRT(WORK_PHYS), 0, 0x200000);		/* queue, MB neighbour, start of mbcol */
	fprintf(stderr, "%s: %ld bytes, %d access units\n", file, fsize, n_au);

	for (i = 0; i <= n_au; i++) {
		double t0, dt;
		uint32_t st0, st1, cnt, mba, len;
		int k, done = 0, err;

		if (i < n_au && (max_pics < 0 || pics < max_pics)) {
			len = (i + 1 < n_au ? aus[i + 1] : (uint32_t)fsize) - aus[i];
			if (len + 0x200 > BS_SIZE)
				return fprintf(stderr, "access unit %d too large (%u bytes)\n", i, len), 1;
			memcpy(VIRT(BS_PHYS), data + aus[i], len);
			memset(VIRT(BS_PHYS) + len, 0, 0x200);	/* window end slack is read by the VLD */
			r = vfh264_decode_au(&dec, data + aus[i], len, BS_PHYS, &pic);
			if (r == VFH264_ERR_NOPIC)
				continue;
			if (r) {
				fprintf(stderr, "access unit %d: %s\n", i, vfh264_strerror(r));
				return 1;
			}
			for (k = 0; k < pic.n_direct; k++)
				reg_write(pic.direct[k].addr, pic.direct[k].value);
			VE(0x00) = 1;
			VE(0x04) = 0;
			VE(0xc0) = (pic.queue_phys & 0x0fffff00u) | 0x10000000u;	/* queue + queue-finished int enable */
			VE(0xc4) = pic.records;
			t0 = now();
			VE(0xc8) = 1;
			while ((dt = now() - t0) < timeout_ms / 1e3)
				if (VE(0xcc) & 1) {
					done = 1;
					break;
				}
			dt = (now() - t0) * 1e3;
			st0 = H(0x88);
			VE(0xc0) = 0;			/* acknowledge as the vendor ISR / vdec-try */
			H(0x88) = 7;
			VE(0xcc) = 1;
			st1 = H(0x88);
			cnt = H(0x8c) & 0xffff;
			mba = H(0x90);
			/* vendor ISR: decode_error read after the acknowledge, picture failed when fewer than half
			 * of its MBs were counted; the state before the acknowledge is checked as well */
			err = !done || ((st0 | st1) & 2) || 2 * cnt < pic.mbs;
			fprintf(stderr, "pic %4d %c%s slot %2d poc %5d slices %2u records %4u: %s %7.3f ms state %08x/%08x mbs %u/%u%s\n",
				pics, pic.type, pic.idr ? " IDR" : "    ", pic.slot, pic.poc, pic.slices, pic.records,
				done ? "done" : "TIMEOUT", dt, st0, st1, cnt, pic.mbs, err ? " ERROR" : cnt != pic.mbs ? " (count differs)" : "");
			if (err) {
				fprintf(stderr, "mba x %u y %u\n", (mba >> 16) & 0x7f, mba & 0x7f);
				stop_engine();
				return 2;
			}
			vfh264_picture_done(&dec, 0);
			hw_total += dt;
			if (dt > hw_max)
				hw_max = dt;
			pics++;
		} else if (i == n_au || (max_pics >= 0 && pics >= max_pics)) {
			vfh264_flush(&dec);		/* end: remaining frames in output order */
			i = n_au;
		}
		while (vfh264_get_output(&dec, &f)) {
			char hex[33];
			size_t size;

			if (!header++)
				print_header(f.crop_w, f.crop_h);
			frame_md5(VIRT(f.y_phys), VIRT(f.c_phys), f.stride_mbs, f.height, f.crop_x, f.crop_y, f.crop_w, f.crop_h,
				  hex, &size, yuv);
			printf("0, %10d, %10d, %8d, %8zu, %s\n", out, out, 1, size, hex);
			fflush(stdout);
			out++;
			vfh264_release(&dec, f.slot);
		}
	}
	fprintf(stderr, "%d pictures decoded, %d output; hardware %.1f ms total, %.3f ms average, %.3f ms max\n", pics, out,
		hw_total, pics ? hw_total / pics : 0.0, hw_max);
	if (yuv)
		fclose(yuv);
	return 0;
}

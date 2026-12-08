/* vdec-try: run ONE command queue on the HC16xx H.264 decoder from Linux user space.
 * First-light tool for docs/linux/reverse/H264_DECODER.md; all buffers live in the DDR above
 * Linux's mem=71M, at the fixed addresses mkqueue.py relocated the queue to.
 *   vdec-try --state                 print clock/reset/decoder registers, change nothing
 *   vdec-try queue.bin bits.bin      load, kick, poll (no interrupt is unmasked), report */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define Q	0x05800000u
#define NEIGH	0x05810000u
#define MBCOL	0x05820000u
#define BS	0x05A00000u
#define FRAMES	0x06000000u
#define FRAME	0x15E000u
#define WORK	0x05800000u
#define WORKLEN	(0x06000000u - WORK + 7 * FRAME)

static volatile uint32_t *sys, *ve;
#define SYS(o)	sys[(o) / 4]
#define VE(o)	ve[(o) / 4]
#define H(o)	ve[(0x200 + (o)) / 4]

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void state(const char *when)
{
	printf("%s: SYS 28=%08x 60=%08x 64=%08x 7c=%08x 80=%08x 84=%08x 3a0=%08x | TOP 00=%08x 04=%08x c0=%08x c4=%08x cc=%08x | "
	       "H264 80=%08x 88=%08x 8c=%08x 90=%08x\n", when, SYS(0x28), SYS(0x60), SYS(0x64), SYS(0x7c), SYS(0x80), SYS(0x84),
	       SYS(0x3a0), VE(0x00), VE(0x04), VE(0xc0), VE(0xc4), VE(0xcc), H(0x80), H(0x88), H(0x8c), H(0x90));
}

static size_t load(const char *path, uint8_t *dst, size_t max)
{
	FILE *f = fopen(path, "rb");
	size_t n = f ? fread(dst, 1, max, f) : 0;

	if (f)
		fclose(f);
	return n;
}

int main(int argc, char **argv)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	uint8_t *w;
	size_t nq, nb, i;
	double t0;
	int done = 0;

	if (fd < 0)
		return perror("/dev/mem"), 1;
	sys = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18800000);
	ve = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x18802000);
	if ((void *)sys == MAP_FAILED || (void *)ve == MAP_FAILED)
		return perror("mmap regs"), 1;
	state("before");
	if (argc < 3)
		return 0;
	w = mmap(NULL, WORKLEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, WORK);
	if (w == MAP_FAILED)
		return perror("mmap work"), 1;
	if (VE(0xc0) & (1u << 29) || (VE(0xc4) >> 16) != (VE(0xc4) & 0xffff && 0)) { /* informative only */ }
	memset(w + (Q - WORK), 0, 0x10000);
	memset(w + (NEIGH - WORK), 0, 0xF000);
	memset(w + (MBCOL - WORK), 0, 0x1A0000);
	memset(w + (BS - WORK), 0, 0x100000);
	for (i = 0; i < 7; i++) {			/* recognisable fill: what the decoder did not write stays */
		memset(w + (FRAMES - WORK) + i * FRAME, i ? 0x10 : 0x55, 0xE6000);
		memset(w + (FRAMES - WORK) + i * FRAME + 0xE6000, i ? 0x80 : 0xAA, 0x78000);
	}
	/* argv: queue0 bits0 [queue1 bits1 ...]; bitstream k goes to BS + k * 1 MiB (mkqueue.py layout) */
	for (i = 0; 2 * i + 2 < (size_t)argc; i++) {
		nb = load(argv[2 * i + 2], w + (BS - WORK) + i * 0x100000, 0xFF000);
		printf("bitstream %zu: %zu bytes at 0x%08x\n", i, nb, BS + (unsigned)i * 0x100000);
	}
	msync(w, WORKLEN, MS_SYNC);
	for (i = 0; 2 * i + 1 < (size_t)argc; i++) {
		memset(w + (Q - WORK), 0, 0x10000);
		nq = load(argv[2 * i + 1], w + (Q - WORK), 0x10000) / 8;
		msync(w + (Q - WORK), 0x10000, MS_SYNC);
		if (!nq)
			return 1;
		VE(0x00) = 1;
		VE(0x04) = 0;
		VE(0xc0) = (Q & 0x0fffff00u) | 0x10000000u;	/* queue address + queue-finished interrupt enable */
		VE(0xc4) = (uint32_t)nq;
		done = 0;
		t0 = now();
		VE(0xc8) = 1;
		while (now() - t0 < 1.0)
			if (VE(0xcc) & 1) {
				done = 1;
				break;
			}
		printf("picture %zu (%zu records): %s after %.3f ms; ", i, nq, done ? "finished" : "TIMEOUT", (now() - t0) * 1e3);
		VE(0xc0) = 0;
		H(0x88) = 7;
		VE(0xcc) = 1;
		printf("CTRL_STATE=%08x MB_COUNT=%u mb_y=%u\n", H(0x88), H(0x8c) & 0xffff, H(0x90) & 0xff);
		if (!done) {				/* stop the engine: vendor error path */
			volatile uint8_t *rst = (volatile uint8_t *)&SYS(0x80);

			*rst = 0x02;
			usleep(50);
			*rst = 0x00;
			VE(0x00) = 1;
			state("reset ");
			return 2;
		}
	}
	return done ? 0 : 2;
}

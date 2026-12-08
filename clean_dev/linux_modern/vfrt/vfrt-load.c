// SPDX-License-Identifier: GPL-2.0-only
/* vfrt-load: load, start and talk to the second-CPU firmware from Linux.
 *
 *   vfrt-load start STAGE0.bin IMAGE.bin   put both into RAM and start the SCPU on them without a
 *                                          reset: from the launcher's boot loop (first start per boot)
 *                                          or by EXEC through a running vfrt (reload)
 *   vfrt-load status                       shared page, SCPU program counter, log
 *   vfrt-load freq                         measure the SCPU clock from CP0 Count
 *   vfrt-load ping N | peek ADDR | poke ADDR VALUE | park | stop
 *
 * Everything goes through /dev/mem (uncached): the firmware lives in RAM above the
 * kernel's mem= limit. Rules learnt on the hardware: enter RAM code through KSEG0
 * only, and always through the resident stage 0 so stale I-cache lines are dropped.
 */
#define _GNU_SOURCE
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "libvfrt.h"

static int memfd;
static struct vfrt V;

static void *map(uint32_t phys, size_t len)
{
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, phys);

	if (p == MAP_FAILED) {
		perror("vfrt-load: mmap /dev/mem");
		exit(1);
	}
	return p;
}

static void msleep(unsigned ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static long slurp(const char *path, uint8_t *buf, size_t max)
{
	int fd = open(path, O_RDONLY);
	uint8_t more;
	long n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, max);
	if (n == (long)max && read(fd, &more, 1) == 1)
		n = -1;		/* longer than the buffer: never stage a cut-off image */
	close(fd);
	return n;
}

static int command(volatile struct vfrt_shared *sh, uint32_t cmd, uint32_t a0, uint32_t a1, uint32_t *resp)
{
	uint32_t seq = sh->cmd_seq + 1;
	int i;

	if (sh->magic != VFRT_MAGIC || sh->state != 1) {
		fprintf(stderr, "vfrt-load: firmware is not running\n");
		return -1;
	}
	sh->cmd = cmd;
	sh->cmd_arg0 = a0;
	sh->cmd_arg1 = a1;
	sh->cmd_seq = seq;
	for (i = 0; i < 200; i++) {
		if (sh->resp_seq == seq) {
			if (resp)
				*resp = sh->resp;
			return 0;
		}
		msleep(1);
	}
	fprintf(stderr, "vfrt-load: no answer to command %u\n", cmd);
	return -1;
}

static void status(volatile uint32_t *sys, volatile struct vfrt_shared *sh)
{
	uint32_t w = sh->log_wr, i, n = w < sizeof(sh->log) ? w : sizeof(sh->log);

	printf("scpu: reset-reg=0x%08x pc=0x%08x pc=0x%08x\n", sys[SYS_RESET / 4], sys[SYS_PC / 4], sys[SYS_PC / 4]);
	if (sh->magic != VFRT_MAGIC) {
		printf("vfrt: not running (magic 0x%08x)\n", sh->magic);
		return;
	}
	printf("vfrt: v%u state=%u heartbeat=%u ticks=%u count=0x%08x\n", sh->version, sh->state,
	       sh->heartbeat, sh->ticks, sh->count);
	printf("cp0:  prid=0x%08x config=0x%08x config1=0x%08x status=0x%08x cause=0x%08x ebase=0x%08x (wanted 0x%08x)\n",
	       sh->prid, sh->config, sh->config1, sh->status, sh->cause, sh->ebase, sh->ebase_written);
	printf("trap: unexpected=%u last cause=0x%08x epc=0x%08x\n", sh->exc_count, sh->exc_cause, sh->exc_epc);
	printf("log:\n");
	for (i = w - n; i != w; i++)
		putchar(sh->log[i % sizeof(sh->log)]);
}

int main(int argc, char **argv)
{
	volatile uint32_t *sys;
	volatile struct vfrt_shared *sh;
	uint32_t r = 0;

	if (argc < 2)
		goto usage;
	if (vfrt_open(&V)) {
		perror("vfrt-load: /dev/mem");
		return 1;
	}
	memfd = V.fd;
	sys = V.sys;
	sh = V.sh;

	if (strcmp(argv[1], "status") && strcmp(argv[1], "freq")) {
		/* Starting the first image also works before a ring exists. */
		V.ownerfd = open(VFRT_LOCK_DIR "/vfrt.client.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
		V.ringfd = open(VFRT_LOCK_DIR "/vfrt.ring.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
		if (V.ownerfd < 0 || vfrt_flock(V.ownerfd, LOCK_EX | LOCK_NB) ||
		    V.ringfd < 0 || vfrt_flock(V.ringfd, LOCK_EX | LOCK_NB)) {
			fprintf(stderr, "vfrt-load: second CPU in use or lock unavailable\n");
			return 1;
		}
	}
	if (!strcmp(argv[1], "start") && argc == 4) {
		int rc = vfrt_load(&V, argv[2], argv[3]);

		if (rc < 0)
			return 1;
		printf("start: %s\n", V.mode);
		status(sys, sh);
		return rc;
	}
	if (!strcmp(argv[1], "job") && argc >= 3) {	/* job FN [a0..a5] */
		uint32_t a[6] = { 0 }, t;
		int k;

		if (!vfrt_ready(&V)) {
			fprintf(stderr, "vfrt-load: firmware is not running\n");
			return 1;
		}
		for (k = 0; k < 6 && 3 + k < argc; k++)
			a[k] = (uint32_t)strtoul(argv[3 + k], NULL, 0);
		t = vfrt_submit(&V, (uint32_t)strtoul(argv[2], NULL, 0), a);
		printf("job %s -> 0x%08x\n", argv[2], vfrt_wait(&V, t));
		return 0;
	}
	if (!strcmp(argv[1], "bench")) {		/* both CPUs on the same integer loop */
		uint32_t n = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 20000000u, a[6] = { n }, t, x = 1, i;
		volatile uint32_t sink;
		double t0, t1, t2, t3;

		if (!vfrt_ready(&V)) {
			fprintf(stderr, "vfrt-load: firmware is not running\n");
			return 1;
		}
		t0 = now();
		t = vfrt_submit(&V, 3, a);
		vfrt_wait(&V, t);
		t1 = now();
		for (i = 0; i < n; i++)
			x = x * 1103515245u + 12345u;
		sink = x;
		t2 = now();
		t = vfrt_submit(&V, 3, a);
		for (i = 0; i < n; i++)
			x = x * 1103515245u + 12345u;
		sink = x;
		vfrt_wait(&V, t);
		t3 = now();
		(void)sink;
		printf("%u iterations: SCPU alone %.1f ms, main CPU alone %.1f ms, both at once %.1f ms -> %.2fx\n",
		       n, (t1 - t0) * 1e3, (t2 - t1) * 1e3, (t3 - t2) * 1e3, ((t1 - t0) + (t2 - t1)) / (t3 - t2));
		return 0;
	}
	if (!strcmp(argv[1], "stage") && argc == 3) {	/* only refill staging (recovery of a reload loop) */
		static uint8_t img[VFRT_IMAGE_MAX];
		long n1 = slurp(argv[2], img, sizeof(img));
		volatile struct vfrt_boot *bb = (volatile struct vfrt_boot *)((volatile uint8_t *)sh + VFRT_BOOT_OFF);
		uint8_t *st = map(VFRT_STAGING_PHYS, VFRT_IMAGE_MAX);

		if (n1 <= (long)VFRT_ENTRY_OFFSET)
			return 1;
		n1 = (n1 + 3) & ~3L;
		memcpy(st, img, (size_t)n1);
		bb->len = (uint32_t)n1;
		printf("staged %ld bytes\n", n1);
		return 0;
	}
	if (!strcmp(argv[1], "status")) {
		status(sys, sh);
		return 0;
	}
	if (!strcmp(argv[1], "freq")) {
		uint32_t c0, c1, t0k, t1k;
		double t0, t1;

		if (sh->magic != VFRT_MAGIC || sh->state != 1) {
			fprintf(stderr, "vfrt-load: firmware is not running\n");
			return 1;
		}
		c0 = sh->count; t0 = now(); t0k = sh->ticks;
		msleep(1000);
		c1 = sh->count; t1 = now(); t1k = sh->ticks;
		printf("CP0 Count: %.0f/s -> SCPU pipeline clock about %.1f MHz; timer ticks %.1f/s\n",
		       (c1 - c0) / (t1 - t0), 2.0 * (c1 - c0) / (t1 - t0) / 1e6, (t1k - t0k) / (t1 - t0));
		return 0;
	}
	if (!strcmp(argv[1], "ping") && argc == 3) {
		uint32_t v = (uint32_t)strtoul(argv[2], NULL, 0);

		if (command(sh, VFRT_CMD_PING, v, 0, &r))
			return 1;
		printf("ping %u -> %u\n", v, r);
		return r == v + 1 ? 0 : 1;
	}
	if (!strcmp(argv[1], "peek") && argc == 3) {
		if (command(sh, VFRT_CMD_PEEK, (uint32_t)strtoul(argv[2], NULL, 0), 0, &r))
			return 1;
		printf("0x%08x\n", r);
		return 0;
	}
	if (!strcmp(argv[1], "poke") && argc == 4)
		return command(sh, VFRT_CMD_POKE, (uint32_t)strtoul(argv[2], NULL, 0),
			       (uint32_t)strtoul(argv[3], NULL, 0), &r) ? 1 : 0;
	if (!strcmp(argv[1], "park")) {
		if (command(sh, VFRT_CMD_PARK, 0, 0, &r))
			return 1;
		msleep(20);
		status(sys, sh);
		return 0;
	}
	if (!strcmp(argv[1], "stop")) {
		sys[SYS_RESET / 4] = sys[SYS_RESET / 4] & ~0x12u;
		sh->magic = 0;
		printf("scpu held in reset\n");
		return 0;
	}
usage:
	fprintf(stderr, "usage: vfrt-load start STAGE0 IMAGE | stage IMAGE | job FN [ARGS] | bench [N] | status | freq | ping N | peek ADDR | poke ADDR VAL | park | stop\n");
	return 2;
}

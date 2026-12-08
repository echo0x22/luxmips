/* SPDX-License-Identifier: GPL-2.0-only */
/* libvfrt: use the D3100's second CPU from a Linux program (header only, /dev/mem).
 *
 *   struct vfrt v;
 *   if (!vfrt_open(&v) && vfrt_ready(&v) && !vfrt_claim(&v) &&
 *       !vfrt_flock(v.ringfd, LOCK_EX)) {
 *           uint32_t t = vfrt_submit(&v, 3, (uint32_t[6]){ 1000000 });
 *           ... work on this CPU meanwhile ...
 *           uint32_t r = vfrt_wait(&v, t);
 *           vfrt_flock(v.ringfd, LOCK_UN);
 *   }
 *   vfrt_close(&v);
 *
 * Shared buffers: v.app (uncached view) at physical VFRT_APP_PHYS; the SCPU side sees the same
 * memory (invalidate / write back its cache in the kernel, see vfrt_rt.h). A load never resets
 * the core: first start per boot patches the launcher's boot loop, later loads go through EXEC.
 */
#ifndef LIBVFRT_H
#define LIBVFRT_H
#include <sys/mman.h>
#include <sys/file.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "vfrt.h"

#define SYS_PHYS	0x18800000u
#define SYS_DTBPTR	0x004	/* scratch pointer register: firmware entry for stage 0 */
#define SYS_PC		0x0a8	/* live SCPU program counter */
#define SYS_RESET	0x220	/* bit 1: 0 = SCPU held in reset, 1 = running; bit 4 reads 1 after the
				 * SCPU executed `wait` and must be written back as 0 or the reset
				 * request is ignored (seen on the device) */
#define SYS_VECTOR	0x280	/* four boot instructions */

/* Header only: a program seldom calls every helper, so none of them is reported as unused. */
#define VFRT_FN	static __attribute__((unused))

struct vfrt {
	int fd, ownerfd, ringfd;
	volatile uint32_t *sys;
	volatile struct vfrt_shared *sh;
	volatile struct vfrt_ring *ring;
	volatile uint8_t *app;		/* VFRT_APP_PHYS, uncached */
	const char *mode;		/* how the last load went */
};

VFRT_FN void *vfrt_map(struct vfrt *v, uint32_t phys, size_t len)
{
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, v->fd, phys);

	return p == MAP_FAILED ? NULL : p;
}

VFRT_FN void vfrt_msleep(unsigned ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&t, NULL);
}

#ifndef VFRT_LOCK_DIR
#define VFRT_LOCK_DIR "/run"
#endif

/* The decoder state and the game renderer are each single-instance services. Give a client
 * the session or let it fall back immediately. Keep the legacy producer lock separate so
 * old audio clients can still submit between short graphics batches on the resident image. */
VFRT_FN int vfrt_flock(int fd, int op)
{
	int r;
	do r = flock(fd, op); while (r < 0 && errno == EINTR);
	return r;
}

VFRT_FN int vfrt_claim(struct vfrt *v)
{
	v->ownerfd = open(VFRT_LOCK_DIR "/vfrt.client.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (v->ownerfd < 0 || vfrt_flock(v->ownerfd, LOCK_EX | LOCK_NB) < 0)
		return -1;
	v->ringfd = open(VFRT_LOCK_DIR "/vfrt.ring.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	if (v->ringfd < 0 || vfrt_flock(v->ringfd, LOCK_EX | LOCK_NB) < 0)
		return -1;
	/* An earlier client may have died while its job was running. Its buffers belong
	 * to that job until the tail catches up, even though the kernel released its flock. */
	for (int i = 0; v->ring->head != v->ring->tail && i < 200; i++)
		vfrt_msleep(1);
	int idle = v->ring->head == v->ring->tail;
	vfrt_flock(v->ringfd, LOCK_UN);
	return idle ? 0 : -1;
}

VFRT_FN void vfrt_close(struct vfrt *v)
{
	if (v->app) munmap((void *)v->app, VFRT_APP_SIZE);
	if (v->sh) munmap((void *)v->sh, 0x1000);
	if (v->sys) munmap((void *)v->sys, 0x1000);
	if (v->fd >= 0) close(v->fd);
	if (v->ringfd >= 0) close(v->ringfd);
	if (v->ownerfd >= 0) close(v->ownerfd);
	memset(v, 0, sizeof(*v));
	v->fd = v->ringfd = v->ownerfd = -1;
}

VFRT_FN int vfrt_open(struct vfrt *v)
{
	memset(v, 0, sizeof(*v));
	v->ownerfd = v->ringfd = -1;
	v->fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (v->fd < 0)
		return -1;
	v->sys = vfrt_map(v, SYS_PHYS, 0x1000);
	v->sh = vfrt_map(v, VFRT_SHARED_PHYS, 0x1000);
	v->app = vfrt_map(v, VFRT_APP_PHYS, VFRT_APP_SIZE);
	if (!v->sys || !v->sh || !v->app)
		return -1;
	v->ring = (volatile struct vfrt_ring *)((volatile uint8_t *)v->sh + VFRT_JOB_OFF);
	return 0;
}

/* firmware main loop alive (heartbeat moving) */
VFRT_FN int vfrt_ready(struct vfrt *v)
{
	uint32_t hb;

	if (v->sh->magic != VFRT_MAGIC || v->sh->state != 1)
		return 0;
	hb = v->sh->heartbeat;
	vfrt_msleep(2);
	return v->sh->heartbeat != hb;
}

/* plain static (vfrt_load always uses it): vfrt-load's own slurp() still folds into this one */
static long vfrt_slurp(const char *path, uint8_t *buf, size_t max)
{
	int fd = open(path, O_RDONLY);
	uint8_t more;
	long n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, max);
	if (n == (long)max && read(fd, &more, 1) == 1)
		n = -1;		/* longer than the buffer: never run a cut-off image */
	close(fd);
	return n;
}

VFRT_FN int vfrt_command(struct vfrt *v, uint32_t cmd, uint32_t a0, uint32_t a1, uint32_t *resp)
{
	volatile struct vfrt_shared *sh = v->sh;
	uint32_t seq = sh->cmd_seq + 1;
	int i;

	if (sh->magic != VFRT_MAGIC || sh->state != 1)
		return -1;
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
		vfrt_msleep(1);
	}
	return -1;
}

/* Put stage 0 and a firmware image into RAM and run it, without resetting the core.
 * 0 = running, 1 = did not come up, -1 = refused (SCPU in an unknown state: reboot the SoC). */
VFRT_FN int vfrt_load(struct vfrt *v, const char *stage0, const char *image)
{
	static uint8_t s0[4096], img[VFRT_IMAGE_MAX];
	volatile uint32_t *sys = v->sys;
	volatile struct vfrt_shared *sh = v->sh;
	long n0 = vfrt_slurp(stage0, s0, sizeof(s0)), n1 = vfrt_slurp(image, img, sizeof(img));
	uint8_t *p0 = vfrt_map(v, VFRT_STAGE0_PHYS, 0x1000);
	volatile struct vfrt_boot *bb = (volatile struct vfrt_boot *)((volatile uint8_t *)sh + VFRT_BOOT_OFF);
	uint32_t pc = sys[SYS_PC / 4], entry = (0x80000000u | VFRT_IMAGE_PHYS) + VFRT_ENTRY_OFFSET;
	int i, looping = 0, running, mode, rc;

	if (!p0 || n0 <= 0 || n0 > 0x100 || n1 <= (long)VFRT_ENTRY_OFFSET)
		return -1;
	n1 = (n1 + 3) & ~3L;
	/* Where is the SCPU? (a) still in the launcher's boot loop (first start this boot):
	 * PC on the register-backed boot instructions, which are the launcher's;
	 * (b) running vfrt: heartbeat moving; (c) anything else. */
	for (i = 0; i < 8; i++) {
		pc = sys[SYS_PC / 4];
		looping += pc >= 0xbfc00000u && pc <= 0xbfc0000cu;
	}
	looping = looping == 8 && sys[SYS_VECTOR / 4 + 2] == 0x1000ffffu && (sys[SYS_RESET / 4] & 2u);
	running = vfrt_ready(v);
	mode = running ? 'R' : looping ? 'L' : getenv("VFRT_FORCE_RESET") ? 'F' : 0;
	if (!mode) {
		fprintf(stderr, "vfrt: the SCPU is neither in the boot loop nor running vfrt (pc 0x%08x);\n"
			"  a reset start hangs it 1 time in 2 - reboot the SoC, or set VFRT_FORCE_RESET=1\n", pc);
		munmap(p0, 0x1000);
		return -1;
	}
	if (memcmp(p0, s0, (size_t)n0)) {
		int used = 0;

		for (i = 0; i < n0; i++)
			used |= p0[i];
		if (used && mode != 'L')
			fprintf(stderr, "vfrt: WARNING stage 0 differs from the resident copy; "
				"its stale I-cache lines may run until the SoC reboots\n");
		memcpy(p0, s0, (size_t)n0);
	}
	munmap(p0, 0x1000);
	if (mode == 'R') {			/* reload through the running firmware: no reset */
		uint8_t *st = vfrt_map(v, VFRT_STAGING_PHYS, VFRT_IMAGE_MAX);

		if (!st)
			return -1;
		memcpy(st, img, (size_t)n1);
		munmap(st, VFRT_IMAGE_MAX);
		bb->src = VFRT_STAGING_PHYS;
		bb->dst = VFRT_IMAGE_PHYS;
		bb->len = (uint32_t)n1;
		sys[SYS_DTBPTR / 4] = entry;
		if (vfrt_command(v, VFRT_CMD_EXEC, 0, 0, NULL))
			return 1;
	} else {
		uint8_t *p1 = vfrt_map(v, VFRT_IMAGE_PHYS, VFRT_IMAGE_MAX);

		if (!p1)
			return -1;
		memcpy(p1, img, (size_t)n1);
		munmap(p1, VFRT_IMAGE_MAX);
		memset((void *)sh, 0, 0x1000);
		sys[SYS_DTBPTR / 4] = entry;
		if (mode == 'L') {
			/* The SCPU runs "b . ; sb t1,0x6b(t0)" from the boot-instruction registers
			 * (uncached, refetched every turn). Swap the delay slot for "lui t0,hi(stage 0)"
			 * and then the branch for "jr t0": it walks into stage 0 by itself. */
			sys[SYS_VECTOR / 4 + 3] = 0x3c080000u | ((0x80000000u | VFRT_STAGE0_PHYS) >> 16);
			vfrt_msleep(2);
			sys[SYS_VECTOR / 4 + 2] = 0x01000008u;			/* jr t0 */
		} else {			/* forced: the old reset start */
			sys[SYS_RESET / 4] = sys[SYS_RESET / 4] & ~0x12u;
			vfrt_msleep(5);
			sys[SYS_VECTOR / 4 + 0] = 0x3c080000u | ((0x80000000u | VFRT_STAGE0_PHYS) >> 16);
			sys[SYS_VECTOR / 4 + 1] = 0x01000008u;
			sys[SYS_VECTOR / 4 + 2] = 0;
			sys[SYS_VECTOR / 4 + 3] = 0;
			sys[SYS_RESET / 4] = (sys[SYS_RESET / 4] & ~0x10u) | 2u;
		}
	}
	for (i = 0; i < 100 && !(sh->magic == VFRT_MAGIC && sh->state == 1); i++)
		vfrt_msleep(10);
	v->mode = mode == 'R' ? "reload through EXEC" : mode == 'L' ? "boot loop patched" : "reset (forced)";
	rc = sh->magic == VFRT_MAGIC ? 0 : 1;
	return rc;
}

/* queue a job; returns its ticket. Blocks while the ring is full. */
VFRT_FN uint32_t vfrt_submit(struct vfrt *v, uint32_t fn, const uint32_t a[6])
{
	volatile struct vfrt_ring *r = v->ring;
	uint32_t h = r->head, k;

	while (h - r->tail >= VFRT_JOBS)
		sched_yield();
	r->job[h % VFRT_JOBS].fn = fn;
	for (k = 0; k < 6; k++)
		r->job[h % VFRT_JOBS].a[k] = a ? a[k] : 0;
	__sync_synchronize();
	r->head = h + 1;
	return h;
}

VFRT_FN int vfrt_done(struct vfrt *v, uint32_t ticket) { return (int32_t)(v->ring->tail - ticket) > 0; }

/* wait for a job (spins: jobs are short) and return its result */
VFRT_FN uint32_t vfrt_wait(struct vfrt *v, uint32_t ticket)
{
	while (!vfrt_done(v, ticket))
		;
	return v->ring->job[ticket % VFRT_JOBS].ret;
}
#endif

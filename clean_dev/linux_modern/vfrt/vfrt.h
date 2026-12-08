/* SPDX-License-Identifier: GPL-2.0-only */
/* vfrt: our firmware for the D3100's second CPU. Shared layout, Linux <-> SCPU. */
#ifndef VFRT_H
#define VFRT_H
#include <stdint.h>

/* Physical addresses. All above the kernel's mem=71M and the 4 MiB framebuffer. */
#define VFRT_STAGE0_PHYS	0x04f70000u	/* resident stage 0, v2 (copy + cache flush); 64 KiB aligned
						 * so one `lui` reaches it from the boot loop */
#define VFRT_STAGE0_COPY	0x40u		/* stage 0 entry B: copy the image, then entry A */
#define VFRT_IMAGE_PHYS		0x05000000u	/* firmware image: vectors, then code */
#define VFRT_IMAGE_MAX		0x000f0000u
#define VFRT_SHARED_PHYS	0x05100000u	/* one page, both sides access it uncached */
#define VFRT_BOOT_OFF		0x800u		/* boot block in the shared page, read by stage 0 entry B */
#define VFRT_STAGING_PHYS	0x05200000u	/* a new image waits here until stage 0 copies it */
#define VFRT_APP_PHYS		0x05300000u	/* buffers shared by an app and its kernels ... */
#define VFRT_APP_SIZE		0x004ff000u	/* ... up to 0x057FF000; luxplay/lxrx own 0x05400000 up
						 * while they run (only audio + menu stay below) */
#define VFRT_JOBS		16u		/* job ring entries (power of two) */
#define VFRT_JOB_OFF		0xa00u		/* job ring in the shared page */
#define VFRT_ENTRY_OFFSET	0x400u		/* _start, after the exception vectors */

#define VFRT_MAGIC		0x54524656u	/* "VFRT" */
#define VFRT_VERSION		3u

/* The resident renderer has its own range. HELLO identifies the layout of its records. */
#define VFRT_CUBE_BASE		0x300u
#define VFRT_CUBE_HELLO		0x303u
#define VFRT_CUBE_ABI		0x4c430001u

enum { VFRT_CMD_NONE, VFRT_CMD_PING, VFRT_CMD_PARK, VFRT_CMD_PEEK, VFRT_CMD_POKE, VFRT_CMD_EXEC };

/* at VFRT_SHARED_PHYS + VFRT_BOOT_OFF: what stage 0 entry B copies (physical addresses) */
struct vfrt_boot {
	uint32_t src, dst, len;		/* len in bytes, multiple of 4 */
};

struct vfrt_shared {
	uint32_t magic, version;
	uint32_t state;			/* 1 = main loop running, 2 = parked */
	uint32_t heartbeat;		/* main-loop iterations */
	uint32_t ticks;			/* timer interrupts taken */
	uint32_t count;			/* CP0 Count snapshot (pipeline clock / 2) */
	uint32_t prid, config, config1, status, cause, ebase;
	uint32_t ebase_written;		/* what we tried to put into EBase */
	uint32_t exc_cause, exc_epc, exc_count;	/* last unexpected exception */
	uint32_t cmd, cmd_arg0, cmd_arg1, cmd_seq;	/* Linux writes, cmd_seq last */
	uint32_t resp, resp_seq;			/* SCPU answers */
	uint32_t log_wr;
	char log[1024];
};

/* Job ring at VFRT_SHARED_PHYS + VFRT_JOB_OFF, uncached on both sides. Linux fills
 * job[head % VFRT_JOBS] and then increments head; the SCPU runs jobs in order, stores each
 * result in .ret and increments tail. Kernel numbers index the firmware's vfrt_kernels[]. */
struct vfrt_job {
	uint32_t fn;
	uint32_t a[6];
	uint32_t ret;
};
struct vfrt_ring {
	uint32_t head, tail;
	uint32_t nkernels;		/* firmware: how many kernels it has */
	uint32_t pad;
	struct vfrt_job job[VFRT_JOBS];
};

/* firmware side (SCPU) */
typedef uint32_t (*vfrt_kernel_t)(const uint32_t *a);
#endif

// SPDX-License-Identifier: GPL-2.0-only
/* vfrt: first C firmware on the D3100's second CPU (24KE-class, CPUNum 0).
 * Skeleton: runtime, exception/interrupt entry, CP0 timer tick, a shared page
 * for status, a log and a tiny command channel from Linux. No drivers yet.
 */
#include "vfrt_rt.h"

#define SH ((volatile struct vfrt_shared *)(0xa0000000u | VFRT_SHARED_PHYS))	/* uncached */
#define RING ((volatile struct vfrt_ring *)(0xa0000000u | VFRT_SHARED_PHYS | VFRT_JOB_OFF))

#define mfc0(reg, sel) ({ uint32_t __v; \
	__asm__ volatile("mfc0 %0, $" #reg ", " #sel : "=r"(__v)); __v; })
#define mtc0(reg, sel, v) do { \
	__asm__ volatile("mtc0 %0, $" #reg ", " #sel "\n\tehb" : : "r"((uint32_t)(v))); } while (0)

extern char _vectors[];
static uint32_t tick_interval;
static int irqs_on;

static void log_puts(const char *s)
{
	uint32_t w = SH->log_wr;

	while (*s) {
		SH->log[w % sizeof(SH->log)] = *s++;
		w++;
	}
	SH->log_wr = w;
}

static void log_hex(const char *name, uint32_t v)
{
	char b[12];
	int i;

	for (i = 0; i < 8; i++) {
		uint32_t n = (v >> (28 - 4 * i)) & 15;

		b[i] = (char)(n < 10 ? '0' + n : 'a' + n - 10);
	}
	b[8] = '\n';
	b[9] = 0;
	log_puts(name);
	log_puts("=");
	log_puts(b);
}

void vfrt_log(const char *s) { log_puts(s); }

/* Called from the assembly stub with Cause and EPC; returns the EPC to resume at. */
uint32_t vfrt_trap(uint32_t cause, uint32_t epc)
{
	if (((cause >> 2) & 31) == 0 && (cause & (1u << 15))) {	/* interrupt, IP7 = CP0 timer */
		mtc0(11, 0, mfc0(9, 0) + tick_interval);		/* rearm Compare, clears TI */
		SH->ticks++;
		return epc;
	}
	SH->exc_cause = cause;
	SH->exc_epc = epc;
	SH->exc_count++;
	return epc + 4;		/* skip the faulting instruction; good enough for a skeleton */
}

void vfrt_main(void)
{
	uint32_t seq, ebase;

	SH->magic = 0;
	seq = SH->cmd_seq;	/* a command pending from before (the EXEC that started us) is done */
	SH->version = VFRT_VERSION;
	SH->log_wr = 0;
	SH->prid = mfc0(15, 0);
	SH->config = mfc0(16, 0);
	SH->config1 = mfc0(16, 1);
	SH->status = mfc0(12, 0);
	SH->cause = mfc0(13, 0);
	log_puts("vfrt: hello from the second CPU\n");

	/* Exception base to our own vectors. Only if EBase really took the value do we
	 * drop BEV; otherwise vectors would live in Linux's memory at 0x80000000. */
	ebase = (uint32_t)_vectors;
	SH->ebase_written = ebase;
	mtc0(15, 1, ebase);
	SH->ebase = mfc0(15, 1);
	log_hex("ebase", SH->ebase);
	if ((SH->ebase & 0x3ffff000u) == (ebase & 0x3ffff000u)) {
		uint32_t st;

		tick_interval = 1000000;			/* Count units; rate measured from Linux */
		mtc0(13, 0, 1u << 23);				/* Cause.IV: interrupts at +0x200 */
		mtc0(11, 0, mfc0(9, 0) + tick_interval);
		st = mfc0(12, 0);
		st &= ~((1u << 22) | (1u << 2) | (1u << 1) | 0xff00u);	/* clear BEV, ERL, EXL, IM */
		st |= (1u << 15) | 1u;					/* IM7 (timer) + IE */
		mtc0(12, 0, st);
		irqs_on = 1;
		log_puts("vfrt: own vectors, timer interrupt on\n");
	} else {
		log_puts("vfrt: EBase not writable, staying with BEV, no interrupts\n");
	}
	SH->status = mfc0(12, 0);
	RING->tail = RING->head;		/* jobs queued for an earlier firmware are dropped */
	RING->nkernels = vfrt_nkernels;
	__asm__ volatile("sync" : : : "memory");
	SH->state = 1;
	SH->magic = VFRT_MAGIC;
	for (;;) {
		uint32_t d;

		SH->heartbeat++;
		SH->count = mfc0(9, 0);
		while (RING->tail != RING->head) {	/* jobs first: this is what the core is for */
			volatile struct vfrt_job *j = &RING->job[RING->tail % VFRT_JOBS];
			uint32_t a[6], fn = j->fn, k;

			for (k = 0; k < 6; k++)
				a[k] = j->a[k];
			j->ret = fn < vfrt_nkernels && vfrt_kernels[fn] ? vfrt_kernels[fn](a) : 0xffffffffu;	/* merged tables have gaps */
			RING->tail++;
		}
		for (d = 0; d < 256; d++)	/* poll the uncached page ~1 us apart, not flat out */
			__asm__ volatile("nop");
		if (SH->cmd_seq != seq) {
			uint32_t cmd = SH->cmd, a0 = SH->cmd_arg0, a1 = SH->cmd_arg1, r = 0;

			seq = SH->cmd_seq;
			if (cmd == VFRT_CMD_EXEC) {
				/* Reload: Linux put the new image in staging, the boot block and the new
				 * entry in SYS 0x04. Interrupts off (the vectors are about to be
				 * overwritten), answer, then stage 0 entry B copies and starts it. The
				 * core is never reset. */
				mtc0(12, 0, mfc0(12, 0) & ~1u);
				SH->state = 3;
				SH->magic = 0;
				SH->resp = 0;
				SH->resp_seq = seq;
				((void (*)(void))(0x80000000u | (VFRT_STAGE0_PHYS + VFRT_STAGE0_COPY)))();
			}
			if (cmd == VFRT_CMD_PING)
				r = a0 + 1;
			else if (cmd == VFRT_CMD_PEEK)
				r = *(volatile uint32_t *)a0;
			else if (cmd == VFRT_CMD_POKE)
				*(volatile uint32_t *)a0 = a1;
			SH->resp = r;
			SH->resp_seq = seq;
			if (cmd == VFRT_CMD_PARK) {
				/* `wait` with interrupts off is a trap on this SoC: the core's clock
				 * is gated and not even the reset bit brings it back (only a SoC
				 * reboot). Sleep only when the timer interrupt can wake us. */
				SH->state = 2;
				for (;;) {
					if (irqs_on)
						__asm__ volatile("wait");
					SH->heartbeat++;
				}
			}
		}
	}
}

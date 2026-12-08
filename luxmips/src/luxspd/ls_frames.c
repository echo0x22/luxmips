/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd frame statistics: how long frames take and where the time goes, per scene.
 *
 * The game loop marks every frame (ls_bench_mark: 0 game starts, 1 drawn, 2 updated, 3 presented);
 * TeaVM's garbage collector reports its start and end (heaptrace.c hooks, wrapped by the linker:
 * see the Makefile). LuxBench's `mark NAME` closes a section and prints one FRAMES line for it:
 *
 *   period   frame start to the next frame start (what the eye sees): median, 95th, 99th, worst
 *   work     start to presented, without the sleep that follows
 *   draw / update / present   means of the three parts of the work
 *   gc       collections that ran in the section (young+full), their total and longest pause
 *   cpu      scheduler CPU time of the game loop thread and of the whole process (mixer thread
 *            included) as a share of the section's wall time
 *   over     frames whose period was longer than 40 / 66 / 100 ms
 *   wait     mean time ls_present waited for its refresh (not counted as work)
 *   majflt, preempted   major page faults and involuntary context switches of the process
 *            (slow frames show their own major faults: swap-ins stall the game too)
 *
 * and the five slowest frames with their parts, so a stutter can be attributed. Costs two
 * clock_gettime() per frame and nothing else until a section is printed. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE		/* the stress build's watchpoints: F_SETSIG, F_OWNER_TID, REG_RIP */
#endif
#include "luxspd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#if defined(__x86_64__)
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <ucontext.h>
#include <execinfo.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include <linux/hw_breakpoint.h>
#endif

#define MAXF	32768		/* frames per section (9 min at 60 fps); later ones only count */

struct frame { uint32_t period, work, draw, update, present, gc, wait, majflt; };
static struct frame *fr;
static int nfr, nover;
static int64_t t_start, t_drawn, t_updated, t_prev_start, sec_start;
static int64_t gc_begin, gc_in_frame, gc_total, gc_worst;
static int gc_young, gc_full, gc_is_full;
static int64_t cpu_thread0, cpu_proc0;
static int waited_us;
static long majflt0, nivcsw0, flt_prev;

/* major page faults so far (swap-ins, code read in again): one getrusage() per frame */
static long majflt_now(void)
{
	struct rusage ru;

	return getrusage(RUSAGE_SELF, &ru) ? 0 : ru.ru_majflt;
}

static int64_t cpu_ns(clockid_t id)
{
	struct timespec t;

	if (clock_gettime(id, &t))
		return 0;
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

void ls_frame_mark(int what, int64_t now)
{
	if (what == 0) {
		if (!sec_start) {
			sec_start = now;
			cpu_thread0 = cpu_ns(CLOCK_THREAD_CPUTIME_ID);
			cpu_proc0 = cpu_ns(CLOCK_PROCESS_CPUTIME_ID);
		}
		long flt = majflt_now();

		if (t_prev_start && fr && nfr > 0 && nfr <= MAXF) {	/* the frame before this one is complete */
			fr[nfr - 1].period = (uint32_t)(now - t_prev_start);
			fr[nfr - 1].gc = (uint32_t)gc_in_frame;
			fr[nfr - 1].majflt = (uint32_t)(flt - flt_prev);
		}
		flt_prev = flt;
		gc_in_frame = 0;
		t_prev_start = t_start = now;
		t_drawn = t_updated = 0;
	} else if (what == 1) {
		t_drawn = now;
	} else if (what == 2) {
		t_updated = now;
	} else if (t_start) {
		if (!fr)
			fr = malloc(MAXF * sizeof(*fr));
		if (fr && nfr < MAXF) {
			struct frame *f = &fr[nfr];

			f->wait = (uint32_t)waited_us;	/* for the refresh: neither work nor present */
			f->work = (uint32_t)(now - t_start) - f->wait;
			f->draw = t_drawn ? (uint32_t)(t_drawn - t_start) : 0;
			f->update = t_updated ? (uint32_t)(t_updated - (t_drawn ? t_drawn : t_start)) : 0;
			f->present = t_updated ? (uint32_t)(now - t_updated) - f->wait : 0;
			f->period = f->work;		/* until the next frame starts */
			f->gc = 0;
			f->majflt = 0;
			nfr++;
		} else {
			nover++;
		}
	}
}

void ls_frame_waited(int us) { waited_us = us; }

/* TeaVM's collector (classes/org/teavm/runtime/GC.c) calls these in heaptrace.c */
void __real_teavm_gc_gcStarted(int32_t full);
void __real_teavm_gc_gcCompleted(void);

static int gc_verify_level(void);
static void gc_verify_hook(int end);
static void guard_on_gc(int end);

void __wrap_teavm_gc_gcStarted(int32_t full)
{
	gc_begin = ls_now_us();
	gc_is_full = full != 0;
	guard_on_gc(0);
	if (gc_verify_level())
		gc_verify_hook(0);
	__real_teavm_gc_gcStarted(full);
}

void __wrap_teavm_gc_gcCompleted(void)
{
	int64_t d;

	__real_teavm_gc_gcCompleted();
	if (gc_verify_level())
		gc_verify_hook(1);
	guard_on_gc(1);
	d = ls_now_us() - gc_begin;
	gc_in_frame += d;
	gc_total += d;
	gc_worst = d > gc_worst ? d : gc_worst;
	if (gc_is_full)
		gc_full++;
	else
		gc_young++;
	if (getenv("LUXSPD_GCLOG"))
		fprintf(stderr, LS_NAME ": GC %s %ld.%ld ms\n", gc_is_full ? "full" : "young", (long)(d / 1000), (long)(d / 100 % 10));
}

/* Laptop builds only (luxspd-host-gcstress links this in front of TeaVM's allocator):
 * LUXSPD_GCSTRESS=N collects before every Nth allocation, every fourth time a full collection.
 * Both kinds move objects, so a reference that the generated code keeps outside the shadow stack
 * goes stale at once instead of once in many runs on the projector. */
void *__real_meth_otr_GC_alloc(int32_t size) __attribute__((weak));	/* only that build has it */
void teavm_gc_collect(void);
void teavm_gc_collectFull(void);

/* The same build: LUXSPD_ALLOCPROF=1 counts the allocated bytes per call site (the id that the
 * generated code stores in its shadow stack frame before every call; callsites.json names the
 * Java method and line). Printed and reset with every FRAMES section: tools/ls_allocprof.py. */
struct ls_teavm_frame { struct ls_teavm_frame *next; void *jmp_target; int32_t size, call_site; };	/* stack.h */
extern struct ls_teavm_frame *teavm_stackTop __attribute__((weak));
#define PROF_SITES	262144
static struct { uint64_t bytes; uint32_t count; } *prof;
static int prof_on = -1;

static void prof_report(const char *name, int frames)
{
	int i, k;

	if (prof_on <= 0 || !prof)
		return;
	for (k = 0; k < 40; k++) {
		int best = -1;

		for (i = 0; i < PROF_SITES; i++)
			if (prof[i].bytes && (best < 0 || prof[i].bytes > prof[best].bytes))
				best = i;
		if (best < 0)
			break;
		fprintf(stderr, LS_NAME ": ALLOC %s site %d: %llu bytes, %u objects in %d frames\n", name, best,
			(unsigned long long)prof[best].bytes, prof[best].count, frames);
		prof[best].bytes = 0;
	}
	memset(prof, 0, PROF_SITES * sizeof(*prof));
}

/* The same build: LUXSPD_GCVERIFY=1 walks the whole heap before and after every forced
 * collection: objects and free chunks must follow each other with sane sizes, and every region's
 * "first object" offset (where a young collection starts reading a dirty region) must be one of
 * those boundaries. The first failure says whether the program (before) or the collector (after)
 * broke the heap, and aborts for a core. */
extern void *teavm_gc_heapAddress __attribute__((weak));
extern void *teavm_gc_regionsAddress __attribute__((weak));
extern int64_t teavm_gc_availableBytes __attribute__((weak));
int32_t meth_otr_GC_objectSize(void *p) __attribute__((weak));
extern void *sfld_otr_GC_currentChunk __attribute__((weak)), *sfld_otr_GC_currentChunkLimit __attribute__((weak));
extern char *teavm_beforeClasses __attribute__((weak));
extern char _end[] __attribute__((weak));
#define GC_REGION	2048	/* GC.regionSize() */

/* an object's class pointer must lie between TeaVM's class base and the program's end (TEAVM_UNPACK_CLASS, core.h) */
static int class_ok(const uint8_t *p)
{
	uint32_t c = *(const uint32_t *)p & 0x3FFFFFFFu;	/* without the mark / old-generation bits */
	const char *k = teavm_beforeClasses + ((uintptr_t)c << 3);

	return !c || !&teavm_beforeClasses || !_end || (k > teavm_beforeClasses && k < _end);
}

/* LUXSPD_GCVERIFY=2: the references too (ls_heapcheck.c, only in luxspd-host-gcstress) */
int ls_heap_refs_ok(const uint8_t *p, const uint8_t *heap, const uint8_t *end, const uint8_t *bound, char *why, size_t n)
	__attribute__((weak));
extern const uint8_t *ls_heap_bump_lo __attribute__((weak)), *ls_heap_bump_hi __attribute__((weak));

/* the last allocations (stress build): call site, size, address; printed with a broken heap */
#define RING	256
static struct { int32_t site, size; uint8_t *at; } ring[RING];
static unsigned ring_n;

static void ring_dump(const uint8_t *bad)
{
	unsigned i, k;

	fprintf(stderr, LS_NAME ": allocations near %p (of the last %d):\n", (const void *)bad, RING);
	for (i = 0; i < RING && i < ring_n; i++) {
		k = (ring_n - 1 - i) % RING;
		if (ring[k].at && ring[k].at + ring[k].size > bad - 512 && ring[k].at < bad + 512)
			fprintf(stderr, LS_NAME ":   -%u: %p + %d at call site %d\n", i, (void *)ring[k].at, ring[k].size, ring[k].site);
	}
	fprintf(stderr, LS_NAME ": the last 12 allocations:\n");
	for (i = 0; i < 12 && i < ring_n; i++) {
		k = (ring_n - 1 - i) % RING;
		fprintf(stderr, LS_NAME ":   -%u: %p + %d at call site %d\n", i, (void *)ring[k].at, ring[k].size, ring[k].site);
	}
}

extern void *sfld_otr_GC_lastChunk __attribute__((weak)), *sfld_otr_GC_currentChunkPointer __attribute__((weak));
extern int32_t sfld_otr_GC_freeChunks __attribute__((weak));

/* what: HV_SKIP_BUMP the allocator's chunk is not formatted (between collections);
 * HV_FREELIST the free chunk list must name free chunks of the walk; HV_LAST GC.lastChunk must be
 * the last thing in the heap (the heap is resized from there: a free chunk before live objects
 * would be grown over them, or the heap cut short) */
#define HV_SKIP_BUMP	1
#define HV_FREELIST	2
#define HV_LAST		4

static void heap_verify_x(const char *when, long gcno, int refs, int what)
{
	uint8_t *heap = teavm_gc_heapAddress, *p, *end;
	const int16_t *regions = teavm_gc_regionsAddress;
	uint8_t *bound, *prev = NULL;
	long nregions, r, nobj = 0;

	if (!heap || !meth_otr_GC_objectSize)
		return;
	end = heap + teavm_gc_availableBytes;
	nregions = (long)((teavm_gc_availableBytes + GC_REGION - 1) / GC_REGION);
	bound = calloc((size_t)nregions * GC_REGION / 4 + 1, 1);	/* one flag per 4-byte word */
	for (p = heap; p < end; nobj++) {
		int32_t sz;

		if ((what & HV_SKIP_BUMP) && &sfld_otr_GC_currentChunk && p == (uint8_t *)sfld_otr_GC_currentChunk && p < (uint8_t *)sfld_otr_GC_currentChunkLimit) {
			/* the allocator's bump chunk is formatted only when a collection starts (used up, it
			 * is empty: currentChunk == currentChunkLimit is the next object) */
			if (bound)
				bound[(p - heap) / 4] = 1;
			p = sfld_otr_GC_currentChunkLimit;
			continue;
		}
		sz = class_ok(p) ? meth_otr_GC_objectSize(p) : -1;
		if (sz <= 0 || (sz & 3) || p + sz > end) {
			fprintf(stderr, LS_NAME ": HEAP BROKEN %s collection %ld: object %ld at heap+%ld (%p) has size %d; header %08x %08x %08x %08x;"
				" the one before at %p\n", when, gcno, nobj, (long)(p - heap), (void *)p, sz, ((uint32_t *)p)[0],
				((uint32_t *)p)[1], ((uint32_t *)p)[2], ((uint32_t *)p)[3], (void *)prev);
			ring_dump(p);
			abort();
		}
		prev = p;
		if (bound)
			bound[(p - heap) / 4] = 1;
		p += sz;
	}
	if ((what & HV_LAST) && &sfld_otr_GC_lastChunk && (uint8_t *)sfld_otr_GC_lastChunk != prev) {
		uint8_t *l = sfld_otr_GC_lastChunk;

		fprintf(stderr, LS_NAME ": HEAP BROKEN %s collection %ld: GC.lastChunk is heap+%ld (header %08x %08x), the heap's last"
			" thing is heap+%ld (header %08x %08x, size %d); heap size %ld\n", when, gcno, (long)(l - heap),
			l >= heap && l < end ? ((uint32_t *)l)[0] : 0, l >= heap && l < end ? ((uint32_t *)l)[1] : 0,
			(long)(prev - heap), ((uint32_t *)prev)[0], ((uint32_t *)prev)[1], meth_otr_GC_objectSize(prev),
			(long)teavm_gc_availableBytes);
		abort();
	}
	if ((what & HV_FREELIST) && bound && &sfld_otr_GC_currentChunkPointer && &sfld_otr_GC_freeChunks) {
		uint8_t **list = sfld_otr_GC_currentChunkPointer;
		int i;

		for (i = 0; i < sfld_otr_GC_freeChunks; i++) {
			uint8_t *c = list[i];

			if (c < heap || c >= end || ((c - heap) & 7) || !bound[(c - heap) / 4] || ((uint32_t *)c)[0]
			    || ((int32_t *)c)[1] <= 0 || c + ((int32_t *)c)[1] > end) {
				fprintf(stderr, LS_NAME ": HEAP BROKEN %s collection %ld: free chunk %d of %d at heap+%ld is not one"
					" (header %08x %08x)\n", when, gcno, i, sfld_otr_GC_freeChunks, (long)(c - heap),
					c >= heap && c < end ? ((uint32_t *)c)[0] : 0, c >= heap && c < end ? ((uint32_t *)c)[1] : 0);
				abort();
			}
		}
	}
	for (r = 0; bound && regions && r < nregions; r++) {
		int s = regions[r];

		if (s && (r * GC_REGION + s - 1 >= teavm_gc_availableBytes || !bound[(r * GC_REGION + s - 1) / 4])) {
			fprintf(stderr, LS_NAME ": HEAP BROKEN %s collection %ld: region %ld starts at +%d, not at an object\n",
				when, gcno, r, s - 1);
			abort();
		}
	}
	if (refs && bound && ls_heap_refs_ok) {	/* the same walk again, now each object's references */
		char why[256];

		if (&ls_heap_bump_lo) {	/* defined next to ls_heap_refs_ok (ls_heapcheck.c) */
			ls_heap_bump_lo = (what & HV_SKIP_BUMP) && &sfld_otr_GC_currentChunk ? sfld_otr_GC_currentChunk : NULL;
			ls_heap_bump_hi = (what & HV_SKIP_BUMP) && &sfld_otr_GC_currentChunk ? sfld_otr_GC_currentChunkLimit : NULL;
		}

		if ((what & HV_SKIP_BUMP) && &sfld_otr_GC_currentChunk && sfld_otr_GC_currentChunk < sfld_otr_GC_currentChunkLimit)
			bound[((uint8_t *)sfld_otr_GC_currentChunk - heap) / 4] = 0;	/* not an object */
		for (p = heap; p < end;) {
			if ((what & HV_SKIP_BUMP) && &sfld_otr_GC_currentChunk && p == (uint8_t *)sfld_otr_GC_currentChunk && p < (uint8_t *)sfld_otr_GC_currentChunkLimit) {
				p = sfld_otr_GC_currentChunkLimit;
				continue;
			}
			if (!ls_heap_refs_ok(p, heap, end, bound, why, sizeof(why))) {
				fprintf(stderr, LS_NAME ": HEAP BROKEN %s collection %ld: dangling reference: %s\n", when, gcno, why);
				ring_dump(p);
				abort();
			}
			p += meth_otr_GC_objectSize(p);
		}
	}
	free(bound);
}

static void heap_verify(const char *when, long gcno, int refs)
{
	heap_verify_x(when, gcno, refs, HV_SKIP_BUMP);
}

/* The same build: LUXSPD_THROWLOG=1 logs every exception thrown (object, class pointer: `nm` names
 * it; the call site: callsites.json) and aborts when the object thrown is already a free chunk,
 * i.e. collected while it was being made or thrown. */
void __real_meth_otr_ExceptionHandling_throwException(void *e) __attribute__((weak));

void __wrap_meth_otr_ExceptionHandling_throwException(void *e)
{
	static int log = -1;

	if (log < 0)
		log = getenv("LUXSPD_THROWLOG") != NULL;
	if (log && e) {
		uint32_t h = *(const uint32_t *)e;
		const char *cls = &teavm_beforeClasses ? teavm_beforeClasses + ((uintptr_t)(h & 0x3FFFFFFFu) << 3) : NULL;

		fprintf(stderr, LS_NAME ": THROW %p header %08x class %p at call site %d%s\n", e, h, (const void *)cls,
			&teavm_stackTop && teavm_stackTop ? teavm_stackTop->call_site : -1, (h & 0x3FFFFFFFu) ? "" : " (a FREE CHUNK)");
		if (!(h & 0x3FFFFFFFu))
			abort();
	}
	__real_meth_otr_ExceptionHandling_throwException(e);
}

extern uint8_t *teavm_gc_heapMap __attribute__((weak));
void teavm_gc_assertFree(void *address, int32_t size);

/* every collection, natural ones too (an allocation that found no free chunk): checked at its
 * start (the heap as the program left it) and its end (as the collector left it, before the
 * heap is resized; the free list and GC.lastChunk too) */
static int verify = -1;
static long gc_seq, gcno;

static int gc_verify_level(void)
{
	if (verify < 0)
		verify = getenv("LUXSPD_GCVERIFY") ? atoi(getenv("LUXSPD_GCVERIFY")) : 0;
	return verify;
}

static void gc_verify_hook(int end)
{
	char when[96];

	if (!end)
		gc_seq++;
	snprintf(when, sizeof(when), "%s collection #%ld (%s) =", end ? "at the end of" : "at the start of", gc_seq,
		gc_is_full ? "full" : "young");
	heap_verify_x(when, gcno, verify >= 2, end ? HV_FREELIST | HV_LAST : 0);
}

/* LUXSPD_GCVERIFY: the allocator's free list, checked at every allocation. After each collection
 * (at the first allocation that follows it, the heap resized by then) the list is copied; the
 * chunks the allocator has not reached must keep their headers, and the chunk it moves to must
 * end where its header said: a free chunk header that something changed in between, or a limit
 * past the end of the chunk, is reported at the allocation that sees it */
#define FL_MAX	8192
static struct { uint8_t *at; int32_t size; } fl[FL_MAX];
static uint8_t **fl_list;
static int fl_n, fl_k;
static long fl_seq = -1, fl_nalloc;

static void freelist_snapshot(void)
{
	uint8_t **list = sfld_otr_GC_currentChunkPointer;
	int i;

	fl_list = list;
	fl_n = sfld_otr_GC_freeChunks < FL_MAX ? sfld_otr_GC_freeChunks : FL_MAX;
	for (i = 0; i < fl_n; i++) {
		fl[i].at = list[i];
		fl[i].size = ((int32_t *)list[i])[1];
	}
	if (fl_n > 0)		/* the current one: the allocation after the collection may have used its start */
		fl[0].size = (int32_t)((uint8_t *)sfld_otr_GC_currentChunkLimit - fl[0].at);
	fl_k = 0;
	fl_seq = gc_seq;
	fl_nalloc = 0;
}

static void freelist_check(void)
{
	uint8_t **list = sfld_otr_GC_currentChunkPointer;
	uint8_t *heap = teavm_gc_heapAddress;
	long k = list - fl_list;
	int i;

	fl_nalloc++;
	if (k < 0 || k >= fl_n) {
		if (sfld_otr_GC_freeChunks == 0 || fl_n >= FL_MAX)
			return;		/* used up: a collection comes next */
		fprintf(stderr, LS_NAME ": FREE LIST the allocator is at entry %ld of %d (%ld allocations after collection #%ld)\n",
			k, fl_n, fl_nalloc, fl_seq);
		abort();
	}
	if (k != fl_k) {	/* it moved on: to a chunk whose header said where it ends */
		if ((uint8_t *)sfld_otr_GC_currentChunkLimit != fl[k].at + fl[k].size) {
			fprintf(stderr, LS_NAME ": FREE LIST chunk %ld at heap+%ld: the allocator's limit is heap+%ld, the chunk"
				" ended at heap+%ld (%ld allocations after collection #%ld)\n", k, (long)(fl[k].at - heap),
				(long)((uint8_t *)sfld_otr_GC_currentChunkLimit - heap), (long)(fl[k].at + fl[k].size - heap),
				fl_nalloc, fl_seq);
			abort();
		}
		fl_k = (int)k;
	}
	for (i = (int)k + 1; i < fl_n; i++) {
		uint8_t *c = fl[i].at;

		if (fl_list[i] != c || ((uint32_t *)c)[0] || ((int32_t *)c)[1] != fl[i].size) {
			fprintf(stderr, LS_NAME ": FREE LIST chunk %d of %d at heap+%ld changed before the allocator got there:"
				" header %08x %08x, was size %d (%ld allocations after collection #%ld; the allocator is at %ld)\n",
				i, fl_n, (long)(c - heap), ((uint32_t *)c)[0], ((uint32_t *)c)[1], fl[i].size, fl_nalloc, fl_seq, k);
			abort();
		}
	}
}

/* Laptop stress build: LUXSPD_WATCH=off[,off...] (heap offsets, up to 4) and LUXSPD_WATCH_FROM=n
 * put hardware write watchpoints (perf_event_open) on those heap words once forced collection n
 * is over: every write to them is logged with the program counter (offset into the executable:
 * addr2line), the TeaVM call site, the collection and the allocations since it. In-process, so
 * the run's timing stays as it was (a heap break that only shows under load stays reproducible). */
#if defined(__x86_64__)
extern char __executable_start[];
static int watch_n;
static uint8_t *watch_at[4];

static void watch_trap(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *u = ctx;
	uintptr_t ip = (uintptr_t)u->uc_mcontext.gregs[REG_RIP];
	char b[320];
	int i, n;
	void *bt[12];

	(void)sig;
	for (i = 0; i < watch_n; i++) {
		uint32_t *w = (uint32_t *)watch_at[i];

		n = snprintf(b, sizeof(b), LS_NAME ": WATCH heap+%ld = %08x %08x at pc exe+%#lx, call site %d, collection #%ld"
			" (forced %ld), %ld allocations after it\n", (long)(watch_at[i] - (uint8_t *)teavm_gc_heapAddress), w[0], w[1],
			(unsigned long)(ip - (uintptr_t)__executable_start), &teavm_stackTop && teavm_stackTop ? teavm_stackTop->call_site : -1,
			gc_seq, gcno, fl_nalloc);
		if (write(2, b, (size_t)n) < 0)
			break;
	}
	n = backtrace(bt, 12);
	for (i = 1; i < n; i++) {
		int m = snprintf(b, sizeof(b), LS_NAME ":   from exe+%#lx\n", (unsigned long)((uintptr_t)bt[i] - (uintptr_t)__executable_start));

		if (write(2, b, (size_t)m) < 0)
			break;
	}
	ioctl(si->si_fd, PERF_EVENT_IOC_REFRESH, 1);
}

static void watch_arm(void)
{
	const char *e = getenv("LUXSPD_WATCH");
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = watch_trap;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGRTMIN + 3, &sa, NULL);
	while (e && *e && watch_n < 4) {
		struct perf_event_attr pe;
		struct f_owner_ex own = { F_OWNER_TID, (pid_t)syscall(SYS_gettid) };
		char *x;
		long off = strtol(e, &x, 0);
		int fd;

		memset(&pe, 0, sizeof(pe));
		pe.type = PERF_TYPE_BREAKPOINT;
		pe.size = sizeof(pe);
		pe.bp_type = HW_BREAKPOINT_W;
		pe.bp_addr = (uintptr_t)teavm_gc_heapAddress + (uintptr_t)off;
		pe.bp_len = HW_BREAKPOINT_LEN_8;
		pe.sample_period = 1;
		pe.wakeup_events = 1;
		pe.disabled = 1;
		pe.exclude_kernel = 1;
		pe.exclude_hv = 1;
		fd = (int)syscall(SYS_perf_event_open, &pe, 0, -1, -1, 0);
		if (fd < 0) {
			perror(LS_NAME ": WATCH perf_event_open");
			return;
		}
		fcntl(fd, F_SETFL, O_ASYNC | O_NONBLOCK);
		fcntl(fd, F_SETSIG, SIGRTMIN + 3);
		fcntl(fd, F_SETOWN_EX, &own);
		ioctl(fd, PERF_EVENT_IOC_RESET, 0);
		ioctl(fd, PERF_EVENT_IOC_REFRESH, 1);
		watch_at[watch_n++] = (uint8_t *)teavm_gc_heapAddress + off;
		fprintf(stderr, LS_NAME ": WATCH armed on heap+%ld after forced collection %ld\n", off, gcno);
		e = *x == ',' ? x + 1 : x;
		if (x == e && *x != ',')
			break;
	}
}
#endif

/* Laptop stress build: LUXSPD_GCGUARD=1 write-protects the free heap between collections. At
 * the end of each collection every free chunk the allocator has not reached yet is made
 * read-only (the whole pages inside it, never its header: the heap resize writes that); the
 * allocator's wrapper opens a chunk when the allocator moves to it, a collection opens them all.
 * A write anywhere else in free memory is a write through a stale reference (an object the
 * collector moved or freed): it faults at once, and the fault is reported with the program
 * counter and the call site of the writer. */
#define GUARD_MAX	4096
static struct { uint8_t *lo, *hi; } guard[GUARD_MAX];
static int guard_n, guard_on = -1, guard_open;	/* guard_open: chunks below this list index are writable */
static uint8_t **guard_list;
#if defined(__x86_64__)
static struct sigaction guard_old_segv;
#endif

static void guard_open_all(void)
{
	uint8_t *end = (uint8_t *)teavm_gc_heapAddress + teavm_gc_availableBytes;
	int i;

	for (i = 0; i < guard_n; i++) {
		uint8_t *hi = guard[i].hi < end ? guard[i].hi : end;

		if (guard[i].lo < hi)
			mprotect(guard[i].lo, (size_t)(hi - guard[i].lo), PROT_READ | PROT_WRITE);
	}
	guard_n = 0;
	guard_list = NULL;
}

#if defined(__x86_64__)
static void guard_segv(int sig, siginfo_t *si, void *ctx)
{
	uint8_t *a = si->si_addr;
	int i;

	for (i = 0; i < guard_n; i++)
		if (a >= guard[i].lo && a < guard[i].hi) {
			ucontext_t *u = ctx;
			uintptr_t ip = (uintptr_t)u->uc_mcontext.gregs[REG_RIP];
			char b[320];
			void *bt[16];
			int n, k;

			n = snprintf(b, sizeof(b), LS_NAME ": STALE WRITE into free heap memory at heap+%ld (free chunk %d of the"
				" collection #%ld list) at pc exe+%#lx, call site %d, %ld allocations after the collection\n",
				(long)(a - (uint8_t *)teavm_gc_heapAddress), i, gc_seq, (unsigned long)(ip - (uintptr_t)__executable_start),
				&teavm_stackTop && teavm_stackTop ? teavm_stackTop->call_site : -1, fl_nalloc);
			if (write(2, b, (size_t)n) < 0)
				break;
			n = backtrace(bt, 16);
			for (k = 1; k < n; k++) {
				int m = snprintf(b, sizeof(b), LS_NAME ":   from exe+%#lx\n",
					(unsigned long)((uintptr_t)bt[k] - (uintptr_t)__executable_start));

				if (write(2, b, (size_t)m) < 0)
					break;
			}
			{	/* and the TeaVM call sites of the frames above (callsites.json names them) */
				struct ls_teavm_frame *f = &teavm_stackTop ? teavm_stackTop : NULL;

				for (k = 0; f && k < 24; k++, f = f->next) {
					int m = snprintf(b, sizeof(b), LS_NAME ":   java frame call site %d\n", f->call_site);

					if (write(2, b, (size_t)m) < 0)
						break;
				}
			}
			guard_open_all();
			abort();
		}
	if (guard_old_segv.sa_flags & SA_SIGINFO)
		guard_old_segv.sa_sigaction(sig, si, ctx);
	else if (guard_old_segv.sa_handler != SIG_IGN && guard_old_segv.sa_handler != SIG_DFL)
		guard_old_segv.sa_handler(sig);
	else {
		signal(sig, SIG_DFL);
		raise(sig);
	}
}
#endif

static void guard_on_gc(int end)
{
	uint8_t **list;
	int i;
	long pg = 4096;

	if (guard_on < 0) {
		guard_on = getenv("LUXSPD_GCGUARD") ? atoi(getenv("LUXSPD_GCGUARD")) : 0;
#if defined(__x86_64__)
		if (guard_on) {
			struct sigaction sa;

			memset(&sa, 0, sizeof(sa));
			sa.sa_sigaction = guard_segv;
			sa.sa_flags = SA_SIGINFO;
			sigaction(SIGSEGV, &sa, &guard_old_segv);
		}
#else
		guard_on = 0;
#endif
	}
	if (!guard_on || !&sfld_otr_GC_currentChunkPointer)
		return;
	guard_open_all();
	if (!end)
		return;		/* the collector writes everywhere */
	/* the collector's list: entry 0 becomes the allocator's chunk; protect the rest */
	list = sfld_otr_GC_currentChunkPointer;
	guard_list = list;
	guard_open = 1;
	for (i = 1; i < sfld_otr_GC_freeChunks && guard_n < GUARD_MAX; i++) {
		uint8_t *c = list[i];
		int32_t sz = ((int32_t *)c)[1];
		uint8_t *lo = (uint8_t *)(((uintptr_t)c + 8 + pg - 1) & ~(uintptr_t)(pg - 1));
		uint8_t *hi = (uint8_t *)(((uintptr_t)c + (uintptr_t)sz) & ~(uintptr_t)(pg - 1));

		/* one entry per list index from 1 on (guard[i - 1]), empty when no whole page fits */
		if (lo < hi && !mprotect(lo, (size_t)(hi - lo), PROT_READ)) {
			guard[guard_n].lo = lo;
			guard[guard_n].hi = hi;
		} else {
			guard[guard_n].lo = guard[guard_n].hi = NULL;
		}
		guard_n++;
	}
}

/* after an allocation: the allocator may have moved on to a protected chunk */
static void guard_after_alloc(void)
{
	long k;

	if (!guard_on || !guard_list)
		return;
	k = (uint8_t **)sfld_otr_GC_currentChunkPointer - guard_list;
	if (k < guard_open)
		return;
	{	/* open every chunk up to and including k (guard[] holds chunks 1.. in order, empty ones as NULL) */
		uint8_t *end = (uint8_t *)teavm_gc_heapAddress + teavm_gc_availableBytes;
		int i;

		for (i = guard_open - 1; i < k && i < guard_n; i++) {
			uint8_t *hi = guard[i].hi < end ? guard[i].hi : end;

			if (guard[i].lo && guard[i].lo < hi)
				mprotect(guard[i].lo, (size_t)(hi - guard[i].lo), PROT_READ | PROT_WRITE);
			guard[i].lo = guard[i].hi = NULL;
		}
		guard_open = (int)k + 1;
	}
}

void *__wrap_meth_otr_GC_alloc(int32_t size)
{
	static int every = -1, n, kind;
	static long every_alloc_from = -1;
#if defined(__x86_64__)
	static long watch_from = -2;
#endif

	if (prof_on < 0) {
		prof_on = getenv("LUXSPD_ALLOCPROF") != NULL;
		if (prof_on)
			prof = calloc(PROF_SITES, sizeof(*prof));
	}
	if (prof_on > 0 && prof && &teavm_stackTop && teavm_stackTop) {
		/* the allocator's own frame is on top when it has one: the caller's id is what counts */
		struct ls_teavm_frame *f = teavm_stackTop;
		uint32_t id = (uint32_t)f->call_site;

		if (id < PROF_SITES) {
			prof[id].bytes += (uint32_t)size;
			prof[id].count++;
		}
	}
	if (every < 0)
		every = getenv("LUXSPD_GCSTRESS") ? atoi(getenv("LUXSPD_GCSTRESS")) : 0;
	if (every_alloc_from == -1) {
		gc_verify_level();
		/* LUXSPD_GCVERIFY_FROM=n: after the n-th forced collection, check before every allocation
		 * (the first failure is then within one allocation of the write that broke the heap) */
		every_alloc_from = getenv("LUXSPD_GCVERIFY_FROM") ? atol(getenv("LUXSPD_GCVERIFY_FROM")) : -2;
	}
	if (verify && every_alloc_from >= 0 && gcno >= every_alloc_from) {
		static long nalloc;

		nalloc++;
		heap_verify(nalloc % 4096 ? "between" : "between (4096 allocations since the check)", gcno, verify >= 2);
	}
	if (every > 0 && ++n >= every) {
		n = 0;
		gcno++;
		if (verify)
			heap_verify("before", gcno, verify >= 2);
		if (verify && &sfld_otr_GC_currentChunk && sfld_otr_GC_currentChunk == sfld_otr_GC_currentChunkLimit)
			fprintf(stderr, LS_NAME ": GCVERIFY collection %ld starts with the current chunk used up\n", gcno);
		/* luxspd-host-gctrace: GC.fixHeap() is about to format the rest of the allocator's chunk
		 * as free; TeaVM's heap map must agree that nothing lives there */
		if (&teavm_gc_heapMap && teavm_gc_heapMap && sfld_otr_GC_currentChunk < sfld_otr_GC_currentChunkLimit)
			teavm_gc_assertFree(sfld_otr_GC_currentChunk,
				(int32_t)((uint8_t *)sfld_otr_GC_currentChunkLimit - (uint8_t *)sfld_otr_GC_currentChunk));
		if (++kind & 3)
			teavm_gc_collect();
		else
			teavm_gc_collectFull();
		if (verify)
			heap_verify_x("after (resized)", gcno, verify >= 2, HV_SKIP_BUMP | HV_FREELIST);
#if defined(__x86_64__)
		if (watch_from == -2)
			watch_from = getenv("LUXSPD_WATCH_FROM") ? atol(getenv("LUXSPD_WATCH_FROM")) : -1;
		if (watch_from >= 0 && gcno == watch_from)
			watch_arm();
#endif
	}
	if (verify > 0 && &sfld_otr_GC_currentChunkPointer && &sfld_otr_GC_freeChunks) {
		if (fl_seq != gc_seq)
			freelist_snapshot();
		freelist_check();
	}
	{
		void *r = __real_meth_otr_GC_alloc(size);

		guard_after_alloc();
		if (verify > 0) {
			unsigned k = ring_n++ % RING;

			ring[k].site = &teavm_stackTop && teavm_stackTop ? teavm_stackTop->call_site : -1;
			ring[k].size = size;
			ring[k].at = r;
		}
		return r;
	}
}

/* luxspd-host-gctrace (TEAVM_MEMORY_TRACE): GC.alloc entered a multi-dimensional array's block
 * (patches/teavm-0010) in TeaVM's heap map as one object; its inner arrays are objects too */
void *__real_meth_otr_Allocator_allocateMultiArray(void *tag, void *dims, int32_t n) __attribute__((weak));

void *__wrap_meth_otr_Allocator_allocateMultiArray(void *tag, void *dims, int32_t n)
{
	uint8_t *r = __real_meth_otr_Allocator_allocateMultiArray(tag, dims, n), *heap = teavm_gc_heapAddress, *p;

	if (&teavm_gc_heapMap && teavm_gc_heapMap && r)
		for (p = r + meth_otr_GC_objectSize(r); p < heap + teavm_gc_availableBytes; p += meth_otr_GC_objectSize(p)) {
			uint8_t *m = teavm_gc_heapMap + (p - heap) / sizeof(void *);

			if (*m != 2)		/* the next object or free memory: the block ends */
				break;
			*m = 1;
		}
	return r;
}

/* Laptop stress builds: LUXSPD_VCLOCK=1 runs the game on a virtual clock, so a run is the same
 * every time (one thread runs the Java code; what it does depends on the time it reads, how long
 * its green threads sleep and what the music thread reports). Every clock read advances the
 * clock by 5 us, sleeping and TeaVM's event-queue wait advance it by their duration and return at
 * once, music reports no position and never ends, the random source is fixed. A heap break then
 * happens at the same allocation in every run, and a watchpoint (LUXSPD_WATCH) can wait for it. */
static int vclock_on = -1;
static int64_t vclock_us = 1000000;
static long vclock_reads;

static int vclock(void)
{
	if (vclock_on < 0)
		vclock_on = getenv("LUXSPD_VCLOCK") != NULL;
	return vclock_on;
}

int64_t __real_ls_now_us(void) __attribute__((weak));
void __real_ls_sleep_us(int32_t us) __attribute__((weak));
int64_t __real_teavm_currentTimeMillis(void) __attribute__((weak));
int64_t __real_teavm_currentTimeNano(void) __attribute__((weak));
void __real_teavm_waitFor(int64_t ms) __attribute__((weak));
int32_t __real_ls_last_present_us(void) __attribute__((weak));
int32_t __real_ls_mus_get(int32_t id, int32_t what) __attribute__((weak));
void __real_ls_urandom(void *buf, int32_t n) __attribute__((weak));
double __real_teavm_rand(void) __attribute__((weak));
void __real_ls_shutdown(void) __attribute__((weak));

int64_t __wrap_ls_now_us(void)
{
	if (!vclock())
		return __real_ls_now_us();
	vclock_reads++;
	return vclock_us += 5;
}

void __wrap_ls_sleep_us(int32_t us)
{
	if (!vclock())
		__real_ls_sleep_us(us);
	else if (us > 0)
		vclock_us += us;
}

int64_t __wrap_teavm_currentTimeMillis(void)
{
	if (!vclock())
		return __real_teavm_currentTimeMillis();
	vclock_reads++;
	vclock_us += 5;
	return INT64_C(1795000000000) + vclock_us / 1000;
}

int64_t __wrap_teavm_currentTimeNano(void)
{
	if (!vclock())
		return __real_teavm_currentTimeNano();
	vclock_reads++;
	vclock_us += 5;
	return vclock_us * 1000;
}

void __wrap_teavm_waitFor(int64_t ms)
{
	if (!vclock())
		__real_teavm_waitFor(ms);
	else if (ms > 0)
		vclock_us += ms * 1000;
}

int32_t __wrap_ls_last_present_us(void) { return vclock() ? 0 : __real_ls_last_present_us(); }

int32_t __wrap_ls_mus_get(int32_t id, int32_t what)
{
	if (vclock() && what)
		return 0;	/* position 0, never finished; what == 0 (wanted playing) is the program's own */
	return __real_ls_mus_get(id, what);
}

void __wrap_ls_urandom(void *buf, int32_t n)
{
	if (!vclock()) {
		__real_ls_urandom(buf, n);
		return;
	}
	for (int32_t i = 0; i < n; i++)
		((uint8_t *)buf)[i] = (uint8_t)(i * 37 + 11);
}

double __wrap_teavm_rand(void)		/* Math.random(): TeaVM seeds rand() with the time */
{
	static uint64_t x = 0x9E3779B97F4A7C15u;

	if (!vclock())
		return __real_teavm_rand();
	x = x * 6364136223846793005u + 1442695040888963407u;
	return (double)(x >> 11) / (double)(UINT64_C(1) << 53);
}

void __wrap_ls_shutdown(void)
{
	if (vclock_on > 0)
		fprintf(stderr, LS_NAME ": VCLOCK end at %lld us: %u allocations, %ld collections, %ld clock reads\n",
			(long long)vclock_us, ring_n, gc_seq, vclock_reads);
	__real_ls_shutdown();
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

static void ms(char *out, size_t cap, uint32_t us) { snprintf(out, cap, "%u.%u", us / 1000, us / 100 % 10); }

/* name: NUL-terminated; prints the section since the previous call and starts the next one */
void ls_frame_section(void *name)
{
	int64_t now = ls_now_us(), wall = now - sec_start, ct = cpu_ns(CLOCK_THREAD_CPUTIME_ID), cp = cpu_ns(CLOCK_PROCESS_CPUTIME_ID);
	uint64_t s_draw = 0, s_update = 0, s_present = 0, s_wait = 0;
	struct rusage ru;
	int n = nfr, i, k, o40 = 0, o66 = 0, o100 = 0;
	uint32_t *v;
	char a[16], b[16], c[16], d[16], e[16], f[16], g[16];

	if (!sec_start || n < 2 || wall <= 0 || !(v = malloc((size_t)n * sizeof(*v))))
		goto reset;
	n--;				/* the last frame's period is not known yet */
	for (i = 0; i < n; i++) {
		v[i] = fr[i].period;
		s_draw += fr[i].draw; s_update += fr[i].update; s_present += fr[i].present; s_wait += fr[i].wait;
		o40 += fr[i].period > 40000; o66 += fr[i].period > 66000; o100 += fr[i].period > 100000;
	}
	qsort(v, (size_t)n, sizeof(*v), cmp_u32);
	ms(a, sizeof(a), v[n / 2]); ms(b, sizeof(b), v[(int)((int64_t)n * 95 / 100)]);
	ms(c, sizeof(c), v[(int)((int64_t)n * 99 / 100)]); ms(d, sizeof(d), v[n - 1]);
	fprintf(stderr, LS_NAME ": FRAMES %-12s n=%d secs=%ld.%ld fps=%ld.%ld | period ms p50=%s p95=%s p99=%s max=%s",
		(const char *)name, n + nover, (long)(wall / 1000000), (long)(wall / 100000 % 10),
		(long)((int64_t)(n + nover) * 1000000 / wall), (long)((int64_t)(n + nover) * 10000000 / wall % 10), a, b, c, d);
	for (i = 0; i < n; i++)
		v[i] = fr[i].work;
	qsort(v, (size_t)n, sizeof(*v), cmp_u32);
	ms(a, sizeof(a), v[n / 2]); ms(b, sizeof(b), v[(int)((int64_t)n * 95 / 100)]); ms(c, sizeof(c), v[n - 1]);
	ms(d, sizeof(d), (uint32_t)(s_draw / (unsigned)n)); ms(e, sizeof(e), (uint32_t)(s_update / (unsigned)n));
	ms(f, sizeof(f), (uint32_t)(s_present / (unsigned)n)); ms(g, sizeof(g), (uint32_t)gc_worst);
	getrusage(RUSAGE_SELF, &ru);
	fprintf(stderr, " | work p50=%s p95=%s max=%s | mean draw=%s update=%s present=%s | gc young=%d full=%d total=%ld ms worst=%s"
		" | cpu loop=%ld%% process=%ld%% | over 40ms=%d 66ms=%d 100ms=%d | wait=%u.%u majflt=%ld preempted=%ld\n", a, b, c, d, e, f,
		gc_young, gc_full, (long)(gc_total / 1000), g, (long)((ct - cpu_thread0) / 10 / wall), (long)((cp - cpu_proc0) / 10 / wall),
		o40, o66, o100, (unsigned)(s_wait / (unsigned)n / 1000), (unsigned)(s_wait / (unsigned)n / 100 % 10),
		ru.ru_majflt - majflt0, ru.ru_nivcsw - nivcsw0);
	for (k = 0; k < 5 && k < n; k++) {		/* the slowest frames and their parts */
		int worst = -1;

		for (i = 0; i < n; i++)
			if (fr[i].period != ~0u && (worst < 0 || fr[i].period > fr[worst].period))
				worst = i;
		if (worst < 0 || fr[worst].period < 40000)
			break;
		fprintf(stderr, LS_NAME ":   slow frame %d of %s: period %u.%u ms = draw %u.%u + update %u.%u + present %u.%u + rest %u.%u (gc inside: %u.%u, major faults %u)\n",
			worst, (const char *)name, fr[worst].period / 1000, fr[worst].period / 100 % 10, fr[worst].draw / 1000,
			fr[worst].draw / 100 % 10, fr[worst].update / 1000, fr[worst].update / 100 % 10, fr[worst].present / 1000,
			fr[worst].present / 100 % 10, (fr[worst].period - fr[worst].work) / 1000, (fr[worst].period - fr[worst].work) / 100 % 10,
			fr[worst].gc / 1000, fr[worst].gc / 100 % 10, fr[worst].majflt);
		fr[worst].period = ~0u;
	}
	free(v);
	prof_report((const char *)name, n);
reset:
	nfr = nover = 0;
	gc_young = gc_full = 0;
	gc_total = gc_worst = 0;
	sec_start = now;
	t_prev_start = 0;
	cpu_thread0 = ct;
	cpu_proc0 = cp;
	if (!getrusage(RUSAGE_SELF, &ru)) {
		majflt0 = ru.ru_majflt;
		nivcsw0 = ru.ru_nivcsw;
	}
	waited_us = 0;
}

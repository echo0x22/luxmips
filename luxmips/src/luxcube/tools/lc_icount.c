/* SPDX-License-Identifier: GPL-2.0-only */
/* lc_icount: QEMU TCG plugin that counts the MIPS instructions luxcube executes per frame in
 * its benchmark, split like the benchmark's own timing (world update / render / present).
 * The laptop cannot time a 74Kc, but it can count its instructions exactly; with the device's
 * measured fps this gives instructions per clock, and it shows where the work goes.
 *
 * The benchmark calls empty marker functions (lc_qmark_* in lc_bench.c) at the frame timing
 * points; their addresses are passed in (from nm). An inline counter per vCPU counts every
 * executed instruction; at each marker the delta since the previous one goes to its bucket.
 * Optional profile=FILE: executions of every translation block between the first and the last
 * marker ("vaddr instructions executions" per line) for a per-function breakdown.
 * Optional leaf=FILE ("start end" hex address ranges per line, e.g. libgcc's soft-float and the
 * float maths helpers) with callers=FILE: instructions executed inside those ranges are charged
 * to the last block outside them that ran on the same thread, i.e. the block that made the call
 * ("caller_vaddr leaf_entry_vaddr instructions" per line; needs profile=).
 *
 *   qemu-mipsel -plugin ./lc_icount.so,frame=0x..,render=0x..,present=0x..,presented=0x..,end=0x.. luxcube
 * (the Makefile target qemu-bench does all of this). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { M_FRAME, M_RENDER, M_PRESENT, M_PRESENTED, M_END, M_N };
static const char *const names[M_N] = { "frame", "render", "present", "presented", "end" };
static uint64_t marker[M_N];
static struct qemu_plugin_scoreboard *sb;
static qemu_plugin_u64 icount;
static uint64_t bucket[M_N], last_count, frames;
static int last = -1, active;
static const char *profile_path, *callers_path;

struct tbrec { uint64_t vaddr, execs; uint32_t n; int leaf; struct tbrec *next; };
#define HASH 65536
static struct tbrec *table[HASH];
static GMutex lock;

/* leaf ranges and the per-thread attribution state (qemu-user: one vCPU per thread) */
#define NLEAF 256
#define MAXV 256
static uint64_t leaf_lo[NLEAF], leaf_hi[NLEAF];
static int nleaf;
static uint64_t cur_caller[MAXV], cur_entry[MAXV];
struct crec { uint64_t caller, entry, insns; struct crec *next; };
static struct crec *ctable[HASH];

static int is_leaf(uint64_t vaddr)
{
	int i;

	for (i = 0; i < nleaf; i++)
		if (vaddr >= leaf_lo[i] && vaddr < leaf_hi[i])
			return 1;
	return 0;
}

static void charge(uint64_t caller, uint64_t entry, uint32_t n)
{
	struct crec *c;
	unsigned h = (unsigned)((caller >> 2) ^ (entry >> 4)) & (HASH - 1);

	g_mutex_lock(&lock);
	for (c = ctable[h]; c; c = c->next)
		if (c->caller == caller && c->entry == entry)
			break;
	if (!c) {
		c = g_new0(struct crec, 1);
		c->caller = caller;
		c->entry = entry;
		c->next = ctable[h];
		ctable[h] = c;
	}
	c->insns += n;
	g_mutex_unlock(&lock);
}

static void on_marker(unsigned int vcpu, void *udata)
{
	int k = (int)(uintptr_t)udata;
	uint64_t now = qemu_plugin_u64_get(icount, vcpu);

	if (last >= 0)
		bucket[last] += now - last_count;
	last = k == M_END ? -1 : k;
	last_count = now;
	active = k != M_END;
	if (k == M_FRAME)
		frames++;
}

static void on_tb(unsigned int vcpu, void *udata)
{
	struct tbrec *r = udata;

	if (!active)
		return;
	__atomic_add_fetch(&r->execs, 1, __ATOMIC_RELAXED);
	if (!nleaf || vcpu >= MAXV)
		return;
	if (!r->leaf) {
		cur_caller[vcpu] = r->vaddr;
		cur_entry[vcpu] = 0;
		return;
	}
	if (!cur_entry[vcpu])
		cur_entry[vcpu] = r->vaddr;
	charge(cur_caller[vcpu], cur_entry[vcpu], r->n);
}

static struct tbrec *rec_for(uint64_t vaddr, uint32_t n)
{
	struct tbrec *r;
	unsigned h = (unsigned)(vaddr >> 2) & (HASH - 1);

	g_mutex_lock(&lock);
	for (r = table[h]; r; r = r->next)
		if (r->vaddr == vaddr && r->n == n)
			break;
	if (!r) {
		r = g_new0(struct tbrec, 1);	/* aborts when out of memory */
		r->vaddr = vaddr;
		r->n = n;
		r->leaf = is_leaf(vaddr);
		r->next = table[h];
		table[h] = r;
	}
	g_mutex_unlock(&lock);
	return r;
}

static void on_translate(struct qemu_plugin_tb *tb, void *userdata)
{
	uint64_t vaddr = qemu_plugin_tb_vaddr(tb);
	size_t n = qemu_plugin_tb_n_insns(tb);
	int k;

	qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64, icount, n);
	for (k = 0; k < M_N; k++)
		if (marker[k] && vaddr == marker[k])
			qemu_plugin_register_vcpu_tb_exec_cb(tb, on_marker, QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)k);
	if (profile_path)
		qemu_plugin_register_vcpu_tb_exec_cb(tb, on_tb, QEMU_PLUGIN_CB_NO_REGS, rec_for(vaddr, (uint32_t)n));
}

static void report(void *userdata)
{
	uint64_t n = frames ? frames : 1, total = bucket[M_FRAME] + bucket[M_RENDER] + bucket[M_PRESENT] + bucket[M_PRESENTED];
	unsigned h;

	fprintf(stderr, "lc_icount: %llu frames measured; MIPS instructions per frame:\n", (unsigned long long)frames);
	fprintf(stderr, "lc_icount:   world update %10llu\n", (unsigned long long)(bucket[M_FRAME] / n));
	fprintf(stderr, "lc_icount:   render       %10llu\n", (unsigned long long)(bucket[M_RENDER] / n));
	fprintf(stderr, "lc_icount:   present      %10llu\n", (unsigned long long)(bucket[M_PRESENT] / n));
	fprintf(stderr, "lc_icount:   between      %10llu\n", (unsigned long long)(bucket[M_PRESENTED] / n));
	fprintf(stderr, "lc_icount:   total        %10llu\n", (unsigned long long)(total / n));
	if (profile_path) {
		FILE *f = fopen(profile_path, "w");

		for (h = 0; f && h < HASH; h++) {
			struct tbrec *r;

			for (r = table[h]; r; r = r->next)
				if (r->execs)
					fprintf(f, "%llx %u %llu\n", (unsigned long long)r->vaddr, r->n,
						(unsigned long long)r->execs);
		}
		if (f)
			fclose(f);
		fprintf(stderr, "lc_icount: per-block counts in %s (frames %llu)\n", profile_path, (unsigned long long)frames);
	}
	if (profile_path && callers_path && nleaf) {
		FILE *f = fopen(callers_path, "w");

		for (h = 0; f && h < HASH; h++) {
			struct crec *c;

			for (c = ctable[h]; c; c = c->next)
				fprintf(f, "%llx %llx %llu\n", (unsigned long long)c->caller,
					(unsigned long long)c->entry, (unsigned long long)c->insns);
		}
		if (f)
			fclose(f);
		fprintf(stderr, "lc_icount: leaf instructions by caller in %s\n", callers_path);
	}
	qemu_plugin_scoreboard_free(sb);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
	int i, k;

	for (i = 0; i < argc; i++) {
		char *eq = strchr(argv[i], '=');

		if (!eq)
			continue;
		*eq = '\0';
		if (!strcmp(argv[i], "profile"))
			profile_path = eq + 1;
		if (!strcmp(argv[i], "callers"))
			callers_path = eq + 1;
		if (!strcmp(argv[i], "leaf")) {
			FILE *f = fopen(eq + 1, "r");
			unsigned long long lo, hi;

			while (f && nleaf < NLEAF && fscanf(f, "%llx %llx", &lo, &hi) == 2) {
				leaf_lo[nleaf] = lo;
				leaf_hi[nleaf++] = hi;
			}
			if (f)
				fclose(f);
		}
		for (k = 0; k < M_N; k++)
			if (!strcmp(argv[i], names[k]))
				marker[k] = strtoull(eq + 1, NULL, 16);
	}
	sb = qemu_plugin_scoreboard_new(sizeof(uint64_t));
	icount = qemu_plugin_scoreboard_u64(sb);
	qemu_plugin_register_vcpu_tb_trans_cb(id, on_translate, NULL);
	qemu_plugin_register_atexit_cb(id, report, NULL);
	return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* ls_icount: QEMU TCG plugin that counts the MIPS instructions luxspd executes per frame in
 * its benchmark, split like the benchmark's own timing (world update / render / present).
 * The laptop cannot time a 74Kc, but it can count its instructions exactly; with the device's
 * measured fps this gives instructions per clock, and it shows where the work goes.
 *
 * The benchmark calls empty marker functions (ls_qmark_* in ls_display.c) at the frame timing
 * points; their addresses are passed in (from nm). An inline counter per vCPU counts every
 * executed instruction; at each marker the delta since the previous one goes to its bucket.
 * Optional profile=FILE: executions of every translation block between the first and the last
 * marker ("vaddr instructions executions" per line) for a per-function breakdown.
 *
 *   qemu-mipsel -plugin ./ls_icount.so,frame=0x..,render=0x..,present=0x..,presented=0x..,end=0x.. luxspd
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
static const char *profile_path;

struct tbrec { uint64_t vaddr, execs; uint32_t n; struct tbrec *next; };
#define HASH 65536
static struct tbrec *table[HASH];
static GMutex lock;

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
	if (active)
		__atomic_add_fetch(&((struct tbrec *)udata)->execs, 1, __ATOMIC_RELAXED);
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

	fprintf(stderr, "ls_icount: %llu frames measured; MIPS instructions per frame:\n", (unsigned long long)frames);
	fprintf(stderr, "ls_icount:   draw   %10llu\n", (unsigned long long)(bucket[M_FRAME] / n));
	fprintf(stderr, "ls_icount:   update %10llu\n", (unsigned long long)(bucket[M_RENDER] / n));
	fprintf(stderr, "ls_icount:   present      %10llu\n", (unsigned long long)(bucket[M_PRESENT] / n));
	fprintf(stderr, "ls_icount:   between      %10llu\n", (unsigned long long)(bucket[M_PRESENTED] / n));
	fprintf(stderr, "ls_icount:   total        %10llu\n", (unsigned long long)(total / n));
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
		fprintf(stderr, "ls_icount: per-block counts in %s (frames %llu)\n", profile_path, (unsigned long long)frames);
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

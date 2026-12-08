/* SPDX-License-Identifier: GPL-2.0-only */
/* lc_fcount: QEMU TCG plugin that counts the MIPS instructions luxcube executes in chosen frames
 * of a scripted run (make qemu-views: seven settled views, tools/lc_views.lcs), with an estimate
 * of the 74Kc's D-cache misses. Unlike lc_icount (the benchmark flight, timed by the clock) the
 * frames are the same in every build, so two builds can be compared view by view.
 *   frame=ADDR   a function entered once per frame (Gfx_BeginFrame)
 *   toggle=ADDR  a function the script calls to start/stop measuring (lc_memory_report, the
 *                script's "memory TAG"); applied at the next frame boundary
 *   profile=FILE executions of every translation block in the measured frames
 *                ("vaddr instructions executions misses" per line, tools/lc_profile.py)
 *   cache=1      D-cache model: 32 KiB, 4-way, 32-byte lines, LRU, write-allocate. "pref" is not
 *                modelled (the plugin API cannot read MIPS registers), so prefetched lines count
 *                as misses: an upper bound of the lines fetched, not of the stalls.
 * Only vCPU 0 (the main thread) is measured. */
#include <qemu-plugin.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

static uint64_t a_frame, a_toggle;
static const char *profile_path;
static int use_cache;
static int active, pending, window = -1;
#define MAXW 64
static uint64_t w_ins[MAXW], w_frames[MAXW], w_ld[MAXW], w_st[MAXW], w_ldm[MAXW], w_stm[MAXW], w_pf[MAXW], w_pfm[MAXW];

struct tbrec { uint64_t vaddr, execs, misses; uint32_t n; struct tbrec *next; };
#define HASH 65536
static struct tbrec *table[HASH];

#define SETS 256
static uint32_t tag[SETS][4], age[SETS][4], tick;

static int touch(uint64_t va)		/* 1 = miss */
{
	uint32_t line = (uint32_t)(va >> 5), set = line % SETS, t = line / SETS + 1;
	int w, v = 0;

	tick++;
	for (w = 0; w < 4; w++)
		if (tag[set][w] == t) {
			age[set][w] = tick;
			return 0;
		}
	for (w = 1; w < 4; w++)
		if (age[set][w] < age[set][v])
			v = w;
	tag[set][v] = t;
	age[set][v] = tick;
	return 1;
}

static void on_tb(unsigned int vcpu, void *udata)
{
	struct tbrec *r = udata;

	if (vcpu || !active)
		return;
	r->execs++;
	w_ins[window] += r->n;
}

static void on_mem(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t va, void *ud)
{
	int m;

	if (vcpu || !active)
		return;
	m = touch(va);
	((struct tbrec *)ud)->misses += m;
	if (qemu_plugin_mem_is_store(info)) {
		w_st[window]++;
		w_stm[window] += m;
	} else {
		w_ld[window]++;
		w_ldm[window] += m;
	}
}

/* pref: base register + offset */
static struct qemu_plugin_register *gpr[32];
static int have_regs;
static void on_pref(unsigned int vcpu, void *ud)
{
	uint32_t insn = (uint32_t)(uintptr_t)ud, base = (insn >> 21) & 31, hint = (insn >> 16) & 31;
	int16_t off = (int16_t)(insn & 0xFFFF);
	GByteArray *buf;
	uint32_t val = 0;

	if (vcpu || !active || !gpr[base])
		return;
	buf = g_byte_array_new();
	if (qemu_plugin_read_register(gpr[base], buf) && buf->len >= 4)
		memcpy(&val, buf->data, 4);
	g_byte_array_free(buf, TRUE);
	w_pf[window]++;
	if (touch((uint32_t)(val + off)) && hint != 30)
		w_pfm[window]++;		/* a line fetched ahead (PrepareForStore fetches none) */
}

static void on_marker(unsigned int vcpu, void *udata)
{
	uintptr_t k = (uintptr_t)udata;

	if (vcpu)
		return;
	if (k == 1) {				/* toggle request */
		pending = !pending;
		return;
	}
	if (pending != active) {
		active = pending;
		if (active && window < MAXW - 1)
			window++;
	}
	if (active)
		w_frames[window]++;
}

static struct tbrec *rec_for(uint64_t vaddr, uint32_t n)
{
	struct tbrec *r;
	unsigned h = (unsigned)(vaddr >> 2) & (HASH - 1);

	for (r = table[h]; r; r = r->next)
		if (r->vaddr == vaddr && r->n == n)
			return r;
	r = g_new0(struct tbrec, 1);
	r->vaddr = vaddr;
	r->n = n;
	r->next = table[h];
	table[h] = r;
	return r;
}

static void on_translate(struct qemu_plugin_tb *tb, void *userdata)
{
	uint64_t vaddr = qemu_plugin_tb_vaddr(tb);
	size_t n = qemu_plugin_tb_n_insns(tb), i;
	struct tbrec *rec = rec_for(vaddr, (uint32_t)n);

	if (vaddr == a_frame)
		qemu_plugin_register_vcpu_tb_exec_cb(tb, on_marker, QEMU_PLUGIN_CB_NO_REGS, (void *)0);
	if (vaddr == a_toggle)
		qemu_plugin_register_vcpu_tb_exec_cb(tb, on_marker, QEMU_PLUGIN_CB_NO_REGS, (void *)1);
	qemu_plugin_register_vcpu_tb_exec_cb(tb, on_tb, QEMU_PLUGIN_CB_NO_REGS, rec);
	if (!use_cache)
		return;
	for (i = 0; i < n; i++) {
		struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
		uint32_t w = 0;

		qemu_plugin_insn_data(insn, &w, 4);
		if ((w >> 26) == 0x33) {
			if (have_regs)
				qemu_plugin_register_vcpu_insn_exec_cb(insn, on_pref, QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)w);
			continue;
		}
		qemu_plugin_register_vcpu_mem_cb(insn, on_mem, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, rec);
	}
}

static void on_init(unsigned int vcpu, void *ud)
{
	GArray *regs;
	guint i;
	static const char *const names[32] = { "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3",
		"t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp",
		"fp", "ra" };

	if (vcpu)
		return;
	regs = qemu_plugin_get_registers();
	for (i = 0; regs && i < regs->len; i++) {
		qemu_plugin_reg_descriptor *d = &g_array_index(regs, qemu_plugin_reg_descriptor, i);
		int k;

		for (k = 0; k < 32; k++) {
			char rn[8];

			snprintf(rn, sizeof(rn), "r%d", k);
			if (!strcmp(d->name, rn) || !strcmp(d->name, names[k]) || (k == 30 && !strcmp(d->name, "s8")))
				gpr[k] = d->handle, have_regs = 1;
		}
	}
	fprintf(stderr, "fcount: %u registers visible, pref modelled: %s\n", regs ? regs->len : 0, have_regs ? "yes" : "no");
	if (regs)
		g_array_free(regs, TRUE);
}

static void report(void *userdata)
{
	uint64_t ti = 0, tf = 0, tld = 0, tst = 0, tm = 0, tpm = 0;
	int k;
	unsigned h;

	for (k = 0; k <= window; k++) {
		fprintf(stderr, "fcount: window %d: %llu frames, %llu insns/frame, loads %llu stores %llu misses %llu+%llu pref %llu (fetch %llu) per frame\n",
			k, (unsigned long long)w_frames[k], (unsigned long long)(w_frames[k] ? w_ins[k] / w_frames[k] : 0),
			(unsigned long long)(w_frames[k] ? w_ld[k] / w_frames[k] : 0), (unsigned long long)(w_frames[k] ? w_st[k] / w_frames[k] : 0),
			(unsigned long long)(w_frames[k] ? w_ldm[k] / w_frames[k] : 0), (unsigned long long)(w_frames[k] ? w_stm[k] / w_frames[k] : 0),
			(unsigned long long)(w_frames[k] ? w_pf[k] / w_frames[k] : 0), (unsigned long long)(w_frames[k] ? w_pfm[k] / w_frames[k] : 0));
		ti += w_ins[k]; tf += w_frames[k]; tld += w_ld[k]; tst += w_st[k]; tm += w_ldm[k] + w_stm[k]; tpm += w_pfm[k];
	}
	if (tf)
		fprintf(stderr, "fcount: TOTAL %llu frames, %llu insns/frame, %llu accesses/frame, %llu demand misses/frame, %llu prefetch fetches/frame\n",
			(unsigned long long)tf, (unsigned long long)(ti / tf), (unsigned long long)((tld + tst) / tf),
			(unsigned long long)(tm / tf), (unsigned long long)(tpm / tf));
	if (profile_path) {
		FILE *f = fopen(profile_path, "w");

		for (h = 0; f && h < HASH; h++) {
			struct tbrec *r;

			for (r = table[h]; r; r = r->next)
				if (r->execs)
					fprintf(f, "%llx %u %llu %llu\n", (unsigned long long)r->vaddr, r->n, (unsigned long long)r->execs, (unsigned long long)r->misses);
		}
		if (f)
			fclose(f);
		fprintf(stderr, "fcount: profile %s (%llu frames)\n", profile_path, (unsigned long long)tf);
	}
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
	int i;

	for (i = 0; i < argc; i++) {
		char *eq = strchr(argv[i], '=');

		if (!eq)
			continue;
		*eq = 0;
		if (!strcmp(argv[i], "frame")) a_frame = strtoull(eq + 1, NULL, 16);
		if (!strcmp(argv[i], "toggle")) a_toggle = strtoull(eq + 1, NULL, 16);
		if (!strcmp(argv[i], "profile")) profile_path = eq + 1;
		if (!strcmp(argv[i], "cache")) use_cache = atoi(eq + 1);
	}
	qemu_plugin_register_vcpu_init_cb(id, on_init, NULL);
	qemu_plugin_register_vcpu_tb_trans_cb(id, on_translate, NULL);
	qemu_plugin_register_atexit_cb(id, report, NULL);
	return 0;
}

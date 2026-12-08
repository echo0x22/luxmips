/* SPDX-License-Identifier: GPL-2.0-only */
/* qcount: QEMU TCG plugin, guest instructions per vCPU (= thread under qemu-user).
 * Args: m0=ADDR .. m7=ADDR (marker function entry points): every time a marker runs, print
 * "qcount: vcpu V mark K icount N" (that vCPU's instructions so far). At exit: per-vCPU totals. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define NM 8
static uint64_t mark[NM];
static struct qemu_plugin_scoreboard *sb;
static qemu_plugin_u64 ic;

static void on_mark(unsigned int vcpu, void *u)
{
	fprintf(stderr, "qcount: vcpu %u mark %d icount %llu\n", vcpu, (int)(uintptr_t)u,
		(unsigned long long)qemu_plugin_u64_get(ic, vcpu));
}

static void on_tb(struct qemu_plugin_tb *tb, void *u)
{
	uint64_t va = qemu_plugin_tb_vaddr(tb);

	qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64, ic,
							  qemu_plugin_tb_n_insns(tb));
	for (int k = 0; k < NM; k++)
		if (mark[k] && va == mark[k])
			qemu_plugin_register_vcpu_tb_exec_cb(tb, on_mark, QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)k);
}

static void on_exit_(void *u)
{
	uint64_t t = 0;

	for (int v = 0; v < qemu_plugin_num_vcpus(); v++) {
		uint64_t n = qemu_plugin_u64_get(ic, v);
		t += n;
		fprintf(stderr, "qcount: vcpu %d total %llu\n", v, (unsigned long long)n);
	}
	fprintf(stderr, "qcount: all total %llu\n", (unsigned long long)t);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
	for (int i = 0; i < argc; i++)
		if (argv[i][0] == 'm' && argv[i][1] >= '0' && argv[i][1] < '0' + NM && argv[i][2] == '=')
			mark[argv[i][1] - '0'] = strtoull(argv[i] + 3, NULL, 16);
	sb = qemu_plugin_scoreboard_new(sizeof(uint64_t));
	ic = qemu_plugin_scoreboard_u64(sb);
	qemu_plugin_register_vcpu_tb_trans_cb(id, on_tb, NULL);
	qemu_plugin_register_atexit_cb(id, on_exit_, NULL);
	return 0;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Run the System settings helper with its real ten-second deadline. */
#include "../lm.h"
#include <assert.h>
#include <sys/stat.h>
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* sys.c's dates look up their words in the menu catalog; this test has none (keys come back) */
const char *I(const char *key) { return key; }

static double elapsed(void)
{
	struct timespec t;
	assert(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void write_helper(const char *path, const char *body)
{
	FILE *f = fopen(path, "w");
	assert(f && fprintf(f, "#!/bin/sh\n%s\n", body) > 0);
	assert(!fclose(f) && !chmod(path, 0700));
}

static void check_query(void)
{
	char root[512], path[600];
	const char *base = getenv("TMPDIR");
	snprintf(root, sizeof(root), "%s/lux-boot-query-XXXXXX", base ? base : "/tmp");
	assert(mkdtemp(root));
	assert(!setenv("LUXMENU_ROOT", root, 1) && !setenv("VF_BOOT_DIR", root, 1));
	const char *dirs[] = { "/usr", "/usr/local", "/usr/local/bin" };
	for (unsigned i = 0; i < 3; i++) {
		snprintf(path, sizeof(path), "%s%s", root, dirs[i]);
		assert(!mkdir(path, 0700));
	}
	snprintf(path, sizeof(path), "%s/usr/local/bin/vf-boot", root);
	write_helper(path, "exec sleep 14");
	double start = elapsed();
	sys_read_boot();
	double dispatch = elapsed() - start;
	assert(dispatch < 0.5 && SI.boot.state == BOOT_READING);
	unsigned ticks = 0;
	while (!sys_collect_boot() && elapsed()-start < 12) {
		sys_read_boot(); /* repeated navigation while pending */
		usleep(20000);
		ticks++;
	}
	double duration = elapsed() - start;
	assert(SI.boot.state == BOOT_FAILED && ticks > 100 && duration < 12);
	write_helper(path, "echo 'mode=auto next_boot=linux current_pair=ok previous_pair=ok'");
	sys_read_boot();
	for (unsigned i=0; i<100 && !sys_collect_boot(); i++) usleep(20000);
	/* The timed-out child's signal may still be pending on a loaded target. */
	if (SI.boot.state == BOOT_FAILED) {
		sys_read_boot();
		for (unsigned i=0; i<100 && !sys_collect_boot(); i++) usleep(20000);
	}
	assert(SI.boot.state == BOOT_READY && !strcmp(SI.boot.next, "linux") && SI.boot.previous_ok);
	assert(!unlink(path));
	for (int i=2; i>=0; i--) {
		snprintf(path, sizeof(path), "%s%s", root, dirs[i]);
		assert(!rmdir(path));
	}
	assert(!rmdir(root));
	printf("query: dispatched %.3f s, %u UI polls, timeout %.3f s, retry read boot pair\n", dispatch, ticks, duration);
}

int main(int argc, char **argv)
{
	char out[8] = "";
	const char *cmd = NULL;
	if (argc != 2) return 2;
	if (!strcmp(argv[1], "query")) { check_query(); return 0; }
	if (!strcmp(argv[1], "normal")) {
		const char *normal[] = { "/bin/sh", "-c", "printf hello; printf 'world' >&2; exit 7", NULL };
		assert(sys_run(normal, out, sizeof(out)) == 7);
		assert(!strcmp(out, "hellowo"));
		char sentinel = 'X';
		assert(sys_run(normal, &sentinel, 0) == 7 && sentinel == 'X');
		puts("normal: exit status, bounded output and zero-capacity buffer passed");
		return 0;
	}
	if (!strcmp(argv[1], "closed"))
		cmd = "exec 1>&- 2>&- 3>&- 4>&- 5>&- 6>&-; exec sleep 14";
	else if (!strcmp(argv[1], "chatty"))
		cmd = "i=0; while [ \"$i\" -lt 65 ]; do echo update; sleep .2; i=$((i+1)); done";
	else if (!strcmp(argv[1], "inherited"))
		cmd = "sleep 14 & echo $!; exit 0";
	if (!cmd) return 2;
	const char *helper[] = { "/bin/sh", "-c", cmd, NULL };
	double start = elapsed();
	int rc = sys_run(helper, out, sizeof(out));
	double seconds = elapsed() - start;
	printf("%s: status=%d duration=%.3f s\n", argv[1], rc, seconds);
	fflush(stdout);
	if (!(rc < 0 && seconds >= 9.5 && seconds < 12.0)) return 1;
	if (!strcmp(argv[1], "inherited")) {
		char path[64], state = 0;
		long child = strtol(out, NULL, 10);
		assert(child > 1);
		snprintf(path, sizeof(path), "/proc/%ld/stat", child);
		for (int i = 0; i < 50; i++) {
			FILE *f = fopen(path, "r");
			if (!f) { assert(errno == ENOENT); state = 'X'; break; }
			assert(fscanf(f, "%*d %*s %c", &state) == 1);
			fclose(f);
			if (state == 'Z' || state == 'X') break;
			usleep(10000);
		}
		assert(state == 'Z' || state == 'X');
	}
	const char *next[] = { "/bin/sh", "-c", "printf next", NULL };
	for (int i = 0; i < 50; i++) {
		if (sys_run(next, out, sizeof(out)) == 0 && !strcmp(out, "next")) return 0;
		usleep(10000);
	}
	return 1;
}

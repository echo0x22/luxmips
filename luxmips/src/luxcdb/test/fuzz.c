/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb fuzz drivers (libFuzzer, clang): one per parser that reads untrusted input.
 *   -DFUZZ_json  the JSON reader and every string/number accessor
 *   -DFUZZ_zip   the zip walker and extractor (into a fresh stage directory under /dev/shm)
 *   -DFUZZ_conf  the Luanti settings file parser and writer
 *   -DFUZZ_png   PNG decoding for thumbnails and the 256 px cap */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../cdb_fix.h"
#include "../cdb_json.h"
#include "../cdb_zip.h"
#include "../ltconf.h"

int LLVMFuzzerTestOneInput(const unsigned char *d, size_t n);

#ifdef FUZZ_json
int LLVMFuzzerTestOneInput(const unsigned char *d, size_t n)
{
	struct cj j;
	struct cdb_error e;
	char s[300];
	long long v;

	if (cj_parse(&j, (const char *)d, n, &e))
		return 0;
	for (int i = 0; i < j.n; i++) {
		cj_str(&j, i, s, sizeof(s));
		cj_str(&j, i, s, 3);
		cj_i64(&j, i, &v);
		cj_bool(&j, i);
		cj_get(&j, i, "release");
		cj_skip(&j, i);
	}
	cj_free(&j);
	return 0;
}
#endif

#ifdef FUZZ_zip
static void rm_tree(const char *p)
{
	char cmd[300];

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", p);
	if (system(cmd))
		abort();
}

int LLVMFuzzerTestOneInput(const unsigned char *d, size_t n)
{
	static char base[100];
	struct zsrc src = { .fd = -1, .mem = d, .mem_off = 0, .mem_len = n, .size = n };
	struct zip z;
	struct zstats st;
	struct zlimits lim = { 8 << 20 };
	struct cdb_error e;
	int fd;

	if (!base[0])
		snprintf(base, sizeof(base), "/dev/shm/luxcdb-fuzz-%d", (int)getpid());
	mkdir(base, 0755);
	if (zip_open(&z, &src, &e) || zip_scan(&z, &st, 8 << 20, &e))
		goto out;
	/* extraction reads through a file, as on the device */
	{
		char zp[140], stage[140];

		snprintf(zp, sizeof(zp), "%s/in.zip", base);
		snprintf(stage, sizeof(stage), "%s/stage", base);
		fd = open(zp, O_RDWR | O_CREAT | O_TRUNC, 0600);
		if (fd < 0 || write(fd, d, n) != (ssize_t)n)
			abort();
		mkdir(stage, 0755);
		{
			int sfd = open(stage, O_RDONLY | O_DIRECTORY);
			struct zsrc fs = { .fd = fd, .size = n };

			if (!zip_open(&z, &fs, &e))
				zip_extract(&z, sfd, &lim, NULL, NULL, &e);
			close(sfd);
		}
		close(fd);
	}
out:
	rm_tree(base);
	return 0;
}
#endif

#ifdef FUZZ_conf
int LLVMFuzzerTestOneInput(const unsigned char *d, size_t n)
{
	struct ltconf *c = ltconf_parse((const char *)d, n, n & 1 ? "[end_of_params]" : NULL);
	const char *k, *v;
	char *t;

	if (!c)
		return 0;
	for (int i = 0; ltconf_item(c, i, &k, &v); i++)
		ltconf_get(c, k);
	ltconf_set(c, "world_name", "x");
	ltconf_set(c, "load_mod_y", "true");
	t = ltconf_text(c, NULL);
	if (t) {	/* what we write must parse again with the same values */
		struct ltconf *c2 = ltconf_parse(t, strlen(t), n & 1 ? "[end_of_params]" : NULL);

		if (c2 && strcmp(ltconf_get(c2, "world_name"), "x"))
			abort();
		ltconf_free(c2);
		free(t);
	}
	ltconf_free(c);
	return 0;
}
#endif

#ifdef FUZZ_png
int LLVMFuzzerTestOneInput(const unsigned char *d, size_t n)
{
	uint32_t *px;
	int w, h;

	if (!cdb_png_argb(d, n, 64, 64, &px, &w, &h))
		free(px);
	return 0;
}
#endif

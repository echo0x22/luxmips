/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb unit tests (host and qemu-mipsel), and small entry points for test/run_tests.py:
 *   unit                       the built-in cases (JSON, settings files, names, Markdown, map generators)
 *   unit zip FILE STAGE [MAX]  extract into STAGE (must exist): "ok files bytes" or "err code text"
 *   unit zipscan FILE          central directory counts (preflight)
 *   unit pngcap DIR NAME CAP   reduce one PNG: "changed" / "kept" / "toobig" / "err"
 *   unit capstop DIR N         cdb_fix_cap whose stop answers yes from its Nth question: "stopped" / "done"
 *   unit argb FILE MAXW MAXH   decode a PNG thumbnail: "w h sum"
 *   unit verify DIR [KEY REL]  check a tree against its .luxcdb.manifest: "good" / "damaged" / "nomanifest" /
 *                              "other" (the manifest is not KEY's release REL) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../cdb_api.h"
#include "../cdb_fix.h"
#include "../cdb_install.h"
#include "../cdb_json.h"
#include "../cdb_net.h"
#include "../cdb_world.h"
#include "../cdb_zip.h"
#include "../ltconf.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKS(a, b) do { checks++; if (strcmp((a), (b))) { fails++; fprintf(stderr, "FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static int jparse(const char *s, struct cj *j)
{
	struct cdb_error e = { "", "", 0 };

	return cj_parse(j, s, strlen(s), &e);
}

static void test_json(void)
{
	struct cj j;
	char s[64], big[200];
	long long v;
	int i, a;

	CHECK(!jparse("[{\"author\":\"Wuzzy\",\"name\":\"tutorial\",\"release\":28723,\"aliases\":[\"a/b\",\"c/d\"],"
		      "\"t\":\"x\\u00e9\\ud83d\\ude00\\n\\\"q\\\"\",\"n\":null,\"b\":true,\"f\":1.5}]", &j));
	CHECK(cj_type(&j, 0) == 'a' && cj_size(&j, 0) == 1);
	i = 1;
	CHECK(cj_type(&j, i) == 'o');
	CHECK(!cj_get_str(&j, i, "author", s, sizeof(s)));
	CHECKS(s, "Wuzzy");
	CHECK(cj_get_i64(&j, i, "release", 0) == 28723);
	a = cj_get(&j, i, "aliases");
	CHECK(cj_type(&j, a) == 'a' && cj_size(&j, a) == 2);
	CHECK(cj_str(&j, cj_skip(&j, a + 1), s, sizeof(s)) == 3);
	CHECKS(s, "c/d");
	CHECK(cj_get_str(&j, i, "t", s, sizeof(s)) == 0);
	CHECKS(s, "x\xc3\xa9\xf0\x9f\x98\x80\n\"q\"");
	CHECK(cj_type(&j, cj_get(&j, i, "n")) == 'n');
	CHECK(cj_bool(&j, cj_get(&j, i, "b")) == 1);
	CHECK(cj_i64(&j, cj_get(&j, i, "f"), &v) == -1);	/* fractions are not integers */
	CHECK(cj_get(&j, i, "missing") == -1);
	/* truncation keeps whole characters */
	CHECK(cj_str(&j, cj_get(&j, i, "t"), s, 3) > 2);
	CHECKS(s, "x");
	cj_free(&j);

	/* malformed input */
	CHECK(jparse("[1,2", &j));
	CHECK(jparse("{\"a\":}", &j));
	CHECK(jparse("{\"a\" 1}", &j));
	CHECK(jparse("[tru]", &j));
	memset(big, '[', 65);
	memset(big + 65, ']', 65);
	big[130] = 0;
	CHECK(jparse(big, &j));		/* nesting 65 */
	big[64] = ']';
	memset(big, '[', 64);
	memset(big + 64, ']', 64);
	big[128] = 0;
	CHECK(!jparse(big, &j));	/* nesting 64 */
	cj_free(&j);
	CHECK(jparse("[\"a\\x\"]", &j));		/* bad escape: the whole answer is refused */
	CHECK(jparse("[01]", &j));
	CHECK(jparse("[1.]", &j));
	CHECK(jparse("[1,]", &j));
	CHECK(jparse("{\"a\":1,}", &j));
	CHECK(jparse("1 2", &j));
	CHECK(!jparse("[99999999999999999999, \"\\ud800\", \"\\udc00x\", \"\\u0000\", \"ok\", -1.5e3]", &j));
	CHECK(cj_i64(&j, 1, &v) < 0);			/* overflow */
	CHECK(cj_str(&j, 2, s, sizeof(s)) < 0);		/* lone high surrogate */
	CHECK(cj_str(&j, 3, s, sizeof(s)) < 0);		/* lone low surrogate */
	CHECK(cj_str(&j, 4, s, sizeof(s)) < 0);		/* NUL */
	CHECK(cj_str(&j, 5, s, sizeof(s)) == 2);
	CHECK(cj_type(&j, 6) == 'd' && cj_i64(&j, 6, &v) < 0);
	cj_free(&j);
	CHECK(!jparse("[\"\xff\xfe\", \"\xc3\x28\", \"a\tb\"]", &j));
	CHECK(cj_str(&j, 1, s, sizeof(s)) < 0);		/* invalid UTF-8 */
	CHECK(cj_str(&j, 2, s, sizeof(s)) < 0);
	CHECK(cj_str(&j, 3, s, sizeof(s)) < 0);		/* raw control character */
	cj_free(&j);
	{
		char *huge = malloc(CJ_MAX_INPUT + 2);
		struct cdb_error e = { "", "", 0 };

		memset(huge, ' ', CJ_MAX_INPUT + 1);
		huge[0] = '[';
		huge[CJ_MAX_INPUT] = ']';
		CHECK(cj_parse(&j, huge, CJ_MAX_INPUT + 1, &e) && !strcmp(e.code, "json"));
		free(huge);
	}
}

static void test_conf(void)
{
	const char *in = "# comment\n\nname = Tutorial\nweird line\ndescription = \"\"\"\nline 1\nline 2\n\"\"\"\n"
			 "group = {\n\ta = 1\n}\nname=Second\n[end_of_params]\nafter = dropped\n";
	struct ltconf *c = ltconf_parse(in, strlen(in), "[end_of_params]");
	char *t;
	size_t n;

	CHECK(c != NULL);
	if (!c)
		return;
	CHECKS(ltconf_get(c, "name"), "Second");	/* the last one wins */
	CHECKS(ltconf_get(c, "description"), "line 1\nline 2");
	CHECK(ltconf_get(c, "a") == NULL);		/* inside a group: opaque */
	t = ltconf_text(c, &n);
	CHECKS(t, "# comment\n\nname = Tutorial\nweird line\ndescription = \"\"\"\nline 1\nline 2\n\"\"\"\n"
		  "group = {\n\ta = 1\n}\nname=Second\n[end_of_params]\n");
	free(t);
	CHECK(!ltconf_set(c, "name", "X"));
	CHECK(!ltconf_set(c, "author", "Wuzzy"));
	CHECK(!ltconf_set(c, "description", "line 1\nline 2"));	/* unchanged: kept as it is */
	t = ltconf_text(c, &n);
	CHECKS(t, "# comment\n\nname = X\nweird line\ndescription = \"\"\"\nline 1\nline 2\n\"\"\"\n"
		  "group = {\n\ta = 1\n}\nname = X\nauthor = Wuzzy\n[end_of_params]\n");
	free(t);
	CHECK(ltconf_set(c, "bad key", "v") < 0);
	CHECK(ltconf_set(c, "k", "a\n\"\"\"\nb") < 0);
	ltconf_free(c);

	c = ltconf_parse("a = 1", 5, NULL);	/* no newline at the end: added before a new key */
	CHECK(!ltconf_set(c, "b", "2"));
	t = ltconf_text(c, NULL);
	CHECKS(t, "a = 1\nb = 2\n");
	free(t);
	ltconf_free(c);

	c = ltconf_parse("", 0, "[end_of_params]");	/* map_meta.txt from nothing */
	ltconf_set(c, "mg_name", "v7");
	ltconf_set(c, "seed", "123");
	t = ltconf_text(c, NULL);
	CHECKS(t, "mg_name = v7\nseed = 123\n[end_of_params]\n");
	free(t);
	ltconf_free(c);

	{	/* caps */
		char *line = malloc(LTCONF_MAX_LINE + 10);

		memset(line, 'x', LTCONF_MAX_LINE + 5);
		memcpy(line, "k = ", 4);
		line[LTCONF_MAX_LINE + 5] = 0;
		CHECK(ltconf_parse(line, strlen(line), NULL) == NULL);
		free(line);
		line = calloc(1, LTCONF_MAX_FILE + 10);
		memset(line, '\n', LTCONF_MAX_FILE + 1);
		CHECK(ltconf_parse(line, LTCONF_MAX_FILE + 1, NULL) == NULL);
		free(line);
	}
	c = ltconf_parse("x = true\ny = 0\nz = yes\n", 22, NULL);
	CHECK(ltconf_get_bool(c, "x", 0) == 1 && ltconf_get_bool(c, "y", 1) == 0 && ltconf_get_bool(c, "z", 0) == 1 &&
	      ltconf_get_bool(c, "w", 7) == 7);
	ltconf_free(c);
}

static void test_names(void)
{
	char o[64];

	cdb_world_folder("Мой мир", o, sizeof(o));
	CHECKS(o, "moy_mir");
	cdb_world_folder("Hello, World! 2", o, sizeof(o));
	CHECKS(o, "hello_world_2");
	cdb_world_folder("Щука-Ёж", o, sizeof(o));
	CHECKS(o, "shchuka-ezh");
	cdb_world_folder("日本", o, sizeof(o));
	CHECKS(o, "");
	cdb_world_folder("a very long title that goes on and on and on", o, sizeof(o));
	CHECK(strlen(o) <= 32);
	cdb_normalize_game_id("sokoblox_game", o, sizeof(o));
	CHECKS(o, "sokoblox");
	cdb_normalize_game_id("_game", o, sizeof(o));
	CHECKS(o, "_game");
	CHECK(cdb_valid_key("Wuzzy/tutorial"));
	CHECK(cdb_valid_key("Mr._Rar/edit"));
	CHECK(cdb_valid_key("Nathan.S/sss"));
	CHECK(!cdb_valid_key("../x"));
	CHECK(!cdb_valid_key(".hidden/x"));
	CHECK(!cdb_valid_key("a/B"));
	CHECK(!cdb_valid_key("a/b/c"));
	CHECK(!cdb_valid_key("a b/c"));
	CHECK(!cdb_valid_key("/c"));
	cdb_key_file("Wuzzy/tutorial", o, sizeof(o));
	CHECKS(o, "Wuzzy__tutorial");
	cdb_sanitize("a\tb\nc\x01\xff\xc3\xa9", 9, o, 20);
	CHECKS(o, "a b c \xef\xbf\xbd\xc3\xa9");
	cdb_sanitize("\xc3\xa9\xc3\xa9", 4, o, 3);	/* cut on a character boundary */
	CHECKS(o, "\xc3\xa9");
	CHECK(cdb_tenths("+8.3") == 83 && cdb_tenths("-1.4") == -14 && cdb_tenths("60") == 600 && cdb_tenths("") == -1);
}

static void test_markdown(void)
{
	char o[400];

	cdb_markdown_text("# Title\n\nSome **bold** and [a link](https://x.y/z) and ![img](a.png).\n\n* one\n- two\n"
			  "```\ncode *stays*\n```\n<b>tag</b> &amp; done\n", o, sizeof(o));
	CHECKS(o, "Title\n\nSome bold and a link and .\n\n\xe2\x80\xa2 one\n\xe2\x80\xa2 two\ncode *stays*\ntag & done");
}

static void test_mapgens(void)
{
	struct cdb_inst_item g;
	char c[8][16], d[16];
	int n;

	memset(&g, 0, sizeof(g));
	n = cdb_mapgen_candidates(&g, c, 8);
	CHECK(n == 8 && !strcmp(c[0], "v7") && !strcmp(c[7], "v5"));
	strcpy(g.disallowed, "v7,flat");
	n = cdb_mapgen_candidates(&g, c, 8);
	CHECK(n == 6 && !strcmp(c[0], "v6"));
	cdb_mapgen_default(&g, "carpathian", d, sizeof(d));
	CHECKS(d, "carpathian");
	cdb_mapgen_default(&g, "v7", d, sizeof(d));	/* the catalogue's is disallowed: next rule */
	CHECKS(d, "v6");
	strcpy(g.mg_name, "valleys");
	cdb_mapgen_default(&g, "", d, sizeof(d));
	CHECKS(d, "valleys");
	strcpy(g.allowed, "singlenode");
	n = cdb_mapgen_candidates(&g, c, 8);
	CHECK(n == 1 && !strcmp(c[0], "singlenode"));
	strcpy(g.disallowed, "singlenode");
	n = cdb_mapgen_candidates(&g, c, 8);
	CHECK(n == 1 && !strcmp(c[0], "singlenode"));	/* never nothing */
}

static void test_clock(void)
{
	long long b = 1795000000;	/* a build time (2026-11) */

	CHECK(cdb_clock_date_ok(b + 86400, 0, b));		/* 1970 clock, Date a day after the build */
	CHECK(!cdb_clock_date_ok(b - 1, 0, b));			/* before the build: no use */
	CHECK(!cdb_clock_date_ok(b + 3LL * 365 * 86400, 0, b));	/* 2029: a forged Date far ahead */
	CHECK(!cdb_clock_date_ok(2366841600LL, 0, b));		/* 2045 */
	CHECK(!cdb_clock_date_ok(b + 100, b + 200, b));		/* never backwards */
	CHECK(!cdb_clock_date_ok(-1, 0, b));
}

static int stop_after;
static int stop_n(void *ctx)
{
	(void)ctx;
	return --stop_after < 0;
}

static int do_zip(const char *file, const char *stage, unsigned long long max)
{
	int fd = open(file, O_RDONLY), sfd = open(stage, O_RDONLY | O_DIRECTORY);
	struct stat st;
	struct zsrc src;
	struct zip z;
	struct zstats zs;
	struct zlimits lim = { max ? max : (1ULL << 30) };
	struct cdb_error e = { "", "", 0 };
	struct wbw *w = wbw_new();

	if (fd < 0 || sfd < 0 || fstat(fd, &st))
		return printf("err io open\n"), 1;
	src = (struct zsrc){ .fd = fd, .size = (uint64_t)st.st_size };
	if (zip_open(&z, &src, &e) || zip_scan(&z, &zs, lim.max_total, &e) || zip_extract(&z, sfd, &lim, w, NULL, &e)) {
		printf("err %s %s\n", e.code, e.text);
		wbw_free(w);
		return 1;
	}
	wbw_free(w);
	printf("ok %u %llu\n", zs.files, (unsigned long long)zs.unpacked);
	return 0;
}

static int do_zipscan(const char *file)
{
	int fd = open(file, O_RDONLY);
	struct stat st;
	struct zsrc src;
	struct zip z;
	struct zstats zs;
	struct cdb_error e = { "", "", 0 };

	if (fd < 0 || fstat(fd, &st))
		return printf("err io open\n"), 1;
	src = (struct zsrc){ .fd = fd, .size = (uint64_t)st.st_size };
	if (zip_open(&z, &src, &e) || zip_scan(&z, &zs, 1ULL << 30, &e))
		return printf("err %s %s\n", e.code, e.text), 1;
	printf("ok entries=%u files=%u dirs=%u skipped=%u unpacked=%llu lua=%llu png=%u/%llu ogg=%llu models=%u\n",
	       zs.entries, zs.files, zs.dirs, zs.skipped, (unsigned long long)zs.unpacked, (unsigned long long)zs.lua_bytes,
	       zs.png_count, (unsigned long long)zs.png_bytes, (unsigned long long)zs.ogg_bytes, zs.model_count);
	return 0;
}

int main(int argc, char **argv)
{
	cdb_paths_init();
	if (argc >= 4 && !strcmp(argv[1], "zip"))
		return do_zip(argv[2], argv[3], argc > 4 ? strtoull(argv[4], NULL, 10) : 0);
	if (argc == 3 && !strcmp(argv[1], "zipscan"))
		return do_zipscan(argv[2]);
	if (argc == 5 && !strcmp(argv[1], "pngcap")) {
		int d = open(argv[2], O_RDONLY | O_DIRECTORY);
		int r = d < 0 ? -1 : cdb_png_cap_file(d, argv[3], atoi(argv[4]), NULL, NULL, NULL);

		printf("%s\n", r == 1 ? "changed" : r == 0 ? "kept" : r == -2 ? "toobig" : "err");
		return r < 0;
	}
	if (argc == 4 && !strcmp(argv[1], "capstop")) {
		int d = open(argv[2], O_RDONLY | O_DIRECTORY), r;
		struct cdb_fix_stats st;
		struct cdb_error e = { "", "", 0 };

		stop_after = atoi(argv[3]);
		r = d < 0 ? -1 : cdb_fix_cap(d, 256, NULL, &st, stop_n, NULL, &e);
		printf("%s %u\n", r ? e.code : "done", st.changed);
		return 0;
	}
	if (argc == 5 && !strcmp(argv[1], "argb")) {
		size_t len = 0;
		char *buf = cdb_read_at(AT_FDCWD, argv[2], 16 << 20, &len);
		uint32_t *px;
		int w, h;
		unsigned long long sum = 0;

		if (!buf || cdb_png_argb(buf, len, atoi(argv[3]), atoi(argv[4]), &px, &w, &h)) {
			free(buf);
			return printf("err\n"), 1;
		}
		for (int i = 0; i < w * h; i++)
			sum = sum * 31 + px[i];
		printf("%d %d %llu\n", w, h, sum);
		free(px);
		free(buf);
		return 0;
	}
	if ((argc == 3 || argc == 5) && !strcmp(argv[1], "verify")) {
		int d = open(argv[2], O_RDONLY | O_DIRECTORY);
		char why[200] = "";
		int r = d < 0 ? -1 : cdb_verify_tree(d, argc == 5 ? argv[3] : NULL, argc == 5 ? atol(argv[4]) : 0, why,
						     sizeof(why));

		printf("%s %s\n", !r ? "good" : r == -2 ? "nomanifest" : r == -3 ? "other" : "damaged", why);
		return r != 0;
	}
	test_json();
	test_conf();
	test_names();
	test_markdown();
	test_mapgens();
	test_clock();
	printf("unit: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* Host test of luxi18n.h, driven by luxmips/tools/test_luxi18n.py: prints domain's texts for keys
 * read from stdin, one "key<TAB>text" line each (a line break as "\\n"), after "open=<rc> lang=<code> rtl=<0|1>". */
#define LUXI18N_IMPLEMENTATION
#include "luxi18n.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	char key[256];
	int rc = lx_i18n_open(argc > 1 ? argv[1] : "");

	printf("open=%d lang=%s rtl=%d\n", rc, lx_lang(), lx_rtl());
	while (fgets(key, sizeof(key), stdin)) {
		key[strcspn(key, "\n")] = 0;
		printf("%s\t", key);
		for (const char *p = LX(key); *p; p++)	/* a line break prints as "\\n" */
			fputs(*p == '\n' ? "\\n" : (char[2]){ *p, 0 }, stdout);
		putchar('\n');
	}
	lx_i18n_close();
	return 0;
}

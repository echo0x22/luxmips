/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: per-site switches (JavaScript on, ad blocking off) over NetSurf's global options.
 * A small list read once and rewritten on every change; hosts compare without "www.". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "content/lux_sites.h"

#define MAXSITES 256

static struct { char host[96]; int flags; } sites[MAXSITES];
static int nsites, loaded;

static const char *path(void)
{
	const char *p = getenv("LUXSURF_SITES");

	return p ? p : "/root/.luxsurf/sites";
}

static void load(void)
{
	char line[160], host[96], fl[16];
	FILE *f;

	loaded = 1;
	f = fopen(path(), "r");
	if (!f)
		return;
	while (nsites < MAXSITES && fgets(line, sizeof(line), f))
		if (sscanf(line, "%95s %15s", host, fl) == 2) {
			snprintf(sites[nsites].host, sizeof(sites[nsites].host), "%s", host);
			sites[nsites].flags = (strchr(fl, 'j') ? LUX_SITE_JS : 0) | (strchr(fl, 'a') ? LUX_SITE_NOBLOCK : 0);
			nsites++;
		}
	fclose(f);
}

static void save(void)
{
	char tmp[512], dir[512], *slash;
	FILE *f;
	int i;

	snprintf(dir, sizeof(dir), "%s", path());
	slash = strrchr(dir, '/');
	if (slash) {
		*slash = 0;
		mkdir(dir, 0700);
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", path());
	f = fopen(tmp, "w");
	if (!f)
		return;
	for (i = 0; i < nsites; i++)
		if (sites[i].flags)
			fprintf(f, "%s %s%s\n", sites[i].host, sites[i].flags & LUX_SITE_JS ? "j" : "",
				sites[i].flags & LUX_SITE_NOBLOCK ? "a" : "");
	if (fclose(f) == 0)
		rename(tmp, path());
}

static int find(const char *host, size_t len)
{
	int i;

	if (len > 4 && !strncasecmp(host, "www.", 4)) {
		host += 4;
		len -= 4;
	}
	if (!loaded)
		load();
	for (i = 0; i < nsites; i++)
		if (strlen(sites[i].host) == len && !strncasecmp(sites[i].host, host, len))
			return i;
	return -1;
}

int lux_site_flags_host(const char *host, size_t len)
{
	int i = find(host, len);

	return i < 0 ? 0 : sites[i].flags;
}

static int flags_of(struct nsurl *page)
{
	lwc_string *h;
	int fl = 0;

	if (!page || !(h = nsurl_get_component(page, NSURL_HOST)))
		return 0;
	fl = lux_site_flags_host(lwc_string_data(h), lwc_string_length(h));
	lwc_string_unref(h);
	return fl;
}

bool lux_site_js(struct nsurl *page)
{
	return nsoption_bool(enable_javascript) || (flags_of(page) & LUX_SITE_JS);
}

bool lux_site_block(struct nsurl *page)
{
	return !(flags_of(page) & LUX_SITE_NOBLOCK);
}

void lux_site_toggle(struct nsurl *page, int flag)
{
	lwc_string *h;
	const char *s;
	size_t len;
	int i;

	if (!page || !(h = nsurl_get_component(page, NSURL_HOST)))
		return;
	s = lwc_string_data(h);
	len = lwc_string_length(h);
	i = find(s, len);
	if (i < 0 && nsites < MAXSITES) {
		if (len > 4 && !strncasecmp(s, "www.", 4)) {
			s += 4;
			len -= 4;
		}
		i = nsites++;
		snprintf(sites[i].host, sizeof(sites[i].host), "%.*s", (int)len, s);
		sites[i].flags = 0;
	}
	if (i >= 0) {
		sites[i].flags ^= flag;
		save();
	}
	lwc_string_unref(h);
}

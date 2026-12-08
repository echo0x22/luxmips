/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: per-site switches (JavaScript on, ad blocking off), lux_sites.c. */
#ifndef NETSURF_CONTENT_LUX_SITES_H
#define NETSURF_CONTENT_LUX_SITES_H

#include <stdbool.h>

struct nsurl;

/* per-site exceptions to the global settings, one line per host in LUXSURF_SITES
 * (default /root/.luxsurf/sites): "host j" = JavaScript on, "host a" = no ad blocking */
enum { LUX_SITE_JS = 1, LUX_SITE_NOBLOCK = 2 };

bool lux_site_js(struct nsurl *page);		/* scripts run on this page */
bool lux_site_block(struct nsurl *page);	/* the ad blocker applies to this page */
void lux_site_toggle(struct nsurl *page, int flag);
int lux_site_flags_host(const char *host, size_t len);

#endif

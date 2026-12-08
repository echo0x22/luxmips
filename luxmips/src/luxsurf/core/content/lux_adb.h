/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: the ad blocker's interface to NetSurf (lux_adb.c): request filtering, the current
 * page's state for the toolbar, element hiding. */
#ifndef NETSURF_CONTENT_LUX_ADB_H
#define NETSURF_CONTENT_LUX_ADB_H

#include <stdbool.h>
#include <stdint.h>
#include "netsurf/content_type.h"

struct nsurl;

/* Every fetch passes here (hlcache_handle_retrieve). A blocked one is replaced by an empty
 * data: URL of the expected kind (*out, a new reference) and true is returned. Documents also
 * start a new page: its exceptions ($document, $generichide), the per-site switch, the counter. */
bool lux_adb_filter(struct nsurl *url, struct nsurl *referer, content_type accepted, bool child,
		    struct nsurl **out);

/* the page now shown (the last document fetched), its blocked requests, whether blocking is
 * off for it (per-site switch or a @@...$document rule) */
struct nsurl *lux_adb_page(void);
unsigned lux_adb_blocked(void);
bool lux_adb_page_off(void);
unsigned lux_adb_page_hide(void);	/* ADB_T_GENERICHIDE / ELEMHIDE / SPECIFICHIDE */
bool lux_adb_ready(void);
void lux_adb_enable(bool on);		/* the whole blocker (control FIFO "adblock on|off") */

/* element hiding for an HTML page; keys: ".class"/"#id" strings found in its DOM */
int lux_adb_cosmetic(const char *host, size_t host_len, const char *const *keys, const size_t *key_lens,
		     int nkeys, int max, void (*emit)(void *ctx, const char *sel), void *ctx);

#endif

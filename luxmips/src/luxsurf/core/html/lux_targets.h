/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: the focusable links and form controls of a laid-out HTML page (lux_targets.c), for
 * D-pad navigation in lux_nav.c. */
#ifndef NETSURF_HTML_LUX_TARGETS_H
#define NETSURF_HTML_LUX_TARGETS_H

struct hlcache_handle;

enum { LUX_T_LINK = 1, LUX_T_INPUT = 2, LUX_T_BUTTON = 3 };

/** a focusable thing on the page, document pixels */
struct lux_target {
	int x0, y0, x1, y1;	/**< union of its boxes */
	int cx, cy;		/**< where a click lands (middle of the first box) */
	const void *id;		/**< the link's URL or the form control: same id = same target */
	int kind;
};

/** fill t[0..max) with the targets of an HTML content in tree order; returns the count */
int lux_targets(struct hlcache_handle *h, struct lux_target *t, int max);

#endif

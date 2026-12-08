/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: element hiding for HTML pages (lux_cosmetic.c), called before the box tree is built. */
#ifndef NETSURF_HTML_LUX_COSMETIC_H
#define NETSURF_HTML_LUX_COSMETIC_H

#include <stdbool.h>

struct html_content;

/* add the page's element-hiding stylesheet; true if one is now being fetched (the conversion
 * then waits for it like for any stylesheet) */
bool lux_cosmetic_inject(struct html_content *c);

#endif

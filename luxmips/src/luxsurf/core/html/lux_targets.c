/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: the things a remote can focus on an HTML page (links and form controls), for
 * D-pad navigation in the framebuffer frontend (lux_nav.c). Lives in content/handlers/html
 * because it walks the layout box tree.
 *
 * A link is every box laid out inside the <a> (text runs, images): runs of the same link that
 * follow each other in tree order become one target whose rectangle is their union and whose
 * click point is the middle of its first run. Coordinates are document pixels (unscaled). */
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "utils/nsurl.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "content/hlcache.h"
#include "css/utils.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/form_internal.h"
#include "html/lux_targets.h"

struct walk {
	struct lux_target *t;
	int n, max;
	const void *last_id;
};

static void add(struct walk *w, struct box *b, const void *id, int kind)
{
	int x, y, x1, y1;
	struct lux_target *t;

	if (b->width <= 0 || b->height <= 0)
		return;
	if (b->style && css_computed_visibility(b->style) == CSS_VISIBILITY_HIDDEN)
		return;
	box_coords(b, &x, &y);
	x1 = x + b->padding[LEFT] + b->width + b->padding[RIGHT];
	y1 = y + b->padding[TOP] + b->height + b->padding[BOTTOM];
	if (w->n > 0 && w->last_id == id) {
		t = &w->t[w->n - 1];		/* the next run of the same link */
		t->x0 = x < t->x0 ? x : t->x0;
		t->y0 = y < t->y0 ? y : t->y0;
		t->x1 = x1 > t->x1 ? x1 : t->x1;
		t->y1 = y1 > t->y1 ? y1 : t->y1;
		return;
	}
	if (w->n >= w->max)
		return;
	t = &w->t[w->n++];
	t->x0 = x;
	t->y0 = y;
	t->x1 = x1;
	t->y1 = y1;
	t->cx = (x + x1) / 2;
	t->cy = (y + y1) / 2;
	t->id = id;
	t->kind = kind;
	w->last_id = id;
}

static void walk(struct walk *w, struct box *b)
{
	for (; b; b = b->next) {
		if (b->gadget) {
			switch (b->gadget->type) {
			case GADGET_HIDDEN:
				break;
			case GADGET_TEXTBOX:
			case GADGET_PASSWORD:
			case GADGET_TEXTAREA:
				add(w, b, b->gadget, LUX_T_INPUT);
				w->last_id = NULL;
				continue;	/* its inner text boxes are not targets */
			default:
				add(w, b, b->gadget, LUX_T_BUTTON);
				w->last_id = NULL;
				continue;
			}
		} else if (b->href && (b->type == BOX_BLOCK || b->type == BOX_INLINE_BLOCK || b->type == BOX_FLEX ||
				       b->type == BOX_INLINE_FLEX) && (!b->parent || b->parent->href != b->href)) {
			/* a link laid out as a block (a tile, a card): the whole box is the target */
			add(w, b, b->href, LUX_T_LINK);
			continue;
		} else if (b->href && (b->type == BOX_TEXT || b->object)) {
			add(w, b, b->href, LUX_T_LINK);
		} else if (b->type != BOX_INLINE && b->type != BOX_INLINE_END && !b->href) {
			w->last_id = NULL;	/* a link interrupted by other content starts anew */
		}
		if (b->children && !b->iframe)
			walk(w, b->children);	/* floats are in the normal child list too */
	}
}

int lux_targets(struct hlcache_handle *h, struct lux_target *t, int max)
{
	struct content *c;
	html_content *html;
	struct walk w = { t, 0, max, NULL };

	if (!h || content_get_type(h) != CONTENT_HTML)
		return 0;
	c = hlcache_handle_get_content(h);
	html = (html_content *)c;
	if (!html || !html->layout)
		return 0;
	walk(&w, html->layout);
	return w.n;
}

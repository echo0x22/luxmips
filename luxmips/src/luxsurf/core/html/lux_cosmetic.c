/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsurf: element hiding (uBO "cosmetic filtering") for an HTML page, once its DOM is complete
 * and before the box tree is built. The page's distinct class and id names are collected; the
 * generic selectors filed under them, the few generic ones without a class/id and the site's
 * own selectors (minus its exceptions) become one small stylesheet, added like an inline
 * <style>. A page thus gets tens of selectors, not EasyList's thousands. */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dom/dom.h>

#include "utils/nsurl.h"
#include "utils/log.h"
#include "utils/corestrings.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "content/lux_adb.h"
#include "html/private.h"
#include "html/css.h"
#include "html/lux_cosmetic.h"

#define MAXKEYS		2048
#define MAXSEL		400

struct keys {
	char *k[MAXKEYS];
	size_t len[MAXKEYS];
	uint32_t hash[MAXKEYS * 2];	/* open addressing set of what is already in k[] */
	int n;
};

static uint32_t h32(const char *s, size_t n)
{
	uint32_t h = 0x811c9dc5u;

	while (n--)
		h = (h ^ (unsigned char)*s++) * 0x01000193u;
	return h | 1;
}

static void add_key(struct keys *k, char kind, const char *s, size_t n)
{
	char buf[128];
	uint32_t h, i;

	if (!n || n + 2 > sizeof(buf) || k->n >= MAXKEYS)
		return;
	buf[0] = kind;
	memcpy(buf + 1, s, n);
	h = h32(buf, n + 1);
	for (i = h % (MAXKEYS * 2); k->hash[i]; i = (i + 1) % (MAXKEYS * 2))
		if (k->hash[i] == h)
			return;
	k->hash[i] = h;
	k->k[k->n] = strndup(buf, n + 1);
	k->len[k->n] = n + 1;
	if (k->k[k->n])
		k->n++;
}

/* n: a node we hold a reference to (released here), then its following siblings */
static void walk(struct keys *k, dom_node *n)
{
	while (n) {
		dom_node *next = NULL, *child = NULL;
		dom_node_type t;

		if (dom_node_get_node_type(n, &t) == DOM_NO_ERR && t == DOM_ELEMENT_NODE) {
			lwc_string **cls = NULL;
			uint32_t nc = 0, i;
			dom_string *id = NULL;

			if (dom_element_get_classes((dom_element *)n, &cls, &nc) == DOM_NO_ERR) {
				for (i = 0; i < nc; i++) {
					add_key(k, '.', lwc_string_data(cls[i]), lwc_string_length(cls[i]));
					lwc_string_unref(cls[i]);
				}
			}
			if (dom_element_get_attribute(n, corestring_dom_id, &id) == DOM_NO_ERR && id) {
				add_key(k, '#', dom_string_data(id), dom_string_byte_length(id));
				dom_string_unref(id);
			}
			if (dom_node_get_first_child(n, &child) == DOM_NO_ERR && child)
				walk(k, child);
		}
		if (dom_node_get_next_sibling(n, &next) != DOM_NO_ERR)
			next = NULL;
		dom_node_unref(n);
		n = next;
	}
}

struct css {
	char *buf;
	size_t len, cap;
};

static void emit(void *ctx, const char *sel)
{
	struct css *c = ctx;
	size_t l = strlen(sel) + 32;

	if (c->len + l + 1 > c->cap) {
		size_t cap = (c->cap + l) * 2;
		char *nb = realloc(c->buf, cap);

		if (!nb)
			return;
		c->buf = nb;
		c->cap = cap;
	}
	c->len += (size_t)snprintf(c->buf + c->len, c->cap - c->len, "%s{display:none!important}\n", sel);
}

bool lux_cosmetic_inject(html_content *c)
{
	static struct keys k;
	struct css css = { NULL, 0, 0 };
	dom_node *root = NULL;
	lwc_string *host;
	int n, i;
	nserror err;

	if (!lux_adb_ready() || lux_adb_page_off())
		return false;
	host = nsurl_get_component(content_get_url(&c->base), NSURL_HOST);
	if (!host)
		return false;
	memset(&k, 0, sizeof(k));
	if (dom_document_get_document_element(c->document, &root) == DOM_NO_ERR && root)
		walk(&k, root);		/* walk() releases root */
	n = lux_adb_cosmetic(lwc_string_data(host), lwc_string_length(host), (const char *const *)k.k, k.len, k.n,
			     MAXSEL, emit, &css);
	NSLOG(netsurf, INFO, "element hiding: %d class/id names, %d selectors, %zu bytes", k.n, n, css.len);
	for (i = 0; i < k.n; i++)
		free(k.k[i]);
	lwc_string_unref(host);
	if (!n || !css.buf) {
		free(css.buf);
		return false;
	}
	err = html_css_append_text(c, css.buf, css.len);
	free(css.buf);
	return err == NSERROR_OK;
}

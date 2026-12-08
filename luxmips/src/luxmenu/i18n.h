/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu i18n: external UTF-8 .lang catalogs and on-demand .lxf glyph packs.
 *
 * Languages live in /usr/share/luxmips/lang/<code>.lang (plain UTF-8 key=value
 * files, open-source friendly, zero strings hardcoded in C). Optional per-script
 * glyph overlays live alongside them as <code>.lxf (LMD2 FONT blocks, LZ4-packed)
 * so only the active language's non-base glyphs occupy RAM. */
#ifndef I18N_H
#define I18N_H
#include "lm.h"

#define I18N_MAX_LANGS 48

struct i18n_lang {
	char code[16]; /* e.g. "en", "ru", "uk", "zh-CN", "ar" */
	char name[64]; /* native endonym, e.g. "Deutsch", "日本語", "العربية" */
	int rtl;       /* 1 for RTL scripts (Arabic, Hebrew), 0 otherwise */
	int order;     /* sort hint from @order (default 500) */
};

void i18n_init(const char *cli_lang);
int i18n_set(const char *code, int persist);
int i18n_count(void);
const struct i18n_lang *i18n_info(int index);
int i18n_current_index(void);
const char *i18n_code(void);
const char *i18n_name(void);

/* O(1) translation lookup: active language -> English fallback -> key itself. */
const char *I(const char *key);

/* Optional per-language and native-name glyph overlays (same struct font layout
 * as luxmenu.dat; NULL if the font has no extra glyphs for the active pack). */
const struct font *i18n_font_overlay(int fn);
const struct font *i18n_font_names(int fn);

#endif

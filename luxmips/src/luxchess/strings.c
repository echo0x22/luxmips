/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess texts: the catalogs lang/<code>.lang (domain "luxchess", installed in
 * /usr/share/luxmips/lang/luxchess/) of the system language that LuxMenu sets, read once at
 * start-up through ../luxi18n.h. lang/en.lang is also built in (assets.c), so English shows when
 * no catalog can be read. The language's glyph pack (<code>.lcf beside the catalogs, made by
 * mkassets.py) adds the characters the linked fonts lack. LUXCHESS_LANG overrides the language. */
#define _GNU_SOURCE
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *STR[S_N];
int rtl;

static const char *const KEYS[S_N] = {
	[S_TITLE] = "title",
	[S_VS_AI] = "mode.vs_ai",
	[S_PVP] = "mode.pvp",
	[S_YOU] = "player.you",
	[S_COMPUTER] = "player.computer",
	[S_WHITE] = "side.white",
	[S_BLACK] = "side.black",
	[S_YOUR_MOVE] = "status.your_move",
	[S_TO_MOVE] = "status.to_move",
	[S_THINKING] = "status.thinking",
	[S_HINTING] = "status.hinting",
	[S_CHECK] = "status.check",
	[S_WINNER] = "status.winner",
	[S_LOST] = "status.lost",
	[S_MATE] = "result.checkmate",
	[S_STALEMATE] = "result.stalemate",
	[S_DRAW] = "result.draw",
	[S_WINS_WHITE] = "result.white_wins",
	[S_WINS_BLACK] = "result.black_wins",
	[S_YOU_WIN] = "result.you_win",
	[S_AI_WINS] = "result.computer_wins",
	[S_REPETITION] = "result.repetition",
	[S_FIFTY] = "result.fifty",
	[S_MATERIAL] = "result.material",
	[S_KEY_MOVE] = "key.move",
	[S_KEY_CANCEL] = "key.cancel",
	[S_KEY_MENU] = "key.menu",
	[S_KEY_CHANGE] = "key.change",
	[S_KEY_CHOOSE] = "key.choose",
	[S_KEY_CLOSE] = "key.close",
	[S_KEY_START] = "key.start",
	[S_TO_BOARD] = "key.board",
	[S_MENU] = "menu.title",
	[S_RESUME] = "menu.resume",
	[S_NEW] = "menu.new",
	[S_UNDO] = "menu.undo",
	[S_HINT] = "menu.hint",
	[S_LEVEL] = "menu.level",
	[S_ROTATE] = "menu.rotate",
	[S_FLIP] = "menu.flip",
	[S_THEME] = "menu.theme",
	[S_EXIT] = "menu.quit",
	[S_AUTO] = "value.auto",
	[S_OFF] = "value.off",
	[S_NEWGAME] = "new.title",
	[S_OPP] = "new.opponent",
	[S_OPP_AI] = "new.computer",
	[S_OPP_FRIEND] = "new.friend",
	[S_MY_COLOR] = "new.colour",
	[S_RANDOM] = "new.random",
	[S_START_GAME] = "new.start",
	[S_ROTATE_NOTE] = "new.rotate_note",
	[S_LEVEL_1] = "level.1",
	[S_LEVEL_2] = "level.2",
	[S_LEVEL_3] = "level.3",
	[S_LEVEL_4] = "level.4",
	[S_LEVEL_5] = "level.5",
	[S_LEVEL_6] = "level.6",
	[S_LEVEL_7] = "level.7",
	[S_LEVEL_8] = "level.8",
	[S_THEME_0] = "theme.wood",
	[S_THEME_1] = "theme.tournament",
	[S_THEME_2] = "theme.ice",
};

static int thai_upper(uint32_t c)
{
	return c == 0xE31 || (c >= 0xE34 && c <= 0xE37) || c == 0xE47 || c == 0xE4D;
}

static uint32_t thai_at(const unsigned char *p) /* the Thai letter at p, else 0 */
{
	return p[0] == 0xE0 && (p[1] == 0xB8 || p[1] == 0xB9) && p[2] ? 0xE00 + ((p[1] - 0xB8u) << 6) + (p[2] & 0x3Fu) : 0;
}

/* The glyphs have no shaping engine behind them, so Thai marks whose place in the font does not
 * suit become private-use characters that mkassets.py draws in the right place: 0xF000 + variant *
 * 0x80 + (mark - 0xE00); variant 1: left of the stem of a tall consonant (ป ฝ ฟ ฬ), 2: a tone mark
 * raised over an upper vowel or SARA AM's ring, 3: both. Both are 3 bytes in UTF-8, so the copy has
 * the same length. The same rule as thai_marks() in mkassets.py. */
static const char *thai_marks(const char *s)
{
	size_t n = strlen(s);
	unsigned char *o;
	int tall = 0, upper = 0;
	if (!strstr(s, "\xe0\xb8") && !strstr(s, "\xe0\xb9"))
		return s;
	if (!(o = malloc(n + 1)))
		return s;
	memcpy(o, s, n + 1);
	for (size_t i = 0; i < n;) {
		uint32_t c = thai_at(o + i), tone = c >= 0xE48 && c <= 0xE4C;
		if (!c) {
			tall = upper = 0;
			for (i++; i < n && (o[i] & 0xC0) == 0x80; i++)
				;
			continue;
		}
		if (c >= 0xE01 && c <= 0xE2E) {
			tall = c == 0xE1B || c == 0xE1D || c == 0xE1F || c == 0xE2C;
			upper = 0;
		} else if (thai_upper(c) || tone) {
			uint32_t v = tall ? 1 : 0;
			if (tone && (upper || (i + 3 < n && thai_at(o + i + 3) == 0xE33)))
				v |= 2;
			upper |= thai_upper(c);
			if (v) {
				uint32_t u = 0xF000 + v * 0x80 + c - 0xE00;
				o[i] = 0xEF;
				o[i + 1] = (unsigned char)(0x80 | ((u >> 6) & 0x3F));
				o[i + 2] = (unsigned char)(0x80 | (u & 0x3F));
			}
		} else if (c < 0xE38 || c > 0xE3A) {
			tall = upper = 0;
		}
		i += 3;
	}
	return (const char *)o;
}

void strings_init(void)
{
	const char *lang = getenv("LUXCHESS_LANG"), *root = getenv("LUXMIPS_ROOT");
	char path[512];
	if (lang)
		setenv("LUXMIPS_LANG", lang, 1);
	lx_i18n_open("luxchess");
	for (int i = 0; i < S_N; i++) {
		const char *v = LX(KEYS[i]);
		for (int k = 0; v == KEYS[i] && k < lc_en_n; k++) /* in no catalog: the built-in English */
			if (!strcmp(lc_en[k][0], KEYS[i]))
				v = lc_en[k][1];
		STR[i] = thai_marks(v);
	}
	rtl = lx_rtl();
	snprintf(path, sizeof(path), "%s/usr/share/luxmips/lang/luxchess/%s.lcf", root ? root : "", lx_lang());
	glyphs_load(path);
}

void join(char *out, int cap, const char *a, const char *b)
{
	snprintf(out, (size_t)cap, "%s \xc2\xb7 %s", rtl ? b : a, rtl ? a : b);
}

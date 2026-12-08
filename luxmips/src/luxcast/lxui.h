/* SPDX-License-Identifier: GPL-2.0-only */
/* lxui: luxcastd's own screens on the graphics layer, in the LuxMenu design's palette and type
 * (Inter 420/620, amber on warm black): the pairing PIN, the phone-browser code, the waiting
 * screen with a QR code, and the info line shown over a running cast (design "cast_picture"). */
#ifndef LXUI_H
#define LXUI_H
#include <stdint.h>

struct lxui_prompt {
	const char *caps;	/* small header, e.g. "Cast  ·  pairing" */
	const char *title;	/* e.g. "New device wants to cast" */
	const char *who;	/* e.g. "laptop  ·  192.0.2.227" */
	const char *code;	/* the digits, shown huge (grouped 3+3) */
	const char *line1, *line2;	/* instructions under the code; line2 is dimmed */
	const char *qr;		/* optional QR code text (URL), shown on the right */
	int seconds_left;	/* countdown bar: seconds left of seconds_total */
	int seconds_total;	/* the bar's full length (0 = no bar) */
	const char *back_label;	/* text next to the BACK key (NULL: "Cancel" / "Return") */
};

/* The "luxcast" catalog (/usr/share/luxmips/lang/luxcast/<code>.lang) in the system language,
 * through luxi18n.h: lxui's own texts ("ui.*") and luxcastd's. The language file is checked again
 * on every call (and on every prompt), so a change in LuxMenu applies to the next screen. */
const char *lxui_text(const char *key);
/* the same text in logical order and unshaped, for a renderer that lays it out itself (a browser) */
const char *lxui_text_raw(const char *key);
const char *lxui_lang(void);
int lxui_rtl(void);	/* the texts are right to left: lxui_prompt mirrors its layout */

/* Full-screen prompt (opaque). lxs_take() first. Texts come translated (visual order for
 * right-to-left languages, as luxi18n.h's LX() returns them); long ones are cut or wrapped. */
void lxui_prompt(const struct lxui_prompt *p);
/* Bottom info line over the picture (transparent elsewhere); hold = 0..1000 fill of the
 * "Hold BACK to stop" bar, < 0 hides the bar. text NULL clears the line. */
void lxui_info(const char *text, int hold);
/* Small multi-line text box in the top-left corner (stats); NULL clears it. */
void lxui_hud(const char *text);

/* Player controls over the picture (luxyoutube), bottom band y 520..720 in the info line's
 * style: brand dot, title, sub line, progress with time, key legend; a centred pause mark while
 * paused. Strings are UTF-8: Latin, Greek and Cyrillic always; CJK, Thai and Arabic glyphs only as far
 * as the current language's pack has them (the texts of the catalogs). NULL clears the band. */
struct lxui_player {
	const char *brand;	/* next to the dot, e.g. "YouTube" */
	const char *title;	/* the video title (cut with an ellipsis) */
	const char *sub;	/* channel, queue position... */
	const char *state;	/* translated by the caller, e.g. "Paused", "Loading 40 %"; NULL while playing */
	int pos_ms, dur_ms;	/* dur_ms 0 = live: no bar */
	int buf_ms;		/* buffered up to (media time) */
	int paused;
	const char *keys[8];	/* legend pairs: key, action, key, action... (NULL ends) */
};
void lxui_player(const struct lxui_player *p);
#endif

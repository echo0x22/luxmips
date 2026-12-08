/* SPDX-License-Identifier: GPL-2.0-only */
/* A remote-first on-screen keyboard for password and plain-text fields: five rows of keys
 * (digits, three letter rows, actions) walked with the arrows, typed with OK. Latin and
 * Russian layouts plus one symbol page; the value is UTF-8, limited in bytes. LuxMenu
 * draws it with gfx.c; luxterm builds the same file with LUXTERM_KEYBOARD. The editor's own
 * words (Space, Delete, the hints) come from kb_text(), which each program implements. */
#include "keyboard.h"
#ifdef LUXTERM_KEYBOARD
#include "../luxterm/keyboard_graphics.h"
#else
#include "lm.h"
#endif
#include <stdio.h>
#include <string.h>

static const char *const letters[][4] = {{"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"},
					 {"1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"},
					 {"1234567890", "йцукенгшщзхъ", "фывапролджэ", "ячсмитьбюё"},
					 {"1234567890", "ЙЦУКЕНГШЩЗХЪ", "ФЫВАПРОЛДЖЭ", "ЯЧСМИТЬБЮЁ"},
					 {"1234567890", "!@#$%^&*()", "-_=+[]{}<>", ".,:;/?|\\'\"`~"}};

enum { SHIFT, LAYOUT, LANGUAGE, PREV_CHAR, NEXT_CHAR, SPACE, ERASE, ACCEPT, ACTIONS };
static const int action_edges[] = {0, 114, 228, 350, 438, 526, 748, 896, 1104};
static const char *row_chars(const struct keyboard *kb, int r)
{
	return letters[kb->symbols ? 4 : kb->russian * 2 + kb->upper][r];
}
static int bytes(const char *s)
{
	return (unsigned char)*s < 128 ? 1 : 2;
} /* built-in alphabets */
static int count(const struct keyboard *kb, int r)
{
	if (r == 4)
		return ACTIONS;
	int n = 0;
	for (const char *s = row_chars(kb, r); *s; s += bytes(s))
		n++;
	return n;
}
static rect key_rect(const struct keyboard *kb, int row, int col)
{
	int n = count(kb, row), pitch = n > 10 ? 1104 / n : 110;
	int x = row == 4 ? 88 + action_edges[col] : (SW - n * pitch) / 2 + col * pitch;
	int w = row == 4 ? action_edges[col + 1] - action_edges[col] : pitch;
	if (kb->compact) {	/* docked: rows of 40 px under a one-line field, the screen above stays */
		int yc = KB_DOCK_Y + 8 + row * 46 + (row == 4 ? 4 : 0);
		return (rect){x + 3, yc, x + w - 3, yc + 40};
	}
	int y = 260 + row * 65 + (row == 4 ? 10 : 0);
	return (rect){x + 3, y, x + w - 3, y + 56};
}
void kb_clear(struct keyboard *kb)
{
	volatile unsigned char *p = (volatile unsigned char *)kb;
	for (unsigned i = 0; i < sizeof(*kb); i++)
		p[i] = 0;
}
void kb_open(struct keyboard *kb, unsigned limit, int secret, int russian)
{
	kb_clear(kb);
	kb->limit = limit < sizeof(kb->value) ? limit : sizeof(kb->value) - 1;
	kb->secret = secret;
	kb->russian = russian;
	kb_text(NULL);	/* a new editor: the words may follow a changed language */
}
int kb_hover(struct keyboard *kb, int x, int y)
{
	for (int row = 0; row < 5; row++)
		for (int col = 0; col < count(kb, row); col++) {
			rect r = key_rect(kb, row, col);
			if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) {
				kb->row = row;
				kb->col = col;
				return 1;
			}
		}
	return 0;
}
static size_t last_char(const char *s, size_t len)
{
	if (!len)
		return 0;
	size_t i = len - 1;
	while (i && ((unsigned char)s[i] & 0xc0) == 0x80)
		i--;
	return i;
}
int kb_key(struct keyboard *kb, int k, uint32_t now)
{
	int row = kb->row, col = kb->col, n = count(kb, row);
	if (k == K_UP || k == K_DOWN) {
		rect from = key_rect(kb, row, col);
		kb->row = (row + (k == K_UP ? 4 : 1)) % 5;
		int best = SW * 2;
		for (int i = 0; i < count(kb, kb->row); i++) {
			rect r = key_rect(kb, kb->row, i);
			int d = (r.x0 + r.x1) - (from.x0 + from.x1);
			if (d < 0)
				d = -d;
			if (d < best) {
				best = d;
				kb->col = i;
			}
		}
	} else if (k == K_LEFT || k == K_RIGHT)
		kb->col = (col + n + (k == K_LEFT ? -1 : 1)) % n;
	else if (k == K_PLAY || (k == K_OK && row == 4 && col == ACCEPT))
		return KB_SUBMIT;
	else if (k == K_OK) {
		size_t len = strlen(kb->value);
		if (row != 4 || col == SPACE) {
			const char *s = " ";
			if (row != 4) {
				s = row_chars(kb, row);
				for (int i = 0; i < col; i++)
					s += bytes(s);
			}
			int add = bytes(s);
			if (len + add <= kb->limit) {
				memmove(kb->value + kb->cursor + add, kb->value + kb->cursor,
					len - kb->cursor + 1);
				memcpy(kb->value + kb->cursor, s, add);
				kb->cursor += add;
				kb->typed_at = now;
				kb->revealing = kb->secret;
				return KB_EDIT;
			}
		} else if (col == PREV_CHAR || col == NEXT_CHAR) {
			if (col == PREV_CHAR)
				kb->cursor = last_char(kb->value, kb->cursor);
			else if (kb->cursor < len)
				kb->cursor += bytes(kb->value + kb->cursor);
			kb->revealing = 0;
		} else if (col == ERASE && kb->cursor) {
			size_t prev = last_char(kb->value, kb->cursor);
			size_t removed = kb->cursor - prev;
			memmove(kb->value + prev, kb->value + kb->cursor, len - kb->cursor + 1);
			memset(kb->value + len - removed, 0, removed + 1);
			kb->cursor = prev;
			kb->revealing = 0;
			return KB_EDIT;
		} else if (col == SHIFT) {
			kb->upper = !kb->upper;
			kb->symbols = 0;
		} else if (col == LAYOUT)
			kb->symbols = !kb->symbols;
		else if (col == LANGUAGE) {
			kb->russian = !kb->russian;
			kb->symbols = 0;
		}
	}
	return KB_NAV;
}
/* The docked keyboard types straight into a terminal: the bytes OK (or PLAY) on the focused key
 * sends (a letter, " ", DEL for Delete, CR for Enter, ESC [ D / ESC [ C for the arrows) go to out;
 * 0 for a move or a layout switch, which kb_key() makes. Nothing is kept in kb->value. */
int kb_press(struct keyboard *kb, int k, uint32_t now, char *out, size_t cap)
{
	out[0] = 0;
	if (k == K_PLAY)
		return snprintf(out, cap, "\r");
	if (k != K_OK) {
		kb_key(kb, k, now);
		return 0;
	}
	if (kb->row == 4) {
		const char *seq = kb->col == SPACE ? " " : kb->col == ERASE ? "\x7f" : kb->col == ACCEPT ? "\r"
				: kb->col == PREV_CHAR ? "\x1b[D" : kb->col == NEXT_CHAR ? "\x1b[C" : NULL;
		if (!seq) {		/* Shift, symbols, the other alphabet */
			kb_key(kb, k, now);
			return 0;
		}
		return snprintf(out, cap, "%s", seq);
	}
	const char *s = row_chars(kb, kb->row);
	for (int i = 0; i < kb->col; i++)
		s += bytes(s);
	int n = bytes(s);
	if ((size_t)n >= cap)
		return 0;
	memcpy(out, s, n);
	out[n] = 0;
	return n;
}
int kb_reveal_wait(struct keyboard *kb, uint32_t now)
{
	if (!kb->revealing)
		return -1;
	uint32_t elapsed = now - kb->typed_at;
	if (elapsed < 2000)
		return 2000 - (int)elapsed;
	kb->revealing = 0;
	return 0;
}
/* the editor's own words: kb.* keys of LuxMenu's catalog through kb_text(); the English text
 * stands in when no catalog has the key (a host test without an installed catalog) */
static const char *word(const char *key, const char *en)
{
	const char *s = kb_text(key);

	return s && *s && strcmp(s, key) ? s : en;
}

void kb_draw(const struct keyboard *kb, const char *context, const char *title, const char *submit,
	     const char *message, int unused)
{
	(void)unused;
	char fit[144], ch[4], tally[32];
	/* the field's text baseline and box: the page's, or the docked keyboard's one-line field */
	int fy = kb->compact ? KB_DOCK_Y + 34 : 204, fy0 = kb->compact ? KB_DOCK_Y + 6 : 158,
	    fy1 = kb->compact ? KB_DOCK_Y + 44 : 229;
	if (kb->compact) {	/* docked: the keys only, they type straight into the terminal */
		g_rect(0, KB_DOCK_Y, SW, SH, 0x151311, 255);
		g_rect(0, KB_DOCK_Y, SW, KB_DOCK_Y + 2, C_AMBER, 255);
		(void)context;
		(void)title;
		goto keys;
	} else {
		g_rect(0, 0, SW, SH, 0x151311, 255);
		g_rect(88, 53, 116, 56, C_AMBER, 255);
		t_fit(FN_L24, context, 0, 900, fit, sizeof(fit));
		g_text(FN_L24, 131, 63, fit, C_DIM, 255, 0);
		g_text(FN_H52, 86, 133, title, C_INK, 255, 0);
	}
	g_rrect(88, fy0, 1192, fy1, 12, 0, 0x302a24, 255);
	g_rect(88, fy0 + 21 - (kb->compact ? 12 : 0), 91, fy1 - 21 + (kb->compact ? 12 : 0), C_AMBER, 255);
	size_t len = strlen(kb->value);
	snprintf(tally, sizeof(tally), "%zu / %u B", len, kb->limit);
	g_text(FN_S22, 1166, fy - 1, tally, C_DIM, 255, T_RIGHT | T_TNUM);
	int end = 115, caret = end;
	if (!len)
		g_text(FN_R28, 130, fy,
		       kb->secret ? word("kb.password", "Password") : word("kb.text", "Text"),
		       C_MUTE, 255, 0);
	else if (kb->secret) {
		size_t last = last_char(kb->value, kb->cursor);
		for (size_t i = 0; i < len; i += bytes(kb->value + i)) {
			if (i == kb->cursor)
				caret = end;
			if (i == last && kb->revealing) {
				int n = bytes(kb->value + i);
				memcpy(ch, kb->value + i, n);
				ch[n] = 0;
				end += g_text(FN_R28B, end, fy, ch[0] == ' ' ? "_" : ch, C_LUX, 255, 0);
			} else {
				g_disc((end + 5) * 16, (fy - 10) * 16, 4 * 16, C_INK, 255);
				end += 13;
			}
		}
	} else {
		char window[sizeof(kb->value)];
		memcpy(window, kb->value, len + 1);
		window[kb->cursor] = 0;
		size_t start = 0;
		while (t_width(FN_R28, window + start, 0) > 900)
			start += bytes(window + start);
		caret = end + t_width(FN_R28, window + start, 0);
		memcpy(window, kb->value, len + 1);
		size_t stop = len;
		while (stop > kb->cursor && t_width(FN_R28, window + start, 0) > 900) {
			stop = last_char(window, stop);
			window[stop] = 0;
		}
		end += g_text(FN_R28, end, fy, window + start, C_INK, 255, 0);
	}
	if (kb->cursor == len)
		caret = end;
	if (len)
		g_rect(caret + 1, fy - 25, caret + 3, fy + 4, C_LUX, 255);
keys:
	for (int r = 0; r < 5; r++) {
		const char *s = r == 4 ? "" : row_chars(kb, r);
		for (int c = 0; c < count(kb, r); c++) {
			const char *label;
			int on = (r == kb->row && c == kb->col);
			rect box = key_rect(kb, r, c);
			if (r == 4) {
				const char *labels[] = {kb->upper ? "abc" : "ABC",
							kb->symbols ? (!kb->russian ? "abc" : "АБВ") : "#+=",
							/* names the layout it switches to */
							kb->russian ? "EN" : "РУ",
							"←",
							"→",
							word("kb.space", "Space"),
							word("kb.delete", "Delete"),
							submit};
				label = labels[c];
			} else {
				int l = bytes(s);
				memcpy(ch, s, l);
				ch[l] = 0;
				s += l;
				label = ch;
			}
			uint32_t fill = r == 4 ? (c == ACCEPT ? 0x614926 : 0x332d26) : 0x292621;
			g_rrect(box.x0, box.y0, box.x1, box.y1, 10, 0, on ? C_LUX : fill, 255);
			g_text(r == 4 ? FN_L24B : FN_R28B, (box.x0 + box.x1) / 2, box.y0 + (kb->compact ? 29 : 37), label,
			       on ? 0x211b13 : (r == 4 ? C_LUX : C_INK), 255, T_MID);
		}
	}
	if (kb->compact) {	/* no hint row: a message sits in the panel's top edge */
		if (*message)
			g_text(FN_S22, 1192, KB_DOCK_Y + 3, message, C_LUX, 255, T_RIGHT);
		return;
	}
	if (*message)
		g_text(FN_S22, 90, 628, message, C_LUX, 255, 0);
	const char *h[] = {"UD",   word("kb.row", "Row"),   "LR",   word("kb.key", "Key"),
			   "OK",   word("kb.type", "Type"), "PLAY", submit,
			   "BACK", word("kb.cancel", "Cancel")};
	g_hints(h, 5, 88, 680);
}

/* SPDX-License-Identifier: GPL-2.0-only */
/* The on-screen keyboard (keyboard.c), shared by LuxMenu and luxterm. kb_key() returns
 * KB_NAV (focus moved), KB_EDIT (the value changed) or KB_SUBMIT. The editor's own words are kb.*
 * keys of LuxMenu's catalog, looked up through kb_text() (the layout is `russian`). */
#ifndef LUX_KEYBOARD_H
#define LUX_KEYBOARD_H
#include <stdint.h>
struct keyboard {
	char value[129];
	unsigned limit, cursor;
	int row, col, upper, russian, symbols, secret, revealing;
	int compact;		/* set after kb_open(): keys docked under KB_DOCK_Y, typed with kb_press() */
	uint32_t typed_at;
};
enum { KB_NAV, KB_EDIT, KB_SUBMIT };
#define KB_DOCK_Y 482	/* the docked keyboard's top edge (kb->compact) */
void kb_open(struct keyboard *kb, unsigned byte_limit, int secret, int russian);
void kb_clear(struct keyboard *kb);
int kb_key(struct keyboard *kb, int key, uint32_t now);
int kb_hover(struct keyboard *kb, int x, int y);
int kb_reveal_wait(struct keyboard *kb, uint32_t now);
#include <stddef.h>
int kb_press(struct keyboard *kb, int key, uint32_t now, char *out, size_t cap);
/* (the last argument is ignored: the editor's words follow the system language through kb_text()) */
void kb_draw(const struct keyboard *kb, const char *context, const char *title, const char *submit,
	     const char *message, int unused);
/* Implemented by the program: the text of a kb.* key in the current language, or the key itself
 * when it has none; kb_text(NULL) says a new editor opens (a program may reread the language). */
const char *kb_text(const char *key);
#endif

/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti: C++ glue between the IrrlichtMt device (la_device.cpp), the input layer
 * (la_input.cpp) and the video driver (la_driver.cpp). */
#ifndef LA_IRR_H
#define LA_IRR_H
#include "IEventReceiver.h"
#include "Keycodes.h"

bool la_post_event(const SEvent &ev);		/* into Luanti's event receiver */
int la_cursor_relative(void);			/* 1 = playing (camera), 0 = a menu wants a pointer */
int la_cursor_visible(void);
void la_cursor_get(int *x, int *y);
void la_cursor_set(int x, int y);
void la_game_size(int *w, int *h);

/* SDL scancodes (= USB HID usages), which Luanti's key settings store (SYSTEM_SCANCODE_n) */
u32 la_scancode_from_key(const Keycode &key);
Keycode la_key_from_scancode(u32 scancode);

#endif

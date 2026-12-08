/* SPDX-License-Identifier: GPL-2.0-only */
/* evdev key and button codes -> LuxMenu keys (K_*), for input_dev.c */
#ifndef LUXMENU_KEYMAP_H
#define LUXMENU_KEYMAP_H
#include <linux/input.h>
#include "lm.h"

static inline int map_key(int code, int vf320_ir)
{
	switch (code) {
	case KEY_UP: case BTN_DPAD_UP: return K_UP;
	case KEY_DOWN: case BTN_DPAD_DOWN: return K_DOWN;
	case KEY_LEFT: case BTN_DPAD_LEFT: return K_LEFT;
	case KEY_RIGHT: case BTN_DPAD_RIGHT: return K_RIGHT;
	case KEY_OK: case KEY_ENTER: case KEY_KPENTER: case KEY_SELECT: return K_OK;
	case KEY_EXIT: case KEY_BACK: case KEY_ESC: case KEY_BACKSPACE: return K_BACK;
	case KEY_MENU: return vf320_ir ? K_SETTINGS : K_MENU;
	case KEY_COMPOSE: return K_MENU;
	case KEY_SETUP: case KEY_CONFIG: return K_SETTINGS;
	case KEY_SWITCHVIDEOMODE: case KEY_VIDEO_NEXT: case KEY_VIDEO: return K_SOURCE;
	case KEY_HOME: return vf320_ir ? K_SOURCE : K_HOME;
	case KEY_HOMEPAGE: return K_HOME;
	case KEY_PLAY: case KEY_PLAYPAUSE: case KEY_PAUSE: case KEY_SPACE: return K_PLAY;
	case KEY_VOLUMEUP: case KEY_KPPLUS: return K_VOLUP;
	case KEY_VOLUMEDOWN: case KEY_KPMINUS: return K_VOLDOWN;
	case KEY_MUTE: return K_MUTE;
	case KEY_POWER: return K_POWER;
	}
	return K_NONE;
}

#endif
